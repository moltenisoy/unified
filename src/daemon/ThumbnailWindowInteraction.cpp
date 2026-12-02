#include "ThumbnailWindow.h"

#include "GraphicsDevice.h"
#include "ThumbnailRenderer.h"
#include "WgcCaptureSession.h"
#include "common/RamCounter.h"

#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace stage {

namespace {

enum : uintptr_t {
    TID_RAM = 4,
    TID_PRESENT_RETRY = 5,
    TID_FRAME_RETRY = 6,
    TID_CAPTURE_RETRY = 7,
    TID_CAPTURE_WATCHDOG = 8,
    // Pulso de neón de la miniatura seleccionada (edición Vice); el enum se
    // duplica por TU igual que el resto de ids (ver ThumbnailWindow.cpp).
    TID_SELECTION_GLOW = 9,
};

constexpr int kGeometryMargin = 256;
constexpr int kScreenCoordinateMinimum =
    (std::numeric_limits<int>::min)() + kGeometryMargin;
constexpr int kScreenCoordinateMaximum =
    (std::numeric_limits<int>::max)() - kGeometryMargin;
constexpr int kScreenOriginMaximum = kScreenCoordinateMaximum - 1;

int bounded_screen_coordinate(long long value) {
    if (value < static_cast<long long>(kScreenCoordinateMinimum)) {
        return kScreenCoordinateMinimum;
    }
    if (value > static_cast<long long>(kScreenOriginMaximum)) {
        return kScreenOriginMaximum;
    }
    return static_cast<int>(value);
}

int bounded_integer(long long value) {
    constexpr int kMinimum = (std::numeric_limits<int>::min)();
    constexpr int kMaximum = (std::numeric_limits<int>::max)();
    if (value < static_cast<long long>(kMinimum)) return kMinimum;
    if (value > static_cast<long long>(kMaximum)) return kMaximum;
    return static_cast<int>(value);
}

int bounded_dimension(long long value);

int anchored_end(LONG start, int extent) {
    const int safe_extent = bounded_dimension(extent);
    const long long maximum =
        static_cast<long long>((std::numeric_limits<int>::max)()) -
        safe_extent;
    const long long bounded_start = std::clamp(
        static_cast<long long>(start),
        static_cast<long long>((std::numeric_limits<int>::min)()),
        maximum);
    return static_cast<int>(bounded_start + safe_extent);
}

int bounded_dimension(long long value) {
    if (value <= 1) return 1;
    constexpr long long maximum =
        static_cast<long long>((std::numeric_limits<int>::max)());
    return value > maximum
        ? (std::numeric_limits<int>::max)()
        : static_cast<int>(value);
}

int positive_span(LONG first, LONG last) {
    const long long span =
        static_cast<long long>(last) - static_cast<long long>(first);
    if (span <= 0) return 0;
    return span > static_cast<long long>((std::numeric_limits<int>::max)())
        ? (std::numeric_limits<int>::max)()
        : static_cast<int>(span);
}

int interpolated_integer(LONG from, LONG to, double progress) {
    const double fraction = std::isfinite(progress)
        ? std::clamp(progress, 0.0, 1.0)
        : 1.0;
    const double value = static_cast<double>(from) +
        (static_cast<double>(to) - static_cast<double>(from)) * fraction;
    if (!std::isfinite(value)) return bounded_integer(to);
    return bounded_integer(std::llround(value));
}

int interpolated_screen_coordinate(LONG from, LONG to, double progress) {
    return bounded_screen_coordinate(
        interpolated_integer(from, to, progress));
}

void slide_origin(ScreenEdge edge, int& x, int& y, int width, int height) {
    x = bounded_screen_coordinate(x);
    y = bounded_screen_coordinate(y);
    width = static_cast<int>((std::min)(
        static_cast<long long>(bounded_dimension(width)),
        static_cast<long long>(kScreenCoordinateMaximum) - x));
    height = static_cast<int>((std::min)(
        static_cast<long long>(bounded_dimension(height)),
        static_cast<long long>(kScreenCoordinateMaximum) - y));
    const RECT target{x, y, x + width, y + height};
    const HMONITOR monitor =
        MonitorFromRect(&target, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!monitor || !GetMonitorInfoW(monitor, &info)) {
        info.rcMonitor = {
            0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)
        };
    }

