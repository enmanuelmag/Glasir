// SPDX-License-Identifier: MIT
#include "scaler_d3d12.h"

#include <cstring>
#include <format>

#include "../../third_party/smaa/AreaTex.h"
#include "../../third_party/smaa/SearchTex.h"
#include "native_blend_ps.h"
#include "native_edges_low_ps.h"
#include "native_edges_medium_ps.h"
#include "native_edges_high_ps.h"
#include "native_edges_ultra_ps.h"
#include "native_fxaa_ps.h"
#include "temporal_luma_ps.h"
#include "temporal_cut_ps.h"
#include "temporal_motion_ps.h"
#include "temporal_resolve_ps.h"
#include "dlaa_color_ps.h"
#include "dlaa_depth_ps.h"
#include "dlaa_vectors_ps.h"
#include "dlaa_resolve_ps.h"
#include "native_weights_low_ps.h"
#include "native_weights_medium_ps.h"
#include "native_weights_high_ps.h"
#include "native_weights_ultra_ps.h"

// fxc output (CMakeLists.txt): scale.hlsl.
#include "native_adaptive_edge_ps.h"
#include "native_adaptive_ps.h"
#include "native_easu_ps.h"
#include "native_fine_repair_ps.h"
#include "native_finesharp_ps.h"
#include "native_lanczos_ps.h"
#include "native_luma_ps.h"
#include "native_nis_ps.h"
#include "native_rcas_ps.h"
#include "native_scale_vs.h"

