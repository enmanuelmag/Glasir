// SPDX-License-Identifier: MIT
// The native engine (engine.backend = native, --engine native): Glasir shows
// the capture itself, without mpv or ReShade.
//
// Glasir.exe opens the source and runs the capture thread as for the classic
// engine (capture_loop or raw_loop, dedup, the signal watch); the frames come
// to the native engine through the same FrameSlot they would have gone to
// mpv's standard input from. The engine then owns everything until it ends:
//
// - its window (full screen, borderless over the monitor, or a window) and a
//   Direct3D 12 presenter on it (presenter.h): a flip-model swap chain, the
//   frame uploaded from system memory and converted in HLSL into a picture
//   at the capture's size, drawn into its rectangle with black bars around
//   it. SDR and HDR10 switch while
//   playing, with the signal (video.mode = auto) or the menu, without a new
//   window or swap chain;
// - the card's sound (src/audio/audio_engine.h) in Glasir's own process;
// - the menu (Tab), toasts, the corner HUD (F7), the screenshot (s) and F9's
//   bug report with the five frames before it (frame_capture.h);
// - a small IPC server on Glasir's pipe (ipc_server.h) that speaks enough of
//   mpv's JSON protocol for the tools.
//
// What happens to the picture (seams.h, renderer.h): scaling (Lanczos, FSR 1,
// RCAS, Supersample; scaler_d3d12.h), NVIDIA's scaling (RTX VSR, NVIDIA SR)
// and RTX Video HDR for SDR on a Direct3D 11 island (island_scaler.h), DLSS 5
// (NVIDIA's neural rendering run through NGX by Glasir itself;
// dlss5_stage.h) and frame generation (fg_interp, or NVIDIA Video Frame
// Generation, on a Direct3D 11 island; fg_interp_stage.h), on a render thread
// of its own, with NVIDIA Reflex where the driver has it. Frame generation
// shows 2x by default; 3x and 4x are provided as is, not recommended and
// never the default, as in the classic engine. NVIDIA's parts are optional
// and found at run time: elsewhere the menu says what runs instead.
#pragma once
#include "../common/antialiasing.h"
#include "../common/chroma.h"
#include <windows.h>

#include <atomic>
#include <functional>
#include <optional>
#include <string>

#include "capture.h"

namespace glasir::native {

enum class Picture { Auto = 0, Sdr = 1, Hdr = 2 };
enum class WindowMode { Fullscreen, Borderless, Windowed };
// glasir.ini video.scaling, as Settings has it. The native engine has
// Lanczos (mpv), FSR 1, RTX VSR and NVIDIA SR; ArtCNN and Anime4K (classic
// only) and NVIDIA's where they cannot run fall back to FSR 1.
enum class Scaling { Mpv = 0, Fsr, Vsr, Cnn, Anime4k, Nvidia };

struct Config {
    // The source, as Glasir.exe opened it. slot gets every frame to show;
    // signal (a 10-bit capture only) says whether it is SDR or HDR.
    FrameSlot *slot = nullptr;
    SignalMonitor *signal = nullptr;
    FrameLayout layout;
    double fps = 0;
    std::wstring source_name;
    std::atomic<HRESULT> *capture_status = nullptr;  // the capture thread's: S_OK while it runs

    // glasir.ini (what the menu and the keys change is kept there), and what it says.
    std::wstring settings_path;
    Picture picture = Picture::Auto;
    bool start_hdr = false;      // what the frames are shown as to start with
    bool live = false;           // a 10-bit capture: SDR and HDR switch while playing
    bool hdr_available = false;  // the card has an HDR mode
    bool sdr_full_range = false;
    int hdr_peak_nits = 1000;
    WindowMode window = WindowMode::Borderless;
    bool hud = false;
    // [display] (src/app/display.h): the screen the window opens on (its GDI
    // name, \\.\DISPLAY2; empty: the primary), and the GPU everything runs
    // on: the one the settings named, else the screen's as display.cpp found
    // it, so the log and DLSS 5's choice name the GPU that draws (gpu_set
    // false: none known, the presenter finds the screen's).
    std::wstring monitor;
    bool gpu_set = false;
    LUID gpu{};

