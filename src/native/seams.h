// SPDX-License-Identifier: MIT
// Where later work plugs into the native engine's frame, without changing
// the presenter around it:
//
//   capture frame -> picture (RGB, the source's size, its own encoding)
//                 -> IUpscaler       (AA, scaling, Sharpen)               } either order:
//                 -> IEnhancer       (DLSS 5 through NGX, dlss5_stage.h)  } [video] enhance_before_upscale
//                 -> IFrameGenerator (fg_interp on the Direct3D 11 island)
//                 -> back buffer (the output's encoding), overlay, present
//
// The picture is made once for each new frame from the source (or again
// when a setting changes it); the result is kept, so redrawing the menu, a
// toast or the HUD never runs a stage again (renderer.h).
//
// The contract between stages:
// - A picture is a FrameDesc. It changes hands in kReadState (pixel and
//   non-pixel shader resource: a pixel shader or a compute pass, on the
//   direct or the compute queue, may read it). Every resource-state change
//   is recorded on the direct queue's list (Gpu::list()).
// - A stage records on the direct queue's open list, or submits it
//   (Gpu::submit()) and works elsewhere: on the compute queue, or on another
//   device (the Direct3D 11 island), with fences between. Gpu::wait() makes
//   the direct queue wait on the GPU for such work before what follows.
// - Pictures that may cross to another device are created with
//   D3D12_HEAP_FLAG_SHARED; FrameDesc::shared is then their NT handle.
// - A stage binds its own descriptor heaps and pipeline state; the
//   presenter binds its own again after the stages.
// - Time: StageFrame::follows says whether the frame continues the one the
//   stages saw before at the source's rate (false after a pause, a hitch,
//   the first frame, a setting that made the picture again): frame
//   generation's pair starts again when it does not.
//   StageFrame::enhancer_follows is the enhancer's (DLSS 5's history): a
//   pause of the source (dedup's still picture, a hitch) does not break it,
//   only a picture made again for a setting does. Sizes, the encoding and
//   switching the stage are its own to notice. forget() says it between
//   frames (a cut, a switch): every temporal stage starts again.
// - Teardown (Renderer::stop): the GPU is flushed (Gpu::flush), then each
//   stage's shutdown() in a fixed order, while the device and its queues
//   are still alive; then the presenter goes.
#pragma once
#include <windows.h>
#include <d3d12.h>
#include <dxgi.h>

#include <array>
#include <string>

