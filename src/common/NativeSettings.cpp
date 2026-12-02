// ===========================================================================
// NativeSettings.cpp - I/O bridge from the unified Stage ConfigDialog to the
// three NON-stage native config files.
// MIRROR: src/capture/Captura.cpp (InitializeSettingsStorage, LoadSettings,
//         SaveSettings, IsValidHotkey, VirtualKeyName, FormatHotkey)
// MIRROR: src/recent/RecientesModule.cpp (load_config_locked, save_config_locked,
//         parse_config_key, py_parse_*, rec_config_path)
// MIRROR: src/common/Config.cpp (default_config_path style, temp+MoveFileExW)
// ===========================================================================
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "common/NativeSettings.h"

#include <windows.h>
#include <shlobj.h>
#include <objbase.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

namespace stage {
namespace {

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------
// to_lower_w/trim_w (usados solo por label_to_hotkey) se eliminaron en la
// Tanda E junto con esa función: los atajos ya no se parsean desde texto.
static std::string to_lower_a(std::string s) {
    for (auto& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

static void trim_a(std::string& s) {
    auto isws = [](unsigned char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f'; };
    size_t a = 0, b = s.size();
    while (a < b && isws((unsigned char)s[a])) ++a;
    while (b > a && isws((unsigned char)s[b - 1])) --b;
    s = s.substr(a, b - a);
}

static bool parse_dword_w(const std::wstring& text, DWORD& value) {
    if (text.empty()) return false;
    wchar_t* end = nullptr;
    const unsigned long parsed = std::wcstoul(text.c_str(), &end, 10);
    if (end == text.c_str() || end == nullptr || *end != L'\0') return false;
    value = static_cast<DWORD>(parsed);
    return true;
}

static std::wstring parent_dir_of(const std::wstring& path) {
    size_t p = path.find_last_of(L"\\/");
    if (p == std::wstring::npos) return L"";
    return path.substr(0, p);
}

static bool is_existing_directory(const std::wstring& path) {
    if (path.empty()) return false;
    DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

// UTF-8 helpers (mirror Captura.cpp WideToUtf8/Utf8ToWide)
static std::string wide_to_utf8(const std::wstring& text) {
    if (text.empty()) return {};
    int required = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
        text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (required <= 0) return {};
    std::string result(static_cast<size_t>(required), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
            text.data(), static_cast<int>(text.size()),
            result.data(), required, nullptr, nullptr) != required) {
        return {};
    }
    return result;
}

static bool utf8_to_wide(const std::string& text, std::wstring& result) {
    if (text.empty()) { result.clear(); return true; }
    int required = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
        text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (required <= 0) return false;
    std::wstring converted(static_cast<size_t>(required), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
            text.data(), static_cast<int>(text.size()),
            converted.data(), required) != required) {
        return false;
    }
    result = converted;
    return true;
}

// Read whole file as UTF-8 text (strips BOM). Returns false if missing/unreadable.
static bool read_text_utf8(const std::wstring& path, std::wstring& out) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;

    LARGE_INTEGER fileSize = {};
    if (!GetFileSizeEx(file, &fileSize) || fileSize.QuadPart < 0 ||
        fileSize.QuadPart > 1024 * 1024) {
        CloseHandle(file);
        return false;
    }

    std::vector<char> bytes(static_cast<size_t>(fileSize.QuadPart));
    DWORD totalRead = 0;
    bool readOk = true;
    while (totalRead < bytes.size()) {
        DWORD bytesRead = 0;
        DWORD remaining = static_cast<DWORD>(bytes.size() - totalRead);
        if (!ReadFile(file, bytes.data() + totalRead, remaining, &bytesRead, nullptr)) {
            readOk = false;
            break;
        }
        if (bytesRead == 0) break;
        totalRead += bytesRead;
    }
    CloseHandle(file);
    if (!readOk || totalRead != bytes.size()) return false;

    size_t offset = 0;
    if (bytes.size() >= 3 &&
        (unsigned char)bytes[0] == 0xEF &&
        (unsigned char)bytes[1] == 0xBB &&
        (unsigned char)bytes[2] == 0xBF) {
        offset = 3;
    }
    std::string utf8(bytes.begin() + offset, bytes.end());
    return utf8_to_wide(utf8, out);
}

// Read whole file as raw bytes (for recientes UTF-8). Returns empty vector on failure.
static std::string read_raw_bytes(const std::wstring& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    LARGE_INTEGER fileSize = {};
    if (!GetFileSizeEx(file, &fileSize) || fileSize.QuadPart < 0 ||
        fileSize.QuadPart > 1024 * 1024) {
        CloseHandle(file);
        return {};
    }
    std::vector<char> bytes(static_cast<size_t>(fileSize.QuadPart));
    DWORD totalRead = 0;
    bool readOk = true;
    while (totalRead < bytes.size()) {
        DWORD bytesRead = 0;
        DWORD remaining = static_cast<DWORD>(bytes.size() - totalRead);
        if (!ReadFile(file, bytes.data() + totalRead, remaining, &bytesRead, nullptr)) {
            readOk = false;
            break;
        }
        if (bytesRead == 0) break;
        totalRead += bytesRead;
    }
    CloseHandle(file);
    if (!readOk || totalRead != bytes.size()) return {};
    return std::string(bytes.begin(), bytes.end());
}

static bool write_raw_bytes(const std::wstring& path, const std::string& data) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD totalWritten = 0;
    bool ok = true;
    while (totalWritten < data.size()) {
        DWORD written = 0;
        DWORD remaining = static_cast<DWORD>(data.size() - totalWritten);
        if (!WriteFile(file, data.data() + totalWritten, remaining, &written, nullptr) || written == 0) {
            ok = false;
            break;
        }
        totalWritten += written;
    }
    CloseHandle(file);
    return ok;
}

static bool atomic_write_bytes(const std::wstring& path, const std::string& data) {
    std::wstring dir = parent_dir_of(path);
    if (!dir.empty()) CreateDirectoryW(dir.c_str(), nullptr);
    std::wstring tmp = path + L".tmp" + std::to_wstring(GetCurrentProcessId());
    if (!write_raw_bytes(tmp, data)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

// IsExtendedVirtualKey / VirtualKeyName (mirror Captura.cpp)
static bool is_extended_virtual_key(UINT vk) {
    switch (vk) {
    case VK_INSERT: case VK_DELETE: case VK_HOME: case VK_END:
    case VK_PRIOR: case VK_NEXT: case VK_LEFT: case VK_RIGHT:
    case VK_UP: case VK_DOWN: case VK_NUMLOCK: case VK_DIVIDE:
    case VK_RCONTROL: case VK_RMENU: case VK_LWIN: case VK_RWIN:
    case VK_APPS:
        return true;
    default:
        return false;
    }
}

static std::wstring virtual_key_name(UINT virtualKey) {
    if ((virtualKey >= L'A' && virtualKey <= L'Z') ||
        (virtualKey >= L'0' && virtualKey <= L'9')) {
        return std::wstring(1, static_cast<wchar_t>(virtualKey));
    }
    if (virtualKey >= VK_NUMPAD0 && virtualKey <= VK_NUMPAD9) {
        return L"Num " + std::to_wstring(virtualKey - VK_NUMPAD0);
    }
    UINT scanCode = MapVirtualKeyW(virtualKey, MAPVK_VK_TO_VSC);
    LONG keyData = static_cast<LONG>(scanCode) << 16;
    if (is_extended_virtual_key(virtualKey)) {
        keyData |= (1L << 24);
    }
    wchar_t name[64] = {};
    if (GetKeyNameTextW(keyData, name, 64) > 0) {
        return name;
    }
    wchar_t fallback[32] = {};
    swprintf_s(fallback, L"VK 0x%02X", virtualKey);
    return fallback;
}

static bool is_valid_hotkey(UINT modifiers, UINT virtualKey) {
    const UINT supported = MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN;
    return modifiers != 0 && (modifiers & ~supported) == 0 &&
           virtualKey != 0 && virtualKey != VK_ESCAPE && virtualKey <= 0xFF;
}

// Recientes parsing helpers (mirror RecientesModule)
static bool py_parse_int(const std::string& raw, long long& out) {
    std::string s = raw;
    trim_a(s);
    if (s.empty()) return false;
    size_t i = 0;
    bool neg = false;
    if (s[i] == '+' || s[i] == '-') { neg = (s[i] == '-'); i++; }
    if (i >= s.size()) return false;
    long long v = 0;
    bool lastDigit = false, anyDigit = false;
    for (; i < s.size(); ++i) {
        char c = s[i];
        if (c >= '0' && c <= '9') {
            v = v * 10 + (c - '0');
            lastDigit = true; anyDigit = true;
        } else if (c == '_') {
            if (!lastDigit) return false;
            lastDigit = false;
        } else if (c == ' ' || c == '\t') {
            break;
        } else {
            return false;
        }
    }
    if (!anyDigit) return false;
    while (i < s.size()) { if (s[i] != ' ' && s[i] != '\t') return false; i++; }
    out = neg ? -v : v;
    return true;
}

static bool py_parse_float(const std::string& raw, double& out) {
    std::string s = raw;
    trim_a(s);
    if (s.empty()) return false;
    // keyword forms
    {
        std::string low = s;
        for (auto& c : low) c = (char)tolower((unsigned char)c);
        if (low == "inf" || low == "+inf" || low == "-inf" ||
            low == "infinity" || low == "+infinity" || low == "-infinity") {
            out = (low[0] == '-') ? -HUGE_VAL : HUGE_VAL;
            return true;
        }
        if (low == "nan" || low == "+nan" || low == "-nan") {
            out = std::numeric_limits<double>::quiet_NaN();
            return true;
        }
    }
    size_t i = 0;
    auto isD = [](char c) { return c >= '0' && c <= '9'; };
    if (s[i] == '+' || s[i] == '-') i++;
    bool intPart = false, fracPart = false;
    while (i < s.size() && (isD(s[i]) || s[i] == '_')) {
        if (s[i] != '_') intPart = true;
        i++;
    }
    for (size_t j = 0; j < s.size(); ++j) {
        if (s[j] == '_') {
            bool prevD = j > 0 && isD(s[j - 1]);
            bool nextD = j + 1 < s.size() && isD(s[j + 1]);
            if (!prevD || !nextD) return false;
        }
    }
    if (i < s.size() && s[i] == '.') {
        i++;
        while (i < s.size() && (isD(s[i]) || s[i] == '_')) {
            if (s[i] != '_') fracPart = true;
            i++;
        }
    }
    if (!intPart && !fracPart) return false;
    if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
        i++;
        if (i < s.size() && (s[i] == '+' || s[i] == '-')) i++;
        bool expD = false;
        while (i < s.size() && (isD(s[i]) || s[i] == '_')) {
            if (s[i] != '_') expD = true;
            i++;
        }
        if (!expD) return false;
    }
    if (i != s.size()) return false;
    std::string clean;
    clean.reserve(s.size());
    for (char c : s) if (c != '_') clean += c;
    char* end = nullptr;
    double v = strtod(clean.c_str(), &end);
    if (end != clean.c_str() + clean.size()) return false;
    out = v;
    return true;
}

static bool py_parse_bool(const std::string& raw) {
    std::string s = raw;
    trim_a(s);
    for (auto& c : s) c = (char)tolower((unsigned char)c);
    return s == "true" || s == "1" || s == "si" ||
           s == "s\xc3\xad" || s == "s\xc3\x8d" || s == "yes";
}

static std::string py_float_repr(double v) {
    char buf[64];
    snprintf(buf, sizeof(buf), "%.10g", v);
    std::string s = buf;
    if (s.find('.') == std::string::npos && s.find('e') == std::string::npos &&
        s.find("inf") == std::string::npos && s.find("nan") == std::string::npos) {
        s += ".0";
    }
    return s;
}

static const char* const kValidKeys[7] = {
    "max_files_display", "run_in_background", "refresh_interval_seconds",
    "show_location", "hold_duration", "hotkey_modifiers", "hotkey_virtual_key"
};

static int known_key_index(const std::string& line) {
    size_t e = line.find('=');
    if (e == std::string::npos) return -1;
    std::string key = line.substr(0, e);
    trim_a(key);
    for (int i = 0; i < 7; ++i) if (key == kValidKeys[i]) return i;
    return -1;
}

} // namespace

// ===========================================================================
// Path helpers
// ===========================================================================
std::wstring venta_ini_path() {
    PWSTR raw = nullptr;
    std::wstring result;
    HRESULT hr = SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_DEFAULT, nullptr, &raw);
    if (SUCCEEDED(hr) && raw != nullptr) {
        result = std::wstring(raw) + L"\\OLINGUAN.ini";
    } else {
        result = L"OLINGUAN.ini";
    }
    if (raw != nullptr) CoTaskMemFree(raw);
    return result;
}

std::wstring captura_cfg_path() {
#ifdef CAPTURA_SETTINGS_PORTABLE
    // Mirror InitializeSettingsStorage (portable): file next to exe.
    std::vector<wchar_t> buf(512);
    for (;;) {
        SetLastError(ERROR_SUCCESS);
        DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) return L"CapturaAltC.cfg";
        if (len < buf.size() - 1 ||
            (len < buf.size() && GetLastError() != ERROR_INSUFFICIENT_BUFFER)) {
            std::wstring path(buf.data(), len);
            size_t sep = path.find_last_of(L"\\/");
            std::wstring dir = (sep == std::wstring::npos) ? std::wstring() : path.substr(0, sep);
            if (dir.empty()) dir = L".";
            return dir + L"\\CapturaAltC.cfg";
        }
        if (buf.size() >= 32768) return L"CapturaAltC.cfg";
        buf.resize(buf.size() * 2);
    }
#else
    PWSTR raw = nullptr;
    std::wstring result;
    HRESULT hr = SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_DEFAULT, nullptr, &raw);
    if (SUCCEEDED(hr) && raw != nullptr) {
        result = std::wstring(raw) + L"\\CapturaAltC\\CapturaAltC.cfg";
    } else {
        result = L"CapturaAltC.cfg";
    }
    if (raw != nullptr) CoTaskMemFree(raw);
    return result;
