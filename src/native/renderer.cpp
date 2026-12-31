// SPDX-License-Identifier: MIT
#include "renderer.h"

#include <avrt.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>

#include "log.h"
#include "native_util.h"

namespace glasir::native {

// ---------------------------------------------------------------- overlay

OverlayFrame::~OverlayFrame() {
    for (ImDrawList *l : lists_) IM_DELETE(l);
}

void OverlayFrame::copy(int pass, const ImDrawData *src) {
    if (!src || pass < 0 || pass > 1) return;
    ImDrawData &d = data_[pass];
    d.Clear();
    d.Valid = src->Valid;
    d.TotalIdxCount = src->TotalIdxCount;
    d.TotalVtxCount = src->TotalVtxCount;
    d.DisplayPos = src->DisplayPos;
    d.DisplaySize = src->DisplaySize;
    d.FramebufferScale = src->FramebufferScale;
    d.OwnerViewport = src->OwnerViewport;
    d.Textures = src->Textures;  // Dear ImGui's own list: read under its lock
    for (ImDrawList *l : src->CmdLists) {
        ImDrawList *c = l->CloneOutput();
        lists_.push_back(c);
        d.CmdLists.push_back(c);
    }
    d.CmdListsCount = d.CmdLists.Size;
    has_[pass] = true;
}

// ---------------------------------------------------------------- the window's thread

Renderer::Renderer(Presenter &presenter, const FrameLayout &layout, bool test_stage)
    : presenter_(presenter), layout_(layout), test_stage_(test_stage) {}

void Renderer::start(const RenderSettings &s, std::recursive_mutex &imgui_m) {
    imgui_m_ = &imgui_m;
    {
        std::lock_guard<std::mutex> lock(m_);
        wanted_ = s;
        settings_changed_ = true;
    }
    wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer_) timer_ = CreateWaitableTimerW(nullptr, FALSE, nullptr);

    std::string why;
    scaler_ok_ = scaler_.init(presenter_.device(), why);
    if (!scaler_ok_) log(L"native: the scaling could not start ({}): the picture is scaled bilinearly", widen(why));
    if (test_stage_) {
        test_ok_ = test_.init(presenter_.device(), why);
        log(L"native: the test stage is on (GLASIR_NATIVE_TEST_STAGE): {}", test_ok_ ? L"an enhancer that marks the picture" : widen(why));
    }
    stage_timer_ok_ = stage_timer_.init(presenter_.device(), presenter_.direct_queue());
    scaler_.on_sdk_start([this] { keep_device(); });
    island_.on_sdk_start([this] { keep_device(); });
    framegen_.on_sdk_start([this] { keep_device(); });
    stop_ = false;
    thread_ = std::thread([this] { run(); });
}

void Renderer::stop() {
    if (!thread_.joinable()) return;
    stop_ = true;
    wake();
    thread_.join();
    // The fixed order of the end (seams.h): the GPU done with everything,
    // then each stage lets go of what it made, devices and runtimes too,
    // while the presenter's device and queues are alive.
    if (presenter_.drawn()) presenter_.present();
    presenter_.flush();
    capture_.shutdown();
    framegen_.shutdown();
    dlss5_.shutdown();
    test_.shutdown();
    island_.shutdown();
    scaler_.shutdown();
    stage_timer_.release();
    presenter_.flush();
    if (wake_) CloseHandle(wake_);
    if (timer_) CloseHandle(timer_);
    wake_ = timer_ = nullptr;
}

void Renderer::update(const RenderSettings &s) {
    {
        std::lock_guard<std::mutex> lock(m_);
        wanted_ = s;
        settings_changed_ = true;
    }
    wake();
}

void Renderer::resize(UINT w, UINT h) {
    {
        std::lock_guard<std::mutex> lock(m_);
        resize_w_ = w;
        resize_h_ = h;
        resize_asked_ = true;
    }
    wake();
}

bool Renderer::take_screenshot(Readback &out, std::string &error) {
    std::lock_guard<std::mutex> lock(m_);
    if (!shot_done_) return false;
    shot_done_ = false;
    error = shot_error_;
    shot_error_.clear();
    if (shot_) out = std::move(*shot_);
    shot_.reset();
    return true;
}

void Renderer::capture_frames(const std::wstring &captures_dir) {
    {
        std::lock_guard<std::mutex> lock(m_);
        capture_dir_ = captures_dir;
    }
    capture_asked_ = true;
    wake();
}

RenderStatus Renderer::status() {
    std::lock_guard<std::mutex> lock(m_);
    return status_;
}

// ---------------------------------------------------------------- the render thread

RECT Renderer::picture_rect() const {
    return fit_picture(presenter_.width(), presenter_.height(), layout_.width, layout_.height);
}

