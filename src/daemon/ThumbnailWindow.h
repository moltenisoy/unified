#pragma once
#include "AnimationModel.h"
#include "FrameMailboxModel.h"
#include "WindowBatch.h"
#include "common/WindowEnumerator.h"
#include "common/Config.h"
#include <windows.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

struct ID3D11Texture2D;
struct ID3D11Query;

namespace stage {

class ThumbnailWindow;
class GraphicsDevice;
class ThumbnailRenderer;
class WgcCaptureSession;
class WgcFrameLease;

inline constexpr UINT WM_STAGE_RENDER = WM_APP + 803;

class CaptureStopCoordinator {
public:
    void begin();
    void complete();
    void wait();
    bool wait_for(std::chrono::milliseconds timeout);

private:
    std::mutex mutex_;
    std::condition_variable idle_;
    size_t pending_ = 0;
};

enum class DirtyReason : uint32_t {
    None = 0,
    Frame = 1u << 0,
    Geometry = 1u << 1,
    Animation = 1u << 2,
    Overlay = 1u << 3,
    Visibility = 1u << 4,
};

constexpr DirtyReason operator|(
    DirtyReason left, DirtyReason right) {
    return static_cast<DirtyReason>(
        static_cast<uint32_t>(left) |
        static_cast<uint32_t>(right));
}

enum class ThumbnailLifecycleState {
    AttachedVisible,
    AttachedHiding,
    AttachedSuspended,
    Retiring,
    Destroyed,
};

class ThumbnailEvents {
public:
    virtual ~ThumbnailEvents() = default;
    virtual void on_thumb_bring_to_front(ThumbnailWindow* self) = 0;
    virtual void on_thumb_source_metrics_changed(ThumbnailWindow* self) = 0;
    virtual void on_thumb_capture_resume_requested(
        ThumbnailWindow* self,
        UINT delay_ms) = 0;
    virtual void on_thumb_request_close(ThumbnailWindow* self) = 0;
    virtual void on_thumb_animation_requested() = 0;
    virtual bool alttab_active() const = 0;
};

struct ThumbnailAnimationUpdate {
    WindowMove move{};
    bool has_move = false;
    bool finalize_resize = false;
    bool hide_after = false;
    bool needs_render = false;
    bool activate_after = false;
};

class ThumbnailWindow {
public:


    ThumbnailWindow(HINSTANCE inst, ThumbnailEvents* events,
                    std::shared_ptr<GraphicsDevice> graphics,
                    HWND controller_notify_wnd,
                    std::shared_ptr<CaptureStopCoordinator>
                        capture_stop_coordinator);
    ~ThumbnailWindow();

    ThumbnailWindow(const ThumbnailWindow&) = delete;
    ThumbnailWindow& operator=(const ThumbnailWindow&) = delete;
    ThumbnailWindow(ThumbnailWindow&&) = delete;
    ThumbnailWindow& operator=(ThumbnailWindow&&) = delete;

    bool create(const WindowInfo& src, const ThumbnailCfg& cfg);
    void destroy();


    void set_rect(int x, int y, int w, int h, bool animate = false, bool repaint = true);
    void set_selected(bool selected, bool repaint = true);

    void apply_config(const ThumbnailCfg& cfg);
    bool update_source_info(const WindowInfo& source);
    void recognize_layout_source_size(SIZE size);
    void acknowledge_source_metrics_layout();
    bool has_pending_source_metrics() const {
        return source_metrics_layout_pending_;
    }
    bool content_rect_matches(const RECT& rect) const;

    void set_visible(bool v);
    bool stage_visibility(bool visible, WindowMove& move);
    void complete_visibility(bool visible);
    bool is_visible() const { return visible_; }
    ThumbnailLifecycleState lifecycle_state() const {
        return lifecycle_state_;
    }
    void mark_retiring();

    HWND hwnd() const { return hwnd_; }
    HWND source_hwnd() const { return source_.hwnd; }
    DWORD source_pid() const { return source_.pid; }
    bool matches_source_identity(const WindowInfo& source) const {
        return source_.hwnd == source.hwnd &&
               source_.pid == source.pid;
    }
    const ThumbnailCfg& cfg() const { return cfg_; }


    SIZE source_size_px() const;
    SIZE recognized_source_size_px() const {
        return recognized_source_size_;
    }


    bool matches_capture_owner(uint64_t owner_id) const;

    void repaint();
    void refresh_now();
    void request_render(DirtyReason reason);

    void stop_capture();
    void restart_capture();
    void release_graphics_resources();
    bool restart_graphics_resources();

    void on_tick(UINT_PTR timer_id);

    void animate_in(ScreenEdge edge);
    void animate_out(ScreenEdge edge);
    void begin_focus_activation();
    bool has_active_animation() const;
    bool has_active_visibility_animation() const {
        return animating_in_ || animating_out_;
    }
    bool stage_animation_frame(
        uint64_t now_ms,
        ThumbnailAnimationUpdate& update);
    bool stage_direct_content_rect(
        const RECT& content_rect,
        bool managed_animation,
        WindowMove& move);
    bool complete_staged_move(
        bool finalize_resize,
        bool repaint_after);
    void cancel_staged_move();
    bool reserve_render_size(int content_width, int content_height);
    bool set_carousel_perspective(float position);
    void cancel_layout_animation();