#endif
}

std::wstring recientes_txt_path() {
    std::vector<wchar_t> buf(512);
    for (;;) {
        SetLastError(ERROR_SUCCESS);
        DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) return L"RECIENTES.txt";
        if (len < buf.size() - 1 ||
            (len < buf.size() && GetLastError() != ERROR_INSUFFICIENT_BUFFER)) {
            std::wstring path(buf.data(), len);
            size_t sep = path.find_last_of(L"\\/");
            std::wstring dir = (sep == std::wstring::npos) ? std::wstring() : path.substr(0, sep);
            if (dir.empty()) dir = L".";
            return dir + L"\\RECIENTES.txt";
        }
        if (buf.size() >= 32768) return L"RECIENTES.txt";
        buf.resize(buf.size() * 2);
    }
}

// ===========================================================================
// Venta
// ===========================================================================
VentaNative load_venta_native() {
    VentaNative v; // defaults
    std::wstring path = venta_ini_path();
    const wchar_t* sec = L"Settings";
    v.pin_topmost        = GetPrivateProfileIntW(sec, L"PinTopmost",        1, path.c_str()) != 0;
    v.wheel_opacity      = GetPrivateProfileIntW(sec, L"WheelOpacity",      1, path.c_str()) != 0;
    v.brightness_gesture = GetPrivateProfileIntW(sec, L"BrightnessGesture", 1, path.c_str()) != 0;
    v.volume_gesture     = GetPrivateProfileIntW(sec, L"VolumeGesture",     1, path.c_str()) != 0;
    v.side_scroll        = GetPrivateProfileIntW(sec, L"SideScroll",        1, path.c_str()) != 0;
    v.side_nav           = GetPrivateProfileIntW(sec, L"SideNav",           1, path.c_str()) != 0;
    v.allow_injected_wheel = GetPrivateProfileIntW(sec, L"AllowInjectedWheel", 1, path.c_str()) != 0;
    return v;
}