// NVIDIA's Video Effects SDK is about to start NGX (NVIDIA SR, NVIDIA Video
// Frame Generation), which DLSS 5 shares: the presenter's device is held to
// the end of the process (never given back), as the add-on's KeptDevices.
// GLASIR_KEEP_DEVICE=0 leaves it out (to test whether it is still needed).
void Renderer::keep_device() {
    if (kept_) return;
    kept_ = true;
    wchar_t v[4] = {};
    if (GetEnvironmentVariableW(L"GLASIR_KEEP_DEVICE", v, 4) && v[0] == L'0') {
        log(L"native: NVIDIA's SDK starts; the presenter's device is not held (GLASIR_KEEP_DEVICE=0)");
        return;
    }
    presenter_.device()->AddRef();
    presenter_.device()->AddRef();
    log(L"native: NVIDIA's SDK starts; the presenter's Direct3D 12 device is held to the end (NGX is shared with DLSS 5)");
}

// NVIDIA Reflex's low latency mode for the presenter's device, as asked.
void Renderer::apply_low_latency(bool first) {
    reflex_ = nv_ok_ && nv_.offered(presenter_.device());
    const int mode = std::clamp(s_.low_latency, 0, 2);
    if (!reflex_) {
        ll_active_ = false;
        if (mode > 0) log(L"native: NVIDIA Reflex is not offered here (it needs an NVIDIA GPU and driver)");
        return;
    }
    if (first && mode == 0) return;  // the driver's own default
    const int status = nv_.set_mode(presenter_.device(), mode > 0, mode == 2);
    if (status != 0)
        log(L"native: NVIDIA Reflex: the driver did not take low latency mode {} (NVAPI status {})",
            widen(low_latency_word(mode)), status);
    else
        log(L"native: NVIDIA Reflex: low latency mode {}", mode == 2 ? L"on, with boost" : mode == 1 ? L"on" : L"off");
    ll_active_ = status == 0 && mode > 0;
    ll_stage_ = 0;
}