    constexpr int kOutsideGap = 2;
    switch (edge) {
        case ScreenEdge::Left:
            x = bounded_screen_coordinate(
                static_cast<long long>(info.rcMonitor.left) -
                width - kOutsideGap);
            break;
        case ScreenEdge::Right:
            x = bounded_screen_coordinate(
                static_cast<long long>(info.rcMonitor.right) + kOutsideGap);
            break;
        case ScreenEdge::Top:
            y = bounded_screen_coordinate(
                static_cast<long long>(info.rcMonitor.top) -
                height - kOutsideGap);
            break;
        case ScreenEdge::Bottom:
            y = bounded_screen_coordinate(
                static_cast<long long>(info.rcMonitor.bottom) + kOutsideGap);
            break;
    }
}

}

void ThumbnailWindow::animate_in(ScreenEdge edge) {
    if (!hwnd_) return;
    anim_edge_ = edge;
    if (!cfg_.animate_entry) {
        animating_in_ = false;
        animating_out_ = false;
        anim_progress_ = 1.0;
        bool opacity_changed = false;
        if (renderer_ &&
            renderer_->set_opacity(
                1.0f, false, &opacity_changed) &&
            opacity_changed) {
            composition_geometry_changed_ = true;
        }
        if (!visible_) {
            visible_ = true;
            // Respetar Retiring (misma regla que stage_visibility).
            if (lifecycle_state_ != ThumbnailLifecycleState::Retiring)
                lifecycle_state_ = ThumbnailLifecycleState::AttachedVisible;
            update_ram_timer(true);
        }
        apply_slide_position();
        if (!renderer_ ||
            !renderer_->has_presented_content() ||
            dirty_reasons_.load(std::memory_order_acquire) != 0) {
            request_render(DirtyReason::Visibility);
        }
        schedule_capture_resume();
        return;
    }

    const ULONGLONG now = GetTickCount64();
    const double from =
        (animating_in_ || animating_out_ ||
         visibility_animation_.active())
        ? visibility_animation_.sample(now).value
        : anim_progress_;
    animating_in_ = true;
    animating_out_ = false;
    anim_progress_ = std::clamp(from, 0.0, 1.0);
    const double full_duration =
        cfg_.entry_duration_ms > 0.0
            ? cfg_.entry_duration_ms
            : 220.0;
    visibility_animation_.start(
        anim_progress_,
        1.0,
        now,
        static_cast<uint64_t>(
            (std::max)(1.0, full_duration * (1.0 - anim_progress_))),
        AnimationEasing::EaseOutQuad);
    visible_ = true;
    // Respetar Retiring (misma regla que stage_visibility).
    if (lifecycle_state_ != ThumbnailLifecycleState::Retiring)
        lifecycle_state_ = ThumbnailLifecycleState::AttachedVisible;
    bool opacity_changed = false;
    if (renderer_ && renderer_->set_opacity(
            static_cast<float>(anim_progress_),
            false,
            &opacity_changed) &&
        opacity_changed) {
        composition_geometry_changed_ = true;
    }
    update_ram_timer(true);
    if (!renderer_ ||
        !renderer_->has_presented_content() ||
        dirty_reasons_.load(std::memory_order_acquire) != 0) {
        request_render(DirtyReason::Visibility);
    }
    schedule_capture_resume();
    if (events_) events_->on_thumb_animation_requested();
}

