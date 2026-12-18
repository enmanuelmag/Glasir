// SPDX-License-Identifier: MIT
#include "presenter.h"

#include <d3d12sdklayers.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <cstring>

#include <imgui.h>
#include <imgui_impl_dx12.h>

#include "display_hdr.h"
#include "log.h"
#include "pixel_format.h"
// fxc output (CMakeLists.txt): present.hlsl and src/overlay/composite.hlsl.
#include "native_composite_ps.h"
#include "native_composite_vs.h"
#include "native_convert_ps.h"
#include "native_present_ps.h"
#include "native_present_vs.h"

namespace glasir::native {
namespace {

constexpr DXGI_FORMAT kBackFormat = DXGI_FORMAT_R10G10B10A2_UNORM;
constexpr DXGI_FORMAT kPictureFormat = DXGI_FORMAT_R10G10B10A2_UNORM;
constexpr DXGI_FORMAT kUiFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
constexpr UINT kFirstPictureView = 4;  // 0-1 the capture's planes, 2-3 the UI textures
constexpr UINT kPictureViews = 16;     // more than the frames in flight
constexpr UINT kImguiFirstSrv = kFirstPictureView + kPictureViews;
constexpr UINT kSrvCount = kImguiFirstSrv + 64;
constexpr UINT kPictureRtv = Presenter::kBuffers + 2;  // after the back buffers and the UI textures

UINT64 align_up(UINT64 v, UINT64 a) { return (v + a - 1) & ~(a - 1); }

// GLASIR_D3D12_DEBUG=1: the debug layer's messages into glasir.log (the
// first 50), errors and corruption counted (IPC user-data/glasir/d3d12-errors).
std::atomic<UINT64> g_debug_errors{0};
std::atomic<UINT> g_debug_logged{0};
void CALLBACK debug_message(D3D12_MESSAGE_CATEGORY, D3D12_MESSAGE_SEVERITY severity, D3D12_MESSAGE_ID id,
                            LPCSTR text, void *) {
    if (severity > D3D12_MESSAGE_SEVERITY_WARNING) return;
    const bool error = severity <= D3D12_MESSAGE_SEVERITY_ERROR;
    if (error) ++g_debug_errors;
    if (g_debug_logged++ < 50)
        log(L"native: D3D12 {} #{}: {}", error ? L"ERROR" : L"warning", int(id), widen(text ? text : ""));
}

D3D12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE type) {
    D3D12_HEAP_PROPERTIES h{};
    h.Type = type;
    return h;
}

D3D12_RESOURCE_DESC buffer_desc(UINT64 bytes) {
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = bytes;
    d.Height = 1;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return d;
}

D3D12_RESOURCE_DESC texture_desc(UINT w, UINT h, DXGI_FORMAT f, D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE) {
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = w;
    d.Height = h;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.Format = f;
    d.SampleDesc.Count = 1;
    d.Flags = flags;
    return d;
}

bool root_signature(ID3D12Device *device, const D3D12_ROOT_SIGNATURE_DESC &desc, ComPtr<ID3D12RootSignature> &out,
                    std::wstring &error) {
    ComPtr<ID3DBlob> blob, errors;
    HRESULT hr = D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors);
    if (SUCCEEDED(hr))
        hr = device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&out));
    if (FAILED(hr)) {
        error = L"could not make a root signature (" + hresult_text(hr) + L")";
        if (errors) error += L": " + widen(static_cast<const char *>(errors->GetBufferPointer()));
        return false;
    }
    return true;
}

int format_index(PixelFormat f) {
    switch (f) {
    case PixelFormat::NV12: return 0;
    case PixelFormat::P010: return 1;
    case PixelFormat::YUY2: return 2;
    case PixelFormat::UYVY: return 3;
    }
    return 0;
}

// present.hlsl's b0.
struct PictureConstants {
    UINT format, source, output;
    float paper_white, width, height;
    UINT chroma, pad;
};
static_assert(sizeof(PictureConstants) == 32);

}  // namespace