void save_venta_native(const VentaNative& v) {
    std::wstring path = venta_ini_path();
    const wchar_t* sec = L"Settings";
    WritePrivateProfileStringW(sec, L"PinTopmost",        v.pin_topmost        ? L"1" : L"0", path.c_str());
    WritePrivateProfileStringW(sec, L"WheelOpacity",      v.wheel_opacity      ? L"1" : L"0", path.c_str());
    WritePrivateProfileStringW(sec, L"BrightnessGesture", v.brightness_gesture ? L"1" : L"0", path.c_str());
    WritePrivateProfileStringW(sec, L"VolumeGesture",     v.volume_gesture     ? L"1" : L"0", path.c_str());
    WritePrivateProfileStringW(sec, L"SideScroll",        v.side_scroll        ? L"1" : L"0", path.c_str());
    WritePrivateProfileStringW(sec, L"SideNav",           v.side_nav           ? L"1" : L"0", path.c_str());
    WritePrivateProfileStringW(sec, L"AllowInjectedWheel", v.allow_injected_wheel ? L"1" : L"0", path.c_str());
}

// ===========================================================================
// Captura
// ===========================================================================
CapturaNative load_captura_native() {
    CapturaNative c; // defaults
    std::wstring path = captura_cfg_path();
    std::wstring content;
    if (!read_text_utf8(path, content)) return c;

    // Collect raw parsed values, then validate.
    bool hasNotification = false, notificationValue = false;
    bool hasRecNotification = false, recNotificationValue = false;
    bool hasModifiers = false, hasVirtualKey = false;
    DWORD modifiers = 0, virtualKey = 0;
    bool hasRecModifiers = false, hasRecVirtualKey = false;
    DWORD recModifiers = 0, recVirtualKey = 0;
    bool hasTimerVisible = false, timerVisible = false;
    bool hasTimerCorner = false; DWORD timerCorner = 0;
    bool hasFps = false; DWORD fps = 0;
    bool hasQuality = false; DWORD quality = 0;
    bool hasMaxSize = false; DWORD maxSize = 0;
    bool hasAudio = false, audio = false;
    std::wstring captureDirectory, recordingDirectory;

    size_t position = 0;
    while (position < content.size()) {
        size_t end = content.find(L'\n', position);
        std::wstring line = content.substr(position,
            end == std::wstring::npos ? std::wstring::npos : end - position);
        if (!line.empty() && line.back() == L'\r') line.pop_back();

        if (!line.empty() && line.front() != L'#') {
            size_t sep = line.find(L'=');
            if (sep != std::wstring::npos) {
                std::wstring key = line.substr(0, sep);
                std::wstring value = line.substr(sep + 1);

                if (key == L"MostrarNotificacion" && (value == L"0" || value == L"1")) {
                    notificationValue = (value == L"1");
                    hasNotification = true;
                } else if (key == L"HotkeyModifiers") {
                    DWORD v = 0;
                    if (parse_dword_w(value, v)) { modifiers = v & (MOD_ALT|MOD_CONTROL|MOD_SHIFT|MOD_WIN); hasModifiers = true; }
                } else if (key == L"HotkeyVirtualKey") {
                    DWORD v = 0;
                    if (parse_dword_w(value, v)) { if (v >= 1 && v <= 255) { virtualKey = v; hasVirtualKey = true; } }
                } else if (key == L"CarpetaCapturas") {
                    captureDirectory = value;
                } else if (key == L"NotificacionGrabacion" && (value == L"0" || value == L"1")) {
                    recNotificationValue = (value == L"1");
                    hasRecNotification = true;
                } else if (key == L"GrabHotkeyModifiers") {
                    DWORD v = 0;
                    if (parse_dword_w(value, v)) { recModifiers = v & (MOD_ALT|MOD_CONTROL|MOD_SHIFT|MOD_WIN); hasRecModifiers = true; }
                } else if (key == L"GrabHotkeyVirtualKey") {
                    DWORD v = 0;
                    if (parse_dword_w(value, v)) { if (v >= 1 && v <= 255) { recVirtualKey = v; hasRecVirtualKey = true; } }
                } else if (key == L"MostrarTimerGrabacion" && (value == L"0" || value == L"1")) {
                    timerVisible = (value == L"1");
                    hasTimerVisible = true;
                } else if (key == L"PosicionTimerGrabacion") {
                    DWORD v = 0;
                    if (parse_dword_w(value, v)) { if (v <= 3) { timerCorner = v; hasTimerCorner = true; } }
                } else if (key == L"FpsGrabacion") {
                    DWORD v = 0;
                    if (parse_dword_w(value, v)) { if (v == 30 || v == 60) { fps = v; hasFps = true; } }
                } else if (key == L"CalidadGrabacion") {
                    DWORD v = 0;
                    if (parse_dword_w(value, v)) { if (v <= 2) { quality = v; hasQuality = true; } }
                } else if (key == L"TamanoMaximoGrabacionMb") {
                    DWORD v = 0;
                    if (parse_dword_w(value, v)) { if (v <= 1000000) { maxSize = v; hasMaxSize = true; } }
                } else if (key == L"AudioGrabacion" && (value == L"0" || value == L"1")) {
                    audio = (value == L"1");
                    hasAudio = true;
                } else if (key == L"CarpetaGrabaciones") {
                    recordingDirectory = value;
                }
            }
        }

        if (end == std::wstring::npos) break;
        position = end + 1;
    }

    if (hasNotification) c.mostrar_notificacion = notificationValue;
    if (hasModifiers && hasVirtualKey && is_valid_hotkey(modifiers, virtualKey)) {
        c.hotkey_modifiers = static_cast<int>(modifiers);
        c.hotkey_vk = static_cast<int>(virtualKey);
    }
    if (!captureDirectory.empty() && is_existing_directory(captureDirectory)) {
        c.carpeta_capturas = captureDirectory;
    }
    if (hasRecNotification) c.notificacion_grabacion = recNotificationValue;
    if (hasRecModifiers && hasRecVirtualKey && is_valid_hotkey(recModifiers, recVirtualKey)) {
        c.grab_hotkey_modifiers = static_cast<int>(recModifiers);
        c.grab_hotkey_vk = static_cast<int>(recVirtualKey);
    }
    if (hasTimerVisible) c.mostrar_timer = timerVisible;
    if (hasTimerCorner) c.posicion_timer = static_cast<int>(timerCorner);
    if (hasFps) c.fps = static_cast<int>(fps);
    if (hasQuality) c.calidad = static_cast<int>(quality);
    if (hasMaxSize) c.tamano_maximo_mb = static_cast<int>(maxSize);
    if (hasAudio) c.audio = audio;
    if (!recordingDirectory.empty() && is_existing_directory(recordingDirectory)) {
        c.carpeta_grabaciones = recordingDirectory;
    }

    return c;
}