void ThumbnailWindow::animate_out(ScreenEdge edge) {
    if (!hwnd_) return;
    // Misma regla que stage_visibility(false): cancelar la animacion de
    // layout y el activate pendiente para que un hide durante la salida no
    // robe el foreground ni arrastre el rect hacia el destino del layout.
    cancel_layout_animation();
    KillTimer(hwnd_, TID_PRESENT_RETRY);
    KillTimer(hwnd_, TID_FRAME_RETRY);
    cancel_capture_recovery();
    if (wgc_capture_) {
        wgc_capture_->set_frame_notifications_enabled(false);
        wgc_capture_->set_frame_copy_enabled(false);
    }
    if (lifecycle_state_ != ThumbnailLifecycleState::Retiring) {
        lifecycle_state_ =
            ThumbnailLifecycleState::AttachedHiding;
    }
    animating_out_ = true;
    animating_in_ = false;
    const ULONGLONG now = GetTickCount64();
    const double from = visibility_animation_.active()
        ? visibility_animation_.sample(now).value
        : anim_progress_;
    anim_progress_ = std::clamp(from, 0.0, 1.0);
    anim_edge_ = edge;
    visibility_animation_.start(
        anim_progress_,
        0.0,
        now,
        160,
        AnimationEasing::EaseOutQuad);
    if (events_) events_->on_thumb_animation_requested();
}

bool ThumbnailWindow::has_active_animation() const {
    return animating_in_ ||
           animating_out_ ||
           layout_animating_;
}

bool ThumbnailWindow::stage_animation_frame(
    uint64_t now_ms,
    ThumbnailAnimationUpdate& update) {
    update = {};
    if (!has_active_animation()) return false;
    if (!hwnd_ ||
        lifecycle_state_ == ThumbnailLifecycleState::AttachedSuspended ||
        lifecycle_state_ == ThumbnailLifecycleState::Destroyed) {
        animating_in_ = false;
        animating_out_ = false;
        visibility_animation_.cancel(anim_progress_);
        cancel_layout_animation();
        return false;
    }
    if (!content_valid_) {
        const bool hide = animating_out_;
        animating_in_ = false;
        animating_out_ = false;
        visibility_animation_.cancel(anim_progress_);
        cancel_layout_animation();
        if (hide) {
            set_visible(false);
        } else if (visible_) {
            // Respetar Retiring (misma regla que stage_visibility).
            if (lifecycle_state_ != ThumbnailLifecycleState::Retiring)
                lifecycle_state_ = ThumbnailLifecycleState::AttachedVisible;
        }
        return false;
    }

    RECT content = content_screen_;
    bool managed_layout = false;
    if (layout_animating_) {
        const RectAnimationSample sample =
            layout_animation_.sample(now_ms);
        content = {
            bounded_integer(std::llround(sample.rect.left)),
            bounded_integer(std::llround(sample.rect.top)),
            bounded_integer(std::llround(sample.rect.right)),
            bounded_integer(std::llround(sample.rect.bottom)),
        };
        if (content.right <= content.left) {
            content.right = anchored_end(content.left, 1);
        }
        if (content.bottom <= content.top) {
            content.bottom = anchored_end(content.top, 1);
        }
        managed_layout = true;
        update.finalize_resize = sample.complete;
        if (sample.complete) {
            update.activate_after = focus_activation_pending_;
            focus_activation_pending_ = false;
            layout_animating_ = false;
            layout_animation_.cancel(sample.rect);
        }
    }

    if (animating_in_ || animating_out_) {
        const AnimationSample sample =
            visibility_animation_.sample(now_ms);
        anim_progress_ = std::clamp(sample.value, 0.0, 1.0);
        if (sample.complete) {
            if (animating_out_) {
                update.hide_after = true;
            } else {
                // Respetar Retiring (misma regla que stage_visibility).
                if (lifecycle_state_ != ThumbnailLifecycleState::Retiring)
                    lifecycle_state_ = ThumbnailLifecycleState::AttachedVisible;
            }
            animating_in_ = false;
            animating_out_ = false;
            visibility_animation_.cancel(anim_progress_);
        }
        bool opacity_changed = false;
        if (renderer_ && renderer_->set_opacity(
                static_cast<float>(anim_progress_),
                false,
                &opacity_changed) &&
            opacity_changed) {
            composition_geometry_changed_ = true;
        }
    }

    if (!stage_direct_content_rect(
            content,
            managed_layout,
            update.move)) {
        return false;
    }
    update.has_move = true;
    update.needs_render =
        managed_layout && update.finalize_resize;

    if (anim_progress_ < 1.0 ||
        animating_in_ ||
        animating_out_ ||
        update.hide_after) {
        int width = positive_span(
            update.move.rect.left,
            update.move.rect.right);
        int height = positive_span(
            update.move.rect.top,
            update.move.rect.bottom);
        if (cfg_.entry_animation != EntryAnimationStyle::Slide) {
            const double scale = 0.84 + 0.16 * anim_progress_;
            const int scaled_width = bounded_dimension(
                std::llround(static_cast<double>(width) * scale));
            const int scaled_height = bounded_dimension(
                std::llround(static_cast<double>(height) * scale));
            const long long center_x =
                static_cast<long long>(update.move.rect.left) + width / 2;
            const long long center_y =
                static_cast<long long>(update.move.rect.top) + height / 2;
            update.move.rect.left = bounded_screen_coordinate(
                center_x - scaled_width / 2);
            update.move.rect.top = bounded_screen_coordinate(
                center_y - scaled_height / 2);
            update.move.rect.right = anchored_end(
                update.move.rect.left, scaled_width);
            update.move.rect.bottom = anchored_end(
                update.move.rect.top, scaled_height);
            width = scaled_width;
            height = scaled_height;
        }
        if (cfg_.entry_animation == EntryAnimationStyle::Scale) {
            update.move.flags |= SWP_SHOWWINDOW;
            return true;
        }
        int outside_x = update.move.rect.left;
        int outside_y = update.move.rect.top;
        slide_origin(
            anim_edge_,
            outside_x,
            outside_y,
            width,
            height);
        const int final_x = update.move.rect.left;
        const int final_y = update.move.rect.top;
        const int moved_x = interpolated_screen_coordinate(
            outside_x,
            final_x,
            anim_progress_);
        const int moved_y = interpolated_screen_coordinate(
            outside_y,
            final_y,
            anim_progress_);
        update.move.rect = {
            moved_x,
            moved_y,
            anchored_end(moved_x, width),
            anchored_end(moved_y, height),
        };
        update.move.flags |= SWP_SHOWWINDOW;
    }
    return true;
}

