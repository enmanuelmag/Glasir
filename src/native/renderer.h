// SPDX-License-Identifier: MIT
// The native engine's render thread: everything that touches the GPU while
// playing, off the window's thread, so that dragging or resizing the window
// (Windows' modal loops) never stops the picture, and so frame generation
// has a clock of its own.
//
// Each turn of its loop it waits for whichever comes first: a new frame in
// the upload ring, a word from the window's thread (a setting, the window's
// size, a new overlay frame, a screenshot), or the time the next frame is
// due. Then:
//
// - a new frame from the source (or a setting that changes the picture):
//   converted (presenter.h), whether it follows the one before (pacing.h's
//   meter, before any stage runs: DLSS 5's history and frame generation's
//   pair start again when not), then the stages in their order (seams.h:
//   Upscale -> Enhance, or Enhance -> Upscale; the enhancer is DLSS 5,
//   dlss5_stage.h), timed on the GPU, and the result kept. A redraw of the
//   overlay presents the kept picture again: no stage runs;
// - the overlay (menu, toasts, HUD) goes out with the next frame of the
//   video, new or made in between: a new overlay frame is presented on its
//   own only while the video is idle (no frame of it presented for 1.5
//   intervals of the source, 45 to 100 ms: a still picture, a paused game).
//   Presenting it between the video's frames would add presents (2x frame
//   generation's 60 became ~90 with the menu open). A resize, a new swap
//   chain output, the first frame and a screenshot present at once;
// - frame generation (fg_interp_stage.h) on: for each new frame that
//   follows the one before at the source's rate, m - 1 frames in between
//   and then the real frame, a step of interval / m apart (pacing.h), the
//   first once the stages (scaling, DLSS 5) and it are made. A
//   keepalive (dedup's repeat of a still picture) is the kept picture:
//   nothing runs and nothing is drawn for it;
// - present: with tearing (sync interval 0) only while the display runs
//   variable refresh, as NVIDIA's driver reports every half second. With
//   NVIDIA Reflex on ([video] low_latency), each present is marked for the
//   driver (its frame starts at the draw) and the driver's sleep follows
//   the last present of each new frame, as the add-on does for mpv.
//
// NVIDIA's scaling (VSR, NVIDIA SR) and RTX Video HDR run in the scaling's
// place before the D3D12 scaler (island_scaler.h), on an island of their
// own: never on the presenter's device. Where NVIDIA's software ran,
// the scaling's and the stages' times are kept out of the log and IPC
// (NVIDIA's licences); pacing.h still has them.
//
// The window's thread builds the overlay (Dear ImGui) and hands over
// copies of its draw lists; the render thread draws them into the overlay
// textures once and puts them on every frame until the next.
//
// stop(): the thread ends, the GPU is flushed, then the stages' shutdown()
// in a fixed order (frame generation, DLSS 5, the test stage, NVIDIA's
// scaling, the scaling) while the presenter's device and queues are alive.
// Once NVIDIA's Video Effects SDK has started (NVIDIA SR, NVIDIA Video Frame
// Generation), the presenter's device is held to the end of the process, as
// the add-on's KeptDevices: NGX, shared with DLSS 5, released such a device
// once too often at exit in 0.4.0.
#pragma once
#include "../common/antialiasing.h"
#include "../common/chroma.h"
#include <windows.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <imgui.h>

#include "dlss5_stage.h"
#include "fg_interp_stage.h"
#include "frame_capture.h"
#include "gpu_timer.h"
#include "island_scaler.h"
#include "nv_low_latency.h"
#include "pacing.h"
#include "presenter.h"
#include "scaler_d3d12.h"
#include "seams.h"
#include "test_stage.h"

