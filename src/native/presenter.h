// SPDX-License-Identifier: MIT
// The native engine's Direct3D 12 presenter (the design measured in
// docs/NATIVE-PHASE0.md, B):
//
// - one device, on the GPU the window's monitor is connected to, with two
//   queues: present (direct) and enhance (compute, not used yet), and
//   one fence made with D3D12_FENCE_FLAG_SHARED. It is the stages' Gpu
//   (seams.h): any number of submissions a frame, from a ring of command
//   allocators, with GPU waits on other fences between them;
// - a flip-model swap chain: FLIP_DISCARD, three buffers, R10G10B10A2, the
//   frame latency waitable object with SetMaximumFrameLatency(1), and
//   ALLOW_TEARING with sync interval 0 while the display runs variable
//   refresh (G-SYNC / VRR, as NVIDIA's driver says); sync interval 1
//   otherwise, so that a fixed refresh display never tears;
// - SDR (RGB_FULL_G22_NONE_P709) or HDR10 (RGB_FULL_G2084_NONE_P2020, with
//   HDR10 metadata) on the same swap chain, switched between presents;
// - an upload ring of three persistently mapped buffers: the frame thread
//   copies each new frame from the FrameSlot into a free one, the render
//   thread copies the newest into the capture's textures (the PCIe copy a
//   capture costs) and converts it into the picture (present.hlsl,
//   PSConvert): R10G10B10A2 at the source's size in the source's encoding,
//   made with D3D12_HEAP_FLAG_SHARED. The stages take it from there;
// - draw(): the picture the stages made into the back buffer's rectangle, in
//   the output's encoding (PSPresent: HDR10 tone-mapped on an SDR output),
//   black bars around it, then the overlay; present() shows it, at the time
//   the renderer chooses;
// - the overlay: Dear ImGui (imgui_impl_dx12) drawn into RGBA8 textures
//   once for each new overlay frame, put onto every back buffer in its
//   encoding by src/overlay/composite.hlsl, as the classic engine's menu is;
// - the screenshot: the picture's rectangle copied into a readback buffer
//   before the overlay, read once the GPU is done (never waiting on it).
//
// Threads: write_frame() is the frame thread's; everything else is the
// render thread's, except init(), imgui_init() and shutdown(), which run
// while the render thread is not.
#pragma once
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

#include "../common/chroma.h"
#include "capture.h"
#include "seams.h"

struct ImDrawData;

namespace glasir::native {

using Microsoft::WRL::ComPtr;

// A picture read back for the screenshot: R10G10B10A2, tightly packed.
struct Readback {
    UINT width = 0, height = 0;
    bool hdr = false;  // PQ BT.2020 (else SDR gamma BT.709)
    std::vector<BYTE> pixels;
};

class Presenter final : public Gpu {
public:
    static constexpr UINT kBuffers = 3;
    static constexpr UINT kUploadSlots = 3;
    static constexpr UINT kAllocators = 12;

    Presenter() = default;
    Presenter(const Presenter &) = delete;
    Presenter &operator=(const Presenter &) = delete;
    ~Presenter() override { shutdown(); }

    // Creates the device, the queues, the swap chain for hwnd's client
    // area, and the capture's textures for this layout. The device is on the
    // GPU the window's monitor is connected to, or on gpu ([display] gpu)
    // when given and it has Direct3D 12.
    bool init(HWND hwnd, const FrameLayout &layout, std::wstring &error, const LUID *gpu = nullptr);
    void shutdown();

    // ------------------------------------------------ frame thread
    // Copies a tightly packed frame into a free upload buffer; the render
    // thread takes the newest. False if no buffer came free in time (the
    // frame is dropped). Sets the frame event.
    // is_new_frame: false for a keepalive (dedup's repeat of a still picture);
    // stamp: when the capture thread published it (QPC ticks).
    bool write_frame(const BYTE *data, size_t bytes, bool is_new_frame, LONG64 stamp);
    HANDLE frame_event() const { return frame_event_; }

    // ------------------------------------------------ Gpu (seams.h)
    ID3D12Device *device() override { return device_.Get(); }
    ID3D12GraphicsCommandList *list() override;
    UINT64 submit() override;
    void wait(ID3D12Fence *fence, UINT64 value) override;
    ID3D12CommandQueue *direct_queue() override { return present_queue_.Get(); }
    ID3D12CommandQueue *compute_queue() override { return enhance_queue_.Get(); }
    ID3D12Fence *fence() override { return fence_.Get(); }
    UINT64 next_fence_value() override { return fence_value_ + 1; }
    void flush() override;

