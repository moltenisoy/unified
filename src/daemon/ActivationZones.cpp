#include "ActivationZones.h"
#include "common/Win32Util.h"
#include <algorithm>
#include <utility>

namespace stage {

VOID CALLBACK ActivationZones::timer_cb(PVOID p, BOOLEAN) {
    auto* self = static_cast<ActivationZones*>(p);
    if (!self) return;

    try {
        std::unique_lock<std::mutex> tick_lock(
            self->tick_mutex_, std::try_to_lock);
        if (!tick_lock.owns_lock()) return;
        self->tick();
    } catch (...) {
    }
}

bool ActivationZones::start(ScreenEdge edge, int depth_px, int delay_ms,
                            ShowCb on_show, HideCb on_hide,
                            std::function<bool()> cursor_over_own_window) {
    std::unique_lock<std::mutex> state_lock(state_mutex_);
    edge_ = edge;
    depth_px_ = std::clamp(depth_px, 1, 10000);
    delay_ms_ = std::clamp(delay_ms, 1, 3600000);
    on_show_  = std::move(on_show);
    on_hide_  = std::move(on_hide);
    cursor_over_own_window_ = std::move(cursor_over_own_window);
    const bool already_running = timer_ != nullptr;
    in_zone_ = false;
    entered_ms_ = 0;


    if (!already_running) shown_ = false;
    if (already_running) return true;


    if (!CreateTimerQueueTimer(
            &timer_, nullptr, &timer_cb, this, 80, 80, WT_EXECUTEDEFAULT)) {
        timer_ = nullptr;
        in_zone_ = false;
        shown_ = false;
        entered_ms_ = 0;
        on_show_ = {};
        on_hide_ = {};
        cursor_over_own_window_ = {};
        return false;
    }
    return true;
}

void ActivationZones::stop() {


    cancel_timer_queue_timer_safe(timer_);
    // CancelTimerQueueTimer no espera a un tick en vuelo: tomar tick_mutex_
    // (mismo orden tick_mutex_ -> state_mutex_ que timer_cb/tick) garantiza
    // que al retornar ningun tick este copiando o ejecutando callbacks
    // zombie tras el stop.
    std::lock_guard<std::mutex> tick_lock(tick_mutex_);
    std::lock_guard<std::mutex> lock(state_mutex_);
    in_zone_ = false;
    shown_   = false;
    entered_ms_ = 0;
    on_show_ = {};
    on_hide_ = {};
    cursor_over_own_window_ = {};
}

RECT ActivationZones::zone_rect(const POINT& cursor) const {
    // The zone is built on the monitor that currently holds the cursor so
    // the edges of secondary monitors (including negative coordinates)
    // also activate.  SM_CXSCREEN/SM_CYSCREEN would keep the zone locked
    // to the primary monitor with its origin at (0,0).
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    const HMONITOR monitor =
        MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
    RECT bounds{};
    if (monitor && GetMonitorInfoW(monitor, &info)) {
        bounds = info.rcMonitor;
    } else {
        bounds = { 0, 0,
                   (std::max)(1, GetSystemMetrics(SM_CXSCREEN)),
                   (std::max)(1, GetSystemMetrics(SM_CYSCREEN)) };
    }
    const int sw = (std::max)(1, static_cast<int>(bounds.right - bounds.left));
    const int sh = (std::max)(1, static_cast<int>(bounds.bottom - bounds.top));
    const int horizontal_depth = std::clamp(depth_px_, 1, sw);
    const int vertical_depth = std::clamp(depth_px_, 1, sh);


    switch (edge_) {
        case ScreenEdge::Left:
            return { bounds.left, bounds.top,
                     bounds.left + horizontal_depth, bounds.bottom };
        case ScreenEdge::Right:
            return { bounds.right - horizontal_depth, bounds.top,
                     bounds.right, bounds.bottom };
        case ScreenEdge::Top:
            return { bounds.left, bounds.top,
                     bounds.right, bounds.top + vertical_depth };
        case ScreenEdge::Bottom:
            return { bounds.left, bounds.bottom - vertical_depth,
                     bounds.right, bounds.bottom };
    }
    return { bounds.left, bounds.top,
             bounds.left + horizontal_depth, bounds.bottom };
}

void ActivationZones::tick() {
    POINT pt{};
    if (!GetCursorPos(&pt)) return;

    ShowCb show_callback;
    HideCb hide_callback;
    std::function<bool()> cursor_over_callback;
    bool needs_hide_check = false;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        const RECT z = zone_rect(pt);
        const bool in = PtInRect(&z, pt) != 0;

        if (in) {

            if (!in_zone_) {
                in_zone_ = true;
                entered_ms_ = GetTickCount64();
            } else if (!shown_ &&
                       (GetTickCount64() - entered_ms_) >=
                           static_cast<ULONGLONG>(delay_ms_)) {


                show_callback = on_show_;
                if (show_callback) shown_ = true;
            }

        } else {


            if (in_zone_) {
                in_zone_ = false;
                entered_ms_ = 0;
            }
            if (shown_) {
                cursor_over_callback = cursor_over_own_window_;
                needs_hide_check = true;
            }
        }
    }


    if (needs_hide_check) {
        const bool over_own =
            cursor_over_callback && cursor_over_callback();
        if (!over_own) {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (shown_ && !in_zone_) {
                hide_callback = on_hide_;
                if (hide_callback) shown_ = false;
            }
        }
    }
    if (show_callback) {
        try {
            show_callback();
        } catch (...) {
            std::lock_guard<std::mutex> lock(state_mutex_);
            shown_ = false;
            throw;
        }
    }
    if (hide_callback) {
        try {
            hide_callback();
        } catch (...) {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (!shown_ && !in_zone_) shown_ = true;
            throw;
        }
    }
}

}