void Renderer::apply_settings(double now) {
    RenderSettings w;
    bool changed = false, resized = false;
    UINT rw = 0, rh = 0;
    {
        std::lock_guard<std::mutex> lock(m_);
        if (!settings_changed_ && !resize_asked_) return;
        changed = settings_changed_;
        resized = resize_asked_;
        settings_changed_ = resize_asked_ = false;
        if (changed) w = wanted_;
        rw = resize_w_;
        rh = resize_h_;
    }
    // A window resize keeps capture-sized DLAA and DLSS 5 history.
    auto release_stages = [&](bool keep_enhancer) {
        // Everything made for the old sizes or encoding goes; the GPU first lets go of it.
        if (presenter_.drawn()) presenter_.present();
        presenter_.flush();
        if (keep_enhancer && s_.antialiasing == AntiAliasing::Dlaa) scaler_.release_scaling();
        else scaler_.release();
        island_.release();
        test_.release();
        if (!keep_enhancer) dlss5_.release();
        framegen_.release();
        governor_.forget_stage_time();
        schedule_.active = false;
        picture_ = FrameDesc{};  // made again from the frame (rerun_), never drawn from what went
        rerun_ = true;
    };
    if (resized && rw > 0 && rh > 0) {
        const RECT before = picture_rect();
        presenter_.resize(rw, rh);
        overlay_drawn_ = ~0ull;  // the overlay is drawn again at the new size
        const RECT after = picture_rect();
        if (after.right - after.left != before.right - before.left ||
            after.bottom - after.top != before.bottom - before.top)
            release_stages(true);
        redraw_ = true;
    }
    if (!changed) return;
    const RenderSettings old = s_;
    const bool first = output_check_ == ~0ull;
    s_ = std::move(w);
    if (first) redraw_ = true;
    if (!first && old.chroma != s_.chroma) {
        log(L"native: chroma {}", chroma_name<wchar_t>(s_.chroma));
        rerun_ = true;
        forget_all();
    }
    // A new overlay frame: drawn with the next frame of the video (run()).
    if (s_.overlay_generation != old.overlay_generation) overlay_dirty_ = true;
    // RTX Video HDR switched counts as SDR <-> HDR: the stages after it see the other encoding.
    const bool encoding = first || s_.source_hdr != old.source_hdr || s_.full_range != old.full_range ||
                          s_.island.rtx_hdr != old.island.rtx_hdr;
    const bool wish_hdr = s_.source_hdr || s_.island.rtx_hdr;
    if (encoding || s_.output_check != output_check_ || s_.peak_nits != old.peak_nits) {
        const bool was = presenter_.output_hdr();
        const bool out = presenter_.set_output(wish_hdr, s_.peak_nits);
        if (first || out != was || wish_hdr != (old.source_hdr || old.island.rtx_hdr))
            log(L"native: swap chain {} ({}){}", out ? L"HDR10" : L"SDR", presenter_.color_space_name(),
                wish_hdr && !out ? L": HDR is tone-mapped, Windows HDR is off on this display" : L"");
        output_check_ = s_.output_check;
        redraw_ = true;
    }
    if (encoding && !first) release_stages(false);  // SDR <-> HDR: the stages start again in the new encoding
    const bool island_wanted = s_.island.mode != IslandMode::None || s_.island.rtx_hdr;
    if (island_wanted && !island_tried_) {
        // A Direct3D 11 device of its own: made when first asked for; once.
        island_tried_ = true;
        std::string why;
        island_ok_ = island_.init(presenter_.device(), why);
        if (!island_ok_) log(L"native: NVIDIA's scaling and RTX Video HDR cannot run here ({})", widen(why));
    }
    // RTX Video HDR only where the swap chain is HDR10: with Windows HDR off
    // its HDR would only be tone-mapped back down.
    IslandConfig island = s_.island;
    island.rtx_hdr = island.rtx_hdr && presenter_.output_hdr();
    if (island.rtx_hdr != island_.config().rtx_hdr && !first && s_.island == old.island) {
        island_.configure(island);  // Windows HDR switched: the same settings, another swap chain
        rerun_ = true;
        log(L"native: RTX Video HDR {}", island.rtx_hdr ? L"on again (Windows HDR is on)" : L"skipped: Windows HDR is off");
    }
    if (first || !(s_.island == old.island)) {
        island_.configure(island);
        rerun_ = true;
        if (!first && !(s_.island.mode == old.island.mode && s_.island.target_lines == old.island.target_lines &&
                        s_.island.rtx_hdr == old.island.rtx_hdr))
            forget_all();  // the quality alone keeps the pictures' history
        if (!first)
            log(L"native: NVIDIA's scaling {}{}, RTX Video HDR {}",
                s_.island.mode == IslandMode::Vsr ? L"RTX VSR" : s_.island.mode == IslandMode::Sr ? L"NVIDIA SR" : L"off",
                s_.island.mode == IslandMode::Sr
                    ? std::format(L" (quality {})", widen(scaling_quality_word(s_.island.sr_level)))
                    : std::wstring(),
                !s_.island.rtx_hdr ? L"off" : island.rtx_hdr ? L"asked for" : L"skipped (Windows HDR is off)");
    }
    if (first || s_.low_latency != old.low_latency) apply_low_latency(first);
    if (s_.dlss5 && !dlss5_tried_) {
        // Loaded when first switched on (the runtime is large); once.
        dlss5_tried_ = true;
        std::string why;
        if (!dlss5_.init(presenter_.device(), why)) log(L"native: DLSS 5 cannot run here ({})", widen(why));
    }
    if (first || !(s_.dlss5_tuning == old.dlss5_tuning)) {
        // From the next evaluate; another preset or resolution scale makes the features again.
        dlss5_.set_tuning(s_.dlss5_tuning);
        if (!first) {
            tuning_pending_ = true;
            const Dlss5Tuning &t = s_.dlss5_tuning, &o = old.dlss5_tuning;
            // Another model, size or number of passes costs the GPU another time: measured again.
            const bool work = t.preset != o.preset || t.scale != o.scale || t.passes != o.passes;
            if (work) governor_.forget_stage_time();
            // A switch or a choice is logged at once; a slider once it has rested (periodic), not
            // on every step of a drag.
            if (work || t.style != o.style || t.character_mask != o.character_mask ||
                t.skin_independent != o.skin_independent || t.ui_correction != o.ui_correction) {
                log_tuning();
            } else {
                tuning_log_due_ = now + kTuningLogRest;
            }
        }
    }
    if (first || s_.dlss5 != old.dlss5) {
        dlss5_.set_enabled(s_.dlss5);
        if (!first) {  // the engine logs DLSS 5's state as it changes
            rerun_ = true;
            forget_all();
        }
    }
    if (first || !(s_.scaler == old.scaler) || s_.enhance_first != old.enhance_first ||
        s_.antialiasing != old.antialiasing) {
        scaler_.retire_unused_aa(presenter_, s_.antialiasing);
        scaler_.configure(s_.scaler);
        rerun_ = true;
        forget_all();
        if (!first)
            log(L"native: AA {}, scaling {}, Supersample {}, Sharpen {} ({}); order {}",
                aa_name<wchar_t>(s_.antialiasing), widen(scaler_.name()),
                s_.scaler.target_lines > 0 ? std::to_wstring(s_.scaler.target_lines) : std::wstring(L"off"),
                s_.scaler.sharpen, widen(sharpen_method_word(int(s_.scaler.sharpen_method))),
                widen(stage_order_name(s_.enhance_first)));
    }
    if (s_.framegen && !fg_tried_) {
        fg_tried_ = true;
        std::string why;
        fg_ok_ = framegen_.init(presenter_.device(), why);
        if (!fg_ok_) log(L"native: frame generation cannot run here ({})", widen(why));
    }
    if (s_.framegen != old.framegen || first) {
        schedule_.active = false;
        governor_.reset();
        if (!first) log(L"native: frame generation {}", s_.framegen ? L"on" : L"off");
    }
    framegen_.set_enabled(s_.framegen && fg_ok_);
    if (first || s_.framegen_nvidia != old.framegen_nvidia) {
        framegen_.set_nvidia(s_.framegen_nvidia);
        governor_.reset();
        if (!first)
            log(L"native: frame generation made by {}", s_.framegen_nvidia ? L"NVIDIA Video Frame Generation" : L"Glasir");
    }
    if (first || s_.nvidia_quality != old.nvidia_quality) {
        framegen_.set_vfg_quality(s_.nvidia_quality);
        if (!first) log(L"native: NVIDIA Video Frame Generation quality {}", widen(nvidia_quality_word(s_.nvidia_quality)));
    }
    if (s_.multiplier != old.multiplier) governor_.reset();
    framegen_.set_multiplier(s_.multiplier);
    if (first || s_.framegen_fast != old.framegen_fast) framegen_.set_fast(s_.framegen_fast);
}