    // ------------------------------------------------ render thread
    // The swap chain at the window's new client size (no new swap chain).
    bool resize(UINT width, UINT height);
    UINT width() const { return width_; }
    UINT height() const { return height_; }

    // SDR or HDR10 output. hdr10 is a wish: false if the display cannot show
    // it (Windows HDR off), and then the picture pass tone-maps. Sets the
    // swap chain's colour space every time it is called with force (after
    // a resize), else only when it changes.
    bool set_output(bool hdr10, int peak_nits, bool force = false);
    bool output_hdr() const { return output_hdr_; }
    const wchar_t *color_space_name() const;

    // Whether the display runs variable refresh now (NVIDIA's driver):
    // present() then allows tearing with sync interval 0.
    void set_vrr(bool vrr) { vrr_ = vrr; }
    bool presents_tearing() const { return vrr_ && tearing_; }
    // The window's monitor's refresh rate (Hz; 0 if not known).
    double refresh_hz() const;

    // A new frame from the frame thread waits to be converted.
    bool frame_pending();
    // Converts the newest uploaded frame (if there is one, else the one
    // before) into the picture. An empty FrameDesc before the first frame.
    struct Convert {
        bool source_hdr = false;  // HDR10 frames (else SDR)
        bool full_range = false;  // SDR full range
        Chroma chroma = Chroma::Hybrid;
    };
    struct Upload {
        bool taken = false;         // a frame from the upload ring was taken
        bool is_new_frame = false;  // ... a new picture (else a keepalive)
        LONG64 stamp = 0;           // ... published then (QPC ticks)
    };
    FrameDesc convert(const Convert &c, Upload &upload);
    // Takes the newest upload without converting it if it is a keepalive
    // (the same picture as the one converted last): false if it is not.
    bool skip_keepalive(Upload &upload);
    bool has_picture() const { return planes_written_; }

    // Waits (at most ms) for the swap chain to take another frame.
    bool wait_swap_chain(DWORD ms);
    struct Draw {
        FrameDesc picture;          // what the stages made (empty: black)
        RECT rect{};                // where it goes in the back buffer
        float paper_white = 203.0f; // nits: SDR on HDR10, HDR10 tone-mapped to SDR
        bool overlay = false;       // composite the overlay textures
        bool hud = false;           // ... the HUD's too, in its rectangle
        RECT hud_rect{};
        float hud_paper = 110.0f;
        bool screenshot = false;    // read the picture's rectangle back
        // A readback buffer to copy the picture's rectangle into as drawn,
        // before the overlay (F9's frames, frame_capture.h): R10G10B10A2,
        // rows capture_pitch bytes apart. Done once submitted() is reached.
        ID3D12Resource *capture = nullptr;
        UINT capture_pitch = 0;
    };
    // Records the back buffer and submits it; present() shows it.
    bool draw(const Draw &d);
    bool drawn() const { return drawn_; }
    // The fence value the last submission (draw's) reaches when done.
    UINT64 submitted() const { return fence_value_; }
    HRESULT present();

    // Draws an overlay frame into the overlay textures (menu and toasts in
    // one, the HUD in the other). Holds imgui_m while Dear ImGui's renderer
    // reads its state.
    void render_overlay(ImDrawData *menu, ImDrawData *hud, std::recursive_mutex &imgui_m);

    // A screenshot's pixels, once the GPU has made them (else false).
    bool take_readback(Readback &out);
    bool readback_busy() const { return readback_.Get() != nullptr; }

    // Dear ImGui's renderer on this device (after init, before shutdown).
    bool imgui_init();
    void imgui_shutdown();
    bool imgui_ready() const { return imgui_ready_; }

    // Waits until the GPU has done everything submitted.
    void wait_idle();

    IDXGIAdapter1 *adapter() const { return adapter_.Get(); }
    std::wstring adapter_name() const { return adapter_name_; }
    bool tearing() const { return tearing_; }
    UINT64 presented() const { return presented_; }
    UINT swap_chains_created() const { return swap_chains_created_; }
    UINT64 dropped_uploads() const { return dropped_uploads_.load(); }
    UINT64 submit_failures() const { return submit_failures_; }
    // Errors the debug layer reported (GLASIR_D3D12_DEBUG=1; else 0).
    static UINT64 debug_errors();

private:
    struct UploadSlot {
        ComPtr<ID3D12Resource> buffer;
        BYTE *mapped = nullptr;
        UINT64 fence = 0;      // done with once the fence reaches this
        bool writing = false;  // the frame thread is copying into it
        bool is_new_frame = true;
        LONG64 stamp = 0;
    };
    struct Command {
        ComPtr<ID3D12CommandAllocator> allocator;
        UINT64 fence = 0;
    };