bool Presenter::init(HWND hwnd, const FrameLayout &layout, std::wstring &error, const LUID *gpu) {
    hwnd_ = hwnd;
    layout_ = layout;
    if (layout.width < 2 || layout.height < 2 || (layout.width & 1) || (is_planar(layout.format) && (layout.height & 1))) {
        error = std::format(L"the native engine needs an even frame size ({}x{})", layout.width, layout.height);
        return false;
    }
    wchar_t debug[8] = {};
    // GLASIR_D3D12_DEBUG=1: the debug layer; 2: with GPU-based validation too
    // (what the GPU reads: descriptors against the heap bound, states).
    if (GetEnvironmentVariableW(L"GLASIR_D3D12_DEBUG", debug, 8) && (debug[0] == L'1' || debug[0] == L'2')) {
        ComPtr<ID3D12Debug> d;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&d)))) {
            d->EnableDebugLayer();
            ComPtr<ID3D12Debug1> d1;
            const bool gbv = debug[0] == L'2' && SUCCEEDED(d.As(&d1));
            if (gbv) d1->SetEnableGPUBasedValidation(TRUE);
            log(L"native: Direct3D 12 debug layer on (GLASIR_D3D12_DEBUG){}", gbv ? L", with GPU-based validation" : L"");
        }
    }
    HRESULT hr = CreateDXGIFactory2(0, IID_PPV_ARGS(&factory_));
    if (FAILED(hr)) {
        error = L"DXGI could not start (" + hresult_text(hr) + L")";
        return false;
    }
    // [display] gpu: the GPU the settings named, or the screen's as
    // display.cpp found it, if it has Direct3D 12.
    if (gpu) {
        ComPtr<IDXGIAdapter1> a;
        if (SUCCEEDED(factory_->EnumAdapterByLuid(*gpu, IID_PPV_ARGS(&a))) &&
            SUCCEEDED(D3D12CreateDevice(a.Get(), D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), nullptr)))
            adapter_ = a;
        else
            log(L"native: the GPU picked ([display] gpu) has no Direct3D 12 now: the first one that lists the screen is used");
    }
    // The GPU the window's monitor is connected to: presenting from another
    // one means a copy across GPUs and no independent flip (this PC has two).
    const HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY);
    ComPtr<IDXGIAdapter1> first;
    for (UINT i = 0; !adapter_; ++i) {
        ComPtr<IDXGIAdapter1> a;
        if (factory_->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&a)) ==
            DXGI_ERROR_NOT_FOUND)
            break;
        DXGI_ADAPTER_DESC1 d{};
        a->GetDesc1(&d);
        if (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
        if (FAILED(D3D12CreateDevice(a.Get(), D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), nullptr))) continue;
        if (!first) first = a;
        for (UINT o = 0;; ++o) {
            ComPtr<IDXGIOutput> out;
            if (a->EnumOutputs(o, &out) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_OUTPUT_DESC od{};
            if (SUCCEEDED(out->GetDesc(&od)) && od.Monitor == monitor) adapter_ = a;
        }
        if (adapter_) break;
    }
    if (!adapter_) adapter_ = first;
    if (!adapter_) {
        error = L"no GPU with Direct3D 12 was found";
        return false;
    }
    DXGI_ADAPTER_DESC1 ad{};
    adapter_->GetDesc1(&ad);
    adapter_name_ = ad.Description;
    hr = D3D12CreateDevice(adapter_.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device_));
    if (FAILED(hr)) {
        error = L"Direct3D 12 could not start on " + adapter_name_ + L" (" + hresult_text(hr) + L")";
        return false;
    }
    if (debug[0] == L'1' || debug[0] == L'2') {
        ComPtr<ID3D12InfoQueue1> q;
        DWORD cookie = 0;
        if (SUCCEEDED(device_.As(&q)) &&
            SUCCEEDED(q->RegisterMessageCallback(debug_message, D3D12_MESSAGE_CALLBACK_FLAG_NONE, nullptr, &cookie)))
            log(L"native: the debug layer's messages go to this log");
    }
    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    hr = device_->CreateCommandQueue(&qd, IID_PPV_ARGS(&present_queue_));
    if (SUCCEEDED(hr)) {
        // For work that may overlap the present (docs/NATIVE-PHASE0.md, B); not
        // used yet: DLSS 5 records into the present list (dlss5_stage.h).
        D3D12_COMMAND_QUEUE_DESC cd{};
        cd.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
        hr = device_->CreateCommandQueue(&cd, IID_PPV_ARGS(&enhance_queue_));
    }
    for (UINT i = 0; SUCCEEDED(hr) && i < kAllocators; ++i)
        hr = device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&commands_[i].allocator));
    if (SUCCEEDED(hr))
        hr = device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, commands_[0].allocator.Get(), nullptr,
                                        IID_PPV_ARGS(&list_));
    if (SUCCEEDED(hr)) hr = list_->Close();
    // Shared: the Direct3D 11 island and NGX may wait on it.
    if (SUCCEEDED(hr)) hr = device_->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&fence_));
    if (FAILED(hr)) {
        error = L"could not make the Direct3D 12 queues (" + hresult_text(hr) + L")";
        return false;
    }
    present_queue_->SetName(L"Glasir present");
    enhance_queue_->SetName(L"Glasir enhance");
    fence_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    frame_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    D3D12_DESCRIPTOR_HEAP_DESC sd{};
    sd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    sd.NumDescriptors = kSrvCount;
    sd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    D3D12_DESCRIPTOR_HEAP_DESC rd{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kBuffers + 3, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    if (FAILED(device_->CreateDescriptorHeap(&sd, IID_PPV_ARGS(&srv_heap_))) ||
        FAILED(device_->CreateDescriptorHeap(&rd, IID_PPV_ARGS(&rtv_heap_)))) {
        error = L"could not make descriptor heaps";
        return false;
    }
    srv_size_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    rtv_size_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    for (int i = int(kSrvCount) - 1; i >= int(kImguiFirstSrv); --i) imgui_free_.push_back(i);
    {
        // The pictures' views start as null views (every descriptor a table
        // may reach is a valid one).
        D3D12_SHADER_RESOURCE_VIEW_DESC v{};
        v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        v.Texture2D.MipLevels = 1;
        v.Format = kPictureFormat;
        D3D12_CPU_DESCRIPTOR_HANDLE h = srv_heap_->GetCPUDescriptorHandleForHeapStart();
        h.ptr += SIZE_T(kFirstPictureView) * srv_size_;
        for (UINT i = 0; i < kPictureViews; ++i, h.ptr += srv_size_) device_->CreateShaderResourceView(nullptr, &v, h);
    }

    if (!create_pipelines(error) || !create_source(error) || !create_swap_chain(hwnd, error)) return false;
    log(L"native: Direct3D 12 on {}; swap chain {}x{}, flip discard, {} buffers, frame latency 1, tearing {}",
        adapter_name_, width_, height_, kBuffers,
        tearing_ ? L"allowed while the display runs variable refresh (sync interval 0), else sync interval 1"
                 : L"not supported (sync interval 1)");
    return true;
}

bool Presenter::create_swap_chain(HWND hwnd, std::wstring &error) {
    BOOL tearing = FALSE;
    ComPtr<IDXGIFactory5> f5;
    if (SUCCEEDED(factory_.As(&f5)))
        tearing_ = SUCCEEDED(f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing))) &&
                   tearing;
    RECT rc{};
    GetClientRect(hwnd, &rc);
    width_ = std::max(1L, rc.right - rc.left);
    height_ = std::max(1L, rc.bottom - rc.top);
    DXGI_SWAP_CHAIN_DESC1 d{};
    d.Width = width_;
    d.Height = height_;
    d.Format = kBackFormat;
    d.SampleDesc.Count = 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.BufferCount = kBuffers;
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    d.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT | (tearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
    ComPtr<IDXGISwapChain1> sc1;
    HRESULT hr = factory_->CreateSwapChainForHwnd(present_queue_.Get(), hwnd, &d, nullptr, nullptr, &sc1);
    if (SUCCEEDED(hr)) hr = sc1.As(&swap_chain_);
    if (SUCCEEDED(hr)) hr = swap_chain_->SetMaximumFrameLatency(1);
    if (FAILED(hr)) {
        error = L"could not make the swap chain (" + hresult_text(hr) + L")";
        return false;
    }
    factory_->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    waitable_ = swap_chain_->GetFrameLatencyWaitableObject();
    ++swap_chains_created_;
    if (!create_targets()) {
        error = L"could not get the swap chain's buffers";
        return false;
    }
    return true;
}