namespace glasir::native {

// One overlay frame: copies of Dear ImGui's draw lists (the menu and toasts,
// the HUD), made on the window's thread.
class OverlayFrame {
public:
    OverlayFrame() = default;
    OverlayFrame(const OverlayFrame &) = delete;
    OverlayFrame &operator=(const OverlayFrame &) = delete;
    ~OverlayFrame();
    // Copies src (ImGui::GetDrawData() after ImGui::Render()) into pass 0 or 1.
    void copy(int pass, const ImDrawData *src);
    ImDrawData *data(int pass) { return has_[pass] ? &data_[pass] : nullptr; }
    RECT hud_rect{};

private:
    ImDrawData data_[2];
    bool has_[2]{};
    std::vector<ImDrawList *> lists_;
};

// What the window's thread decides.
struct RenderSettings {
    bool source_hdr = false;  // what the frames are shown as
    bool full_range = false;  // SDR full range
    int peak_nits = 1000;
    UINT64 output_check = 0;  // changed: ask the display about HDR again (Windows HDR may have been switched)
    float paper_white = 203.0f;
    Chroma chroma = Chroma::Hybrid;
    AntiAliasing antialiasing = AntiAliasing::Off;
    int smaa_quality = 2;  // Low, Medium, High (default), Ultra
    ScalerConfig scaler;
    // NVIDIA's scaling (video.scaling = vsr | nvidia) and RTX Video HDR (SDR
    // frames shown as HDR10: Picture = HDR, video.rtx_hdr, the signal SDR).
    // The swap chain is HDR10 for source_hdr or island.rtx_hdr.
    IslandConfig island;
    int low_latency = 0;           // NVIDIA Reflex: 0 off, 1 on, 2 boost
    bool framegen_nvidia = false;  // [framegen] method = nvidia
    int nvidia_quality = 3;        // its model: 0 low, 1 medium, 2 high, 3 auto
    bool enhance_first = false;  // [video] enhance_before_upscale
    bool dlss5 = false;          // DLSS 5 switched on (F6, the menu, [dlss5] enabled)
    Dlss5Tuning dlss5_tuning;    // [dlss5]: strength, model, look, resolution scale, stack passes, HDR white
    bool framegen = true;
    int multiplier = 2;
    bool framegen_fast = false;
    std::shared_ptr<OverlayFrame> overlay;  // null: none
    UINT64 overlay_generation = 0;
};

// What the window's thread reads back (for the menu, the HUD and IPC).
struct RenderStatus {
    UINT64 new_frames = 0, keepalives = 0, presented = 0, generated = 0, stage_runs = 0;
    double real_fps = 0, shown_fps = 0;
    bool output_hdr = false;
    std::string colorspace;
    UINT swap_chains = 0;
    UINT width = 0, height = 0;  // the swap chain's
    RECT picture{};              // the picture's rectangle in it
    int gsync = -1;              // 1 on, 0 off, -1 not known
    bool tearing_now = false;    // presents with sync interval 0
    double refresh_hz = 0;
    bool aa_failed = false;
    std::string upscaler, scaling_way;  // "lanczos" / "fsr1"; what the scaling did to the last picture
    // NVIDIA's scaling: whether each can run here, why not (words).
    bool vsr_ok = false, sr_ok = false;
    std::string vsr_why, sr_why;
    std::string rtx_hdr = "off";        // RTX Video HDR: off, on (it made the last picture), unavailable
    std::string rtx_hdr_why;
    // NVIDIA Video Frame Generation: off (not chosen), on (it made the last
    // frame in between), starting, unavailable (fg_interp makes them; why).
    std::string vfg = "off", vfg_why;
    int vfg_mode = 1;                   // its model now: 0 low, 1 medium, 2 high
    bool vfg_offered = false;           // downloaded, on an NVIDIA GPU
    // NVIDIA Reflex: the driver has it for the device; the mode asked; the driver's word (-1 not known).
    bool reflex = false;
    int low_latency = 0, low_latency_driver = -1;
    std::string framegen = "off";       // off, on, paused, unavailable
    std::string framegen_why;           // why paused or fewer than asked (words)
    int framegen_now = 1;               // frames shown for each of the source's now
    std::string order;
    std::string dlss5 = "off";          // off, on, unavailable
    std::string dlss5_why;              // why unavailable (words)
    std::string dlss5_way;              // "R10G10B10A2" or "PQ proxy"
    UINT dlss5_w = 0, dlss5_h = 0;      // the size the model runs at
    UINT dlss5_out_w = 0, dlss5_out_h = 0;  // the picture's (larger at a resolution scale under 100 %)
    UINT64 dlss5_evaluates = 0, dlss5_resets = 0;
    int dlss5_preset_now = -1;          // the preset its feature was made with (-1: none made)
    int dlss5_passes_now = 0;           // evaluates a frame (stack passes made)
    float dlss5_white_now = 0;          // HDR10: the nits the proxy takes as white now (Auto: the governor's)
    float dlss5_key_nits = 0;           // HDR white Auto: the scene's key (log-average, nits)
    // DLSS 5's GPU time (ms) a second for the last 30 s, oldest first (0: it did not run that second).
    std::vector<float> dlss5_history;
    // GPU time (ms, median of the last second's frames): DLSS 5 (all of it,
    // its motion vectors, its evaluate), the scaling, and the stages together
    // (-1 for the last two while NVIDIA's scaling or RTX Video HDR runs).
    double dlss5_ms = 0, dlss5_motion_ms = 0, dlss5_evaluate_ms = 0, upscale_ms = 0, stages_ms = 0;
    double dlss5_resolve_ms = 0;  // DLSS 5's resolve (the change, its history, the black guard, the proxy back)
    UINT64 test_runs = 0;
    UINT test_w = 0, test_h = 0;
    UINT64 dropped_uploads = 0;
    // Between presents over the last second (ms): mean, standard deviation, longest.
    double interval_mean = 0, interval_sd = 0, interval_max = 0;
    bool device_lost = false;
    std::string present_error;
};

class Renderer {
public:
    Renderer(Presenter &presenter, const FrameLayout &layout, bool test_stage);
    ~Renderer() { stop(); }