    // The picture's stages (glasir.ini [video] and [framegen]).
    Scaling scaling = Scaling::Mpv;
    int scale_to = 0;              // Supersample's height, 0 = the screen
    int sharpen = 0;               // 0 off .. 3 high
    Chroma chroma = Chroma::Hybrid;
    AntiAliasing antialiasing = AntiAliasing::Off;
    int smaa_quality = 2;  // Low, Medium, High (default), Ultra
    int sharpen_method = 0;        // [video] sharpen_method: 0 rcas, 1 nis, 2 adaptive, 3 luma, 4 finesharp
    int scaling_quality = 1;       // NVIDIA SR's: 0 low, 1 medium, 2 high, 3 ultra
    bool rtx_hdr = false;          // [video] rtx_hdr: Picture = HDR shows an SDR signal through RTX Video HDR
    int low_latency = 0;           // [video] low_latency: NVIDIA Reflex 0 off, 1 on, 2 boost
    bool enhance_first = false;    // [video] enhance_before_upscale: DLSS 5 before the scaling
    bool dlss5 = false;            // [dlss5] enabled (auto: an RTX 30, 40 or 50 series GPU)
    int dlss5_intensity = 100;     // [dlss5] intensity, 0-100 %
    int dlss5_preset = 0;          // [dlss5] preset: 0 default, 1 the other model
    int dlss5_style = 0;           // [dlss5] style: 0 default, 1 natural, 2 cinematic
    int dlss5_local_tone = 100, dlss5_structure = 100, dlss5_skin = 45, dlss5_color = 100;  // hundredths
    bool dlss5_character_mask = false, dlss5_skin_independent = true, dlss5_ui_correction = false;
    int dlss5_passes = 1;          // [dlss5] passes, 1-4
    int dlss5_scale = 100;         // [dlss5] resolution_scale, 50-100 %
    int dlss5_white_nits = 0;      // [dlss5] hdr_white_nits: HDR10, the nits that become the model's white; 0 auto
                                   // (203, lowered in dark scenes)
    int dlss5_stability = 70;      // [dlss5] stability, hundredths: the change's history kept (dark-scene flicker)
    bool framegen = true;
    int multiplier = 2;            // 2, 3 or 4 (3x and 4x: provided as is, not recommended)
    bool framegen_fast = false;
    bool framegen_nvidia = false;  // [framegen] method = nvidia: NVIDIA Video Frame Generation
    int nvidia_quality = 3;        // [framegen] nvidia_quality: 0 low, 1 medium, 2 high, 3 auto
    bool test_stage = false;       // GLASIR_NATIVE_TEST_STAGE=1 (tools/native_smoke.py)

    // Sound: the card's audio input (WASAPI endpoint ID), empty for none.
    std::wstring audio_device;
    bool audio_missing = false;  // the card's input was looked for and not found: say so
    bool audio_min_period = true;
    int volume = 100, boost = 100, audio_delay_ms = 0;
    std::wstring audio_log;  // logs\audio.log

    std::wstring screenshot_dir;
    std::wstring captures_dir;  // F9's frames: <captures_dir>\<date-time>\ (frame_capture.h)
    std::wstring ipc_pipe;  // \\.\pipe\glasir
    HANDLE quit_event = nullptr;  // set by another Glasir starting: close

    // F9: saves a bug report with pictures of the frames in frames (a
    // Captures\<date-time> folder F9 saved first; "" for none, why_none
    // says why) and returns what to say. Runs on a thread of its own.
    std::function<std::wstring(const std::wstring &frames, const std::wstring &why_none)> bug_report;
};

struct Result {
    // What the signal turned out to be while the picture followed it.
    std::optional<bool> found_hdr;
    bool quit_by_other = false;  // another Glasir asked this one to close
    bool restart = false;        // the menu chose a picture an 8-bit capture cannot show: open the card again
    UINT64 presented = 0;        // frames presented
    UINT64 new_frames = 0;       // new frames from the source shown
    UINT64 generated = 0;        // frames in between shown
};

// Plays until quit (q, Esc, the window closed, IPC "quit", another Glasir,
// or the source ending). Returns 0, or 1 after logging why it could not run
// (error: what to tell the user).
int run(const Config &config, Result &result, std::wstring &error);

}  // namespace glasir::native