bool Presenter::create_targets() {
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
    for (UINT i = 0; i < kBuffers; ++i) {
        if (FAILED(swap_chain_->GetBuffer(i, IID_PPV_ARGS(&back_[i])))) return false;
        device_->CreateRenderTargetView(back_[i].Get(), nullptr, rtv);
        rtv.ptr += rtv_size_;
    }
    return create_ui_textures();
}

void Presenter::release_targets() {
    for (auto &b : back_) b.Reset();
    for (auto &u : ui_) u.Reset();
    ui_w_ = ui_h_ = 0;
    ui_drawn_[0] = ui_drawn_[1] = false;
}

bool Presenter::create_ui_textures() {
    if (ui_[0] && ui_w_ == width_ && ui_h_ == height_) return true;
    D3D12_CLEAR_VALUE clear{};
    clear.Format = kUiFormat;
    const D3D12_HEAP_PROPERTIES h = heap(D3D12_HEAP_TYPE_DEFAULT);
    const D3D12_RESOURCE_DESC d = texture_desc(width_, height_, kUiFormat, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += SIZE_T(kBuffers) * rtv_size_;
    D3D12_CPU_DESCRIPTOR_HANDLE srv = srv_heap_->GetCPUDescriptorHandleForHeapStart();
    srv.ptr += SIZE_T(2) * srv_size_;
    for (UINT i = 0; i < 2; ++i) {
        if (FAILED(device_->CreateCommittedResource(&h, D3D12_HEAP_FLAG_NONE, &d,
                                                    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &clear,
                                                    IID_PPV_ARGS(&ui_[i]))))
            return false;
        device_->CreateRenderTargetView(ui_[i].Get(), nullptr, rtv);
        device_->CreateShaderResourceView(ui_[i].Get(), nullptr, srv);
        rtv.ptr += rtv_size_;
        srv.ptr += srv_size_;
    }
    ui_w_ = width_;
    ui_h_ = height_;
    ui_drawn_[0] = ui_drawn_[1] = false;  // drawn again with the next overlay frame
    return true;
}

bool Presenter::create_pipelines(std::wstring &error) {
    D3D12_STATIC_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    // The capture's conversion and the picture's present: 8 constants
    // (present.hlsl's b0), t0-t1, a linear sampler. The present reads t0 only.
    {
        D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, 0};
        D3D12_ROOT_PARAMETER params[2]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants.Num32BitValues = 8;
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable.NumDescriptorRanges = 1;
        params[1].DescriptorTable.pDescriptorRanges = &range;
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        const D3D12_ROOT_SIGNATURE_DESC rd{2, params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE};
        if (!root_signature(device_.Get(), rd, picture_rs_, error)) return false;
    }
    // The overlay (composite.hlsl): 4 constants (b0), t0.
    {
        D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0};
        D3D12_ROOT_PARAMETER params[2]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants.Num32BitValues = 4;
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable.NumDescriptorRanges = 1;
        params[1].DescriptorTable.pDescriptorRanges = &range;
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        const D3D12_ROOT_SIGNATURE_DESC rd{2, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
        if (!root_signature(device_.Get(), rd, composite_rs_, error)) return false;
    }
    auto pso = [&](ID3D12RootSignature *rs, const void *vs, size_t vs_size, const void *ps, size_t ps_size, bool blend,
                   DXGI_FORMAT target, ComPtr<ID3D12PipelineState> &out) {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature = rs;
        pd.VS = {vs, vs_size};
        pd.PS = {ps, ps_size};
        auto &rt = pd.BlendState.RenderTarget[0];
        rt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        if (blend) {
            // As the classic engine's compositor: the menu mixed in with its
            // alpha, the frame keeps its own.
            rt.BlendEnable = TRUE;
            rt.SrcBlend = D3D12_BLEND_SRC_ALPHA;
            rt.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
            rt.BlendOp = D3D12_BLEND_OP_ADD;
            rt.SrcBlendAlpha = D3D12_BLEND_ZERO;
            rt.DestBlendAlpha = D3D12_BLEND_ONE;
            rt.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        }
        pd.SampleMask = UINT_MAX;
        pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pd.RasterizerState.DepthClipEnable = TRUE;
        pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pd.NumRenderTargets = 1;
        pd.RTVFormats[0] = target;
        pd.SampleDesc.Count = 1;
        const HRESULT hr = device_->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&out));
        if (FAILED(hr)) error = L"could not make a pipeline (" + hresult_text(hr) + L")";
        return SUCCEEDED(hr);
    };
    return pso(picture_rs_.Get(), g_native_present_vs, sizeof(g_native_present_vs), g_native_convert_ps,
               sizeof(g_native_convert_ps), false, kPictureFormat, convert_pso_) &&
           pso(picture_rs_.Get(), g_native_present_vs, sizeof(g_native_present_vs), g_native_present_ps,
               sizeof(g_native_present_ps), false, kBackFormat, present_pso_) &&
           pso(composite_rs_.Get(), g_native_composite_vs, sizeof(g_native_composite_vs), g_native_composite_ps,
               sizeof(g_native_composite_ps), true, kBackFormat, composite_pso_);
}