    // Starts the render thread. imgui_m guards Dear ImGui's state.
    void start(const RenderSettings &s, std::recursive_mutex &imgui_m);
    void stop();

    // ------------------------------------------------ window's thread
    void update(const RenderSettings &s);
    void resize(UINT w, UINT h);
    void screenshot() { screenshot_asked_ = true; wake(); }
    // A screenshot's pixels, or why there is none, once the render thread has it.
    bool take_screenshot(Readback &out, std::string &error);
    // F9's frames (frame_capture.h) into captures_dir\<date-time>; the
    // result comes from take_capture, always (none saved: why).
    void capture_frames(const std::wstring &captures_dir);
    bool take_capture(FrameCapture::Result &out) { return capture_.take(out); }
    RenderStatus status();
    HANDLE frame_event() const { return presenter_.frame_event(); }

private:
    void wake() { SetEvent(wake_); }
    void run();
    void apply_settings(double now);
    bool process(Presenter::Upload &upload);
    void start_schedule(double now, double interval, int m);
    bool prepare_next(double now);
    // video: a frame of the video (new, made in between, or made again), not the overlay's alone.
    // role, index, m: what it is to F9's capture (index of m for a frame in between).
    bool draw(const FrameDesc &picture, bool video = true, FrameCapture::Role role = FrameCapture::Role::Still,
              int index = 0, int m = 1);
    // No frame of the video presented for a while (1.5 of the source's intervals, 45-100 ms).
    double idle_after() const;
    bool video_idle(double now) const { return now - last_video_present_ >= idle_after(); }
    void present_now();
    void wait_until(double t, bool idle);
    void periodic(double now);
    // DLSS 5's tuning in the log: at once for a switch or choice, after
    // kTuningLogRest seconds without a change for a slider (tuning_log_due_).
    void log_tuning();
    static constexpr double kTuningLogRest = 1.0;
    void publish(double now);
    void apply_low_latency(bool first);
    void keep_device();
    RECT picture_rect() const;

    Presenter &presenter_;
    FrameLayout layout_;
    std::recursive_mutex *imgui_m_ = nullptr;
    std::thread thread_;
    std::atomic<bool> stop_{false};
    HANDLE wake_ = nullptr, timer_ = nullptr;

    // From the window's thread.
    std::mutex m_;
    RenderSettings wanted_;
    bool settings_changed_ = false;
    UINT resize_w_ = 0, resize_h_ = 0;
    bool resize_asked_ = false;
    std::atomic<bool> screenshot_asked_{false};
    std::wstring capture_dir_;  // a capture asked for (capture_asked_)
    std::atomic<bool> capture_asked_{false};
    FrameCapture capture_;      // the render thread's; its result read from any
    std::optional<Readback> shot_;
    std::string shot_error_;
    bool shot_done_ = false;
    RenderStatus status_;