    bool cpu_wait(UINT64 value, DWORD ms);
    bool create_swap_chain(HWND hwnd, std::wstring &error);
    bool create_targets();
    void release_targets();
    bool create_pipelines(std::wstring &error);
    bool create_source(std::wstring &error);
    bool create_ui_textures();
    void record_upload(UINT slot);
    void record_screenshot(const RECT &rect);
    void copy_rect(ID3D12Resource *buffer, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT &fp, const RECT &rect);
    void composite_ui(UINT index, float paper, const RECT *scissor, D3D12_CPU_DESCRIPTOR_HANDLE rtv);
    void barrier(ID3D12Resource *r, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after);
    void bind_heap();

    HWND hwnd_ = nullptr;
    FrameLayout layout_;
    std::wstring adapter_name_;
    ComPtr<IDXGIFactory6> factory_;
    ComPtr<IDXGIAdapter1> adapter_;
    ComPtr<ID3D12Device> device_;
    ComPtr<ID3D12CommandQueue> present_queue_, enhance_queue_;
    ComPtr<ID3D12GraphicsCommandList> list_;
    Command commands_[kAllocators];
    UINT command_next_ = 0;
    bool list_open_ = false;
    UINT64 submit_failures_ = 0;
    ComPtr<ID3D12Fence> fence_;
    UINT64 fence_value_ = 0;
    HANDLE fence_event_ = nullptr;

    ComPtr<IDXGISwapChain4> swap_chain_;
    HANDLE waitable_ = nullptr;
    bool tearing_ = false;  // the system allows it
    bool vrr_ = false;      // ... and the display runs variable refresh now
    UINT width_ = 0, height_ = 0;
    ComPtr<ID3D12Resource> back_[kBuffers];
    ComPtr<ID3D12DescriptorHeap> rtv_heap_;  // back buffers, the two UI textures, the picture
    UINT rtv_size_ = 0;
    bool output_hdr_ = false;
    int peak_nits_ = 1000;
    UINT swap_chains_created_ = 0;
    UINT64 presented_ = 0;
    bool drawn_ = false;
    UINT drawn_index_ = 0;

    // Shader-visible: 0-1 the capture's planes, 2-3 the UI textures, 4.. a
    // ring of views of the pictures drawn, then Dear ImGui's.
    ComPtr<ID3D12DescriptorHeap> srv_heap_;
    UINT srv_size_ = 0;
    UINT picture_view_next_ = 0;
    std::vector<int> imgui_free_;  // free descriptor indices for Dear ImGui
    bool imgui_ready_ = false;
    UINT64 overlay_fences_[3]{};   // Dear ImGui's buffers turn over: the overlay frames before
    UINT overlay_next_ = 0;

    ComPtr<ID3D12RootSignature> picture_rs_, composite_rs_;
    ComPtr<ID3D12PipelineState> convert_pso_, present_pso_, composite_pso_;

    // The capture's textures (planar: Y and CbCr; packed: one), the upload
    // ring, and the picture they are converted into.
    ComPtr<ID3D12Resource> planes_[2];
    UINT plane_count_ = 0;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint_[2]{};
    UINT footprint_rows_[2]{};
    UINT64 upload_bytes_ = 0;
    bool planes_written_ = false;  // in PIXEL_SHADER_RESOURCE once copied into
    ComPtr<ID3D12Resource> picture_;
    HANDLE picture_shared_ = nullptr;
    UploadSlot slots_[kUploadSlots];
    std::mutex ring_mutex_;
    int pending_ = -1;  // newest written slot the render thread has not taken
    HANDLE frame_event_ = nullptr;
    std::atomic<UINT64> dropped_uploads_{0};
    bool lost_new_ = false;  // a new frame was dropped: the next upload carries it (its picture)
    LONG64 lost_stamp_ = 0;

    ComPtr<ID3D12Resource> ui_[2];  // RGBA8: menu and toasts, the HUD
    UINT ui_w_ = 0, ui_h_ = 0;
    bool ui_drawn_[2]{};

    ComPtr<ID3D12Resource> readback_;
    UINT64 readback_fence_ = 0;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT readback_fp_{};
    UINT readback_w_ = 0, readback_h_ = 0;
    bool readback_hdr_ = false;
    bool readback_recorded_ = false;  // in the list not yet submitted
};

}  // namespace glasir::native
