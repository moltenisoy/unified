
#include "AltTabHook.h"
namespace stage {


static AltTabHook* g_alttab = nullptr;


static bool g_hook_state_uncertain = false;

namespace {

[[nodiscard]] bool post_hook_notification(
    HWND notify_wnd,
    UINT msg,
    WPARAM value = 0) noexcept {
    return notify_wnd &&
           PostMessageW(notify_wnd, msg, value, 0) != FALSE;
}

}

LRESULT CALLBACK AltTabHook::ll_proc(int code, WPARAM wp, LPARAM lp) try {

    AltTabHook* const self = g_alttab;
    if (code == HC_ACTION && self && lp != 0) {
        const KBDLLHOOKSTRUCT* k = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lp);
        const bool isAlt =
            k->vkCode == VK_MENU ||
            k->vkCode == VK_LMENU ||
            k->vkCode == VK_RMENU;
        const bool isTab = k->vkCode == VK_TAB;
        const bool isCtrl =
            k->vkCode == VK_CONTROL ||
            k->vkCode == VK_LCONTROL ||
            k->vkCode == VK_RCONTROL;
        const bool isShift =
            k->vkCode == VK_SHIFT ||
            k->vkCode == VK_LSHIFT ||
            k->vkCode == VK_RSHIFT;
        const bool isWindowsKey =
            k->vkCode == VK_LWIN || k->vkCode == VK_RWIN;
        const bool injected = (k->flags & LLKHF_INJECTED) != 0;
        const bool key_down = wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN;
        const bool key_up = wp == WM_KEYUP || wp == WM_SYSKEYUP;


        if (!injected) {
            if (isCtrl) {
                if (key_down) self->ctrl_down_ = true;
                if (key_up) self->ctrl_down_ = false;
            }
            if (isShift) {
                if (key_down) self->shift_down_ = true;
                if (key_up) self->shift_down_ = false;
            }
        }

        if (!injected && self->windows_key_enabled_ && isWindowsKey) {
            // The Windows key may only be consumed while the immersive
            // overlay is actually visible.  When the view is closed the key
            // must keep its normal system behaviour (Start menu, Win+E...),
            // otherwise the user loses it permanently in immersive mode.
            const bool overlay_visible =
                self->visibility_callback_ &&
                self->visibility_callback_();
            if (key_down) {
                if (overlay_visible && !self->windows_key_down_) {
                    if (!post_hook_notification(
                            self->notify_wnd_, kMsgWindowsToggle)) {
                        return CallNextHookEx(nullptr, code, wp, lp);
                    }
                    self->windows_key_down_ = true;
                }
                return overlay_visible
                    ? 1
                    : CallNextHookEx(nullptr, code, wp, lp);
            }
            if (key_up) {
                const bool consume = self->windows_key_down_;
                self->windows_key_down_ = false;
                if (consume) return 1;
            }
        }


        const bool altgr = self->ctrl_down_ && (isAlt || isTab);

        if (self->enabled_ && key_down) {
            if (!injected) {
                if (isTab && (!altgr || self->alt_held_)) {

                    const bool alt_down =
                        (k->flags & LLKHF_ALTDOWN) != 0;
                    const bool consume = self->on_tab_down(alt_down);
                    if (consume) return 1;

                }


            }
        } else if (key_up) {
            if (isTab && !injected &&
                (self->enabled_ || self->tab_was_down_) &&
                (!altgr || self->alt_held_ ||
                 self->tab_was_down_)) {
                const bool consume = self->on_tab_up();
                if (consume) return 1;
            }
            if (self->enabled_ && isAlt && !injected &&
                (!altgr || self->alt_held_)) {
                self->on_alt_up();

            }
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
} catch (...) {
    return CallNextHookEx(nullptr, code, wp, lp);
}

bool AltTabHook::on_tab_down(bool alt_down) {


    if (alt_held_) {
        if (hold_alt_advance_ && !tab_was_down_) {
            int direction = shift_down_ ? -1 : 1;
            notify(kMsgAltAdvance, static_cast<WPARAM>(
                static_cast<INT_PTR>(direction)));
        }
        tab_was_down_ = true;
        return true;
    }


    if (!alt_down) {


        return false;
    }


    if (tab_was_down_) return true;


    const int direction = shift_down_ ? -1 : 1;
    if (!post_hook_notification(
            notify_wnd_,
            kMsgAltActivate,
            static_cast<WPARAM>(static_cast<INT_PTR>(direction)))) {
        return false;
    }
    alt_held_ = true;
    tab_was_down_ = true;
    return true;
}

bool AltTabHook::on_tab_up() {


    if (alt_held_ || tab_was_down_) {
        tab_was_down_ = false;
        return true;
    }
    return false;
}

void AltTabHook::on_alt_up() {

    if (alt_held_) {
        alt_held_ = false;


        notify(kMsgAltConfirm);
    }
}

void AltTabHook::notify(UINT msg, WPARAM value) const {


    const bool posted = post_hook_notification(notify_wnd_, msg, value);
    if (!posted) return;
}

void AltTabHook::set_enabled(bool e) {
    if (enabled_ == e) return;
    if (!e && alt_held_) {


        alt_held_ = false;


        notify(kMsgAltConfirm);
    }
    enabled_ = e;
}

void AltTabHook::set_windows_key_enabled(bool enabled) {
    windows_key_enabled_ = enabled;
    if (!enabled) windows_key_down_ = false;
}

void AltTabHook::set_visibility_callback(VisibilityCallback callback) {
    visibility_callback_ = callback;
}

bool AltTabHook::install(HINSTANCE hInst) {
    if (g_hook_state_uncertain) {
        return false;
    }
    if (hook_) {
        if (g_alttab == this) return true;
        return false;
    }
    if (g_alttab && g_alttab != this) {
        return false;
    }


    ctrl_down_ = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    shift_down_ = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    g_alttab = this;
    SetLastError(ERROR_SUCCESS);
    hook_ = SetWindowsHookExW(WH_KEYBOARD_LL, ll_proc, hInst, 0);
    if (hook_) {
        return true;
    } else {
        if (g_alttab == this) g_alttab = nullptr;
        return false;
    }
}

void AltTabHook::uninstall() {


    if (g_alttab == this) g_alttab = nullptr;
    if (hook_) {
        SetLastError(ERROR_SUCCESS);
        if (!UnhookWindowsHookEx(hook_)) {
            g_hook_state_uncertain = true;


            return;
        }
        hook_ = nullptr;
        g_hook_state_uncertain = false;
    }
}

void AltTabHook::start(HWND notify_wnd) {
    notify_wnd_ = notify_wnd;

}

void AltTabHook::stop() {

    alt_held_ = false;
    tab_was_down_ = false;
    ctrl_down_ = false;
    shift_down_ = false;
    windows_key_enabled_ = false;
    windows_key_down_ = false;
    visibility_callback_ = nullptr;
    notify_wnd_ = nullptr;
    uninstall();
}

}