void ThumbnailWindow::cancel_layout_animation() {
    layout_animating_ = false;
    focus_activation_pending_ = false;
    const RECT current = content_valid_
        ? content_screen_
        : layout_target_;
    layout_animation_.cancel({
        static_cast<double>(current.left),
        static_cast<double>(current.top),
        static_cast<double>(current.right),
        static_cast<double>(current.bottom),
    });
}

void ThumbnailWindow::apply_slide_position() {
    if (!hwnd_ || !content_valid_) return;

    int pad_left = 0;
    int pad_top = 0;
    int pad_right = 0;
    int pad_bottom = 0;
    const int content_width =
        (std::max)(1, positive_span(
            content_screen_.left, content_screen_.right));
    const int content_height =
        (std::max)(1, positive_span(
            content_screen_.top, content_screen_.bottom));
    compute_overlay_padding(
        content_width, content_height,
        pad_left, pad_top, pad_right, pad_bottom);

    const int final_x = bounded_screen_coordinate(
        static_cast<long long>(content_screen_.left) - pad_left);
    const int final_y = bounded_screen_coordinate(
        static_cast<long long>(content_screen_.top) - pad_top);
    const int width = bounded_dimension(
        static_cast<long long>(content_width) + pad_left + pad_right);
    const int height = bounded_dimension(
        static_cast<long long>(content_height) + pad_top + pad_bottom);
    int outside_x = final_x;
    int outside_y = final_y;
    slide_origin(
        anim_edge_, outside_x, outside_y, width, height);

    const int x = interpolated_screen_coordinate(
        outside_x, final_x, anim_progress_);
    const int y = interpolated_screen_coordinate(
        outside_y, final_y, anim_progress_);
    SetWindowPos(
        hwnd_,
        nullptr,
        x,
        y,
        width,
        height,
        SWP_NOACTIVATE | SWP_NOZORDER | SWP_SHOWWINDOW);
}

bool ThumbnailWindow::hit_close_button(POINT point) const {
    return PtInRect(&rc_close_, point) != 0;
}

