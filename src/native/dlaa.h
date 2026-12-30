// SPDX-License-Identifier: MIT
#pragma once
#include "ngx_abi.h"
#include "seams.h"
#include <functional>
#include <utility>
#include <wrl/client.h>

namespace glasir::native {

// NVIDIA Super Sampling at 1:1. Owns the NGX feature, not the input textures.
// The caller drains the queue before release or a device change.
class Dlaa {
public:
    bool prepare(Gpu &gpu, UINT width, UINT height, Encoding encoding);
    ID3D12Resource *evaluate(const StageFrame &frame, ID3D12Resource *color, ID3D12Resource *vectors,
                             ID3D12Resource *depth, bool reset);
    void on_sdk_start(std::function<void()> f) { on_sdk_start_ = std::move(f); }
    void release_feature();
    void release();
    bool allocated() const { return feature_ != nullptr; }

private:
    bool start(ID3D12Device *device);
    bool fail(const wchar_t *step, ngx::Result result = ngx::kFail);
    std::function<void()> on_sdk_start_;
    ID3D12Device *device_ = nullptr;
    ngx::Parameter *params_ = nullptr;
    ngx::Handle *feature_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D12Resource> output_;
    bool initialized_ = false, failed_ = false, reported_ = false;
    Encoding encoding_ = Encoding::Sdr;
    UINT width_ = 0, height_ = 0;
    double last_time_ = 0;
};

}  // namespace glasir::native