void Renderer::log_tuning() {
    tuning_log_due_ = 0;
    const Dlss5Tuning &t = s_.dlss5_tuning;
    log(L"native: DLSS 5 strength {:.2f}, preset {}, style {}, local tone {:.2f}, structure {:.2f}, skin {:.2f}"
        L"{}{}, colour {:.2f}, stability {:.2f}, UI correction {}, {} pass(es), {} %, HDR white {}",
        t.intensity, t.preset, t.style, t.local_tone, t.structure, t.skin, t.character_mask ? L", character mask" : L"",
        t.skin_independent ? L"" : L" (follows structure)", t.color, t.stability, t.ui_correction ? L"on" : L"off", t.passes, t.scale,
        t.white_nits > 0 ? std::format(L"{} nits", std::lround(t.white_nits)) : std::wstring(L"auto"));
}

void Renderer::periodic(double now) {
    if (tuning_log_due_ > 0 && now >= tuning_log_due_) log_tuning();  // a slider has rested
    if (now - last_periodic_ >= 0.5) {
        last_periodic_ = now;
        if (nv_ok_) {
            NvLowLatency::Status st;
            const bool known = nv_.status(presenter_.device(), st);
            const int g = known ? (st.vrr ? 1 : 0) : -1;
            ll_driver_ = known ? (st.low_latency ? 1 : 0) : -1;
            if (g != gsync_ && g >= 0) log(L"native: G-SYNC {} for the window", g ? L"on" : L"off");
            gsync_ = g;
        }
        presenter_.set_vrr(gsync_ == 1);
    }
    if (now - last_refresh_ >= 2.0) {
        last_refresh_ = now;
        refresh_hz_ = presenter_.refresh_hz();
    }
    // F9's frames: armed here, on the thread that draws them; a still
    // picture is drawn again to be the one frame.
    if (capture_asked_.exchange(false)) {
        std::wstring dir;
        {
            std::lock_guard<std::mutex> lock(m_);
            dir = capture_dir_;
        }
        capture_.arm(dir, now);
    }
    if (capture_.tick(now) && picture_) redraw_ = true;
    double g = 0;
    while (framegen_.take_gen_time(g)) governor_.add_gen_time(g);
    take_times();
    Readback rb;
    if (presenter_.take_readback(rb)) {
        std::lock_guard<std::mutex> lock(m_);
        shot_ = std::move(rb);
        shot_error_.clear();
        shot_done_ = true;
        screenshot_pending_ = false;
    } else if (screenshot_pending_ && !presenter_.readback_busy()) {
        // Recorded, never run (a list that could not be closed).
        std::lock_guard<std::mutex> lock(m_);
        shot_error_ = "the picture could not be read back";
        shot_done_ = true;
        screenshot_pending_ = false;
    }
    if (now - fps_since_ >= 1.0) {
        if (fps_since_ > 0) {
            real_fps_ = fps_new_ / (now - fps_since_);
            shown_fps_ = (presenter_.presented() - shown_before_) / (now - fps_since_);
        }
        fps_new_ = 0;
        shown_before_ = presenter_.presented();
        fps_since_ = now;
    }
}