void save_captura_native(const CapturaNative& in) {
    CapturaNative c = in;
    // Clamp / validate.
    int modifiers = c.hotkey_modifiers & (MOD_ALT|MOD_CONTROL|MOD_SHIFT|MOD_WIN);
    int vk = c.hotkey_vk;
    if (vk < 1) vk = 1; if (vk > 255) vk = 255;
    if (!is_valid_hotkey((UINT)modifiers, (UINT)vk)) { modifiers = 1; vk = 67; } // defaults
    c.hotkey_modifiers = modifiers;
    c.hotkey_vk = vk;

    int gmodifiers = c.grab_hotkey_modifiers & (MOD_ALT|MOD_CONTROL|MOD_SHIFT|MOD_WIN);
    int gvk = c.grab_hotkey_vk;
    if (gvk < 1) gvk = 1; if (gvk > 255) gvk = 255;
    if (!is_valid_hotkey((UINT)gmodifiers, (UINT)gvk)) { gmodifiers = 1; gvk = 82; }
    c.grab_hotkey_modifiers = gmodifiers;
    c.grab_hotkey_vk = gvk;

    if (c.posicion_timer < 0) c.posicion_timer = 0; if (c.posicion_timer > 3) c.posicion_timer = 3;
    if (c.fps != 30 && c.fps != 60) c.fps = 30;
    if (c.calidad < 0) c.calidad = 0; if (c.calidad > 2) c.calidad = 2;
    if (c.tamano_maximo_mb < 0) c.tamano_maximo_mb = 0; if (c.tamano_maximo_mb > 1000000) c.tamano_maximo_mb = 1000000;

    std::wstring content =
        L"# Configuracion de Captura de pantalla\r\n"
        L"# 1 = activado, 0 = desactivado\r\n"
        L"# PosicionTimerGrabacion: 0=arriba izq., 1=arriba der., 2=abajo izq., 3=abajo der.\r\n"
        L"# CalidadGrabacion: 0=baja, 1=media, 2=nativa\r\n"
        L"# FpsGrabacion: 30 o 60\r\n"
        L"# TamanoMaximoGrabacionMb: 0 = sin limite\r\n"
        L"MostrarNotificacion=";
    content += c.mostrar_notificacion ? L"1" : L"0";
    content += L"\r\nHotkeyModifiers=" + std::to_wstring(c.hotkey_modifiers);
    content += L"\r\nHotkeyVirtualKey=" + std::to_wstring(c.hotkey_vk);
    content += L"\r\n";
    if (!c.carpeta_capturas.empty()) {
        content += L"CarpetaCapturas=" + c.carpeta_capturas + L"\r\n";
    }
    content += L"NotificacionGrabacion=" + std::wstring(c.notificacion_grabacion ? L"1" : L"0");
    content += L"\r\nGrabHotkeyModifiers=" + std::to_wstring(c.grab_hotkey_modifiers);
    content += L"\r\nGrabHotkeyVirtualKey=" + std::to_wstring(c.grab_hotkey_vk);
    content += L"\r\nMostrarTimerGrabacion=" + std::wstring(c.mostrar_timer ? L"1" : L"0");
    content += L"\r\nPosicionTimerGrabacion=" + std::to_wstring((unsigned long)c.posicion_timer);
    content += L"\r\nFpsGrabacion=" + std::to_wstring(c.fps);
    content += L"\r\nCalidadGrabacion=" + std::to_wstring((unsigned long)c.calidad);
    content += L"\r\nTamanoMaximoGrabacionMb=" + std::to_wstring(c.tamano_maximo_mb);
    content += L"\r\nAudioGrabacion=" + std::wstring(c.audio ? L"1" : L"0");
    content += L"\r\n";
    if (!c.carpeta_grabaciones.empty()) {
        content += L"CarpetaGrabaciones=" + c.carpeta_grabaciones + L"\r\n";
    }

    std::string utf8 = wide_to_utf8(content);
    // Prepend BOM.
    std::string data;
    data.push_back((char)0xEF);
    data.push_back((char)0xBB);
    data.push_back((char)0xBF);
    data += utf8;

    std::wstring path = captura_cfg_path();
    atomic_write_bytes(path, data);
}

