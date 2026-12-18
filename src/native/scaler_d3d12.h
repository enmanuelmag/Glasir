// SPDX-License-Identifier: MIT
// The native engine's scaling (IUpscaler, seams.h), in Direct3D 12
// (scale.hlsl): the picture to its rectangle on the screen, as the classic
// engine's glasir_scaling.lua has mpv do it.
//
//   Lanczos   Lanczos 3, separable, up or down (mpv's dscale=lanczos: a
//             picture larger than its place is averaged, not aliased).
//             glasir.ini video.scaling = mpv.
//   FSR 1     AMD FSR 1's EASU where the picture is made larger, Lanczos
//             where it is made smaller. video.scaling = fsr; the modes the
//             native engine does not have yet (vsr, nvidia, cnn, anime4k)
//             fall back to it.
//   Supersample (video.scale_to = a height, FSR 1 only, as in the classic
//             engine): EASU to that size first (at most four times the
//             capture's height), then Lanczos down to the rectangle.
//   Sharpen   (video.sharpen = low, medium, high): at the rectangle's size,
//             whatever scaled it, by video.sharpen_method: FSR 1's RCAS (the
//             default; 2, 1 and 0.5 stops under RCAS's most, as
//             glasir_scaling.lua has it), NIS, Adaptive (two passes), Luma
//             Bilateral or FineSharp (two passes): scale.hlsl.
//
// A picture already its rectangle's size, without Sharpen, goes by untouched.
#pragma once
#include "../common/antialiasing.h"
#include "d3d12_util.h"
#include "dlaa.h"
#include "seams.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace glasir::native {

using Microsoft::WRL::ComPtr;

enum class ScaleMode { Lanczos, Fsr };
// glasir.ini video.sharpen_method, in its order (sharpen_method_word, native_util.h).
enum class SharpenMethod { Rcas, Nis, Adaptive, Luma, FineSharp };

struct ScalerConfig {
    ScaleMode mode = ScaleMode::Lanczos;
    int target_lines = 0;  // Supersample's height; 0 = the rectangle
    int sharpen = 0;       // 0 off, 1 low, 2 medium, 3 high
    SharpenMethod sharpen_method = SharpenMethod::Rcas;
    bool operator==(const ScalerConfig &o) const {
        return mode == o.mode && target_lines == o.target_lines && sharpen == o.sharpen &&
               sharpen_method == o.sharpen_method;
    }
};

// RCAS's strength for a Sharpen level (exp2(-stops)); 0 for off.
inline float sharpen_strength(int level) {
    static const float kStops[] = {2.0f, 1.0f, 0.5f};
    if (level <= 0) return 0.0f;
    const float stops = kStops[std::min(level, 3) - 1];
    return std::exp2(-stops);
}

// How much a sharpener sharpens at a Sharpen level (scale.hlsl's
// `sharpness`): RCAS's strength, the others' amount; 0 for off. Set so
// that each method's Low, Medium and High look about as strong as RCAS's
// on the same picture.
inline float sharpen_amount(SharpenMethod method, int level) {
    if (level <= 0) return 0.0f;
    const int i = std::min(level, 3) - 1;
    static const float kNis[] = {0.33f, 0.7f, 1.2f};
    static const float kAdaptive[] = {0.33f, 0.68f, 1.2f};
    static const float kLuma[] = {0.42f, 0.9f, 1.7f};
    static const float kFine[] = {0.4f, 0.85f, 1.6f};
    switch (method) {
    case SharpenMethod::Nis: return kNis[i];
    case SharpenMethod::Adaptive: return kAdaptive[i];
    case SharpenMethod::Luma: return kLuma[i];
    case SharpenMethod::FineSharp: return kFine[i];
    default: return sharpen_strength(level);
    }
}

// The passes a sharpener takes: Adaptive and FineSharp two, the others one.
inline int sharpen_passes(SharpenMethod method) {
    return method == SharpenMethod::Adaptive || method == SharpenMethod::FineSharp ? 2 : 1;
}

// What the scaling does for a picture of src at a rectangle of dst: the
// sizes of its steps (header only for the tests).
struct ScalePlan {
    UINT easu_w = 0, easu_h = 0;  // EASU's output (0: no EASU)
    bool lanczos = false;         // Lanczos to the rectangle after it
    int sharpen_passes = 0;       // Sharpen's passes at the rectangle's size (0: none)
    bool supersample = false;     // EASU made Supersample's size
    bool nothing() const { return !easu_w && !lanczos && !sharpen_passes; }
};
inline ScalePlan plan_scale(const ScalerConfig &c, UINT src_w, UINT src_h, UINT dst_w, UINT dst_h) {
    ScalePlan p;
    if (!src_w || !src_h || !dst_w || !dst_h) return p;
    UINT w = src_w, h = src_h;
    if (c.mode == ScaleMode::Fsr && c.target_lines > 0) {
        const UINT th = UINT(std::min<long long>(c.target_lines, 4LL * src_h));
        const UINT tw = UINT((unsigned long long)th * src_w / src_h);
        if (th > src_h && (tw != dst_w || th != dst_h)) {
            p.easu_w = w = tw;
            p.easu_h = h = th;
            p.supersample = true;
        }
    }
    if (w != dst_w || h != dst_h) {
        if (c.mode == ScaleMode::Fsr && !p.easu_w && dst_w > w && dst_h > h) {
            p.easu_w = dst_w;
            p.easu_h = dst_h;
        } else {
            p.lanczos = true;
        }
    }
    p.sharpen_passes = c.sharpen > 0 ? sharpen_passes(c.sharpen_method) : 0;
    return p;
}