bool Presenter::create_source(std::wstring &error) {
    const UINT w = layout_.width, h = layout_.height;
    D3D12_RESOURCE_DESC descs[2]{};
    DXGI_FORMAT views[2]{};
    switch (layout_.format) {
    case PixelFormat::NV12:
        descs[0] = texture_desc(w, h, views[0] = DXGI_FORMAT_R8_UNORM);
        descs[1] = texture_desc(w / 2, h / 2, views[1] = DXGI_FORMAT_R8G8_UNORM);
        plane_count_ = 2;
        break;
    case PixelFormat::P010:
        descs[0] = texture_desc(w, h, views[0] = DXGI_FORMAT_R16_UNORM);
        descs[1] = texture_desc(w / 2, h / 2, views[1] = DXGI_FORMAT_R16G16_UNORM);
        plane_count_ = 2;
        break;
    default:  // YUY2, UYVY: one texel holds two pixels
        descs[0] = texture_desc(w / 2, h, views[0] = DXGI_FORMAT_R8G8B8A8_UNORM);
        plane_count_ = 1;
        break;
    }
    const D3D12_HEAP_PROPERTIES def = heap(D3D12_HEAP_TYPE_DEFAULT);
    UINT64 offset = 0;
    for (UINT p = 0; p < plane_count_; ++p) {
        HRESULT hr = device_->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &descs[p],
                                                      D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&planes_[p]));
        if (FAILED(hr)) {
            error = L"could not make the capture's textures (" + hresult_text(hr) + L")";
            return false;
        }
        UINT64 row = 0, total = 0;
        offset = align_up(offset, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
        device_->GetCopyableFootprints(&descs[p], 0, 1, offset, &footprint_[p], &footprint_rows_[p], &row, &total);
        offset += total;
    }
    upload_bytes_ = align_up(offset, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
    const D3D12_HEAP_PROPERTIES up = heap(D3D12_HEAP_TYPE_UPLOAD);
    const D3D12_RESOURCE_DESC bd = buffer_desc(upload_bytes_);
    for (UploadSlot &s : slots_) {
        HRESULT hr = device_->CreateCommittedResource(&up, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ,
                                                      nullptr, IID_PPV_ARGS(&s.buffer));
        if (SUCCEEDED(hr)) {
            const D3D12_RANGE none{0, 0};
            hr = s.buffer->Map(0, &none, reinterpret_cast<void **>(&s.mapped));
        }
        if (FAILED(hr)) {
            error = L"could not make the upload buffers (" + hresult_text(hr) + L")";
            return false;
        }
    }
    D3D12_CPU_DESCRIPTOR_HANDLE srv = srv_heap_->GetCPUDescriptorHandleForHeapStart();
    for (UINT p = 0; p < 2; ++p) {
        D3D12_SHADER_RESOURCE_VIEW_DESC v{};
        v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        v.Texture2D.MipLevels = 1;
        // A packed format has one plane: t1 is a null view.
        v.Format = p < plane_count_ ? views[p] : DXGI_FORMAT_R8G8_UNORM;
        device_->CreateShaderResourceView(p < plane_count_ ? planes_[p].Get() : nullptr, &v, srv);
        srv.ptr += srv_size_;
    }
    // The picture the capture is converted into: shared, so that a stage on
    // another device (the Direct3D 11 island, NGX) can open it.
    const D3D12_RESOURCE_DESC pd = texture_desc(w, h, kPictureFormat, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    D3D12_CLEAR_VALUE clear{};
    clear.Format = kPictureFormat;
    HRESULT hr = device_->CreateCommittedResource(&def, D3D12_HEAP_FLAG_SHARED, &pd, kReadState, &clear,
                                                  IID_PPV_ARGS(&picture_));
    if (SUCCEEDED(hr)) hr = device_->CreateSharedHandle(picture_.Get(), nullptr, GENERIC_ALL, nullptr, &picture_shared_);
    if (FAILED(hr)) {
        error = L"could not make the picture's texture (" + hresult_text(hr) + L")";
        return false;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += SIZE_T(kPictureRtv) * rtv_size_;
    device_->CreateRenderTargetView(picture_.Get(), nullptr, rtv);
    return true;
}

void Presenter::shutdown() {
    if (device_ && fence_) {
        if (list_open_) submit();
        wait_idle();
    }
    imgui_shutdown();
    for (UploadSlot &s : slots_) {
        if (s.buffer && s.mapped) s.buffer->Unmap(0, nullptr);
        s.mapped = nullptr;
        s.buffer.Reset();
    }
    readback_.Reset();
    release_targets();
    for (auto &p : planes_) p.Reset();
    picture_.Reset();
    if (picture_shared_) CloseHandle(picture_shared_);
    picture_shared_ = nullptr;
    if (swap_chain_) {
        // A flip-model swap chain is never left in full screen; nothing to undo.
        swap_chain_.Reset();
    }
    if (waitable_) CloseHandle(waitable_);
    waitable_ = nullptr;
    composite_pso_.Reset();
    present_pso_.Reset();
    convert_pso_.Reset();
    composite_rs_.Reset();
    picture_rs_.Reset();
    srv_heap_.Reset();
    rtv_heap_.Reset();
    list_.Reset();
    for (auto &c : commands_) c = Command{};
    fence_.Reset();
    enhance_queue_.Reset();
    present_queue_.Reset();
    device_.Reset();
    adapter_.Reset();
    factory_.Reset();
    if (fence_event_) CloseHandle(fence_event_);
    if (frame_event_) CloseHandle(frame_event_);
    fence_event_ = frame_event_ = nullptr;
}

// Waits for the fence to reach value. The event is shared by every wait
// (auto-reset): it may have been set for an older value, or the wait may
// time out just as the GPU gets there, so the fence itself has the last word.
bool Presenter::cpu_wait(UINT64 value, DWORD ms) {
    if (!fence_) return true;
    const ULONGLONG deadline = GetTickCount64() + ms;
    for (;;) {
        if (fence_->GetCompletedValue() >= value) return true;
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline) return fence_->GetCompletedValue() >= value;
        if (FAILED(fence_->SetEventOnCompletion(value, fence_event_))) return false;
        WaitForSingleObject(fence_event_, DWORD(std::min<ULONGLONG>(deadline - now, 1000)));
    }
}

void Presenter::flush() { wait_idle(); }

UINT64 Presenter::debug_errors() { return g_debug_errors.load(); }

void Presenter::wait_idle() {
    if (!present_queue_ || !fence_) return;
    if (list_open_) submit();
    present_queue_->Signal(fence_.Get(), ++fence_value_);
    if (!cpu_wait(fence_value_, 5000)) log(L"native: the GPU did not finish within 5 s");
}

ID3D12GraphicsCommandList *Presenter::list() {
    if (list_open_) return list_.Get();
    Command &c = commands_[command_next_];
    cpu_wait(c.fence, 2000);
    HRESULT hr = c.allocator->Reset();
    if (SUCCEEDED(hr)) hr = list_->Reset(c.allocator.Get(), nullptr);
    if (FAILED(hr)) log(L"native: a command list could not be reset ({})", hresult_text(hr));
    list_open_ = true;
    bind_heap();
    return list_.Get();
}

void Presenter::bind_heap() {
    ID3D12DescriptorHeap *heaps[] = {srv_heap_.Get()};
    list_->SetDescriptorHeaps(1, heaps);
}

UINT64 Presenter::submit() {
    if (list_open_) {
        list_open_ = false;
        const HRESULT hr = list_->Close();
        if (SUCCEEDED(hr)) {
            ID3D12CommandList *lists[] = {list_.Get()};
            present_queue_->ExecuteCommandLists(1, lists);
        } else {
            if (submit_failures_++ == 0) log(L"native: a command list could not be closed ({})", hresult_text(hr));
            // What it recorded never runs: a screenshot in it is not coming.
            if (readback_recorded_) readback_.Reset();
        }
        commands_[command_next_].fence = fence_value_ + 1;
        command_next_ = (command_next_ + 1) % kAllocators;
    }
    present_queue_->Signal(fence_.Get(), ++fence_value_);
    if (readback_recorded_ && readback_) readback_fence_ = fence_value_;
    readback_recorded_ = false;
    return fence_value_;
}

void Presenter::wait(ID3D12Fence *fence, UINT64 value) {
    if (list_open_) submit();
    present_queue_->Wait(fence, value);
}

bool Presenter::write_frame(const BYTE *data, size_t bytes, bool is_new_frame, LONG64 stamp) {
    if (!fence_ || bytes < layout_.bytes()) return false;
    int chosen = -1;
    for (int attempt = 0; attempt < 50 && chosen < 0; ++attempt) {
        {
            std::lock_guard<std::mutex> lock(ring_mutex_);
            const UINT64 done = fence_->GetCompletedValue();
            for (int i = 0; i < int(kUploadSlots) && chosen < 0; ++i)
                if (!slots_[i].writing && i != pending_ && slots_[i].fence <= done) chosen = i;
            if (chosen < 0 && pending_ >= 0) {
                // Written, never taken: this frame replaces it.
                chosen = pending_;
                pending_ = -1;
                ++dropped_uploads_;
                if (slots_[chosen].is_new_frame && !lost_new_) {
                    lost_new_ = true;
                    lost_stamp_ = slots_[chosen].stamp;
                }
            }
            if (chosen >= 0) slots_[chosen].writing = true;
        }
        if (chosen < 0) Sleep(1);  // every buffer is in the GPU's hands
    }
    if (chosen < 0) {
        ++dropped_uploads_;
        std::lock_guard<std::mutex> lock(ring_mutex_);
        if (is_new_frame && !lost_new_) {
            lost_new_ = true;
            lost_stamp_ = stamp;
        }
        return false;
    }
    UploadSlot &slot = slots_[chosen];
    const size_t row = row_bytes(layout_.format, layout_.width);
    const BYTE *src = data;
    for (UINT p = 0; p < plane_count_; ++p) {
        BYTE *dst = slot.mapped + footprint_[p].Offset;
        const UINT pitch = footprint_[p].Footprint.RowPitch;
        for (UINT r = 0; r < footprint_rows_[p]; ++r) std::memcpy(dst + size_t(r) * pitch, src + size_t(r) * row, row);
        src += row * footprint_rows_[p];
    }
    {
        std::lock_guard<std::mutex> lock(ring_mutex_);
        slot.writing = false;
        if (pending_ >= 0) {
            ++dropped_uploads_;
            if (slots_[pending_].is_new_frame && !lost_new_) {
                lost_new_ = true;
                lost_stamp_ = slots_[pending_].stamp;
            }
        }
        // A keepalive repeats the newest frame the source sent: one that took
        // the place of a new frame never taken carries that frame, and is one.
        slot.is_new_frame = is_new_frame || lost_new_;
        slot.stamp = !is_new_frame && lost_new_ ? lost_stamp_ : stamp;
        lost_new_ = false;
        pending_ = chosen;
    }
    SetEvent(frame_event_);
    return true;
}

bool Presenter::skip_keepalive(Upload &upload) {
    std::lock_guard<std::mutex> lock(ring_mutex_);
    if (pending_ < 0 || slots_[pending_].is_new_frame || !planes_written_) return false;
    upload = Upload{};
    upload.taken = true;
    upload.stamp = slots_[pending_].stamp;
    pending_ = -1;  // free at once: the GPU never saw it
    return true;
}

bool Presenter::frame_pending() {
    std::lock_guard<std::mutex> lock(ring_mutex_);
    return pending_ >= 0;
}

bool Presenter::resize(UINT width, UINT height) {
    width = std::max(1u, width);
    height = std::max(1u, height);
    if (!swap_chain_ || (width == width_ && height == height_)) return true;
    if (drawn_) present();  // a drawn back buffer goes out first
    wait_idle();
    release_targets();
    const UINT flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT | (tearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
    const HRESULT hr = swap_chain_->ResizeBuffers(kBuffers, width, height, kBackFormat, flags);
    if (FAILED(hr)) {
        log(L"native: the swap chain could not be resized to {}x{} ({})", width, height, hresult_text(hr));
        create_targets();
        return false;
    }
    width_ = width;
    height_ = height;
    // The colour space again on the resized buffers, whatever it was, so
    // output_hdr_ always says what the swap chain has.
    set_output(output_hdr_, 0, true);
    return create_targets();
}

const wchar_t *Presenter::color_space_name() const {
    return output_hdr_ ? L"RGB_FULL_G2084_NONE_P2020" : L"RGB_FULL_G22_NONE_P709";
}

double Presenter::refresh_hz() const {
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi)) return 0;
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (!EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) || dm.dmDisplayFrequency <= 1) return 0;
    // 59 and 119 are 59.94 and 119.88.
    const double hz = dm.dmDisplayFrequency;
    return (dm.dmDisplayFrequency % 60 == 59) ? (hz + 1) * 1000.0 / 1001.0 : hz;
}

