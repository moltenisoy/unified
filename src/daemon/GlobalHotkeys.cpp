#include "GlobalHotkeys.h"
#include "common/Config.h"
#include <cwctype>

namespace stage {
namespace {

std::wstring lowered(std::wstring s) {
    for (wchar_t& c : s) {
        c = static_cast<wchar_t>(std::towlower(c));
    }
    return s;
}

// Parses a hotkey description such as "Ctrl+Shift+T", "Alt+Shift+S", "F9"
// or "AltGr+E" into RegisterHotKey arguments.  "AltGr" is accepted as an
// alias for Ctrl+Alt, which is how Windows implements it: unlike the
// low-level AltTabHook, RegisterHotKey cannot tell a real AltGr combo
// apart from a physically pressed Ctrl+Alt, and the daemon would swallow
// the character the focused application expects.  That is why the shipped
// defaults avoid Ctrl+Alt (see HotkeysCfg in common/Config.h); an explicit
// Ctrl+Alt/AltGr value is still honoured as a deliberate user choice.
bool parse_hotkey(const std::wstring& text, UINT& modifiers, UINT& vk) {
    modifiers = MOD_NOREPEAT;
    vk = 0;
    bool has_key = false;
    bool has_modifier = false;
    size_t pos = 0;
    for (;;) {
        const size_t plus = text.find(L'+', pos);
        const std::wstring token = lowered(text.substr(
            pos, plus == std::wstring::npos ? std::wstring::npos
                                            : plus - pos));
        if (token == L"ctrl" || token == L"control") {
            modifiers |= MOD_CONTROL;
            has_modifier = true;
        } else if (token == L"alt") {
            modifiers |= MOD_ALT;
            has_modifier = true;
        } else if (token == L"shift") {
            modifiers |= MOD_SHIFT;
            has_modifier = true;
        } else if (token == L"win" || token == L"windows") {
            modifiers |= MOD_WIN;
            has_modifier = true;
        } else if (token == L"altgr") {
            modifiers |= MOD_CONTROL | MOD_ALT;
            has_modifier = true;
        } else if (!has_key && token.size() >= 2 &&
                   token[0] == L'f' &&
                   token.find_first_not_of(L"0123456789", 1) ==
                       std::wstring::npos) {
            int function = 0;
            for (wchar_t c : token.substr(1)) {
                function = function * 10 + (c - L'0');
                // Cota dentro del bucle: F99999999999 desborda int con UB.
                if (function > 24) return false;
            }
            if (function < 1 || function > 24) return false;
            vk = static_cast<UINT>(VK_F1 + function - 1);
            has_key = true;
        } else if (!has_key && token.size() == 1) {
            const wchar_t c = token[0];
            if (c >= L'a' && c <= L'z') {
                // A bare letter/digit would swallow normal typing
                // everywhere, so a modifier is required.
                if (!has_modifier) return false;
                vk = static_cast<UINT>(L'A' + (c - L'a'));
                has_key = true;
            } else if (c >= L'0' && c <= L'9') {
                if (!has_modifier) return false;
                vk = static_cast<UINT>(L'0' + (c - L'0'));
                has_key = true;
            } else {
                return false;
            }
        } else {
            return false;
        }
        if (plus == std::wstring::npos) break;
        pos = plus + 1;
    }
    return has_key;
}

}  // namespace

GlobalHotkeys::~GlobalHotkeys() {
    unregister_all();
}

bool GlobalHotkeys::register_all(HWND msgwnd) {
    unregister_all();
    if (!msgwnd || !IsWindow(msgwnd)) return false;
    hwnd_ = msgwnd;
    // Combinations come from the shared INI ([hotkeys] section, exposed as
    // Config::hotkeys) so they can be changed without rebuilding.  When the
    // INI is missing or unreadable Config::load keeps the built-in defaults.
    // An empty value leaves that hotkey unregistered (disabled); a value
    // that fails to parse is reported as a registration failure.
    Config cfg;
    (void)cfg.load();
    bool ok = true;
    UINT modifiers = 0;
    UINT vk = 0;
    if (parse_hotkey(cfg.hotkeys.toggle_auto, modifiers, vk)) {
        if (!RegisterHotKey(hwnd_, ID_TOGGLE_AUTO, modifiers, vk)) {
            ok = false;
        }
    } else if (!cfg.hotkeys.toggle_auto.empty()) {
        ok = false;
    }
    if (parse_hotkey(cfg.hotkeys.open_settings, modifiers, vk)) {
        if (!RegisterHotKey(hwnd_, ID_OPEN_SETTINGS, modifiers, vk)) {
            ok = false;
        }
    } else if (!cfg.hotkeys.open_settings.empty()) {
        ok = false;
    }
    return ok;
}

void GlobalHotkeys::unregister_all() {
    if (!hwnd_) return;
    UnregisterHotKey(hwnd_, ID_TOGGLE_AUTO);
    UnregisterHotKey(hwnd_, ID_OPEN_SETTINGS);
    hwnd_ = nullptr;
}

void GlobalHotkeys::on_hotkey(int id) {
    try {
        switch (id) {
        case ID_TOGGLE_AUTO:
            if (on_toggle_auto) on_toggle_auto();
            break;
        case ID_OPEN_SETTINGS:
            if (on_open_settings) on_open_settings();
            break;
        }
    } catch (...) {
    }
}

}
