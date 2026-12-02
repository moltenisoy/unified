#pragma once
#include "ImmersiveCarousel.h"
#include "ThumbnailWindow.h"
#include "common/Config.h"
#include <cstdint>
#include <windows.h>
#include <map>
#include <vector>
#include <memory>

namespace stage {

class GraphicsDevice;

class AutoModeController : public ThumbnailEvents,
                           public ImmersiveCarouselEvents {
public:


    AutoModeController(HINSTANCE inst, HWND notify_wnd);
    ~AutoModeController();
    AutoModeController(const AutoModeController&) = delete;
    AutoModeController& operator=(const AutoModeController&) = delete;
    AutoModeController(AutoModeController&&) = delete;
    AutoModeController& operator=(AutoModeController&&) = delete;

    void set_config(const Config& cfg);
    void show();
    void hide();
    bool visible() const {
        if (immersive_mode() && immersive_) return immersive_->visible();
        return visible_;
    }
    void toggle();


    void shutdown();

    void on_foreground_changed(HWND newFg, HWND oldFg);

    void scroll(int wheel_delta);


    static constexpr UINT kMsgAnimationFrame = WM_APP + 602;
    static constexpr UINT kMsgSourceMetricsChanged = WM_APP + 603;
    static constexpr UINT_PTR kAnimationFallbackTimerId = 0x53A1;
    void handle_animation_message();
    void handle_source_metrics_message();
    void handle_capture_resume_message();

    void alttab_advance(int direction = 1);
    void alttab_confirm();

    bool point_in_scroll_zone(POINT pt) const;


    static constexpr UINT kMsgRemoveThumb = WM_APP + 600;
    static constexpr UINT kMsgRefresh = WM_APP + 601;
    // Fallback SetTimer cuando CreateTimerQueueTimer del tick de refresco
    // falla: sin tick de refresco, on_refresh_tick (y el reintento de
    // recovery que sirve) deja de existir. Mismo patrón que
    // kAnimationFallbackTimerId.
    static constexpr UINT_PTR kRefreshFallbackTimerId = 0x53A2;
    void remove_source_deferred(HWND source, DWORD source_pid);
    void remove_source_capture_owner_deferred(
        HWND source,
        uint64_t owner_id);
    void handle_refresh_message();
    void recover_graphics_device();

private:
    void on_thumb_bring_to_front(ThumbnailWindow* self) override;
    void on_thumb_source_metrics_changed(ThumbnailWindow* self) override;
    void on_thumb_capture_resume_requested(
        ThumbnailWindow* self,
        UINT delay_ms) override;
    void on_thumb_request_close(ThumbnailWindow* self) override;
    void on_thumb_animation_requested() override;
    bool alttab_active() const override { return alttab_active_; }
    void on_immersive_activate(HWND source) override;
    void on_immersive_device_lost() override;

    bool immersive_mode() const {
        return cfg_.carousel.layout == CarouselLayoutMode::Immersive;
    }
    void clear_classic_mode();
    bool stop_all_captures_bounded();

    struct LayoutTarget {
        ThumbnailWindow* thumb = nullptr;
        RECT content_rect{};
        SIZE reserved_content_size{};
        SIZE source_size{};
        float perspective = 0.0f;
    };

    HINSTANCE inst_;
    HWND      notify_wnd_ = nullptr;
    std::shared_ptr<GraphicsDevice> graphics_device_;
    std::shared_ptr<CaptureStopCoordinator> capture_stop_coordinator_;
    std::unique_ptr<ImmersiveCarousel> immersive_;
    Config    cfg_;
    bool      visible_ = false;

    std::map<HWND, ThumbnailPtr> thumbs_;
    std::vector<HWND> thumb_order_;

    std::map<HWND, ThumbnailPtr> retiring_thumbs_;

    double scroll_pos_ = 0.0;
    double scroll_target_ = 0.0;
    ULONGLONG scroll_last_animation_ms_ = 0;
    bool   scroll_animating_ = false;
    int    selected_index_ = -1;
    bool   alttab_active_  = false;
    bool   recovering_graphics_device_ = false;
    bool   shutting_down_ = false;
    bool   composition_commit_retry_pending_ = false;
    bool   layout_retry_pending_ = false;
    bool   force_graphics_recovery_pending_ = false;
    UINT   composition_retry_attempts_ = 0;
    UINT   layout_retry_attempts_ = 0;
    ULONGLONG composition_retry_after_ms_ = 0;
    ULONGLONG layout_retry_after_ms_ = 0;
    HANDLE animation_timer_ = nullptr;
    bool   animation_fallback_timer_active_ = false;
    CoalescedSignal animation_signal_;
    CoalescedSignal refresh_signal_;
    CoalescedSignal source_metrics_signal_;
    std::vector<HWND> last_z_order_;
    std::vector<HWND> desired_z_order_;
    std::map<HWND, SIZE> carousel_base_sizes_;
    std::map<HWND, bool> visibility_retry_targets_;
    ULONGLONG visibility_retry_after_ms_ = 0;
    UINT visibility_retry_attempts_ = 0;

    std::vector<HWND> fresh_thumbs_;

    void rebuild_all();
    void apply_config_to_all();
    bool resync_light();

    void animate_entry_for(const std::vector<HWND>& fresh);
    void remove_thumb(HWND source);
    void prune_retiring();
    // True cuando el par (HWND, PID) corresponde a una miniatura animando su
    // salida: un handle reciclado por otra ventana (PID distinto) no debe
    // saltarse la creación de su miniatura.
    bool retiring_same_source(HWND source, DWORD pid) const;
    bool relayout(bool animate = false);
    bool relayout_carousel(bool animate = false, bool repaint = true);
    std::vector<LayoutTarget> calculate_carousel_layout(
        bool refresh_metrics = true);
    bool apply_layout_targets(
        const std::vector<LayoutTarget>& targets,
        bool managed_animation,
        bool finalize_resize,
        bool repaint);
    std::vector<ThumbnailWindow*> animation_snapshot() const;
    bool any_animation_pending() const;
    void ensure_animation_scheduler();
    void stop_animation_scheduler_if_idle();
    void on_animation_tick();
    ThumbnailWindow* selected_thumb() const;
    void set_visibility_batch(
        const std::vector<ThumbnailWindow*>& thumbs,
        bool visible);
    void retry_visibility_updates();
    void queue_capture_resume(
        ThumbnailWindow* thumb,
        UINT delay_ms = 0);
    void schedule_capture_resume(UINT delay_ms);
    bool commit_composition_now();
    void schedule_layout_retry();
    void clear_layout_retry();

    std::vector<ThumbnailWindow*> ordered_thumbs() const;

    void stop_scroll_animation();
    double scroll_cards_per_second() const;

    HANDLE refresh_timer_ = nullptr;
    bool   refresh_fallback_timer_active_ = false;
    CoalescedSignal capture_resume_signal_;
    std::vector<HWND> capture_resume_queue_;
    std::map<HWND, ULONGLONG> capture_resume_source_due_ms_;
    ULONGLONG capture_resume_due_ms_ = 0;
    ULONGLONG capture_resume_not_before_ms_ = 0;
    ULONGLONG source_metrics_retry_after_ms_ = 0;
    ULONGLONG last_window_sync_ms_ = 0;
    // Reintento diferido cuando wait_for() del coordinador de stops expira:
    // el planificador de animacion re-dispara la operacion original.
    bool capture_stop_retry_pending_ = false;
    bool capture_stop_retry_recovery_ = false;
    ULONGLONG capture_stop_retry_after_ms_ = 0;
    // Reintento diferido del recovery del dispositivo grafico cuando
    // initialize() falla tras shutdown(): con el dispositivo desmontado
    // nadie re-dispara WM_STAGE_DEVICE_LOST, asi que el planificador de
    // animacion re-intenta con backoff exponencial.
    bool graphics_recovery_retry_pending_ = false;
    ULONGLONG graphics_recovery_retry_after_ms_ = 0;
    ULONGLONG graphics_recovery_retry_backoff_ms_ = 0;
    // Cache de la zona de rueda (hook LL): solo se recalcula tras un
    // relayout o cambio de configuracion (invalidacion).
    mutable RECT scroll_zone_cache_{};
    mutable bool scroll_zone_cache_valid_ = false;
    void invalidate_scroll_zone_cache();
    static VOID CALLBACK animation_cb(PVOID, BOOLEAN);
    static VOID CALLBACK refresh_cb(PVOID, BOOLEAN);
    void on_refresh_tick();
};

}