// ===========================================================================
// Recientes
// ===========================================================================
RecientesNative load_recientes_native() {
    RecientesNative r; // defaults
    std::wstring path = recientes_txt_path();
    std::string blob = read_raw_bytes(path);
    if (blob.empty()) return r;

    // Split into lines (UTF-8).
    std::vector<std::string> lines;
    {
        size_t start = 0;
        while (start < blob.size()) {
            size_t nl = blob.find('\n', start);
            std::string line = (nl == std::string::npos) ? blob.substr(start) : blob.substr(start, nl - start);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            lines.push_back(line);
            if (nl == std::string::npos) break;
            start = nl + 1;
        }
    }

    // Parse into a temp RecientesNative starting from defaults.
    RecientesNative cfg = r;
    for (const std::string& rawLine : lines) {
        std::string stripped = rawLine;
        trim_a(stripped);
        if (stripped.empty()) continue;
        if (!stripped.empty() && stripped[0] == '#') continue;
        size_t eq = stripped.find('=');
        if (eq == std::string::npos) continue;
        std::string key = stripped.substr(0, eq);
        std::string val = stripped.substr(eq + 1);
        trim_a(key);
        trim_a(val);

        if (key == "max_files_display") {
            long long v;
            if (py_parse_int(val, v)) {
                if (v < 1) v = 1;
                if (v > 500) v = 500;
                cfg.max_files_display = (int)v;
            }
        } else if (key == "run_in_background") {
            cfg.run_in_background = py_parse_bool(val);
        } else if (key == "refresh_interval_seconds") {
            long long v;
            if (py_parse_int(val, v)) {
                if (v < 10) v = 10;
                if (v > 86400) v = 86400;
                cfg.refresh_interval_seconds = (int)v;
            }
        } else if (key == "show_location") {
            cfg.show_location = py_parse_bool(val);
        } else if (key == "hold_duration") {
            double v;
            if (py_parse_float(val, v)) {
                if (v < 0.25) v = 0.25;
                if (v > 2.0) v = 2.0;
                cfg.hold_duration = v;
            }
        }
        // Tanda D: atajo de DOS teclas para mostrar la ventana (0/0 o
        // ausentes = sin atajo; misma máscara de bits que CapturaAltC.cfg).
        else if (key == "hotkey_modifiers") {
            long long v;
            if (py_parse_int(val, v)) {
                cfg.hotkey_modifiers =
                    (int)(v & (MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN));
            }
        } else if (key == "hotkey_virtual_key") {
            long long v;
            if (py_parse_int(val, v)) {
                if (v < 0) v = 0;
                if (v > 255) v = 255;
                cfg.hotkey_virtual_key = (int)v;
            }
        }
    }

    // Clamp final.
    if (cfg.max_files_display < 1) cfg.max_files_display = 1;
    if (cfg.max_files_display > 500) cfg.max_files_display = 500;
    if (cfg.refresh_interval_seconds < 10) cfg.refresh_interval_seconds = 10;
    if (cfg.refresh_interval_seconds > 86400) cfg.refresh_interval_seconds = 86400;
    if (cfg.hold_duration < 0.25) cfg.hold_duration = 0.25;
    if (cfg.hold_duration > 2.0) cfg.hold_duration = 2.0;

    return cfg;
}