bool Presenter::set_output(bool hdr10, int peak_nits, bool force) {
    if (peak_nits > 0) peak_nits_ = peak_nits;
    if (!swap_chain_) return false;
    if (hdr10) {
        // Windows HDR on for the window's monitor (as the classic engine
        // checks it), else what DXGI says of the output.
        const DisplayHdrState state = window_hdr_state(hwnd_);
        bool display = state == DisplayHdrState::On;
        if (state == DisplayHdrState::Unknown) {
            ComPtr<IDXGIOutput> out;
            ComPtr<IDXGIOutput6> out6;
            DXGI_OUTPUT_DESC1 d{};
            display = SUCCEEDED(swap_chain_->GetContainingOutput(&out)) && SUCCEEDED(out.As(&out6)) &&
                      SUCCEEDED(out6->GetDesc1(&d)) && d.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
        }
        UINT support = 0;
        const bool presentable = SUCCEEDED(swap_chain_->CheckColorSpaceSupport(
                                     DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, &support)) &&
                                 (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT);
        hdr10 = display && presentable;
    }
    if (!force && hdr10 == output_hdr_ && peak_nits <= 0) return output_hdr_;
    if (drawn_) present();
    wait_idle();
    const DXGI_COLOR_SPACE_TYPE cs =
        hdr10 ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    HRESULT hr = swap_chain_->SetColorSpace1(cs);
    if (FAILED(hr) && hdr10) {
        log(L"native: the swap chain could not be set to HDR10 ({}): SDR", hresult_text(hr));
        hdr10 = false;
        hr = swap_chain_->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    }
    if (hdr10) {
        // HDR10 static metadata: BT.2020 primaries, D65, mastered up to the
        // peak glasir.ini gives (video.hdr_peak_nits).
        DXGI_HDR_METADATA_HDR10 md{};
        auto xy = [](double v) { return UINT16(v * 50000.0 + 0.5); };
        md.RedPrimary[0] = xy(0.708), md.RedPrimary[1] = xy(0.292);
        md.GreenPrimary[0] = xy(0.170), md.GreenPrimary[1] = xy(0.797);
        md.BluePrimary[0] = xy(0.131), md.BluePrimary[1] = xy(0.046);
        md.WhitePoint[0] = xy(0.3127), md.WhitePoint[1] = xy(0.3290);
        md.MaxMasteringLuminance = UINT(peak_nits_);
        md.MinMasteringLuminance = 1;  // 0.0001 nits
        md.MaxContentLightLevel = UINT16(std::min(peak_nits_, 10000));
        md.MaxFrameAverageLightLevel = UINT16(std::min(peak_nits_, 400));
        swap_chain_->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(md), &md);
    } else {
        swap_chain_->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_NONE, 0, nullptr);
    }
    output_hdr_ = hdr10;
    return output_hdr_;
}