void Renderer::publish(double now) {
    if (now - last_publish_ < 0.05) return;
    last_publish_ = now;
    RenderStatus st;
    st.new_frames = frame_index_;
    st.keepalives = keepalives_;
    st.presented = presenter_.presented();
    st.generated = generated_;
    st.stage_runs = runs_;
    st.real_fps = real_fps_;
    st.shown_fps = shown_fps_;
    st.output_hdr = presenter_.output_hdr();
    st.colorspace = narrow(presenter_.color_space_name());
    st.swap_chains = presenter_.swap_chains_created();
    st.width = presenter_.width();
    st.height = presenter_.height();
    st.picture = picture_rect();
    st.gsync = gsync_;
    st.tearing_now = presenter_.presents_tearing();
    st.refresh_hz = refresh_hz_;
    st.aa_failed = aa_failed_;
    st.upscaler = scaler_ok_ ? scaler_.name() : "bilinear";
    st.scaling_way = island_way_;
    if (!scaler_.way().empty()) st.scaling_way += (st.scaling_way.empty() ? "" : ", ") + scaler_.way();
    st.vsr_ok = island_ok_ && island_.processor_ok();
    st.sr_ok = island_ok_ && island_.sr_ok();
    st.vsr_why = island_.processor_why();
    st.sr_why = island_.sr_why();
    if (!s_.island.rtx_hdr) {
        st.rtx_hdr = "off";
    } else if (!presenter_.output_hdr()) {
        st.rtx_hdr = "unavailable";  // skipped: its HDR would only be tone-mapped back down
        st.rtx_hdr_why = "Windows HDR is off on this display";
    } else if (island_.hdr_ran()) {
        st.rtx_hdr = "on";
    } else if (island_tried_ && !(island_ok_ && island_.processor_ok())) {
        st.rtx_hdr = "unavailable";
        st.rtx_hdr_why = island_.processor_why();
    } else {
        st.rtx_hdr = "off";  // asked for, and nothing to do (the signal is HDR)
    }
    st.vfg_offered = framegen_.vfg_offered();
    st.vfg_mode = framegen_.vfg_mode_now();
    if (!s_.framegen_nvidia || !s_.framegen || !fg_ok_) {
        st.vfg = "off";
    } else if (framegen_.vfg_running()) {
        st.vfg = "on";
    } else if (!framegen_.vfg_why().empty()) {
        st.vfg = "unavailable";
        st.vfg_why = framegen_.vfg_why();
    } else {
        st.vfg = "starting";
    }
    st.reflex = reflex_;
    st.low_latency = s_.low_latency;
    st.low_latency_driver = ll_driver_;
    st.order = stage_order_name(s_.enhance_first);
    if (!s_.dlss5) {
        st.dlss5 = "off";
    } else if (!dlss5_.ok()) {
        st.dlss5 = "unavailable";
        st.dlss5_why = dlss5_.failure();
    } else {
        st.dlss5 = "on";
    }
    st.dlss5_way = dlss5_.input_way();
    st.dlss5_w = dlss5_.width();
    st.dlss5_h = dlss5_.height();
    st.dlss5_evaluates = dlss5_.evaluates();
    st.dlss5_resets = dlss5_.resets();
    st.dlss5_preset_now = dlss5_.preset_now();
    st.dlss5_out_w = dlss5_.out_width();
    st.dlss5_out_h = dlss5_.out_height();
    st.dlss5_passes_now = dlss5_.passes_now();
    st.dlss5_white_now = dlss5_.white_now();
    st.dlss5_key_nits = dlss5_.key_now();
    st.dlss5_history = dlss5_history_;
    st.dlss5_ms = medians_.dlss5;
    st.dlss5_motion_ms = medians_.motion;
    st.dlss5_evaluate_ms = medians_.evaluate;
    st.dlss5_resolve_ms = medians_.resolve;
    // NVIDIA's licences: no timings of its software in what is reported.
    const bool nvidia = island_.nvidia_ran();
    st.upscale_ms = nvidia ? -1 : medians_.upscale;
    st.stages_ms = nvidia ? -1 : medians_.stages;
    if (!s_.framegen) {
        st.framegen = "off";
    } else if (!fg_ok_) {
        st.framegen = "unavailable";
        st.framegen_why = framegen_.failure();
    } else {
        using Why = FrameGenGovernor::Why;
        st.framegen = m_now_ > 1 ? "on" : why_ == Why::None ? "on" : "paused";
        st.framegen_now = m_now_;
        switch (why_) {
        case Why::Rate: st.framegen_why = "waiting for the source's frame rate"; break;
        case Why::Display:
            st.framegen_why = std::format("the display shows at most {:.0f} frames a second", refresh_hz_);
            break;
        case Why::Gpu: st.framegen_why = "the GPU cannot keep up"; break;
        case Why::None: break;
        }
    }
    st.test_runs = test_.runs();
    st.test_w = test_.input_width();
    st.test_h = test_.input_height();
    st.dropped_uploads = presenter_.dropped_uploads();
    if (present_times_.size() >= 3 && now - present_times_.back() < 0.5) {
        const size_t n = present_times_.size() - 1;
        double sum = 0, sq = 0, longest = 0;
        for (size_t i = 0; i < n; ++i) {
            const double d = (present_times_[i + 1] - present_times_[i]) * 1000.0;
            sum += d;
            sq += d * d;
            longest = std::max(longest, d);
        }
        st.interval_mean = sum / double(n);
        st.interval_sd = std::sqrt(std::max(0.0, sq / double(n) - st.interval_mean * st.interval_mean));
        st.interval_max = longest;
    }
    st.device_lost = device_lost_;
    st.present_error = present_error_;
    std::lock_guard<std::mutex> lock(m_);
    status_ = std::move(st);
}

// The pictures seen so far no longer lead to the next: every temporal stage starts again.
void Renderer::forget_all() {
    scaler_.forget();
    dlss5_.forget();
    test_.forget();
    framegen_.forget();
    governor_.forget_stage_time();
}

namespace {
double median_of(std::vector<double> &v) {
    if (v.empty()) return 0;
    std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
    return v[v.size() / 2];
}
}  // namespace