void save_recientes_native(const RecientesNative& in) {
    RecientesNative c = in;
    if (c.max_files_display < 1) c.max_files_display = 1;
    if (c.max_files_display > 500) c.max_files_display = 500;
    if (c.refresh_interval_seconds < 10) c.refresh_interval_seconds = 10;
    if (c.refresh_interval_seconds > 86400) c.refresh_interval_seconds = 86400;
    if (c.hold_duration < 0.25) c.hold_duration = 0.25;
    if (c.hold_duration > 2.0) c.hold_duration = 2.0;
    // Tanda D: clamps del atajo (mismo criterio que el módulo: bits
    // soportados y vk 0-255; 0/0 = sin atajo, NO se fuerza un default).
    c.hotkey_modifiers &= (MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN);
    if (c.hotkey_virtual_key < 0) c.hotkey_virtual_key = 0;
    if (c.hotkey_virtual_key > 255) c.hotkey_virtual_key = 255;

    std::wstring path = recientes_txt_path();
    std::string blob = read_raw_bytes(path);

    std::vector<std::string> rawLines;
    if (!blob.empty()) {
        size_t start = 0;
        while (start < blob.size()) {
            size_t nl = blob.find('\n', start);
            std::string line = (nl == std::string::npos) ? blob.substr(start) : blob.substr(start, nl - start);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            rawLines.push_back(line);
            if (nl == std::string::npos) break;
            start = nl + 1;
        }
    }

    std::string vals[7];
    vals[0] = std::to_string(c.max_files_display);
    vals[1] = c.run_in_background ? "true" : "false";
    vals[2] = std::to_string(c.refresh_interval_seconds);
    vals[3] = c.show_location ? "true" : "false";
    vals[4] = py_float_repr(c.hold_duration);
    vals[5] = std::to_string(c.hotkey_modifiers);
    vals[6] = std::to_string(c.hotkey_virtual_key);

    std::vector<std::string> out;
    bool seen[7] = {false, false, false, false, false, false, false};
    for (const std::string& raw : rawLines) {
        int idx = known_key_index(raw);
        if (idx >= 0) {
            size_t e = raw.find('=');
            std::string key = raw.substr(0, e);
            trim_a(key);
            out.push_back(key + "=" + vals[idx]);
            seen[idx] = true;
        } else {
            out.push_back(raw);
        }
    }
    for (int i = 0; i < 7; ++i) {
        if (!seen[i]) out.push_back(std::string(kValidKeys[i]) + "=" + vals[i]);
    }

    // Write with LF endings, no BOM.
    std::string data;
    for (size_t i = 0; i < out.size(); ++i) {
        data += out[i];
        data += '\n';
    }

    atomic_write_bytes(path, data);
}