void Presenter::barrier(ID3D12Resource *r, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    list()->ResourceBarrier(1, &b);
}

void Presenter::record_upload(UINT slot) {
    if (planes_written_)
        for (UINT p = 0; p < plane_count_; ++p)
            barrier(planes_[p].Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    for (UINT p = 0; p < plane_count_; ++p) {
        D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
        dst.pResource = planes_[p].Get();
        dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst.SubresourceIndex = 0;
        src.pResource = slots_[slot].buffer.Get();
        src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src.PlacedFootprint = footprint_[p];
        list_->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    }
    for (UINT p = 0; p < plane_count_; ++p)
        barrier(planes_[p].Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    planes_written_ = true;
}

FrameDesc Presenter::convert(const Convert &c, Upload &upload) {
    upload = Upload{};
    int slot = -1;
    {
        std::lock_guard<std::mutex> lock(ring_mutex_);
        slot = pending_;
        pending_ = -1;
        // In the GPU's hands until the next submission is done.
        if (slot >= 0) {
            slots_[slot].fence = fence_value_ + 1;
            upload.taken = true;
            upload.is_new_frame = slots_[slot].is_new_frame;
            upload.stamp = slots_[slot].stamp;
        }
    }
    ID3D12GraphicsCommandList *l = list();
    if (slot >= 0) record_upload(UINT(slot));
    if (!planes_written_) {
        if (slot >= 0) submit();
        return {};
    }
    barrier(picture_.Get(), kReadState, D3D12_RESOURCE_STATE_RENDER_TARGET);
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += SIZE_T(kPictureRtv) * rtv_size_;
    l->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    const D3D12_VIEWPORT vp{0, 0, float(layout_.width), float(layout_.height), 0, 1};
    const RECT all{0, 0, LONG(layout_.width), LONG(layout_.height)};
    l->RSSetViewports(1, &vp);
    l->RSSetScissorRects(1, &all);
    l->SetGraphicsRootSignature(picture_rs_.Get());
    l->SetPipelineState(convert_pso_.Get());
    const PictureConstants k{UINT(format_index(layout_.format)),
                             c.source_hdr ? 2u : c.full_range ? 1u : 0u,
                             0u,
                             203.0f,
                             float(layout_.width),
                             float(layout_.height),
                             UINT(c.chroma), 0u};
    l->SetGraphicsRoot32BitConstants(0, 8, &k, 0);
    l->SetGraphicsRootDescriptorTable(1, srv_heap_->GetGPUDescriptorHandleForHeapStart());
    l->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    l->DrawInstanced(3, 1, 0, 0);
    barrier(picture_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, kReadState);
    FrameDesc out;
    out.resource = picture_.Get();
    out.width = layout_.width;
    out.height = layout_.height;
    out.format = kPictureFormat;
    out.encoding = c.source_hdr ? Encoding::Pq : Encoding::Sdr;
    out.shared = picture_shared_;
    return out;
}

bool Presenter::wait_swap_chain(DWORD ms) {
    if (!waitable_) return false;
    return WaitForSingleObjectEx(waitable_, ms, TRUE) == WAIT_OBJECT_0;
}

void Presenter::record_screenshot(const RECT &rect) {
    const UINT w = UINT(rect.right - rect.left), h = UINT(rect.bottom - rect.top);
    if (!w || !h) return;
    readback_fp_ = {};
    readback_fp_.Footprint.Format = kBackFormat;
    readback_fp_.Footprint.Width = w;
    readback_fp_.Footprint.Height = h;
    readback_fp_.Footprint.Depth = 1;
    readback_fp_.Footprint.RowPitch = UINT(align_up(UINT64(w) * 4, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT));
    const D3D12_HEAP_PROPERTIES rb = heap(D3D12_HEAP_TYPE_READBACK);
    const D3D12_RESOURCE_DESC bd = buffer_desc(UINT64(readback_fp_.Footprint.RowPitch) * h);
    if (FAILED(device_->CreateCommittedResource(&rb, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                IID_PPV_ARGS(&readback_)))) {
        readback_.Reset();
        return;
    }
    copy_rect(readback_.Get(), readback_fp_, rect);
    readback_w_ = w;
    readback_h_ = h;
    readback_hdr_ = output_hdr_;
    readback_fence_ = 0;  // set once submitted
    readback_recorded_ = true;
}

void Presenter::copy_rect(ID3D12Resource *buffer, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT &fp, const RECT &rect) {
    ID3D12Resource *back = back_[drawn_index_].Get();
    barrier(back, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
    dst.pResource = buffer;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint = fp;
    src.pResource = back;
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    const D3D12_BOX box{UINT(rect.left), UINT(rect.top), 0, UINT(rect.right), UINT(rect.bottom), 1};
    list_->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
    barrier(back, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
}

void Presenter::render_overlay(ImDrawData *menu, ImDrawData *hud, std::recursive_mutex &imgui_m) {
    if (!imgui_ready_) return;
    // Dear ImGui's renderer reuses its buffers after NumFramesInFlight draws:
    // the overlay frame three before this one must be done with them.
    cpu_wait(overlay_fences_[overlay_next_], 1000);
    ImDrawData *data[2] = {menu, hud};
    ID3D12GraphicsCommandList *l = list();
    // The list may be open with a stage's heap bound (list() binds ours only
    // when it opens one): Dear ImGui's font and textures are in ours.
    bind_heap();
    for (UINT i = 0; i < 2; ++i) {
        ui_drawn_[i] = false;
        if (!data[i] || !ui_[i]) continue;
        D3D12_CPU_DESCRIPTOR_HANDLE ui_rtv = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
        ui_rtv.ptr += SIZE_T(kBuffers + i) * rtv_size_;
        barrier(ui_[i].Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        const float clear[4] = {0, 0, 0, 0};
        l->ClearRenderTargetView(ui_rtv, clear, 0, nullptr);
        l->OMSetRenderTargets(1, &ui_rtv, FALSE, nullptr);
        {
            std::lock_guard<std::recursive_mutex> lock(imgui_m);
            ImGui_ImplDX12_RenderDrawData(data[i], l);
        }
        barrier(ui_[i].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        ui_drawn_[i] = true;
    }
    bind_heap();
    overlay_fences_[overlay_next_] = fence_value_ + 1;  // the next submission
    overlay_next_ = (overlay_next_ + 1) % 3;
}

void Presenter::composite_ui(UINT index, float paper, const RECT *scissor, D3D12_CPU_DESCRIPTOR_HANDLE back_rtv) {
    if (!ui_drawn_[index]) return;
    ID3D12GraphicsCommandList *l = list();
    l->OMSetRenderTargets(1, &back_rtv, FALSE, nullptr);
    const D3D12_VIEWPORT vp{0, 0, float(width_), float(height_), 0, 1};
    l->RSSetViewports(1, &vp);
    const RECT full{0, 0, LONG(width_), LONG(height_)};
    l->RSSetScissorRects(1, scissor ? scissor : &full);
    l->SetGraphicsRootSignature(composite_rs_.Get());
    l->SetPipelineState(composite_pso_.Get());
    struct {
        UINT mode;
        float paper, pad[2];
    } c{output_hdr_ ? 1u : 0u, paper, {}};  // composite.hlsl: 0 SDR, 1 HDR10
    l->SetGraphicsRoot32BitConstants(0, 4, &c, 0);
    D3D12_GPU_DESCRIPTOR_HANDLE srv = srv_heap_->GetGPUDescriptorHandleForHeapStart();
    srv.ptr += UINT64(2 + index) * srv_size_;
    l->SetGraphicsRootDescriptorTable(1, srv);
    l->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    l->DrawInstanced(3, 1, 0, 0);
}

bool Presenter::draw(const Draw &d) {
    if (!swap_chain_ || drawn_) return false;
    drawn_index_ = swap_chain_->GetCurrentBackBufferIndex();
    ID3D12GraphicsCommandList *l = list();
    bind_heap();  // the stages may have bound their own
    ID3D12Resource *back = back_[drawn_index_].Get();
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += SIZE_T(drawn_index_) * rtv_size_;
    barrier(back, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const float black[4] = {0, 0, 0, 1};
    l->ClearRenderTargetView(rtv, black, 0, nullptr);  // the bars cost nothing more
    const bool picture = d.picture && d.rect.right > d.rect.left && d.rect.bottom > d.rect.top;
    if (picture) {
        // A view of the picture in the ring (never one the GPU may still read).
        D3D12_CPU_DESCRIPTOR_HANDLE cpu = srv_heap_->GetCPUDescriptorHandleForHeapStart();
        D3D12_GPU_DESCRIPTOR_HANDLE gpu = srv_heap_->GetGPUDescriptorHandleForHeapStart();
        const UINT index = kFirstPictureView + picture_view_next_;
        picture_view_next_ = (picture_view_next_ + 1) % kPictureViews;
        cpu.ptr += SIZE_T(index) * srv_size_;
        gpu.ptr += UINT64(index) * srv_size_;
        D3D12_SHADER_RESOURCE_VIEW_DESC v{};
        v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        v.Texture2D.MipLevels = 1;
        v.Format = d.picture.format;
        device_->CreateShaderResourceView(d.picture.resource, &v, cpu);

        l->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        const D3D12_VIEWPORT vp{float(d.rect.left), float(d.rect.top), float(d.rect.right - d.rect.left),
                                float(d.rect.bottom - d.rect.top), 0, 1};
        l->RSSetViewports(1, &vp);
        l->RSSetScissorRects(1, &d.rect);
        l->SetGraphicsRootSignature(picture_rs_.Get());
        l->SetPipelineState(present_pso_.Get());
        const PictureConstants k{0u,
                                 d.picture.encoding == Encoding::Pq ? 2u : 0u,
                                 output_hdr_ ? 1u : 0u,
                                 d.paper_white,
                                 float(d.picture.width),
                                 float(d.picture.height),
                                 0u, 0u};
        l->SetGraphicsRoot32BitConstants(0, 8, &k, 0);
        l->SetGraphicsRootDescriptorTable(1, gpu);
        l->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        l->DrawInstanced(3, 1, 0, 0);
    }
    if (d.screenshot && picture && !readback_) record_screenshot(d.rect);
    if (d.capture && picture) {
        // F9's frames (frame_capture.h): the picture as drawn, before the overlay.
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
        fp.Footprint = {kBackFormat, UINT(d.rect.right - d.rect.left), UINT(d.rect.bottom - d.rect.top), 1,
                        d.capture_pitch};
        copy_rect(d.capture, fp, d.rect);
    }
    if (d.overlay) composite_ui(0, d.paper_white, nullptr, rtv);
    if (d.hud) composite_ui(1, d.hud_paper, &d.hud_rect, rtv);
    barrier(back, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
    const UINT64 before = submit_failures_;
    submit();
    drawn_ = true;
    return submit_failures_ == before;
}

HRESULT Presenter::present() {
    if (!drawn_) return S_FALSE;
    drawn_ = false;
    // Tearing only while the display runs variable refresh: on a fixed
    // refresh display, sync interval 0 would tear the picture.
    const bool tear = vrr_ && tearing_;
    const HRESULT hr = tear ? swap_chain_->Present(0, DXGI_PRESENT_ALLOW_TEARING) : swap_chain_->Present(1, 0);
    present_queue_->Signal(fence_.Get(), ++fence_value_);
    ++presented_;
    return hr;
}

bool Presenter::take_readback(Readback &out) {
    if (!readback_ || !readback_fence_ || fence_->GetCompletedValue() < readback_fence_) return false;
    BYTE *p = nullptr;
    const D3D12_RANGE all{0, SIZE_T(readback_fp_.Footprint.RowPitch) * readback_h_};
    bool ok = SUCCEEDED(readback_->Map(0, &all, reinterpret_cast<void **>(&p)));
    if (ok) {
        out.width = readback_w_;
        out.height = readback_h_;
        out.hdr = readback_hdr_;
        out.pixels.resize(size_t(readback_w_) * readback_h_ * 4);
        for (UINT y = 0; y < readback_h_; ++y)
            std::memcpy(out.pixels.data() + size_t(y) * readback_w_ * 4, p + size_t(y) * readback_fp_.Footprint.RowPitch,
                        size_t(readback_w_) * 4);
        const D3D12_RANGE none{0, 0};
        readback_->Unmap(0, &none);
    }
    readback_.Reset();
    readback_fence_ = 0;
    return ok;
}

bool Presenter::imgui_init() {
    if (imgui_ready_ || !device_) return imgui_ready_;
    ImGui_ImplDX12_InitInfo info;
    info.Device = device_.Get();
    info.CommandQueue = present_queue_.Get();
    // Two draws an overlay frame (the menu and toasts, then the HUD), and
    // the backend turns its buffers over once a draw (render_overlay waits
    // for the third overlay frame before).
    info.NumFramesInFlight = 6;
    info.RTVFormat = kUiFormat;
    info.DSVFormat = DXGI_FORMAT_UNKNOWN;
    info.UserData = this;
    info.SrvDescriptorHeap = srv_heap_.Get();
    info.SrvDescriptorAllocFn = [](ImGui_ImplDX12_InitInfo *i, D3D12_CPU_DESCRIPTOR_HANDLE *cpu,
                                   D3D12_GPU_DESCRIPTOR_HANDLE *gpu) {
        auto *self = static_cast<Presenter *>(i->UserData);
        const int index = self->imgui_free_.empty() ? int(kSrvCount) - 1 : self->imgui_free_.back();
        if (!self->imgui_free_.empty()) self->imgui_free_.pop_back();
        cpu->ptr = self->srv_heap_->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(index) * self->srv_size_;
        gpu->ptr = self->srv_heap_->GetGPUDescriptorHandleForHeapStart().ptr + UINT64(index) * self->srv_size_;
    };
    info.SrvDescriptorFreeFn = [](ImGui_ImplDX12_InitInfo *i, D3D12_CPU_DESCRIPTOR_HANDLE cpu,
                                  D3D12_GPU_DESCRIPTOR_HANDLE) {
        auto *self = static_cast<Presenter *>(i->UserData);
        const int index =
            int((cpu.ptr - self->srv_heap_->GetCPUDescriptorHandleForHeapStart().ptr) / self->srv_size_);
        if (index >= int(kImguiFirstSrv) && index < int(kSrvCount)) self->imgui_free_.push_back(index);
    };
    imgui_ready_ = ImGui_ImplDX12_Init(&info);
    return imgui_ready_;
}

void Presenter::imgui_shutdown() {
    if (!imgui_ready_) return;
    wait_idle();
    ImGui_ImplDX12_Shutdown();
    imgui_ready_ = false;
}

}  // namespace glasir::native
