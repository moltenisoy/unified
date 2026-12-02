


#pragma once
#include <windows.h>
#include <functional>
#include <mutex>
#include "common/Config.h"

namespace stage {

class ActivationZones {
public:
    ActivationZones() = default;
    ActivationZones(const ActivationZones&) = delete;
    ActivationZones& operator=(const ActivationZones&) = delete;
    ActivationZones(ActivationZones&&) = delete;
    ActivationZones& operator=(ActivationZones&&) = delete;
    ~ActivationZones() noexcept { stop(); }


    using ShowCb = std::function<void()>;
    using HideCb = std::function<void()>;


    [[nodiscard]] bool start(
        ScreenEdge edge,
        int depth_px,
        int delay_ms,
        ShowCb on_show,
        HideCb on_hide,
        std::function<bool()> cursor_over_own_window);
    void stop();

private:
    static VOID CALLBACK timer_cb(PVOID, BOOLEAN);
    void tick();

    RECT zone_rect(const POINT& cursor) const;

    HANDLE       timer_ = nullptr;
    ScreenEdge   edge_  = ScreenEdge::Left;
    int          depth_px_ = 200;
    int          delay_ms_ = 350;
    ULONGLONG    entered_ms_ = 0;
    bool         in_zone_  = false;
    bool         shown_    = false;
    ShowCb       on_show_;
    HideCb       on_hide_;
    std::function<bool()> cursor_over_own_window_;


    std::mutex tick_mutex_;
    std::mutex state_mutex_;
};

}