// ===========================================================================
// Hotkey helpers
// ===========================================================================
bool hotkey_to_label(int modifiers, int vk, std::wstring* out) {
    if (out == nullptr) return false;
    if (vk < 1 || vk > 255) return false;
    std::wstring result;
    if ((modifiers & 2) != 0) result += L"Ctrl+";   // MOD_CONTROL
    if ((modifiers & 1) != 0) result += L"Alt+";     // MOD_ALT
    if ((modifiers & 4) != 0) result += L"Shift+";   // MOD_SHIFT
    if ((modifiers & 8) != 0) result += L"Win+";     // MOD_WIN
    result += virtual_key_name((UINT)vk);
    *out = result;
    return true;
}

// label_to_hotkey fue eliminada en la Tanda E: convertía el texto de los
// EDIT de los atajos de captura a mods+vk y su único llamador era
// ConfigDialog::save_to_config. Con el flujo de DOS teclas
// (venta::capture_two_key_hotkey, ids de PRUEBA 4 y 5) los atajos viven en
// miembros de ConfigDialog y ya no se parsea etiqueta alguna.
// hotkey_to_label sigue viva: la usan las etiquetas de captura
// (set_cap_hotkey_label/set_cap_grab_hotkey_label) y de recientes
// (set_rec_hotkey_label).

} // namespace stage