    static LRESULT CALLBACK wnd_proc(HWND, UINT, WPARAM, LPARAM);

private:
    LRESULT handle(UINT msg, WPARAM wp, LPARAM lp);

    bool render_gpu(
        ID3D11Texture2D* source = nullptr,
        const FrameIdentity* frame_identity = nullptr,
        ID3D11Query* completion_query = nullptr,
        bool* query_submitted = nullptr);
    bool initialize_renderer();
    void shutdown_renderer();

    void start_wgc_capture();
    void retire_wgc_capture(
        bool keep_frozen_frame,
        bool asynchronous);
    void suspend_wgc_capture(bool keep_frozen_frame);
    void resume_wgc_capture();
    void schedule_capture_resume(UINT delay_ms = 0);
    void schedule_capture_retry();
    void arm_capture_watchdog();
    void cancel_capture_recovery();
    void observe_source_size(SIZE size);
    bool render_frozen_frame();
    bool consume_wgc_frame(
        bool force_latest = false,
        bool* retry_needed = nullptr);
    void process_render_request();
    void apply_slide_position();
    void apply_content_rect(int x, int y, int w, int h, bool repaint);
    void update_ram_counter();
    void update_ram_timer(bool refresh_immediately);

    bool hit_close_button(POINT pt) const;

    void compute_overlay_padding(int content_width, int content_height,
                                 int& pad_left, int& pad_top,
                                 int& pad_right, int& pad_bottom) const;
    RECT content_rect_client() const;

    HINSTANCE             inst_     = nullptr;
    ThumbnailEvents*      events_   = nullptr;
    HWND                  hwnd_     = nullptr;
    std::shared_ptr<GraphicsDevice> graphics_;
    std::shared_ptr<CaptureStopCoordinator> capture_stop_coordinator_;
    HWND                  controller_notify_wnd_ = nullptr;
    const uint64_t        capture_owner_id_;
    WindowInfo            source_{};
    ThumbnailCfg          cfg_{};
    bool                  selected_ = false;

    std::unique_ptr<ThumbnailRenderer> renderer_;
    std::shared_ptr<WgcCaptureSession> wgc_capture_;
    std::unique_ptr<WgcFrameLease> frozen_frame_;
    uint64_t              consumed_generation_ = 0;
    LiveFrameGate         live_frame_gate_{};
    CaptureRecoveryState  capture_recovery_{};
    bool                  capture_render_retry_attempted_ = false;
    uint64_t              capture_watchdog_session_id_ = 0;
    uint64_t              capture_retry_due_ms_ = 0;
    uint64_t              capture_watchdog_due_ms_ = 0;
    bool                  device_lost_notified_ = false;
    std::atomic_uint32_t  dirty_reasons_{0};
    std::atomic_bool      render_message_pending_{false};
    SIZE                  recognized_source_size_{};
    SIZE                  pending_source_size_{};
    bool                  source_metrics_layout_pending_ = false;
    bool                  enumerated_size_dirty_ = false;

    bool                  visible_  = false;
    ThumbnailLifecycleState lifecycle_state_ =
        ThumbnailLifecycleState::AttachedSuspended;

    bool                  animating_in_   = false;
    bool                  animating_out_  = false;
    double                anim_progress_  = 0.0;
    ScalarAnimation       visibility_animation_{};
    ScreenEdge            anim_edge_      = ScreenEdge::Left;

    bool                  layout_animating_ = false;
    bool                  focus_activation_pending_ = false;
    RECT                  layout_start_{};
    RECT                  layout_target_{};
    RectAnimation         layout_animation_{};
    bool                  staging_batched_move_ = false;
    bool                  staged_geometry_pending_ = false;
    RECT                  staged_previous_content_{};
    bool                  staged_previous_content_valid_ = false;
    RECT                  staged_previous_outer_rect_{};
    RECT                  staged_previous_close_{};
    RECT                  staged_previous_namebar_{};
    RECT                  staged_previous_ram_{};
    bool                  staged_previous_managed_geometry_ = false;
    DeferredResizeState   staged_previous_deferred_resize_{};
    bool                  managed_geometry_update_ = false;
    bool                  composition_geometry_changed_ = false;
    DeferredResizeState   deferred_resize_{};
    UINT                  reserved_render_width_ = 0;
    UINT                  reserved_render_height_ = 0;
    RECT                  staged_outer_rect_{};
    RECT rc_close_{};
    RECT rc_namebar_{};
    RECT rc_ram_{};

    RECT content_screen_{};
    bool content_valid_ = false;

    ULONGLONG last_ram_ms_ = 0;
    std::wstring ram_text_;
};

using ThumbnailPtr = std::unique_ptr<ThumbnailWindow>;

}
