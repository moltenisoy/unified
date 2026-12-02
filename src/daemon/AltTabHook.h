


#pragma once
#include <windows.h>

namespace stage {

class AltTabHook {
public:
    AltTabHook() = default;
    ~AltTabHook() { stop(); }
    AltTabHook(const AltTabHook&) = delete;
    AltTabHook& operator=(const AltTabHook&) = delete;


    void start(HWND notify_wnd);
    void stop();


    void set_enabled(bool e);
    void set_windows_key_enabled(bool enabled);
    // Optional extra guard consulted inside the hook: when it returns false
    // the Windows key is never consumed, even if the immersive mode is
    // configured.  Lets the owner decide whether the overlay is actually on
    // screen at the moment of the key press.
    using VisibilityCallback = bool (*)(void);
    void set_visibility_callback(VisibilityCallback callback);


    void set_hold_alt_advance(bool v) { hold_alt_advance_ = v; }


    bool install(HINSTANCE hInst);
    void uninstall();


    static constexpr UINT kMsgAltActivate = WM_APP + 500;
    static constexpr UINT kMsgAltAdvance  = WM_APP + 501;
    static constexpr UINT kMsgAltConfirm  = WM_APP + 502;
    static constexpr UINT kMsgWindowsToggle = WM_APP + 503;

private:
    static LRESULT CALLBACK ll_proc(int code, WPARAM wp, LPARAM lp);


    bool on_tab_down(bool alt_down);
    bool on_tab_up();
    void on_alt_up();
    void notify(UINT msg, WPARAM value = 0) const;

    HHOOK     hook_           = nullptr;
    HWND      notify_wnd_     = nullptr;
    bool      enabled_        = false;
    bool      windows_key_enabled_ = false;
    bool      windows_key_down_ = false;
    bool      hold_alt_advance_ = true;
    bool      alt_held_       = false;
    bool      ctrl_down_      = false;
    bool      shift_down_     = false;
    VisibilityCallback visibility_callback_ = nullptr;


    bool      tab_was_down_   = false;
};

}
