#include "ForegroundTracker.h"
#include "common/Win32Util.h"
#include <algorithm>
#include <memory>
#include <mutex>

namespace stage {

VOID CALLBACK ForegroundTracker::timer_cb(PVOID param, BOOLEAN) {
    try {
        auto* self = reinterpret_cast<ForegroundTracker*>(param);
        if (!self) return;
        std::unique_lock<std::mutex> tick_lock(
            self->tick_mutex_, std::try_to_lock);
        if (!tick_lock.owns_lock()) return;
        self->tick();
    } catch (...) {
    }
}

void ForegroundTracker::start(HWND notify_wnd, UINT interval_ms) {
    stop();
    if (!notify_wnd || !IsWindow(notify_wnd)) {
        return;
    }
    notify_wnd_ = notify_wnd;
    current_.store(GetForegroundWindow());
    interval_ms = (std::max)(interval_ms, 10u);
    if (!CreateTimerQueueTimer(&timer_, nullptr, &timer_cb, this,
                               interval_ms, interval_ms,
                               WT_EXECUTEDEFAULT)) {
        timer_ = nullptr;
        return;
    }
}

void ForegroundTracker::stop() {

    cancel_timer_queue_timer_safe(timer_);
    notify_wnd_ = nullptr;
}

void ForegroundTracker::tick() {
    HWND fg = GetForegroundWindow();
    HWND old = current_.load();
    if (fg != old) {
        current_.store(fg);
        if (notify_wnd_) {
            // (HWND, PID) de ambos extremos: el receptor revalida contra el
            // proceso vivo antes de actuar (handles reciclados).
            DWORD fg_pid = 0;
            if (fg) (void)GetWindowThreadProcessId(fg, &fg_pid);
            DWORD old_pid = 0;
            if (old) (void)GetWindowThreadProcessId(old, &old_pid);
            std::unique_ptr<ForegroundChange> change(
                new ForegroundChange{fg, fg_pid, old, old_pid});
            if (PostMessageW(
                    notify_wnd_,
                    kMsgFgChange,
                    reinterpret_cast<WPARAM>(change.get()),
                    0)) {
                change.release();
            } else {
                current_.store(old);
            }
        }
    }
}

}
