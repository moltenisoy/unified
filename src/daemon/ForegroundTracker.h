
#pragma once
#include <windows.h>
#include <atomic>
#include <mutex>

namespace stage {

class ForegroundTracker {
public:

    // Payload de kMsgFgChange: transporta (HWND, PID) de cada extremo para
    // que el receptor revalide la identidad y un handle reciclado no
    // refresque la miniatura equivocada. El receptor toma ownership.
    struct ForegroundChange {
        HWND new_fg = nullptr;
        DWORD new_fg_pid = 0;
        HWND old_fg = nullptr;
        DWORD old_fg_pid = 0;
    };

    ForegroundTracker() = default;


    ~ForegroundTracker() { stop(); }
    ForegroundTracker(const ForegroundTracker&) = delete;
    ForegroundTracker& operator=(const ForegroundTracker&) = delete;
    ForegroundTracker(ForegroundTracker&&) = delete;
    ForegroundTracker& operator=(ForegroundTracker&&) = delete;


    void start(HWND notify_wnd, UINT interval_ms = 300);
    void stop();

    static constexpr UINT kMsgFgChange = WM_APP + 400;

private:
    static VOID CALLBACK timer_cb(PVOID param, BOOLEAN fired);
    void tick();

    HANDLE     timer_   = nullptr;
    std::atomic<HWND> current_{ nullptr };
    // Atómico: stop() escribe en el hilo UI y tick() lee en el hilo del
    // timer-queue (la espera acotada de cancel puede agotarse).
    std::atomic<HWND>   notify_wnd_{ nullptr };


    std::mutex tick_mutex_;
};

}
