// SPDX-License-Identifier: MIT
#include "dlaa.h"

#include <algorithm>
#include <filesystem>

#include "d3d12_util.h"
#include "log.h"

namespace glasir::native {
namespace {

// Driver NGX ABI (1.5). Bind only when DLAA is requested. The DLSS feature
// DLL is optional and comes from the existing native runtime installation.
struct CommonInfo {
    struct { const wchar_t *const *paths; unsigned count; } search;
    void *internal;
    struct { void (*callback)(const char *, int, int); int level; bool exclusive; } logging;
};
struct Driver {
    using Init = ngx::Result(__cdecl *)(const char *, int, const char *, const wchar_t *, ID3D12Device *,
                                      unsigned, const CommonInfo *);
    using Allocate = ngx::Result(__cdecl *)(ngx::Parameter **);
    using Destroy = ngx::Result(__cdecl *)(ngx::Parameter *);
    Init init = nullptr;
    Allocate allocate = nullptr, capabilities = nullptr;
    Destroy destroy = nullptr;
    ngx::CreateFn create = nullptr;
    ngx::EvaluateFn evaluate = nullptr;
    ngx::ReleaseFn release = nullptr;
    ngx::Result(__cdecl *shutdown)() = nullptr;
    bool load() {
        wchar_t path[MAX_PATH]{};
        DWORD bytes = sizeof(path);
        if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\NVIDIA Corporation\\Global\\NGXCore", L"FullPath",
                         RRF_RT_REG_SZ, nullptr, path, &bytes) != ERROR_SUCCESS) return false;
        const auto file = std::filesystem::path(path) / L"_nvngx.dll";
        if (!file.is_absolute()) return false;
        // Like the other NGX consumers, keep the module loaded for process life.
        HMODULE dll = LoadLibraryExW(file.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!dll) return false;
        auto bind = [dll](auto &fn, const char *name) {
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(GetProcAddress(dll, name));
            return fn != nullptr;
        };
        return bind(init, "NVSDK_NGX_D3D12_Init_ProjectID") &&
               bind(capabilities, "NVSDK_NGX_D3D12_GetCapabilityParameters") &&
               bind(allocate, "NVSDK_NGX_D3D12_AllocateParameters") &&
               bind(destroy, "NVSDK_NGX_D3D12_DestroyParameters") &&
               bind(create, "NVSDK_NGX_D3D12_CreateFeature") &&
               bind(evaluate, "NVSDK_NGX_D3D12_EvaluateFeature") &&
               bind(release, "NVSDK_NGX_D3D12_ReleaseFeature") &&
               bind(shutdown, "NVSDK_NGX_D3D12_Shutdown");
    }
};
Driver driver;

// Keep driver exceptions out of the render loop, as in dlss5_stage.cpp.
template <typename Fn, typename... Args>
ngx::Result call_ngx(Fn fn, Args... args) {
    __try {
        return fn(args...);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return ngx::kRaised;
    }
}

constexpr int kSuperSampling = 1, kDlaaQuality = 5;
// NVSDK_NGX_DLSS_Feature_Flags_IsHDR, from nvsdk_ngx_defs.h.
constexpr int kHdrInput = 1 << 0;
constexpr char kProject[] = "0d5161be-4543-4ae6-bc42-6b260977d2f6";
constexpr auto kFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
}  // namespace

bool Dlaa::fail(const wchar_t *step, ngx::Result result) {
    if (!failed_) log(L"native: DLAA unavailable at {} (0x{:08X})", step, result);
    failed_ = true;
    return false;
}

bool Dlaa::start(ID3D12Device *device) {
    wchar_t exe[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!n || n >= MAX_PATH) return fail(L"engine directory");
    static const auto engine = std::filesystem::path(exe).parent_path() / L"engine";
    static const auto data = engine / L"ngx";
    if (GetFileAttributesW((engine / L"nvngx_dlss.dll").c_str()) == INVALID_FILE_ATTRIBUTES)
        return fail(L"missing engine/nvngx_dlss.dll");
    static const bool loaded = driver.load();
    if (!loaded) return fail(L"NVIDIA driver NGX");
    std::error_code ec;
    std::filesystem::create_directories(data, ec);
    if (ec) return fail(L"NGX data directory");
    static const wchar_t *const path = engine.c_str();
    static const CommonInfo info{{&path, 1}, nullptr, {}};
    // The driver export takes the version before the search information.
    if (on_sdk_start_) on_sdk_start_();
    auto r = call_ngx(driver.init, kProject, 0, "1.0", data.c_str(), device, ngx::kVersionApi, &info);
    if (r != ngx::kSuccess) return fail(L"initialization", r);
    initialized_ = true;
    device_ = device;
    ngx::Parameter *caps = nullptr;
    r = call_ngx(driver.capabilities, &caps);
    if (r != ngx::kSuccess || !caps) return fail(L"capabilities", r);
    int supported = 0;
    r = caps->Get("SuperSampling.Available", &supported);
    call_ngx(driver.destroy, caps);
    if (r != ngx::kSuccess || !supported) return fail(L"Super Sampling support", r);
    return true;
}