// The GPU times measured (each once): the stages' into frame generation's
// schedule, and medians over a second for the menu, the HUD and IPC.
void Renderer::take_times() {
    std::array<double, 3> s{};
    UINT used = 0;
    while (stage_timer_.take(presenter_, s, used)) {
        if (used < 3) continue;
        const double first = s[1], second = s[2] - s[1];
        const double up = s_.enhance_first ? second : first;
        const double en = s_.enhance_first ? first : second;
        governor_.add_stage_time(s[2]);
        upscale_ms_.push_back(up * 1000);
        enhance_ms_.push_back(en * 1000);
        stages_ms_.push_back(s[2] * 1000);
    }
    float mx = 0, my = 0;
    if (dlss5_.take_motion(presenter_, mx, my))
        log(L"native: DLSS 5 motion vectors: median ({:.2f}, {:.2f}) px (to the frame before)", mx, my);
    Dlss5Stage::Times t;
    while (dlss5_.take_times(presenter_, t)) {
        dlss5_total_ms_.push_back(t.total);
        dlss5_motion_ms_.push_back(t.motion);
        dlss5_eval_ms_.push_back(t.evaluate);
        dlss5_resolve_ms_.push_back(t.decode);
    }
    const double now = now_seconds();
    if (now - last_times_ < 1.0) return;
    last_times_ = now;
    medians_.upscale = median_of(upscale_ms_);
    medians_.stages = median_of(stages_ms_);
    medians_.dlss5 = median_of(dlss5_total_ms_);
    medians_.motion = median_of(dlss5_motion_ms_);
    medians_.evaluate = median_of(dlss5_eval_ms_);
    medians_.resolve = median_of(dlss5_resolve_ms_);
    // The menu's graph: a second's median, or 0 where DLSS 5 did not run.
    dlss5_history_.push_back(dlss5_total_ms_.empty() ? 0.0f : float(medians_.dlss5));
    if (dlss5_history_.size() > 30) dlss5_history_.erase(dlss5_history_.begin());
    if (dlss5_.active() && dlss5_.evaluates() >= dlss5_logged_ + 600) {
        dlss5_logged_ = dlss5_.evaluates();
        // The stages' time includes NVIDIA's scaling where it runs: left out then (NVIDIA's licences).
        log(L"native: DLSS 5: {} frames at {}x{} ({}, {} pass(es)); GPU per frame {:.2f} ms (input and motion vectors "
            L"{:.2f}, evaluate {:.2f}){}",
            dlss5_.evaluates(), dlss5_.width(), dlss5_.height(), widen(dlss5_.input_way()), dlss5_.passes_now(),
            medians_.dlss5,
            medians_.motion, medians_.evaluate,
            island_.nvidia_ran() ? std::wstring() : std::format(L"; stages {:.2f} ms", medians_.stages));
    }
    for (auto *v : {&upscale_ms_, &enhance_ms_, &stages_ms_, &dlss5_total_ms_, &dlss5_motion_ms_, &dlss5_eval_ms_,
                    &dlss5_resolve_ms_})
        v->clear();
}

// Converts the newest upload and runs the stages in their order; keeps the result.
bool Renderer::process(Presenter::Upload &upload) {
    const FrameDesc source = presenter_.convert({s_.source_hdr, s_.full_range, s_.chroma}, upload);
    if (!source) return false;
    const bool fresh = upload.taken && upload.is_new_frame;
    const double captured = upload.stamp ? qpc_seconds(upload.stamp) : now_seconds();
    // Whether this frame follows the one the stages saw before, known before
    // any of them runs (seams.h, "Time", stage_follows).
    if (fresh) {
        ++frame_index_;
        ++fps_new_;
        follows_ = meter_.push(captured);
    } else if (upload.taken) {
        ++keepalives_;
    }
    const RECT rect = picture_rect();
    StageFrame f;
    f.gpu = &presenter_;
    f.input = source;
    f.out_width = UINT(rect.right - rect.left);
    f.out_height = UINT(rect.bottom - rect.top);
    f.frame = frame_index_;
    f.is_new_frame = fresh;
    f.follows = stage_follows(upload.taken, upload.is_new_frame, follows_);
    f.enhancer_follows = enhancer_follows(upload.taken);
    f.capture_time = captured;
    const bool timed = stage_timer_ok_ && stage_timer_.begin(presenter_);
    if (timed) stage_timer_.stamp(presenter_.list(), 0);
    UINT index = 0;
    island_way_.clear();
    for (const StageKind kind : stage_order(s_.enhance_first)) {
        if (kind == StageKind::Upscale) {
            // AA runs at input resolution, before either scaler and also at 1:1.
            bool failed = false;
            if (s_.antialiasing != AntiAliasing::Off) {
                const auto original = f.input.resource;
                if (scaler_ok_) f.input = scaler_.antialias(f, s_.antialiasing);
                failed = f.input.resource == original;
                if (failed && !aa_failed_)
                    log(L"native: {} unavailable, showing unfiltered frames", aa_name<wchar_t>(s_.antialiasing));
            }
            aa_failed_ = failed;
            // NVIDIA's scaling first; then the D3D12 scaler: from what it made down to the rectangle
            // (Lanczos) and Sharpen, or, where it did not scale, as FSR 1 (the fallback).
            bool scaled = false;
            if (island_ok_ && island_.active()) {
                f.input = island_.record(f);
                scaled = island_.scaled();
                island_way_ = island_.way();
            } else {
                island_.idle();  // NVIDIA's scaling left: its timings come back once it is quiet
            }
            scaler_.configure(scaled ? ScalerConfig{ScaleMode::Lanczos, 0, s_.scaler.sharpen, s_.scaler.sharpen_method}
                                     : s_.scaler);
            if (scaler_ok_ && scaler_.active()) f.input = scaler_.record(f);
        } else {
            IStage *stage = enhancer();
            if (stage->active()) {
                f.input = stage->record(f);
                // Tuning can rewrite the same texture on a still frame. Only
                // DLAA downstream of the enhancer needs a new result here.
                if (!fresh && tuning_pending_ && s_.enhance_first && s_.antialiasing == AntiAliasing::Dlaa)
                    scaler_.forget();
            }
        }
        if (timed) stage_timer_.stamp(presenter_.list(), ++index);
    }
    if (timed) stage_timer_.end(presenter_);
    // Frame generation keeps new pictures; a picture made again for a
    // setting starts its pairs again; a keepalive is not one of them.
    if (framegen_.active()) {
        if (!upload.taken) framegen_.forget();
        if (fresh || !upload.taken) framegen_.record(f);
    }
    ++runs_;
    picture_ = f.input;
    tuning_pending_ = false;
    return true;
}

