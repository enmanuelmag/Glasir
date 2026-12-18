// SPDX-License-Identifier: MIT
#pragma once
#include "ngx_abi.h"
#include "seams.h"
#include <wrl/client.h>

namespace glasir::native {

// NVIDIA Super Sampling at 1:1. Owns the NGX feature, not the input textures.
// The caller drains the queue before release or a device change.
class Dlaa {
public:
    bool prepare(Gpu &gpu, UINT width, UINT height);
    ID3D12Resource *evaluate(const StageFrame &frame, ID3D12Resource *color, ID3D12Resource *vectors,
                             ID3D12Resource *depth, bool reset);
    void release();
    bool allocated() const { return feature_ || initialized_; }

private:
    bool start(ID3D12Device *device);
    bool fail(const wchar_t *step, ngx::Result result = ngx::kFail);
    ID3D12Device *device_ = nullptr;
    ngx::Parameter *params_ = nullptr;
    ngx::Handle *feature_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D12Resource> output_;
    bool initialized_ = false, failed_ = false, reported_ = false;
    UINT width_ = 0, height_ = 0;
    double last_time_ = 0;
};

}  // namespace glasir::native