namespace glasir::native {

// How a picture's values are encoded: SDR (BT.709 primaries, gamma) or HDR10
// (BT.2020 primaries, PQ).
enum class Encoding { Sdr, Pq };

// The state pictures change hands in.
constexpr D3D12_RESOURCE_STATES kReadState =
    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

struct FrameDesc {
    ID3D12Resource *resource = nullptr;
    UINT width = 0, height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    Encoding encoding = Encoding::Sdr;
    HANDLE shared = nullptr;  // NT handle (HEAP_FLAG_SHARED), owned by whoever made the resource
    explicit operator bool() const { return resource != nullptr; }
};

// The submission boundary: the presenter's direct queue, its compute queue
// and its (shared) fence.
class Gpu {
public:
    virtual ~Gpu() = default;
    virtual ID3D12Device *device() = 0;
    // The direct queue's open list (one is opened if none is).
    virtual ID3D12GraphicsCommandList *list() = 0;
    // Closes and runs the open list (if any) on the direct queue, then
    // signals the fence; returns the value it will reach.
    virtual UINT64 submit() = 0;
    // Submits what is open, then has the direct queue wait (on the GPU) for
    // fence to reach value.
    virtual void wait(ID3D12Fence *fence, UINT64 value) = 0;
    virtual ID3D12CommandQueue *direct_queue() = 0;
    virtual ID3D12CommandQueue *compute_queue() = 0;
    virtual ID3D12Fence *fence() = 0;  // D3D12_FENCE_FLAG_SHARED
    // The value the fence reaches once everything recorded so far is done
    // (a resource freed before then waits for it).
    virtual UINT64 next_fence_value() = 0;
    // Submits what is open and waits on the CPU until the GPU has done all of it.
    virtual void flush() = 0;
};

// What a stage sees of the frame it works on.
struct StageFrame {
    Gpu *gpu = nullptr;
    FrameDesc input;                 // the picture so far
    UINT out_width = 0, out_height = 0;  // the picture's rectangle on the screen
    UINT64 frame = 0;                // which new frame from the source this is (1, 2, ...)
    bool is_new_frame = true;        // false: the same frame made again (a setting changed), or a keepalive
    bool follows = false;            // continues the frame the stages saw before at the source's rate ("Time")
    bool enhancer_follows = false;   // ... as far as the enhancer's history goes ("Time")
    double capture_time = 0;         // seconds (QPC) when the capture thread published it
};

// StageFrame::follows for a frame from the FrameSlot: a new frame when the
// interval meter paired it with the one before (its rate, no pause or hitch),
// a keepalive (the same picture again) always, the same frame made again for
// a setting (nothing taken) never.
inline bool stage_follows(bool taken, bool is_new_frame, bool meter_paired) {
    return taken && (!is_new_frame || meter_paired);
}

// StageFrame::enhancer_follows: any frame from the FrameSlot, after a pause
// too (a still picture's new frame is the same scene); never the same frame
// made again for a setting.
inline bool enhancer_follows(bool taken) { return taken; }

class IStage {
public:
    virtual ~IStage() = default;
    virtual const char *name() const = 0;
    // Whether this stage changes the picture now (false: the frame goes by).
    virtual bool active() const = 0;
    // Makes what does not depend on sizes (pipelines, devices). False: the
    // stage cannot run here; why says so, and the frame goes by it.
    virtual bool init(ID3D12Device *device, std::string &why) {
        (void)device;
        (void)why;
        return true;
    }
    // Records the stage's work for f; returns the picture with the result
    // (in kReadState), or f.input when it did nothing.
    virtual FrameDesc record(const StageFrame &f) = 0;
    // The sizes or the encoding change: let go of what was made for them
    // (init's work stays). The renderer has flushed the GPU first.
    virtual void release() {}
    // The pictures seen so far no longer lead to the next (a cut, a pause, a
    // switch): temporal state starts again with the next frame.
    virtual void forget() {}
    // The end: let go of everything, init's work too (devices, runtimes),
    // while the device and its queues are alive. The GPU is flushed first.
    // init() may be called again after it.
    virtual void shutdown() { release(); }
};

// DLSS 5 and the like: the size it is given in, the same size out.
class IEnhancer : public IStage {};

// Scaling to the picture's rectangle (or to a size of its own, then down),
// sharpening at that size.
class IUpscaler : public IStage {};

// Frames in between. record() keeps each new picture (and returns it); with
// two kept, generate() makes the picture at phase t (0 the one before, 1
// the newest) for frame `index` of the `multiplier - 1` between them.
class IFrameGenerator : public IStage {
public:
    virtual int multiplier() const = 0;
    virtual bool ready() const = 0;  // two pictures kept
    virtual bool generate(Gpu &gpu, float t, int index, int multiplier, FrameDesc &out) = 0;
};

// The order of the two picture stages. Frame generation is always last.
enum class StageKind { Upscale, Enhance };
inline std::array<StageKind, 2> stage_order(bool enhance_first) {
    return enhance_first ? std::array<StageKind, 2>{StageKind::Enhance, StageKind::Upscale}
                         : std::array<StageKind, 2>{StageKind::Upscale, StageKind::Enhance};
}
inline const char *stage_order_name(bool enhance_first) {
    return enhance_first ? "enhance,upscale,framegen" : "upscale,enhance,framegen";
}

// Phase 1's stages: nothing happens to the picture.
class PassThroughEnhancer final : public IEnhancer {
public:
    const char *name() const override { return "none"; }
    bool active() const override { return false; }
    FrameDesc record(const StageFrame &f) override { return f.input; }
};

}  // namespace glasir::native