bool Dlaa::prepare(Gpu &gpu, UINT w, UINT h, Encoding encoding) {
    // Remember the attempted input even if initialization itself fails.
    if (width_ == w && height_ == h && encoding_ == encoding) {
        if (failed_) return false;
        if (feature_) return true;
    }
    if (feature_) gpu.flush();
    release_feature();
    width_ = w;
    height_ = h;
    encoding_ = encoding;
    if (!initialized_) {
        if (d3d12::adapter_vendor(gpu.device()) != 0x10de) return fail(L"NVIDIA adapter");
        if (!start(gpu.device())) {
            // A failed capability query may have followed a successful init.
            release();
            failed_ = true;
            return false;
        }
    }
    auto result = call_ngx(driver.allocate, &params_);
    if (result != ngx::kSuccess || !params_) return fail(L"parameters", result);
    auto heap = d3d12::heap(D3D12_HEAP_TYPE_DEFAULT);
    auto desc = d3d12::texture_desc(w, h, kFormat, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, kReadState, nullptr,
                                                IID_PPV_ARGS(&output_)))) return fail(L"output texture");
    params_->Set("CreationNodeMask", 1u);
    params_->Set("VisibilityNodeMask", 1u);
    params_->Set("Width", w);
    params_->Set("Height", h);
    params_->Set("OutWidth", w);
    params_->Set("OutHeight", h);
    params_->Set("PerfQualityValue", kDlaaQuality);
    params_->Set("DLSS.Feature.Create.Flags", encoding_ == Encoding::Pq ? kHdrInput : 0);
    params_->Set("DLSS.Enable.Output.Subrects", 0);
    auto r = call_ngx(driver.create, gpu.list(), kSuperSampling, params_, &feature_);
    if (r != ngx::kSuccess || !feature_) return fail(L"feature creation", r);
    return true;
}

ID3D12Resource *Dlaa::evaluate(const StageFrame &f, ID3D12Resource *color, ID3D12Resource *vectors,
                              ID3D12Resource *depth, bool reset) {
    auto *list = f.gpu->list();
    params_->Set("Color", color);
    params_->Set("Output", output_.Get());
    params_->Set("MotionVectors", vectors);
    params_->Set("Depth", depth);
    params_->Set("Jitter.Offset.X", 0.f);
    params_->Set("Jitter.Offset.Y", 0.f);
    params_->Set("MV.Scale.X", 1.f);
    params_->Set("MV.Scale.Y", 1.f);
    params_->Set("DLSS.Render.Subrect.Dimensions.Width", width_);
    params_->Set("DLSS.Render.Subrect.Dimensions.Height", height_);
    params_->Set("DLSS.Pre.Exposure", 1.f);
    params_->Set("DLSS.Exposure.Scale", 1.f);
    params_->Set("Reset", reset ? 1 : 0);
    const double ms = (f.capture_time - last_time_) * 1000;
    params_->Set("FrameTimeDeltaInMsec", reset || ms <= 0 ? 0.f : float(std::min(ms, 250.0)));
    last_time_ = f.capture_time;
    d3d12::barrier(list, output_.Get(), kReadState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    auto r = call_ngx(driver.evaluate, list, feature_, params_, nullptr);
    d3d12::barrier(list, output_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kReadState);
    if (r != ngx::kSuccess) {
        fail(L"evaluation", r);
        return nullptr;
    }
    if (!reported_)
        log(L"native: NVIDIA DLAA evaluated at {}x{} ({}, estimated motion, flat depth, no jitter)",
            width_, height_, encoding_ == Encoding::Pq ? L"HDR10" : L"SDR");
    reported_ = true;
    return output_.Get();
}

void Dlaa::release_feature() {
    if (feature_) call_ngx(driver.release, feature_);
    if (params_) call_ngx(driver.destroy, params_);
    feature_ = nullptr;
    params_ = nullptr;
    output_.Reset();
    failed_ = reported_ = false;
    last_time_ = 0;
}

void Dlaa::release() {
    release_feature();
    // Pair the driver's process-level init with its plain Shutdown export.
    // Shutdown1(device) is for the separate feature runtime used by DLSS 5.
    if (initialized_) call_ngx(driver.shutdown);
    initialized_ = false;
    device_ = nullptr;
}

}  // namespace glasir::native