double Renderer::idle_after() const { return std::clamp(meter_.interval() * 1.5, 0.045, 0.1); }

bool Renderer::draw(const FrameDesc &picture, bool video, FrameCapture::Role role, int index, int m) {
    if (s_.overlay && s_.overlay_generation != overlay_drawn_) {
        presenter_.render_overlay(s_.overlay->data(0), s_.overlay->data(1), *imgui_m_);
        overlay_drawn_ = s_.overlay_generation;
    }
    overlay_dirty_ = false;  // every frame drawn carries the newest overlay
    drawn_video_ = video;
    presenter_.wait_swap_chain(100);
    if (ll_active_) {
        // NVIDIA Reflex: this present's frame starts here, as far as the driver is told.
        ++ll_frame_;
        nv_.mark(presenter_.device(), NvLowLatency::SimulationStart, ll_frame_);
        nv_.mark(presenter_.device(), NvLowLatency::SimulationEnd, ll_frame_);
        nv_.mark(presenter_.device(), NvLowLatency::RenderSubmitStart, ll_frame_);
        ll_stage_ = 1;
    }
    Presenter::Draw d;
    d.picture = picture;
    d.rect = picture_rect();
    d.paper_white = s_.paper_white;
    d.overlay = s_.overlay && s_.overlay->data(0);
    d.hud = s_.overlay && s_.overlay->data(1);
    if (d.hud) d.hud_rect = s_.overlay->hud_rect;
    if (screenshot_asked_.exchange(false)) {
        if (picture && !presenter_.readback_busy()) {
            d.screenshot = true;
            screenshot_pending_ = true;
        } else {
            std::lock_guard<std::mutex> lock(m_);
            shot_error_ = picture ? "still saving the last one" : "nothing is shown yet";
            shot_done_ = true;
        }
    }
    if (capture_.active() && picture) {
        const UINT w = UINT(d.rect.right - d.rect.left), h = UINT(d.rect.bottom - d.rect.top);
        d.capture = capture_.want(presenter_.device(), role, index, m, w, h, presenter_.output_hdr(), d.capture_pitch);
    }
    redraw_ = false;
    const bool ok = presenter_.draw(d);
    if (d.capture) capture_.drawn(ok, presenter_.fence(), presenter_.submitted());
    return ok;
}

void Renderer::present_now() {
    if (ll_active_ && ll_stage_ == 1) {
        nv_.mark(presenter_.device(), NvLowLatency::RenderSubmitEnd, ll_frame_);
        nv_.mark(presenter_.device(), NvLowLatency::PresentStart, ll_frame_);
        ll_stage_ = 2;
    }
    const HRESULT hr = presenter_.present();
    if (ll_active_ && ll_stage_ == 2) nv_.mark(presenter_.device(), NvLowLatency::PresentEnd, ll_frame_);
    ll_stage_ = 0;
    // The driver's wait after the last present of a new frame (not between its frames in between).
    if (ll_active_ && SUCCEEDED(hr) && !schedule_.active) nv_.sleep(presenter_.device());
    if (SUCCEEDED(hr)) {
        const double now = now_seconds();
        if (drawn_video_) last_video_present_ = now;
        present_times_.push_back(now);
        const auto old = std::find_if(present_times_.begin(), present_times_.end(), [&](double t) { return t >= now - 1.0; });
        present_times_.erase(present_times_.begin(), old);
        return;
    }
    const std::string text = narrow(hresult_text(hr));
    if (text != present_error_) log(L"native: present failed ({})", widen(text));
    present_error_ = text;
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
        log(L"native: the GPU was lost (removed {}): closing", hresult_text(presenter_.device()->GetDeviceRemovedReason()));
        device_lost_ = true;
    }
}

void Renderer::start_schedule(double now, double interval, int m) {
    // The stages and the frames in between need the GPU's time before the
    // first can go out: the real frame keeps its place one step after the
    // last of them.
    schedule_.active = true;
    schedule_.start = schedule_start(now, governor_.stage_time(), governor_.gen_time());
    schedule_.interval = interval;
    schedule_.m = m;
    schedule_.next = 0;
}

bool Renderer::prepare_next(double now) {
    const int k = schedule_.next++;
    if (schedule_.next >= schedule_.m) schedule_.active = false;
    const double due = sub_frame_time(schedule_.start, schedule_.interval, schedule_.m, k);
    if (k < schedule_.m - 1) {
        FrameDesc between;
        if (!framegen_.generate(presenter_, sub_frame_phase(k, schedule_.m), k + 1, schedule_.m, between)) {
            schedule_.active = false;
            prepared_due_ = now;
            return draw(picture_, true, FrameCapture::Role::Real);
        }
        ++generated_;
        prepared_due_ = k == 0 ? now : due;  // the first goes out at once: it is on screen once the GPU has made it
        return draw(between, true, FrameCapture::Role::Between, k + 1, schedule_.m);
    }
    prepared_due_ = due;
    return draw(picture_, true, FrameCapture::Role::Real);
}