class D3D12Scaler final : public IUpscaler {
public:
    const char *name() const override { return config_.mode == ScaleMode::Fsr ? "fsr1" : "lanczos"; }
    bool active() const override { return true; }
    bool init(ID3D12Device *device, std::string &why) override;
    FrameDesc record(const StageFrame &f) override;
    // Runs before either scaler, including at 1:1.
    void forget() override { temporal_valid_ = false; }
    void retire_unused_aa(Gpu &gpu, AntiAliasing mode);
    FrameDesc antialias(const StageFrame &f, AntiAliasing mode, int quality);
    void release() override;
    // The end: the pipelines, heaps and the device go too (init() makes them again).
    void shutdown() override;

    void configure(const ScalerConfig &c) { config_ = c; }
    const ScalerConfig &config() const { return config_; }
    // What the last picture went through, for the menu's first line:
    // "FSR 1 to 3840x2160, Lanczos down", "Lanczos", "" (nothing).
    const std::string &way() const { return way_; }

private:
    struct Target {
        ComPtr<ID3D12Resource> tex;
        UINT w = 0, h = 0;
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
        UINT rtv = 0;  // its slot in rtv_heap_
    };
    bool ensure(Target &t, UINT w, UINT h, DXGI_FORMAT format, Gpu &gpu);
    FrameDesc pass(Gpu &gpu, ID3D12PipelineState *pso, const FrameDesc &in, Target &out, const float constants[12],
                   ID3D12Resource *second = nullptr, ID3D12Resource *third = nullptr,
                   ID3D12Resource *fourth = nullptr);
    bool lookup(Gpu &gpu, ComPtr<ID3D12Resource> &tex, UINT w, UINT h, DXGI_FORMAT format,
                const unsigned char *data, UINT pitch);
    FrameDesc temporal(const StageFrame &f, bool neural);
    FrameDesc lanczos(Gpu &gpu, const FrameDesc &in, UINT w, UINT h);
    FrameDesc sharpen(Gpu &gpu, const FrameDesc &in);

    ScalerConfig config_;
    ComPtr<ID3D12Device> device_;
    ComPtr<ID3D12RootSignature> rs_;
    ComPtr<ID3D12PipelineState> lanczos_mid_pso_, lanczos_pso_, easu_pso_;
    // The sharpeners: one pass each, or two with sharp_mid_ (16-bit unorm) between.
    ComPtr<ID3D12PipelineState> rcas_pso_, nis_pso_, adaptive_edge_pso_, adaptive_pso_, luma_pso_, finesharp_pso_,
        fine_repair_pso_;
    ComPtr<ID3D12DescriptorHeap> srv_heap_, rtv_heap_;
    UINT srv_size_ = 0, rtv_size_ = 0, srv_next_ = 0;
    ComPtr<ID3D12PipelineState> fxaa_pso_, blend_pso_;
    struct SmaaPipelines {
        ComPtr<ID3D12PipelineState> edges, weights;
    } smaa_[4];
    ComPtr<ID3D12Resource> area_, search_;
    Target edges_, weights_, aa_;
    // Independent of the enhancer and of generated frames. The history
    // pair is also the output, so there is no extra full-size copy.
    ComPtr<ID3D12PipelineState> temporal_luma_, temporal_cut_, temporal_motion_, temporal_resolve_;
    Target history_[2], luma_history_[2], motion_, cut_;
    Dlaa dlaa_;
    Target dl_vectors_, dl_depth_, dl_color_;
    ComPtr<ID3D12PipelineState> dl_vectors_ps_, dl_depth_ps_, dl_color_ps_, dl_resolve_ps_;
    FrameDesc last_temporal_;
    DXGI_FORMAT temporal_input_ = DXGI_FORMAT_UNKNOWN;
    UINT temporal_slot_ = 0;
    bool temporal_valid_ = false;
    Target mid_, easu_, lanczos_, sharp_, sharp_mid_;
    std::vector<std::pair<ComPtr<ID3D12Resource>, UINT64>> retired_;  // freed once the GPU is past them
    std::string way_;
};

}  // namespace glasir::native