namespace glasir::native {
namespace {

constexpr DXGI_FORMAT kOutFormat = DXGI_FORMAT_R10G10B10A2_UNORM;
constexpr DXGI_FORMAT kMidFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;  // across, before down: ringing kept
// The sharpeners' first pass: the picture as it came (exact for 10 bits, as a
// 16-bit float's rounding is not) and what the second pass needs in alpha.
constexpr DXGI_FORMAT kSharpMidFormat = DXGI_FORMAT_R16G16B16A16_UNORM;
static_assert(sizeof(areaTexBytes) == AREATEX_SIZE && sizeof(searchTexBytes) == SEARCHTEX_SIZE);
constexpr UINT kInputs = 4;  // DLAA resolve: picture, neural output, block motion and previous luma
constexpr UINT kViews = 96 * kInputs;  // ring, including up to seven AA passes per frame
constexpr UINT kConstants = 12;  // scale.hlsl's Constants

}  // namespace

bool D3D12Scaler::init(ID3D12Device *device, std::string &why) {
    device_ = device;
    D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kInputs, 0, 0, 0};
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants.Num32BitValues = kConstants;
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable.NumDescriptorRanges = 1;
    params[1].DescriptorTable.pDescriptorRanges = &range;
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_STATIC_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_STATIC_SAMPLER_DESC samplers[] = {sampler, sampler};
    samplers[1].Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
    samplers[1].ShaderRegister = 1;
    const D3D12_ROOT_SIGNATURE_DESC rd{2, params, 2, samplers, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    if (!d3d12::root_signature(device, rd, rs_, why)) return false;
    auto pso = [&](const void *ps, size_t size, DXGI_FORMAT f, ComPtr<ID3D12PipelineState> &out) {
        return d3d12::fullscreen_pso(device, rs_.Get(), g_native_scale_vs, sizeof(g_native_scale_vs), ps, size, f, out,
                                     why);
    };
    if (!pso(g_native_lanczos_ps, sizeof(g_native_lanczos_ps), kMidFormat, lanczos_mid_pso_) ||
        !pso(g_native_lanczos_ps, sizeof(g_native_lanczos_ps), kOutFormat, lanczos_pso_) ||
        !pso(g_native_easu_ps, sizeof(g_native_easu_ps), kOutFormat, easu_pso_) ||
        !pso(g_native_rcas_ps, sizeof(g_native_rcas_ps), kOutFormat, rcas_pso_) ||
        !pso(g_native_nis_ps, sizeof(g_native_nis_ps), kOutFormat, nis_pso_) ||
        !pso(g_native_adaptive_edge_ps, sizeof(g_native_adaptive_edge_ps), kSharpMidFormat, adaptive_edge_pso_) ||
        !pso(g_native_adaptive_ps, sizeof(g_native_adaptive_ps), kOutFormat, adaptive_pso_) ||
        !pso(g_native_luma_ps, sizeof(g_native_luma_ps), kOutFormat, luma_pso_) ||
        !pso(g_native_finesharp_ps, sizeof(g_native_finesharp_ps), kSharpMidFormat, finesharp_pso_) ||
        !pso(g_native_fine_repair_ps, sizeof(g_native_fine_repair_ps), kOutFormat, fine_repair_pso_))
        return false;
    D3D12_DESCRIPTOR_HEAP_DESC sd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kViews,
                                  D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    D3D12_DESCRIPTOR_HEAP_DESC rtd{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 17, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    if (FAILED(device->CreateDescriptorHeap(&sd, IID_PPV_ARGS(&srv_heap_))) ||
        FAILED(device->CreateDescriptorHeap(&rtd, IID_PPV_ARGS(&rtv_heap_)))) {
        why = "descriptor heaps";
        return false;
    }
    srv_size_ = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    rtv_size_ = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    mid_.rtv = 0;
    easu_.rtv = 1;
    lanczos_.rtv = 2;
    sharp_.rtv = 3;
    sharp_mid_.rtv = 4;
    edges_.rtv = 5;
    weights_.rtv = 6;
    aa_.rtv = 7;
    history_[0].rtv = 8;
    history_[1].rtv = 9;
    luma_history_[0].rtv = 10;
    luma_history_[1].rtv = 11;
    motion_.rtv = 12;
    cut_.rtv = 13;
    dl_color_.rtv = 14;
    dl_depth_.rtv = 15;
    dl_vectors_.rtv = 16;
    return true;
}

void D3D12Scaler::release() {
    dlaa_.release();
    forget();
    last_temporal_ = {};
    for (Target *t : {&mid_, &easu_, &lanczos_, &sharp_, &sharp_mid_, &dl_color_, &dl_depth_, &dl_vectors_,
                      &edges_, &weights_, &aa_,
                      &history_[0], &history_[1], &luma_history_[0], &luma_history_[1], &motion_, &cut_}) {
        t->tex.Reset();
        t->w = t->h = 0;
    }
    retired_.clear();  // the renderer waits for the GPU before a release
    way_.clear();
}

void D3D12Scaler::shutdown() {
    release();
    lanczos_mid_pso_.Reset();
    lanczos_pso_.Reset();
    easu_pso_.Reset();
    rcas_pso_.Reset();
    nis_pso_.Reset();
    adaptive_edge_pso_.Reset();
    adaptive_pso_.Reset();
    luma_pso_.Reset();
    finesharp_pso_.Reset();
    fine_repair_pso_.Reset();
    temporal_luma_.Reset();
    temporal_cut_.Reset();
    temporal_motion_.Reset();
    temporal_resolve_.Reset();
    dl_vectors_ps_.Reset();
    dl_depth_ps_.Reset();
    dl_color_ps_.Reset();
    dl_resolve_ps_.Reset();
    fxaa_pso_.Reset();
    for (auto &p : smaa_) p = {};
    blend_pso_.Reset();
    area_.Reset();
    search_.Reset();
    rs_.Reset();
    srv_heap_.Reset();
    rtv_heap_.Reset();
    device_.Reset();
    srv_next_ = 0;
}

bool D3D12Scaler::ensure(Target &t, UINT w, UINT h, DXGI_FORMAT format, Gpu &gpu) {
    if (t.tex && t.w == w && t.h == h && t.format == format) return true;
    // The texture it replaces may still be read by frames in flight.
    if (t.tex) retired_.emplace_back(std::move(t.tex), gpu.next_fence_value());
    t.tex.Reset();
    if (FAILED(d3d12::render_target(device_.Get(), w, h, format, kReadState, t.tex))) {
        t.w = t.h = 0;
        return false;
    }
    t.w = w;
    t.h = h;
    t.format = format;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += SIZE_T(t.rtv) * rtv_size_;
    device_->CreateRenderTargetView(t.tex.Get(), nullptr, rtv);
    return true;
}

FrameDesc D3D12Scaler::pass(Gpu &gpu, ID3D12PipelineState *pso, const FrameDesc &in, Target &out,
                            const float constants[12], ID3D12Resource *second, ID3D12Resource *third,
                            ID3D12Resource *fourth) {
    ID3D12GraphicsCommandList *l = gpu.list();
    ID3D12DescriptorHeap *heaps[] = {srv_heap_.Get()};
    l->SetDescriptorHeaps(1, heaps);
    const UINT view = srv_next_;
    srv_next_ = (srv_next_ + kInputs) % kViews;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = srv_heap_->GetCPUDescriptorHandleForHeapStart();
    D3D12_GPU_DESCRIPTOR_HANDLE gpu_view = srv_heap_->GetGPUDescriptorHandleForHeapStart();
    cpu.ptr += SIZE_T(view) * srv_size_;
    gpu_view.ptr += UINT64(view) * srv_size_;
    D3D12_SHADER_RESOURCE_VIEW_DESC v{};
    v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    v.Texture2D.MipLevels = 1;
    v.Format = in.format;
    device_->CreateShaderResourceView(in.resource, &v, cpu);
    for (auto *resource : {second, third, fourth}) {
        cpu.ptr += srv_size_;
        v.Format = resource ? resource->GetDesc().Format : in.format;
        device_->CreateShaderResourceView(resource, &v, cpu);
    }

    d3d12::barrier(l, out.tex.Get(), kReadState, D3D12_RESOURCE_STATE_RENDER_TARGET);
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += SIZE_T(out.rtv) * rtv_size_;
    l->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    const D3D12_VIEWPORT vp{0, 0, float(out.w), float(out.h), 0, 1};
    const RECT all{0, 0, LONG(out.w), LONG(out.h)};
    l->RSSetViewports(1, &vp);
    l->RSSetScissorRects(1, &all);
    l->SetGraphicsRootSignature(rs_.Get());
    l->SetPipelineState(pso);
    l->SetGraphicsRoot32BitConstants(0, kConstants, constants, 0);
    l->SetGraphicsRootDescriptorTable(1, gpu_view);
    l->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    l->DrawInstanced(3, 1, 0, 0);
    d3d12::barrier(l, out.tex.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, kReadState);
    FrameDesc d;
    d.resource = out.tex.Get();
    d.width = out.w;
    d.height = out.h;
    d.format = out.format;
    d.encoding = in.encoding;
    return d;
}

// Upload the two immutable SMAA tables on first use. Retire the staging
// buffers on the same fence as resized render targets.
bool D3D12Scaler::lookup(Gpu &gpu, ComPtr<ID3D12Resource> &tex, UINT w, UINT h, DXGI_FORMAT format,
                         const unsigned char *data, UINT pitch) {
    if (tex) return true;
    const auto desc = d3d12::texture_desc(w, h, format);
    const auto local = d3d12::heap(D3D12_HEAP_TYPE_DEFAULT);
    ComPtr<ID3D12Resource> table, upload;
    if (FAILED(device_->CreateCommittedResource(&local, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
                                                nullptr, IID_PPV_ARGS(&table)))) return false;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
    UINT64 bytes = 0;
    device_->GetCopyableFootprints(&desc, 0, 1, 0, &layout, nullptr, nullptr, &bytes);
    const auto host = d3d12::heap(D3D12_HEAP_TYPE_UPLOAD);
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = bytes;
    buffer.Height = 1;
    buffer.DepthOrArraySize = 1;
    buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(device_->CreateCommittedResource(&host, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_GENERIC_READ,
                                                nullptr, IID_PPV_ARGS(&upload)))) return false;
    void *mapped = nullptr;
    const D3D12_RANGE no_read{0, 0};
    if (FAILED(upload->Map(0, &no_read, &mapped))) return false;
    for (UINT y = 0; y < h; ++y)
        std::memcpy(static_cast<unsigned char *>(mapped) + y * layout.Footprint.RowPitch, data + y * pitch, pitch);
    upload->Unmap(0, nullptr);
    D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
    src.pResource = upload.Get();
    src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src.PlacedFootprint = layout;
    dst.pResource = table.Get();
    dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    gpu.list()->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    d3d12::barrier(gpu.list(), table.Get(), D3D12_RESOURCE_STATE_COPY_DEST, kReadState);
    retired_.emplace_back(std::move(upload), gpu.next_fence_value());
    tex = std::move(table);
    return true;
}

void D3D12Scaler::retire_unused_aa(Gpu &gpu, AntiAliasing mode) {
    if (mode != AntiAliasing::Dlaa) {
        if (dlaa_.allocated()) gpu.flush();
        dlaa_.release();
        for (Target *t : {&dl_vectors_, &dl_color_, &dl_depth_})
            if (t->tex) retired_.emplace_back(std::move(t->tex), gpu.next_fence_value());
    }
    if (mode != AntiAliasing::Temporal && mode != AntiAliasing::Dlaa) {
        forget();
        last_temporal_ = {};
        for (Target *t : {&history_[0], &history_[1], &luma_history_[0], &luma_history_[1], &motion_, &cut_})
            if (t->tex) retired_.emplace_back(std::move(t->tex), gpu.next_fence_value());
    }
    // A 4K output and the two SMAA targets occupy about 79 MiB.
    if (mode == AntiAliasing::Smaa) return;
    for (Target *t : {&edges_, &weights_, &aa_}) {
        if (t == &aa_ && mode == AntiAliasing::Fxaa) continue;
        if (t->tex) retired_.emplace_back(std::move(t->tex), gpu.next_fence_value());
    }
}

FrameDesc D3D12Scaler::temporal(const StageFrame &f, bool neural) {
    const auto &in = f.input;
    Gpu &gpu = *f.gpu;
    const UINT w = in.width, h = in.height;
    const UINT lw = (w + 1) / 2, lh = (h + 1) / 2, bw = (w + 7) / 8, bh = (h + 7) / 8;
    if (!f.follows || last_temporal_.width != w || last_temporal_.height != h ||
        last_temporal_.encoding != in.encoding || temporal_input_ != in.format)
        forget();
    if (!f.is_new_frame && temporal_valid_) return last_temporal_;

    auto ready = [&](ComPtr<ID3D12PipelineState> &pso, const auto &shader, DXGI_FORMAT format) {
        std::string why;
        return pso || d3d12::fullscreen_pso(device_.Get(), rs_.Get(), g_native_scale_vs, sizeof(g_native_scale_vs),
                                            shader, sizeof(shader), format, pso, why);
    };
    constexpr auto luma = DXGI_FORMAT_R8_UNORM;
    constexpr auto vectors = DXGI_FORMAT_R16G16_FLOAT;
    constexpr auto depth = DXGI_FORMAT_R32_FLOAT;
    if (neural && (in.encoding != Encoding::Sdr || !dlaa_.prepare(gpu, w, h) ||
                   !ready(dl_color_ps_, g_dlaa_color_ps, kMidFormat) ||
                   !ready(dl_vectors_ps_, g_dlaa_vectors_ps, vectors) ||
                   !ready(dl_depth_ps_, g_dlaa_depth_ps, depth) ||
                   !ready(dl_resolve_ps_, g_dlaa_resolve_ps, kOutFormat) ||
                   !ensure(dl_color_, w, h, kMidFormat, gpu) || !ensure(dl_vectors_, w, h, vectors, gpu) ||
                   !ensure(dl_depth_, w, h, depth, gpu))) {
        forget();
        return in;
    }
    if (!ready(temporal_luma_, g_temporal_luma_ps, luma) ||
        !ready(temporal_cut_, g_temporal_cut_ps, luma) ||
        !ready(temporal_motion_, g_temporal_motion_ps, kMidFormat) ||
        (!neural && !ready(temporal_resolve_, g_temporal_resolve_ps, kOutFormat)) ||
        !ensure(history_[0], w, h, kOutFormat, gpu) || (!neural && !ensure(history_[1], w, h, kOutFormat, gpu)) ||
        !ensure(luma_history_[0], lw, lh, luma, gpu) || !ensure(luma_history_[1], lw, lh, luma, gpu) ||
        !ensure(cut_, 1, 1, luma, gpu) || !ensure(motion_, bw, bh, kMidFormat, gpu)) {
        forget();
        return in;
    }
    const UINT cur = temporal_slot_, prev = cur ^ 1;
    const float k[kConstants] = {1.f / w, 1.f / h, float(w), float(h), 1.f / lw, 1.f / lh,
                                 1.f / bw, 1.f / bh, temporal_valid_ ? 1.f : 0.f};
    auto level = pass(gpu, temporal_luma_.Get(), in, luma_history_[cur], k);
    if (temporal_valid_) {
        auto *prior = luma_history_[prev].tex.Get();
        pass(gpu, temporal_cut_.Get(), level, cut_, k, prior);
        pass(gpu, temporal_motion_.Get(), level, motion_, k, prior, cut_.tex.Get());
    }
    if (neural) {
        // DLAA uses the same motion estimate but never the TAA color blend.
        if (!temporal_valid_) pass(gpu, dl_depth_ps_.Get(), in, dl_depth_, k);
        auto *flow = temporal_valid_ ? motion_.tex.Get() : nullptr;
        auto *prior = temporal_valid_ ? luma_history_[prev].tex.Get() : nullptr;
        pass(gpu, dl_vectors_ps_.Get(), in, dl_vectors_, k, nullptr, flow, prior);
        pass(gpu, dl_color_ps_.Get(), in, dl_color_, k);
        auto *result = dlaa_.evaluate(f, dl_color_.tex.Get(), dl_vectors_.tex.Get(), dl_depth_.tex.Get(), !temporal_valid_);
        if (!result) {
            forget();
            return in;
        }
        last_temporal_ = pass(gpu, dl_resolve_ps_.Get(), in, history_[0], k, result, flow, prior);
    } else {
        last_temporal_ = pass(gpu, temporal_resolve_.Get(), in, history_[cur], k,
                              temporal_valid_ ? history_[prev].tex.Get() : nullptr,
                              temporal_valid_ ? motion_.tex.Get() : nullptr);
    }
    temporal_input_ = in.format;
    temporal_valid_ = true;
    temporal_slot_ = prev;
    return last_temporal_;
}

FrameDesc D3D12Scaler::antialias(const StageFrame &f, AntiAliasing mode, int quality) {
    const FrameDesc &in = f.input;
    if (!in || mode == AntiAliasing::Off) return in;
    if (mode == AntiAliasing::Temporal || mode == AntiAliasing::Dlaa) return temporal(f, mode == AntiAliasing::Dlaa);
    Gpu &gpu = *f.gpu;
    const UINT w = in.width, h = in.height;
    const float k[kConstants] = {1.0f / float(w), 1.0f / float(h), float(w), float(h)};
    if (!ensure(aa_, w, h, kOutFormat, gpu)) return in;
    // Lazy pipelines keep optional AA failures isolated from regular scaling.
    auto ready = [&](ComPtr<ID3D12PipelineState> &pso, const auto &shader, DXGI_FORMAT format) {
        std::string why;
        return pso || d3d12::fullscreen_pso(device_.Get(), rs_.Get(), g_native_scale_vs, sizeof(g_native_scale_vs),
                                            shader, sizeof(shader), format, pso, why);
    };
    if (mode == AntiAliasing::Fxaa) {
        if (!ready(fxaa_pso_, g_native_fxaa_ps, kOutFormat)) return in;
        return pass(gpu, fxaa_pso_.Get(), in, aa_, k);
    }
    constexpr auto edge_format = DXGI_FORMAT_R8G8_UNORM;
    constexpr auto weight_format = DXGI_FORMAT_R8G8B8A8_UNORM;
    // Cache each pair on first use. A previous preset may still be in flight.
    if (quality < 0 || quality > 3) return in;
    auto &p = smaa_[quality];
    auto prepare = [&](const auto &edges, const auto &weights) {
        return ready(p.edges, edges, edge_format) && ready(p.weights, weights, weight_format);
    };
    bool ok = false;
    switch (quality) {
        case 0: ok = prepare(g_native_edges_low_ps, g_native_weights_low_ps); break;
        case 1: ok = prepare(g_native_edges_medium_ps, g_native_weights_medium_ps); break;
        case 2: ok = prepare(g_native_edges_high_ps, g_native_weights_high_ps); break;
        case 3: ok = prepare(g_native_edges_ultra_ps, g_native_weights_ultra_ps); break;
    }
    if (!ok ||
        !ready(blend_pso_, g_native_blend_ps, kOutFormat) ||
        !ensure(edges_, w, h, edge_format, gpu) || !ensure(weights_, w, h, weight_format, gpu) ||
        !lookup(gpu, area_, AREATEX_WIDTH, AREATEX_HEIGHT, DXGI_FORMAT_R8G8_UNORM, areaTexBytes, AREATEX_PITCH) ||
        !lookup(gpu, search_, SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, DXGI_FORMAT_R8_UNORM, searchTexBytes, SEARCHTEX_PITCH))
        return in;
    const auto edges = pass(gpu, p.edges.Get(), in, edges_, k);
    const auto weights = pass(gpu, p.weights.Get(), edges, weights_, k, area_.Get(), search_.Get());
    return pass(gpu, blend_pso_.Get(), in, aa_, k, weights.resource);
}

FrameDesc D3D12Scaler::lanczos(Gpu &gpu, const FrameDesc &in, UINT w, UINT h) {
    if (!ensure(mid_, w, in.height, kMidFormat, gpu) || !ensure(lanczos_, w, h, kOutFormat, gpu)) return in;
    const float across[kConstants] = {float(in.width), float(in.height), float(w), float(in.height),
                                      1.0f, 0.0f, float(in.width) / float(w), 0.0f};
    const FrameDesc m = pass(gpu, lanczos_mid_pso_.Get(), in, mid_, across);
    const float down[kConstants] = {float(w), float(in.height), float(w), float(h),
                                    0.0f, 1.0f, float(in.height) / float(h), 0.0f};
    return pass(gpu, lanczos_pso_.Get(), m, lanczos_, down);
}

FrameDesc D3D12Scaler::sharpen(Gpu &gpu, const FrameDesc &in) {
    const SharpenMethod method = config_.sharpen_method;
    const float k[kConstants] = {float(in.width), float(in.height), float(in.width), float(in.height), 0, 0, 0,
                                 sharpen_amount(method, config_.sharpen), in.encoding == Encoding::Pq ? 1.0f : 0.0f};
    if (!ensure(sharp_, in.width, in.height, kOutFormat, gpu)) return in;
    if (sharpen_passes(method) == 2) {
        if (!ensure(sharp_mid_, in.width, in.height, kSharpMidFormat, gpu)) return in;
        const bool adaptive = method == SharpenMethod::Adaptive;
        const FrameDesc m = pass(gpu, (adaptive ? adaptive_edge_pso_ : finesharp_pso_).Get(), in, sharp_mid_, k);
        return pass(gpu, (adaptive ? adaptive_pso_ : fine_repair_pso_).Get(), m, sharp_, k);
    }
    ID3D12PipelineState *pso = method == SharpenMethod::Nis    ? nis_pso_.Get()
                               : method == SharpenMethod::Luma ? luma_pso_.Get()
                                                               : rcas_pso_.Get();
    return pass(gpu, pso, in, sharp_, k);
}

FrameDesc D3D12Scaler::record(const StageFrame &f) {
    Gpu &gpu = *f.gpu;
    const UINT64 done = gpu.fence()->GetCompletedValue();
    std::erase_if(retired_, [&](const auto &r) { return r.second <= done; });
    const ScalePlan plan = plan_scale(config_, f.input.width, f.input.height, f.out_width, f.out_height);
    way_.clear();
    if (plan.nothing() || !f.input) return f.input;
    FrameDesc cur = f.input;
    if (plan.easu_w) {
        if (ensure(easu_, plan.easu_w, plan.easu_h, kOutFormat, gpu)) {
            const float k[kConstants] = {float(cur.width), float(cur.height), float(plan.easu_w), float(plan.easu_h)};
            cur = pass(gpu, easu_pso_.Get(), cur, easu_, k);
            way_ = plan.supersample ? std::format("FSR 1 to {}x{}", plan.easu_w, plan.easu_h) : "FSR 1";
        }
    }
    if (plan.lanczos || cur.width != f.out_width || cur.height != f.out_height) {
        const bool down = cur.width > f.out_width;
        cur = lanczos(gpu, cur, f.out_width, f.out_height);
        way_ += way_.empty() ? (down ? "Lanczos (down)" : "Lanczos") : ", Lanczos down";
    }
    if (plan.sharpen_passes) cur = sharpen(gpu, cur);
    return cur;
}

}  // namespace glasir::native