LRESULT ThumbnailWindow::handle(
    UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
        case WM_CREATE:
            return 0;

        case WM_DESTROY:
            stop_capture();
            frozen_frame_.reset();
            visible_ = false;
            animating_in_ = false;
            animating_out_ = false;
            visibility_animation_.cancel(anim_progress_);
            cancel_layout_animation();
            cancel_staged_move();
            lifecycle_state_ = ThumbnailLifecycleState::Destroyed;
            dirty_reasons_.store(0, std::memory_order_release);
            render_message_pending_.store(
                false, std::memory_order_release);
            KillTimer(hwnd_, TID_RAM);
            KillTimer(hwnd_, TID_PRESENT_RETRY);
            KillTimer(hwnd_, TID_FRAME_RETRY);
            KillTimer(hwnd_, TID_CAPTURE_RETRY);
            KillTimer(hwnd_, TID_CAPTURE_WATCHDOG);
            return 0;

        case WM_ERASEBKGND:
            return 1;

        case WM_SHOWWINDOW: {
            const bool requested_visible = wparam != 0;
            if (visible_ == requested_visible) return 0;
            visible_ = requested_visible;
            update_ram_timer(visible_);
            if (visible_) {
                // Respetar Retiring (misma regla que stage_visibility).
                if (lifecycle_state_ != ThumbnailLifecycleState::Retiring)
                    lifecycle_state_ = ThumbnailLifecycleState::AttachedVisible;
                bool opacity_changed = false;
                if (renderer_ &&
                    renderer_->set_opacity(
                        1.0f, false, &opacity_changed) &&
                    opacity_changed) {
                    composition_geometry_changed_ = true;
                }
                request_render(DirtyReason::Visibility);
                schedule_capture_resume();
            } else {
                KillTimer(hwnd_, TID_PRESENT_RETRY);
                suspend_wgc_capture(true);
                if (lifecycle_state_ !=
                    ThumbnailLifecycleState::Retiring) {
                    lifecycle_state_ =
                        ThumbnailLifecycleState::AttachedSuspended;
                }
            }
            return 0;
        }

        case WM_SIZE:
            if (renderer_ && renderer_->valid()) {
                const UINT width = (std::max)(
                    1u, static_cast<UINT>(LOWORD(lparam)));
                const UINT height = (std::max)(
                    1u, static_cast<UINT>(HIWORD(lparam)));
                if (managed_geometry_update_ ||
                    (reserved_render_width_ > 0 &&
                     reserved_render_height_ > 0)) {
                    if (!managed_geometry_update_) {
                        renderer_->set_visual_size(
                            width, height, true);
                        return 0;
                    }
                    if (!deferred_resize_.transition_active()) {
                        deferred_resize_.begin_transition();
                    }
                    deferred_resize_.observe_visual_size(
                        width, height);
                    bool visual_size_changed = false;
                    if (renderer_->set_visual_size(
                            width,
                            height,
                            false,
                            &visual_size_changed) &&
                        visual_size_changed) {
                        composition_geometry_changed_ = true;
                    }
                    return 0;
                }

                deferred_resize_.cancel();
                if (!renderer_->resize(width, height)) {
                    if (controller_notify_wnd_ && graphics_ &&
                        graphics_->device_lost() && !device_lost_notified_) {
                        if (PostMessageW(
                                controller_notify_wnd_,
                                WM_STAGE_DEVICE_LOST,
                                static_cast<WPARAM>(graphics_->generation()),
                                static_cast<LPARAM>(
                                    graphics_->device_removed_reason()))) {
                            device_lost_notified_ = true;
                        }
                    }
                } else {
                    deferred_resize_.set_resource_size(
                        width, height);
                    repaint();
                }
            }
            return 0;

        case WM_STAGE_WGC_FRAME:
            if (wgc_capture_ &&
                static_cast<uint64_t>(wparam) ==
                    wgc_capture_->session_id()) {
                request_render(DirtyReason::Frame);
            }
            return 0;

        case WM_STAGE_RENDER:
            process_render_request();
            return 0;

        case WM_PAINT: {
            PAINTSTRUCT paint{};
            BeginPaint(hwnd_, &paint);
            EndPaint(hwnd_, &paint);
            return 0;
        }

        case WM_TIMER:
            on_tick(static_cast<UINT_PTR>(wparam));
            return 0;

        case WM_LBUTTONDOWN: {
            if (events_ && events_->alttab_active()) return 0;
            const POINT point{
                GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)
            };
            if (cfg_.show_close_btn && hit_close_button(point)) {
                if (events_) events_->on_thumb_request_close(this);
                return 0;
            }
            return 0;
        }

        case WM_LBUTTONDBLCLK:
            if (events_ && events_->alttab_active()) return 0;
            // Paridad con WM_LBUTTONDOWN: un doble clic sobre la X ya pidió
            // el cierre en el primer UP/DBLCLK previo; no debe además iniciar
            // la activación de la ventana subyacente.
            if (cfg_.show_close_btn &&
                hit_close_button(
                    POINT{GET_X_LPARAM(lparam),
                          GET_Y_LPARAM(lparam)})) {
                return 0;
            }
            begin_focus_activation();
            return 0;

        case WM_NCHITTEST: {
            POINT client_point{
                GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)
            };
            if (!ScreenToClient(hwnd_, &client_point)) {
                return HTNOWHERE;
            }


            if (cfg_.show_close_btn &&
                PtInRect(&rc_close_, client_point)) {
                return HTCLIENT;
            }
            if (cfg_.show_name &&
                PtInRect(&rc_namebar_, client_point)) {
                return HTCLIENT;
            }
            if (cfg_.show_ram_counter &&
                PtInRect(&rc_ram_, client_point)) {
                return HTCLIENT;
            }
            const RECT content = content_rect_client();
            if (PtInRect(&content, client_point)) return HTCLIENT;
            return HTTRANSPARENT;
        }
    }
    return DefWindowProcW(hwnd_, message, wparam, lparam);
}