// Waits until t (seconds; the timer, then a short spin), or until a new frame
// or a word from the window's thread. idle: no time to wait for (100 ms at most).
void Renderer::wait_until(double t, bool idle) {
    HANDLE handles[3] = {presenter_.frame_event(), wake_, timer_};
    if (idle) {
        WaitForMultipleObjects(2, handles, FALSE, 100);
        return;
    }
    double left = t - now_seconds();
    if (left > 0.0015) {
        LARGE_INTEGER due;
        due.QuadPart = -LONGLONG((left - 0.001) * 1e7);  // relative, 100 ns units
        SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE);
        const DWORD w = WaitForMultipleObjects(3, handles, FALSE, DWORD(left * 1000) + 5);
        if (w == WAIT_OBJECT_0 || w == WAIT_OBJECT_0 + 1) {
            CancelWaitableTimer(timer_);
            if (w == WAIT_OBJECT_0) SetEvent(handles[0]);  // seen again at the top of the loop
            return;
        }
    }
    while (now_seconds() < t) YieldProcessor();
}

void Renderer::run() {
    SetThreadDescription(GetCurrentThread(), L"Glasir render");
    DWORD task = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Games", &task);
    nv_ok_ = nv_.load();
    while (!stop_) {
        double now = now_seconds();
        apply_settings(now);
        periodic(now);
        publish(now);
        if (device_lost_) {
            WaitForSingleObject(wake_, 100);
            continue;
        }

        // A keepalive (dedup's repeat of a still picture) is the picture
        // already kept: nothing runs again, nothing is drawn for it.
        Presenter::Upload skipped;
        if (!rerun_ && picture_ && presenter_.skip_keepalive(skipped)) ++keepalives_;

        // A drawn frame goes out at its time; a new frame from the source
        // ends a schedule early (the frame drawn goes out now).
        const bool pending = presenter_.frame_pending();
        if (presenter_.drawn()) {
            if (pending || rerun_) {
                schedule_.active = false;
                present_now();
            } else if (now >= prepared_due_ - 0.0002) {
                present_now();
            } else {
                wait_until(prepared_due_, false);
                continue;
            }
            now = now_seconds();
        }

        // DLSS 5's tuning changed over a still picture: made again with it
        // (a moving one has it from its next frame).
        if (tuning_pending_ && !pending && !rerun_) {
            if (!dlss5_.active() || !picture_) tuning_pending_ = false;
            else if (video_idle(now)) rerun_ = true;
        }
        if (pending || rerun_) {
            rerun_ = false;
            schedule_.active = false;
            Presenter::Upload upload;
            if (process(upload)) {
                const bool fresh = upload.taken && upload.is_new_frame;
                int m = 1;
                const bool follows = fresh && follows_;
                if (fresh) {
                    if (framegen_.active()) {
                        // NVIDIA's quality auto with a smaller model to take: that first, not fewer frames.
                        const bool lighter = framegen_.vfg_lighter();
                        bool gpu_short = false;
                        m = governor_.choose(framegen_.multiplier(), meter_.interval(), refresh_hz_, now, why_, lighter,
                                             &gpu_short);
                        const bool strained = gpu_short && (lighter || why_ == FrameGenGovernor::Why::Gpu);
                        // nvidia_quality = auto: how the pair before went (fg_vfg_auto.h).
                        framegen_.vfg_frame(now, follows ? meter_.interval() : 0, m, strained, dlss5_.active());
                        if (framegen_.take_model_changed()) governor_.forget_gen_time();
                        // The lighter model is the answer to the GPU: no reason shown while the rate holds.
                        if (lighter && m == framegen_.multiplier() && why_ == FrameGenGovernor::Why::Gpu)
                            why_ = FrameGenGovernor::Why::None;
                    }
                    m_now_ = m;
                }
                // The same frame made again for a setting is not the next of F9's frames.
                if (!upload.taken) capture_.cut("a setting made the picture again");
                if (fresh && m > 1 && follows && framegen_.ready()) {
                    start_schedule(now, meter_.interval(), m);
                    prepare_next(now);
                } else {
                    prepared_due_ = now;
                    draw(picture_, true, fresh ? FrameCapture::Role::Real : FrameCapture::Role::Still);
                }
            }
            continue;
        }
        if (schedule_.active) {
            prepare_next(now);
            continue;
        }
        if (redraw_ || screenshot_asked_) {
            prepared_due_ = now;
            draw(picture_, false);
            continue;
        }
        // A new overlay frame alone only while the video is idle: else it goes
        // out with the video's next frame, and adds no present of its own.
        if (overlay_dirty_ || tuning_pending_) {
            if (overlay_dirty_ && video_idle(now)) {
                prepared_due_ = now;
                draw(picture_, false);
                continue;
            }
            wait_until(last_video_present_ + idle_after(), false);
            continue;
        }
        wait_until(0, true);
    }
    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
}

}  // namespace glasir::native