    // The render thread's.
    RenderSettings s_;
    UINT64 output_check_ = ~0ull;
    D3D12Scaler scaler_;
    IslandScaler island_;
    bool island_tried_ = false, island_ok_ = false;
    std::string island_way_;  // what NVIDIA's scaling did to the last picture
    bool kept_ = false;       // the presenter's device is held (keep_device)
    PassThroughEnhancer passthrough_;
    TestEnhancer test_;
    bool test_stage_ = false;
    Dlss5Stage dlss5_;
    FgInterpStage framegen_;
    bool scaler_ok_ = false, test_ok_ = false, fg_tried_ = false, fg_ok_ = false, dlss5_tried_ = false;
    IEnhancer *enhancer() { return test_ok_ ? static_cast<IEnhancer *>(&test_) : dlss5_.active() ? static_cast<IEnhancer *>(&dlss5_) : &passthrough_; }
    void forget_all();
    void take_times();
    GpuTimer<3> stage_timer_;  // before the stages, after the first, after the second
    bool stage_timer_ok_ = false;
    std::vector<double> upscale_ms_, enhance_ms_, stages_ms_, dlss5_total_ms_, dlss5_motion_ms_, dlss5_eval_ms_,
        dlss5_resolve_ms_;
    double last_times_ = 0, last_dlss5_log_ = 0;
    struct Medians {
        double upscale = 0, stages = 0, dlss5 = 0, motion = 0, evaluate = 0, resolve = 0;
    } medians_;
    UINT64 dlss5_logged_ = 0;
    std::vector<float> dlss5_history_;  // RenderStatus::dlss5_history
    bool follows_ = false;    // the newest new frame follows the one before (meter_)
    bool aa_failed_ = false;
    FrameDesc picture_;       // the stages' result for the newest frame (kept)
    bool rerun_ = false;      // a setting changed: the stages again on the same frame
    bool redraw_ = true;      // resize, output, first frame: present the kept picture again at once
    bool overlay_dirty_ = false;  // a new overlay frame not yet drawn: with the next video frame, or alone when idle
    double tuning_log_due_ = 0;   // when a slider's settled value is logged (0: nothing to log)
    bool tuning_pending_ = false; // DLSS 5's tuning changed: a still picture is made again with it
    bool drawn_video_ = false;    // what is drawn and not yet presented is a frame of the video
    double last_video_present_ = 0;
    UINT64 overlay_drawn_ = ~0ull;
    bool screenshot_pending_ = false;
    double prepared_due_ = 0;
    struct Schedule {
        bool active = false;
        double start = 0, interval = 0;
        int m = 1, next = 0;  // next sub-frame to prepare (0 .. m-1; m-1 the real frame)
    } schedule_;
    IntervalMeter meter_;
    FrameGenGovernor governor_;
    FrameGenGovernor::Why why_ = FrameGenGovernor::Why::None;
    int m_now_ = 1;

    UINT64 frame_index_ = 0, keepalives_ = 0, generated_ = 0, runs_ = 0;
    int gsync_ = -1;
    double refresh_hz_ = 0;
    double last_periodic_ = 0, last_refresh_ = -10, fps_since_ = 0, last_publish_ = 0;
    UINT64 fps_new_ = 0, shown_before_ = 0;
    double real_fps_ = 0, shown_fps_ = 0;
    std::vector<double> present_times_;  // the last second's presents (s)
    bool device_lost_ = false;
    std::string present_error_;
    NvLowLatency nv_;
    bool nv_ok_ = false;
    bool reflex_ = false;          // the driver has low latency mode for the presenter's device
    bool ll_active_ = false;       // asked for and taken
    int ll_driver_ = -1;           // the driver says it is on (1) or off (0)
    UINT64 ll_frame_ = 0;          // the frame number the driver is told
    int ll_stage_ = 0;             // 1: the frame's draw is marked, 2: its present started
};

}  // namespace glasir::native