void ThumbnailWindow::on_tick(UINT_PTR timer_id) {
    if (timer_id == TID_PRESENT_RETRY) {
        KillTimer(hwnd_, TID_PRESENT_RETRY);
        if (visible_ && renderer_) {
            const bool presented = renderer_->retry_present();
            if (presented && renderer_->present_deferred()) {
                SetTimer(hwnd_, TID_PRESENT_RETRY, 16, nullptr);
            } else if (!presented &&
                       controller_notify_wnd_ &&
                       graphics_ &&
                       graphics_->device_lost() &&
                       !device_lost_notified_) {
                if (PostMessageW(
                        controller_notify_wnd_,
                        WM_STAGE_DEVICE_LOST,
                        static_cast<WPARAM>(graphics_->generation()),
                        static_cast<LPARAM>(
                            graphics_->device_removed_reason()))) {
                    device_lost_notified_ = true;
                }
            }
        }
        return;
    }

    if (timer_id == TID_SELECTION_GLOW) {
        // Pulso de neón de la selección (edición Vice): repintado Overlay
        // con el frame ya en caché; el propio tick se apaga si la miniatura
        // dejó de estar seleccionada o visible.
        if (selected_ && visible_) {
            request_render(DirtyReason::Overlay);
        } else {
            KillTimer(hwnd_, TID_SELECTION_GLOW);
        }
        return;
    }

    if (timer_id == TID_FRAME_RETRY) {
        KillTimer(hwnd_, TID_FRAME_RETRY);
        if (visible_) {
            request_render(DirtyReason::Frame | DirtyReason::Overlay);
        }
        return;
    }

    if (timer_id == TID_CAPTURE_RETRY) {
        KillTimer(hwnd_, TID_CAPTURE_RETRY);
        if (capture_retry_due_ms_ == 0) return;
        const ULONGLONG now = GetTickCount64();
        if (now < capture_retry_due_ms_) {
            const UINT remaining = static_cast<UINT>((std::max)(
                1ULL, capture_retry_due_ms_ - now));
            if (!SetTimer(
                    hwnd_,
                    TID_CAPTURE_RETRY,
                    remaining,
                    nullptr)) {
                schedule_capture_resume(remaining);
            }
            return;
        }
        capture_retry_due_ms_ = 0;
        if ((!visible_ && !cfg_.keep_preloaded_when_hidden) ||
            lifecycle_state_ == ThumbnailLifecycleState::Retiring ||
            lifecycle_state_ == ThumbnailLifecycleState::Destroyed) {
            cancel_capture_recovery();
            return;
        }
        if (wgc_capture_ && wgc_capture_->running()) return;
        schedule_capture_resume();
        return;
    }

    if (timer_id == TID_CAPTURE_WATCHDOG) {
        KillTimer(hwnd_, TID_CAPTURE_WATCHDOG);
        if ((!visible_ && !cfg_.keep_preloaded_when_hidden) ||
            lifecycle_state_ == ThumbnailLifecycleState::Retiring ||
            lifecycle_state_ == ThumbnailLifecycleState::Destroyed) {
            cancel_capture_recovery();
            return;
        }
        if (capture_watchdog_due_ms_ == 0) return;
        const ULONGLONG now = GetTickCount64();
        if (now < capture_watchdog_due_ms_) {
            if (!SetTimer(
                    hwnd_,
                    TID_CAPTURE_WATCHDOG,
                    static_cast<UINT>((std::max)(
                        1ULL, capture_watchdog_due_ms_ - now)),
                    nullptr)) {
                retire_wgc_capture(true, true);
                schedule_capture_retry();
            }
            return;
        }
        capture_watchdog_due_ms_ = 0;
        if (!wgc_capture_ || !wgc_capture_->running()) {
            retire_wgc_capture(true, true);
            schedule_capture_retry();
            return;
        }
        if (capture_watchdog_session_id_ !=
                wgc_capture_->session_id() ||
            !capture_recovery_.waiting_for_first_frame()) {
            return;
        }
        if (!capture_render_retry_attempted_ &&
            !capture_recovery_.first_frame_expired(now)) {
            capture_watchdog_due_ms_ =
                now + CaptureRecoveryState::kFirstFrameTimeoutMs;
            if (!SetTimer(
                    hwnd_,
                    TID_CAPTURE_WATCHDOG,
                    CaptureRecoveryState::kFirstFrameTimeoutMs,
                    nullptr)) {
                retire_wgc_capture(true, true);
                schedule_capture_retry();
            }
            return;
        }
        if (!visible_) {
            if (wgc_capture_->has_unconsumed_frame(0)) {
                cancel_capture_recovery();
                return;
            }
        } else if (live_frame_gate_.consumed_generation() != 0) {
            cancel_capture_recovery();
            return;
        } else if (!capture_render_retry_attempted_ &&
                   wgc_capture_->has_unconsumed_frame(0)) {
            capture_render_retry_attempted_ = true;
            if (renderer_) renderer_->clear_source_cache();
            request_render(
                DirtyReason::Frame | DirtyReason::Overlay);
            capture_watchdog_due_ms_ =
                now + CaptureRecoveryState::kRenderRetryDelayMs;
            if (!SetTimer(
                    hwnd_,
                    TID_CAPTURE_WATCHDOG,
                    CaptureRecoveryState::kRenderRetryDelayMs,
                    nullptr)) {
                retire_wgc_capture(true, true);
                schedule_capture_retry();
            }
            return;
        }
        retire_wgc_capture(true, true);
        schedule_capture_retry();
        return;
    }

    if (timer_id == TID_RAM) {
        if (!visible_ || !cfg_.show_ram_counter) {
            KillTimer(hwnd_, TID_RAM);
            return;
        }
        update_ram_counter();
    }
}

void ThumbnailWindow::update_ram_counter() {
    if (!visible_ || !cfg_.show_ram_counter) return;
    last_ram_ms_ = GetTickCount64();
    ram_text_ = format_ram_megabytes(
        process_working_set_bytes(source_.pid));
    repaint();
}

void ThumbnailWindow::update_ram_timer(bool refresh_immediately) {
    if (!hwnd_) return;
    if (!visible_ || !cfg_.show_ram_counter) {
        KillTimer(hwnd_, TID_RAM);
        if (!cfg_.show_ram_counter) {
            last_ram_ms_ = 0;
            ram_text_.clear();
        }
        return;
    }

    if (refresh_immediately) {
        const ULONGLONG now = GetTickCount64();
        if (last_ram_ms_ == 0 || now - last_ram_ms_ >= 1000) {
            update_ram_counter();
        }
    }
    SetTimer(hwnd_, TID_RAM, 1000, nullptr);
}

}
