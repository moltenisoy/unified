// Copiado de venta/shelltest/captura.cpp (Nov 6) como Captura.cpp para el
// motor de gestos en proceso de Unified.exe. Puntos de integracion tocados:
//  - Sin cambios de logica: todas las funciones CapturaModulo* y el bucle de
//    mensajes son identicos al original.
//  - Incluye "captura.h" y "captura_resources.h" de esta carpeta (copias).
//  - OLINGUANNotificar (puente de notificaciones) sigue resolviendo a la
//    definicion de GestureEngine.cpp; con VENTA_STANDALONE_TRAY=0 no hay icono
//    de bandeja propio y las notificaciones de globo se omiten (igual que el
//    original cuando no hay tray).
//  - Anadido CapturaModuloRutaConfig() (declarado en la copia de captura.h)
//    para exponer la ruta de CapturaAltC.cfg via venta::captura_config_file_path().
//  - Anadido CapturaModuloRecargarAjustes(): relee CapturaAltC.cfg y, si el
//    modulo esta activo, desregistra/re-registra Alt+C y Alt+R en el hilo del
//    modulo (RegisterHotKey es afin al hilo que registra).
//  - Los atajos (RegisterHotKey de CapturaModuloIniciar) se registran sobre la
//    ventana propia del modulo, creada en el hilo del motor con bucle de
//    mensajes: misma afinidad de hilo que en la DLL original (WM_HOTKEY llega
//    al bucle de ese hilo).
//  - El icono IDI_APP_ICON y el dialogo IDD_HOTKEY siguen definidos en
//    hotkey.rc (copiado a esta carpeta junto a 1.ico; se compila con rc en la
//    build final).
//  - Auditoria (Dic 2026): cierre de sesion con WM_QUERYENDSESSION/WM_ENDSESSION
//    que finaliza la grabacion antes del apagado; la grabacion escribe a un
//    temporal y solo se renombra tras un Finalize correcto; audio capturado con
//    el mix real de WASAPI y downmix a estereo; timestamps de video por QPC. El
//    atajo de captura ocupado ya no aborta el modulo (modo degradado).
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

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <gdiplus.h>

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <codecapi.h>
#include <timeapi.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <ksmedia.h>

#include "captura.h"
#include "captura_resources.h"

#include <atomic>
#include <cwchar>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#ifdef _MSC_VER
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "winmm.lib")
#endif

namespace {

#if defined(CAPTURA_SETTINGS_PORTABLE)
constexpr wchar_t kAppTitle[] = L"Captura de pantalla (Portable)";
#elif defined(CAPTURA_RECORDING_COMPAT) && !defined(UNIFIED_INTEGRATED)
// El modo AVI tambien se compila en Unified, pero alli el titulo sigue siendo
// el de la aplicacion integrada (no el de la edicion "Universal").
constexpr wchar_t kAppTitle[] = L"Captura de pantalla (Universal)";
#else
constexpr wchar_t kAppTitle[] = L"Captura de pantalla";
#endif
constexpr wchar_t kWindowClass[] = L"CapturaAltC.HiddenWindow";
constexpr wchar_t kMutexName[] = L"Local\\CapturaAltC.SingleInstance";
constexpr wchar_t kSettingsFileName[] = L"CapturaAltC.cfg";

constexpr UINT kTrayIconId = 1;
constexpr UINT kHotkeyId = 1;
constexpr UINT kRecordHotkeyId = 2;
constexpr UINT WM_TRAYICON = WM_APP + 1;
constexpr UINT WM_RECORDING_DONE = WM_APP + 2;
// Recarga de ajustes pedida desde otro hilo (IPC de los Ajustes unificados).
constexpr UINT WM_RELOAD_SETTINGS = WM_APP + 3;
constexpr UINT kTimerTickId = 1;
constexpr DWORD kReloadSettingsTimeoutMs = 5000;
// Espera maxima para que la grabacion en curso termine de escribir el indice
// del archivo antes de que Windows cierre la sesion (apagado/reinicio).
constexpr DWORD kSessionEndRecordingTimeoutMs = 5000;
// Maximo de fotogramas repetidos que el modo AVI puede insertar de golpe para
// mantener la duracion del video cuando un fotograma llega tarde.
constexpr unsigned int kMaxCompatFillFrames = 30;

// Contexto de la recarga sincronica pedida desde otro hilo. Vive en el heap y
// su propiedad es COMPARTIDA: el emisor conserva un shared_ptr mientras espera
// y el receptor toma otro al procesar WM_RELOAD_SETTINGS. Asi ningun lado lee
// un objeto ya liberado aunque el otro haya abandonado la espera.
// 'doneReceiver' es un duplicado del evento del emisor (DuplicateHandle): el
// receptor solo toca SU handle, por lo que cerrar el handle del emisor nunca
// le deja senalando un handle cerrado o reutilizado. 'abandoned' indica que el
// emisor dejo de esperar (timeout/fallo) para que el receptor no escriba ni
// senale un resultado que nadie va a consumir.
struct ReloadSettingsContext {
    HANDLE doneReceiver = nullptr;              // duplicado; propiedad del receptor
    std::atomic<bool> ok{false};
    std::atomic<bool> abandoned{false};
};

constexpr UINT kDefaultHotkeyModifiers = MOD_ALT;
constexpr UINT kDefaultHotkeyVirtualKey = 'C';
constexpr UINT kDefaultRecordHotkeyModifiers = MOD_ALT;
constexpr UINT kDefaultRecordHotkeyVirtualKey = 'R';

constexpr wchar_t kTimerWindowClass[] = L"CapturaAltC.RecTimer";
constexpr wchar_t kInputDialogClass[] = L"CapturaAltC.InputDialog";

// WDA_EXCLUDEFROMCAPTURE: la ventana se ve en el monitor pero no sale en las
// capturas/grabaciones de pantalla (Windows 10 2004 o superior).
constexpr DWORD kDisplayAffinityExcludeFromCapture = 0x00000011;

constexpr DWORD kMaxRecordingSizeMbLimit = 1000000;

constexpr int kRecordingQualityLow = 0;
constexpr int kRecordingQualityMedium = 1;
constexpr int kRecordingQualityNative = 2;

constexpr int kTimerCornerTopLeft = 0;
constexpr int kTimerCornerTopRight = 1;
constexpr int kTimerCornerBottomLeft = 2;
constexpr int kTimerCornerBottomRight = 3;

constexpr UINT IDM_TOGGLE_NOTIFICATION = 1001;
constexpr UINT IDM_CHANGE_HOTKEY = 1002;
constexpr UINT IDM_CHOOSE_FOLDER = 1003;
constexpr UINT IDM_CLOSE = 1004;

constexpr UINT IDM_REC_TOGGLE = 1005;
constexpr UINT IDM_REC_CHANGE_HOTKEY = 1006;
constexpr UINT IDM_REC_CHOOSE_FOLDER = 1007;
constexpr UINT IDM_REC_NOTIFICATION = 1008;
constexpr UINT IDM_REC_TIMER_VISIBLE = 1009;
constexpr UINT IDM_REC_TIMER_TOP_LEFT = 1010;
constexpr UINT IDM_REC_TIMER_TOP_RIGHT = 1011;
constexpr UINT IDM_REC_TIMER_BOTTOM_LEFT = 1012;
constexpr UINT IDM_REC_TIMER_BOTTOM_RIGHT = 1013;
constexpr UINT IDM_REC_FPS_30 = 1014;
constexpr UINT IDM_REC_FPS_60 = 1015;
constexpr UINT IDM_REC_QUALITY_LOW = 1016;
constexpr UINT IDM_REC_QUALITY_MEDIUM = 1017;
constexpr UINT IDM_REC_QUALITY_NATIVE = 1018;
constexpr UINT IDM_REC_MAXSIZE_NONE = 1019;
constexpr UINT IDM_REC_MAXSIZE_50 = 1020;
constexpr UINT IDM_REC_MAXSIZE_100 = 1021;
constexpr UINT IDM_REC_MAXSIZE_250 = 1022;
constexpr UINT IDM_REC_MAXSIZE_500 = 1023;
constexpr UINT IDM_REC_MAXSIZE_1000 = 1024;
constexpr UINT IDM_REC_MAXSIZE_2000 = 1025;
constexpr UINT IDM_REC_MAXSIZE_CUSTOM = 1026;
constexpr UINT IDM_REC_AUDIO = 1027;

constexpr UINT_PTR IDC_INPUT_LABEL = 300;
constexpr UINT_PTR IDC_INPUT_EDIT = 301;
constexpr UINT_PTR IDC_INPUT_HINT = 302;

HINSTANCE g_instance = nullptr;
HICON g_appIcon = nullptr;
NOTIFYICONDATAW g_tray = {};
bool g_trayAdded = false;
UINT g_taskbarCreatedMessage = 0;
ULONG_PTR g_gdiplusToken = 0;
HWND g_mainWindow = nullptr;
bool g_capturaActivo = false;

UINT g_hotkeyModifiers = kDefaultHotkeyModifiers;
UINT g_hotkeyVirtualKey = kDefaultHotkeyVirtualKey;
bool g_notificationsEnabled = true;
bool g_hotkeyDialogOpen = false;
std::wstring g_captureDirectory;
std::wstring g_settingsFilePath;

UINT g_recHotkeyModifiers = kDefaultRecordHotkeyModifiers;
UINT g_recHotkeyVirtualKey = kDefaultRecordHotkeyVirtualKey;
bool g_recHotkeyRegistered = false;
bool g_recNotificationsEnabled = true;
bool g_recTimerVisible = true;
int g_recTimerCorner = kTimerCornerTopLeft;
DWORD g_recFps = 30;
int g_recQuality = kRecordingQualityNative;
DWORD g_recMaxSizeMb = 0;
bool g_recAudioEnabled = true;
std::wstring g_recordingDirectory;

HWND g_timerWindow = nullptr;
LARGE_INTEGER g_recordingStartTime = {};
std::atomic<bool> g_recordingActive{false};
std::atomic<bool> g_recordingStopRequested{false};
// El sistema esta cerrando la sesion: se finaliza la grabacion sin avisos.
std::atomic<bool> g_sessionEnding{false};
HANDLE g_recordingThread = nullptr;

void EnableHighDpiAwareness()
{
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        using SetProcessDpiAwarenessContextFn = BOOL(WINAPI*)(HANDLE);
        auto setContext = reinterpret_cast<SetProcessDpiAwarenessContextFn>(
            GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
        if (setContext) {
            // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
            const HANDLE perMonitorV2 = reinterpret_cast<HANDLE>(static_cast<INT_PTR>(-4));
            if (setContext(perMonitorV2)) {
                return;
            }
        }

        using SetProcessDPIAwareFn = BOOL(WINAPI*)();
        auto setAware = reinterpret_cast<SetProcessDPIAwareFn>(
            GetProcAddress(user32, "SetProcessDPIAware"));
        if (setAware) {
            setAware();
        }
    }
}

bool IsExistingDirectory(const std::wstring& path)
{
    if (path.empty()) {
        return false;
    }
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
        (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool IsValidHotkey(UINT modifiers, UINT virtualKey)
{
    const UINT supportedModifiers = MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN;
    return modifiers != 0 && (modifiers & ~supportedModifiers) == 0 &&
        virtualKey != 0 && virtualKey != VK_ESCAPE && virtualKey <= 0xFF;
}

bool ModifierFromVirtualKey(UINT virtualKey, UINT& modifier)
{
    switch (virtualKey) {
    case VK_CONTROL:
    case VK_LCONTROL:
    case VK_RCONTROL:
        modifier = MOD_CONTROL;
        return true;
    case VK_MENU:
    case VK_LMENU:
    case VK_RMENU:
        modifier = MOD_ALT;
        return true;
    case VK_SHIFT:
    case VK_LSHIFT:
    case VK_RSHIFT:
        modifier = MOD_SHIFT;
        return true;
    default:
        return false;
    }
}

std::wstring ModifierName(UINT modifier)
{
    switch (modifier) {
    case MOD_CONTROL:
        return L"Ctrl";
    case MOD_ALT:
        return L"Alt";
    case MOD_SHIFT:
        return L"Shift";
    case MOD_WIN:
        return L"Win";
    default:
        return L"?";
    }
}

bool IsExtendedVirtualKey(UINT virtualKey)
{
    switch (virtualKey) {
    case VK_INSERT:
    case VK_DELETE:
    case VK_HOME:
    case VK_END:
    case VK_PRIOR:
    case VK_NEXT:
    case VK_LEFT:
    case VK_RIGHT:
    case VK_UP:
    case VK_DOWN:
    case VK_NUMLOCK:
    case VK_DIVIDE:
    case VK_RCONTROL:
    case VK_RMENU:
    case VK_LWIN:
    case VK_RWIN:
    case VK_APPS:
        return true;
    default:
        return false;
    }
}

std::wstring VirtualKeyName(UINT virtualKey)
{
    if ((virtualKey >= 'A' && virtualKey <= 'Z') ||
        (virtualKey >= '0' && virtualKey <= '9')) {
        return std::wstring(1, static_cast<wchar_t>(virtualKey));
    }

    if (virtualKey >= VK_NUMPAD0 && virtualKey <= VK_NUMPAD9) {
        return L"Num " + std::to_wstring(virtualKey - VK_NUMPAD0);
    }

    const UINT scanCode = MapVirtualKeyW(virtualKey, MAPVK_VK_TO_VSC);
    LONG keyData = static_cast<LONG>(scanCode) << 16;
    if (IsExtendedVirtualKey(virtualKey)) {
        keyData |= (1L << 24);
    }

    wchar_t name[64] = {};
    if (GetKeyNameTextW(keyData, name, ARRAYSIZE(name)) > 0) {
        return name;
    }

    wchar_t fallback[32] = {};
    swprintf_s(fallback, L"VK 0x%02X", virtualKey);
    return fallback;
}

std::wstring FormatHotkey(UINT modifiers, UINT virtualKey)
{
    std::wstring result;
    if ((modifiers & MOD_CONTROL) != 0) {
        result += L"Ctrl+";
    }
    if ((modifiers & MOD_ALT) != 0) {
        result += L"Alt+";
    }
    if ((modifiers & MOD_SHIFT) != 0) {
        result += L"Shift+";
    }
    if ((modifiers & MOD_WIN) != 0) {
        result += L"Win+";
    }
    result += VirtualKeyName(virtualKey);
    return result;
}

std::wstring JoinPath(std::wstring directory, const std::wstring& file)
{
    if (!directory.empty() && directory.back() != L'\\' && directory.back() != L'/') {
        directory.push_back(L'\\');
    }
    directory += file;
    return directory;
}

std::wstring GetExecutableDirectory()
{
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = GetModuleFileNameW(nullptr, path.data(),
            static_cast<DWORD>(path.size()));
        if (length == 0) {
            return {};
        }
        if (length < path.size()) {
            path.resize(length);
            break;
        }
        if (path.size() >= 32768) {
            return {};
        }
        path.resize(path.size() * 2);
    }

    const size_t separator = path.find_last_of(L"\\/");
    if (separator == std::wstring::npos) {
        return {};
    }
    return path.substr(0, separator);
}

bool InitializeSettingsStorage()
{
#ifdef CAPTURA_SETTINGS_PORTABLE
    const std::wstring directory = GetExecutableDirectory();
    if (directory.empty()) {
        return false;
    }
    g_settingsFilePath = JoinPath(directory, kSettingsFileName);
    return true;
#else
    PWSTR rawPath = nullptr;
    const HRESULT hr = SHGetKnownFolderPath(FOLDERID_RoamingAppData,
        KF_FLAG_DEFAULT, nullptr, &rawPath);
    if (FAILED(hr) || rawPath == nullptr) {
        if (rawPath != nullptr) {
            CoTaskMemFree(rawPath);
        }
        return false;
    }

    const std::wstring appData = rawPath;
    CoTaskMemFree(rawPath);

    const std::wstring directory = JoinPath(appData, L"CapturaAltC");
    if (!CreateDirectoryW(directory.c_str(), nullptr)) {
        const DWORD error = GetLastError();
        if (error != ERROR_ALREADY_EXISTS || !IsExistingDirectory(directory)) {
            return false;
        }
    }

    g_settingsFilePath = JoinPath(directory, kSettingsFileName);
    return true;
#endif
}

std::string WideToUtf8(const std::wstring& text)
{
    if (text.empty()) {
        return {};
    }

    const int required = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
        text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (required <= 0) {
        return {};
    }

    std::string result(static_cast<size_t>(required), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
            text.data(), static_cast<int>(text.size()),
            result.data(), required, nullptr, nullptr) != required) {
        return {};
    }
    return result;
}

bool Utf8ToWide(const std::string& text, std::wstring& result)
{
    if (text.empty()) {
        result.clear();
        return true;
    }

    const int required = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
        text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (required <= 0) {
        return false;
    }

    std::wstring converted(static_cast<size_t>(required), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
            text.data(), static_cast<int>(text.size()),
            converted.data(), required) != required) {
        return false;
    }

    result = converted;
    return true;
}

bool ReadSettingsFile(const std::wstring& path, std::wstring& text)
{
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }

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
        const DWORD remaining = static_cast<DWORD>(bytes.size() - totalRead);
        if (!ReadFile(file, bytes.data() + totalRead, remaining, &bytesRead, nullptr)) {
            readOk = false;
            break;
        }
        if (bytesRead == 0) {
            break;
        }
        totalRead += bytesRead;
    }
    CloseHandle(file);

    if (!readOk || totalRead != bytes.size()) {
        return false;
    }

    size_t offset = 0;
    if (bytes.size() >= 3 &&
        static_cast<unsigned char>(bytes[0]) == 0xEF &&
        static_cast<unsigned char>(bytes[1]) == 0xBB &&
        static_cast<unsigned char>(bytes[2]) == 0xBF) {
        offset = 3;
    }

    std::string utf8(bytes.begin(), bytes.end());
    if (offset > 0) {
        utf8.erase(0, offset);
    }
    return Utf8ToWide(utf8, text);
}

bool WriteAllToFile(HANDLE file, const void* data, DWORD size)
{
    const auto* bytes = static_cast<const BYTE*>(data);
    DWORD totalWritten = 0;
    while (totalWritten < size) {
        DWORD written = 0;
        if (!WriteFile(file, bytes + totalWritten, size - totalWritten, &written, nullptr) ||
            written == 0) {
            return false;
        }
        totalWritten += written;
    }
    return true;
}

bool WriteSettingsFile(const std::wstring& path, const std::wstring& content)
{
    const std::string utf8 = WideToUtf8(content);
    if (utf8.empty()) {
        return false;
    }

    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }

    const BYTE bom[3] = { 0xEF, 0xBB, 0xBF };
    bool writeOk = WriteAllToFile(file, bom, sizeof(bom));
    if (writeOk) {
        writeOk = WriteAllToFile(file, utf8.data(), static_cast<DWORD>(utf8.size()));
    }
    CloseHandle(file);
    return writeOk;
}

bool ParseDword(const std::wstring& text, DWORD& value)
{
    if (text.empty()) {
        return false;
    }

    wchar_t* end = nullptr;
    const unsigned long parsed = std::wcstoul(text.c_str(), &end, 10);
    if (end == text.c_str() || end == nullptr || *end != L'\0') {
        return false;
    }

    value = static_cast<DWORD>(parsed);
    return true;
}

bool LoadSettings()
{
    if (g_settingsFilePath.empty() && !InitializeSettingsStorage()) {
        return false;
    }

    std::wstring content;
    if (!ReadSettingsFile(g_settingsFilePath, content)) {
        return false;
    }

    bool hasNotification = false;
    DWORD notificationValue = 0;
    bool hasModifiers = false;
    DWORD modifiers = 0;
    bool hasVirtualKey = false;
    DWORD virtualKey = 0;
    std::wstring captureDirectory;

    bool hasRecNotification = false;
    DWORD recNotificationValue = 0;
    bool hasRecModifiers = false;
    DWORD recModifiers = 0;
    bool hasRecVirtualKey = false;
    DWORD recVirtualKey = 0;
    bool hasRecTimerVisible = false;
    DWORD recTimerVisible = 0;
    bool hasRecTimerCorner = false;
    DWORD recTimerCorner = 0;
    bool hasRecFps = false;
    DWORD recFps = 0;
    bool hasRecQuality = false;
    DWORD recQuality = 0;
    bool hasRecMaxSize = false;
    DWORD recMaxSize = 0;
    bool hasRecAudio = false;
    DWORD recAudio = 0;
    std::wstring recordingDirectory;

    size_t position = 0;
    while (position < content.size()) {
        const size_t end = content.find(L'\n', position);
        std::wstring line = content.substr(position,
            end == std::wstring::npos ? std::wstring::npos : end - position);
        if (!line.empty() && line.back() == L'\r') {
            line.pop_back();
        }

        if (!line.empty() && line.front() != L'#') {
            const size_t separator = line.find(L'=');
            if (separator != std::wstring::npos) {
                const std::wstring key = line.substr(0, separator);
                const std::wstring value = line.substr(separator + 1);

                if (key == L"MostrarNotificacion" && (value == L"0" || value == L"1")) {
                    notificationValue = value == L"1" ? 1u : 0u;
                    hasNotification = true;
                } else if (key == L"HotkeyModifiers" && ParseDword(value, modifiers)) {
                    hasModifiers = true;
                } else if (key == L"HotkeyVirtualKey" && ParseDword(value, virtualKey)) {
                    hasVirtualKey = true;
                } else if (key == L"CarpetaCapturas") {
                    captureDirectory = value;
                } else if (key == L"NotificacionGrabacion" && (value == L"0" || value == L"1")) {
                    recNotificationValue = value == L"1" ? 1u : 0u;
                    hasRecNotification = true;
                } else if (key == L"GrabHotkeyModifiers" && ParseDword(value, recModifiers)) {
                    hasRecModifiers = true;
                } else if (key == L"GrabHotkeyVirtualKey" && ParseDword(value, recVirtualKey)) {
                    hasRecVirtualKey = true;
                } else if (key == L"MostrarTimerGrabacion" && (value == L"0" || value == L"1")) {
                    recTimerVisible = value == L"1" ? 1u : 0u;
                    hasRecTimerVisible = true;
                } else if (key == L"PosicionTimerGrabacion" && ParseDword(value, recTimerCorner)) {
                    hasRecTimerCorner = true;
                } else if (key == L"FpsGrabacion" && ParseDword(value, recFps)) {
                    hasRecFps = true;
                } else if (key == L"CalidadGrabacion" && ParseDword(value, recQuality)) {
                    hasRecQuality = true;
                } else if (key == L"TamanoMaximoGrabacionMb" && ParseDword(value, recMaxSize)) {
                    hasRecMaxSize = true;
                } else if (key == L"AudioGrabacion" && (value == L"0" || value == L"1")) {
                    recAudio = value == L"1" ? 1u : 0u;
                    hasRecAudio = true;
                } else if (key == L"CarpetaGrabaciones") {
                    recordingDirectory = value;
                }
            }
        }

        if (end == std::wstring::npos) {
            break;
        }
        position = end + 1;
    }

    if (hasNotification) {
        g_notificationsEnabled = notificationValue != 0;
    }
    if (hasModifiers && hasVirtualKey && IsValidHotkey(modifiers, virtualKey)) {
        g_hotkeyModifiers = modifiers;
        g_hotkeyVirtualKey = virtualKey;
    }
    if (!captureDirectory.empty() && IsExistingDirectory(captureDirectory)) {
        g_captureDirectory = captureDirectory;
    }

    if (hasRecNotification) {
        g_recNotificationsEnabled = recNotificationValue != 0;
    }
    if (hasRecModifiers && hasRecVirtualKey && IsValidHotkey(recModifiers, recVirtualKey)) {
        g_recHotkeyModifiers = recModifiers;
        g_recHotkeyVirtualKey = recVirtualKey;
    }
    if (hasRecTimerVisible) {
        g_recTimerVisible = recTimerVisible != 0;
    }
    if (hasRecTimerCorner && recTimerCorner <= 3) {
        g_recTimerCorner = static_cast<int>(recTimerCorner);
    }
    if (hasRecFps && (recFps == 30 || recFps == 60)) {
        g_recFps = recFps;
    }
    if (hasRecQuality && recQuality <= 2) {
        g_recQuality = static_cast<int>(recQuality);
    }
    if (hasRecMaxSize && recMaxSize <= kMaxRecordingSizeMbLimit) {
        g_recMaxSizeMb = recMaxSize;
    }
    if (hasRecAudio) {
        g_recAudioEnabled = recAudio != 0;
    }
    if (!recordingDirectory.empty() && IsExistingDirectory(recordingDirectory)) {
        g_recordingDirectory = recordingDirectory;
    }

    return true;
}

bool SaveSettings()
{
    if (g_settingsFilePath.empty() && !InitializeSettingsStorage()) {
        return false;
    }

    std::wstring content =
        L"# Configuracion de Captura de pantalla\r\n"
        L"# 1 = activado, 0 = desactivado\r\n"
        L"# PosicionTimerGrabacion: 0=arriba izq., 1=arriba der., 2=abajo izq., 3=abajo der.\r\n"
        L"# CalidadGrabacion: 0=baja, 1=media, 2=nativa\r\n"
        L"# FpsGrabacion: 30 o 60\r\n"
        L"# TamanoMaximoGrabacionMb: 0 = sin limite\r\n"
        L"MostrarNotificacion=";
    content += g_notificationsEnabled ? L"1" : L"0";
    content += L"\r\nHotkeyModifiers=";
    content += std::to_wstring(g_hotkeyModifiers);
    content += L"\r\nHotkeyVirtualKey=";
    content += std::to_wstring(g_hotkeyVirtualKey);
    content += L"\r\n";
    if (!g_captureDirectory.empty()) {
        content += L"CarpetaCapturas=";
        content += g_captureDirectory;
        content += L"\r\n";
    }
    content += L"NotificacionGrabacion=";
    content += g_recNotificationsEnabled ? L"1" : L"0";
    content += L"\r\nGrabHotkeyModifiers=";
    content += std::to_wstring(g_recHotkeyModifiers);
    content += L"\r\nGrabHotkeyVirtualKey=";
    content += std::to_wstring(g_recHotkeyVirtualKey);
    content += L"\r\nMostrarTimerGrabacion=";
    content += g_recTimerVisible ? L"1" : L"0";
    content += L"\r\nPosicionTimerGrabacion=";
    content += std::to_wstring(static_cast<unsigned long>(g_recTimerCorner));
    content += L"\r\nFpsGrabacion=";
    content += std::to_wstring(g_recFps);
    content += L"\r\nCalidadGrabacion=";
    content += std::to_wstring(static_cast<unsigned long>(g_recQuality));
    content += L"\r\nTamanoMaximoGrabacionMb=";
    content += std::to_wstring(g_recMaxSizeMb);
    content += L"\r\nAudioGrabacion=";
    content += g_recAudioEnabled ? L"1" : L"0";
    content += L"\r\n";
    if (!g_recordingDirectory.empty()) {
        content += L"CarpetaGrabaciones=";
        content += g_recordingDirectory;
        content += L"\r\n";
    }

    return WriteSettingsFile(g_settingsFilePath, content);
}

bool GetDesktopDirectory(std::wstring& desktop, std::wstring& error)
{
    PWSTR rawPath = nullptr;
    const HRESULT hr = SHGetKnownFolderPath(FOLDERID_Desktop, KF_FLAG_DEFAULT, nullptr, &rawPath);
    if (FAILED(hr) || rawPath == nullptr) {
        if (rawPath != nullptr) {
            CoTaskMemFree(rawPath);
        }
        error = L"No se pudo obtener la ruta del Escritorio.";
        return false;
    }

    desktop = rawPath;
    CoTaskMemFree(rawPath);
    return true;
}

bool GetCaptureDirectory(std::wstring& directory, std::wstring& error)
{
    if (IsExistingDirectory(g_captureDirectory)) {
        directory = g_captureDirectory;
        return true;
    }

    return GetDesktopDirectory(directory, error);
}

bool GetRecordingDirectory(std::wstring& directory, std::wstring& error)
{
    if (IsExistingDirectory(g_recordingDirectory)) {
        directory = g_recordingDirectory;
        return true;
    }

    return GetDesktopDirectory(directory, error);
}

bool GetPrimaryMonitorBounds(RECT& bounds, std::wstring& error)
{
    HMONITOR monitor = MonitorFromWindow(GetDesktopWindow(), MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO monitorInfo = {};
    monitorInfo.cbSize = sizeof(monitorInfo);
    if (!GetMonitorInfoW(monitor, &monitorInfo)) {
        error = L"No se pudo obtener la información del monitor principal.";
        return false;
    }

    bounds = monitorInfo.rcMonitor;
    return true;
}

std::wstring MakeUniqueFilePath(const std::wstring& directory,
    const std::wstring& prefix, const std::wstring& extension)
{
    SYSTEMTIME now = {};
    GetLocalTime(&now);

    wchar_t baseName[96] = {};
    swprintf_s(baseName, L"%s_%04u-%02u-%02u_%02u-%02u-%02u_%03u",
        prefix.c_str(), now.wYear, now.wMonth, now.wDay,
        now.wHour, now.wMinute, now.wSecond, now.wMilliseconds);

    for (unsigned int suffix = 0;; ++suffix) {
        std::wstring fileName = baseName;
        if (suffix != 0) {
            fileName += L"_";
            fileName += std::to_wstring(suffix);
        }
        fileName += L".";
        fileName += extension;

        const std::wstring fullPath = JoinPath(directory, fileName);
        if (GetFileAttributesW(fullPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
            return fullPath;
        }
    }
}

std::wstring FileExtensionWithDot(const std::wstring& path)
{
    const size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos) {
        return {};
    }
    const size_t slash = path.find_last_of(L"\\/");
    if (slash != std::wstring::npos && dot < slash) {
        return {};
    }
    return path.substr(dot);
}

std::wstring InsertFileNameSuffix(const std::wstring& path, const std::wstring& suffix)
{
    const size_t dot = path.find_last_of(L'.');
    const size_t slash = path.find_last_of(L"\\/");
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) {
        return path + suffix;
    }
    return path.substr(0, dot) + suffix + path.substr(dot);
}

std::wstring ReplaceFileExtension(const std::wstring& path, const std::wstring& extension)
{
    const size_t dot = path.find_last_of(L'.');
    const size_t slash = path.find_last_of(L"\\/");
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) {
        return path + extension;
    }
    return path.substr(0, dot) + extension;
}

// Nombre de trabajo de la grabacion: se escribe siempre a un temporal y solo
// se renombra al nombre definitivo cuando Finalize termina bien. ".tmp" se
// inserta ANTES de la extension para que Media Foundation siga eligiendo el
// contenedor por ella (.mp4) y el modo AVI derive su .avi correctamente.
std::wstring MakeRecordingWorkPath(const std::wstring& finalPath)
{
    return InsertFileNameSuffix(finalPath, L".tmp");
}

// Renombra el temporal al nombre definitivo sin sobrescribir nada: si el
// destino aparecio mientras se grababa se prueban sufijos _1, _2, ... Si no
// se puede mover a ningun nombre se conserva el temporal (el video sigue
// siendo valido y el llamador informa de su ruta).
bool CommitRecordingFile(const std::wstring& workPath,
    const std::wstring& desiredPath, std::wstring& finalPath)
{
    for (unsigned int suffix = 0; suffix < 1000; ++suffix) {
        const std::wstring candidate = suffix == 0
            ? desiredPath
            : InsertFileNameSuffix(desiredPath, L"_" + std::to_wstring(suffix));
        if (MoveFileExW(workPath.c_str(), candidate.c_str(), MOVEFILE_WRITE_THROUGH)) {
            finalPath = candidate;
            return true;
        }
        const DWORD error = GetLastError();
        if (error != ERROR_ALREADY_EXISTS && error != ERROR_FILE_EXISTS) {
            break;
        }
    }
    return false;
}

bool GetJpegEncoderClsid(CLSID& clsid)
{
    UINT encoderCount = 0;
    UINT bufferSize = 0;
    if (Gdiplus::GetImageEncodersSize(&encoderCount, &bufferSize) != Gdiplus::Ok || bufferSize == 0) {
        return false;
    }

    std::vector<BYTE> buffer(bufferSize);
    auto* encoders = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buffer.data());
    if (Gdiplus::GetImageEncoders(encoderCount, bufferSize, encoders) != Gdiplus::Ok) {
        return false;
    }

    for (UINT i = 0; i < encoderCount; ++i) {
        if (encoders[i].MimeType != nullptr &&
            wcscmp(encoders[i].MimeType, L"image/jpeg") == 0) {
            clsid = encoders[i].Clsid;
            return true;
        }
    }
    return false;
}

bool SaveJpeg(Gdiplus::Bitmap& bitmap, const std::wstring& path, std::wstring& error)
{
    CLSID jpegClsid = {};
    if (!GetJpegEncoderClsid(jpegClsid)) {
        error = L"No se encontró el codificador JPEG de Windows.";
        return false;
    }

    ULONG quality = 100;
    Gdiplus::EncoderParameters parameters = {};
    parameters.Count = 1;
    parameters.Parameter[0].Guid = Gdiplus::EncoderQuality;
    parameters.Parameter[0].Type = Gdiplus::EncoderParameterValueTypeLong;
    parameters.Parameter[0].NumberOfValues = 1;
    parameters.Parameter[0].Value = &quality;

    if (bitmap.Save(path.c_str(), &jpegClsid, &parameters) != Gdiplus::Ok) {
        error = L"No se pudo escribir el archivo JPG en la carpeta de capturas.";
        return false;
    }
    return true;
}

bool CapturePrimaryScreen(std::wstring& savedPath, std::wstring& error)
{
    HMONITOR monitor = MonitorFromWindow(GetDesktopWindow(), MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO monitorInfo = {};
    monitorInfo.cbSize = sizeof(monitorInfo);
    if (!GetMonitorInfoW(monitor, &monitorInfo)) {
        error = L"No se pudo obtener la información del monitor principal.";
        return false;
    }

    const RECT& bounds = monitorInfo.rcMonitor;
    const int width = bounds.right - bounds.left;
    const int height = bounds.bottom - bounds.top;
    if (width <= 0 || height <= 0) {
        error = L"El tamaño del monitor no es válido.";
        return false;
    }

    HDC screenDc = GetDC(nullptr);
    if (screenDc == nullptr) {
        error = L"No se pudo acceder a la pantalla.";
        return false;
    }

    HDC memoryDc = CreateCompatibleDC(screenDc);
    if (memoryDc == nullptr) {
        ReleaseDC(nullptr, screenDc);
        error = L"No se pudo crear el contexto de captura.";
        return false;
    }

    BITMAPINFO bitmapInfo = {};
    bitmapInfo.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmapInfo.bmiHeader.biWidth = width;
    bitmapInfo.bmiHeader.biHeight = -height; // Top-down.
    bitmapInfo.bmiHeader.biPlanes = 1;
    bitmapInfo.bmiHeader.biBitCount = 32;
    bitmapInfo.bmiHeader.biCompression = BI_RGB;

    void* pixels = nullptr;
    HBITMAP dib = CreateDIBSection(screenDc, &bitmapInfo, DIB_RGB_COLORS, &pixels, nullptr, 0);
    if (dib == nullptr || pixels == nullptr) {
        DeleteDC(memoryDc);
        ReleaseDC(nullptr, screenDc);
        error = L"No se pudo reservar memoria para la captura.";
        return false;
    }

    HGDIOBJ previousBitmap = SelectObject(memoryDc, dib);
    const BOOL copied = BitBlt(memoryDc, 0, 0, width, height,
        screenDc, bounds.left, bounds.top, SRCCOPY | CAPTUREBLT);
    GdiFlush();

    if (previousBitmap != nullptr && previousBitmap != HGDI_ERROR) {
        SelectObject(memoryDc, previousBitmap);
    }

    bool success = false;
    if (copied) {
        Gdiplus::Bitmap bitmap(width, height, width * 4,
            PixelFormat32bppRGB, static_cast<BYTE*>(pixels));

        if (bitmap.GetLastStatus() != Gdiplus::Ok) {
            error = L"No se pudo crear la imagen de la captura.";
        } else if (!GetCaptureDirectory(savedPath, error)) {
            // Error already set.
        } else {
            savedPath = MakeUniqueFilePath(savedPath, L"Captura", L"jpg");
            success = SaveJpeg(bitmap, savedPath, error);
        }
    } else {
        error = L"Windows no pudo copiar la imagen de la pantalla.";
    }

    DeleteObject(dib);
    DeleteDC(memoryDc);
    ReleaseDC(nullptr, screenDc);

    if (!success) {
        savedPath.clear();
    }
    return success;
}

std::wstring TrayToolTipText()
{
    std::wstring text = L"Captura de pantalla (" +
        FormatHotkey(g_hotkeyModifiers, g_hotkeyVirtualKey) + L")";
    if (g_recHotkeyRegistered) {
        text += L" · Grabar (" +
            FormatHotkey(g_recHotkeyModifiers, g_recHotkeyVirtualKey) + L")";
    }
    text += L" - clic derecho para opciones";
    return text;
}

bool AddTrayIcon(HWND hwnd)
{
    g_tray = {};
    g_tray.cbSize = sizeof(g_tray);
    g_tray.hWnd = hwnd;
    g_tray.uID = kTrayIconId;
    g_tray.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    g_tray.uCallbackMessage = WM_TRAYICON;
    g_tray.hIcon = g_appIcon;
    wcsncpy_s(g_tray.szTip, TrayToolTipText().c_str(), _TRUNCATE);

    g_trayAdded = Shell_NotifyIconW(NIM_ADD, &g_tray) != FALSE;
    return g_trayAdded;
}

void RemoveTrayIcon()
{
    if (g_trayAdded) {
        Shell_NotifyIconW(NIM_DELETE, &g_tray);
        g_trayAdded = false;
    }
}

void UpdateTrayToolTip()
{
    if (!g_trayAdded) {
        return;
    }

    NOTIFYICONDATAW notification = g_tray;
    notification.uFlags = NIF_TIP;
    wcsncpy_s(notification.szTip, TrayToolTipText().c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &notification);
}

void ShowTrayMessage(HWND /*hwnd*/, const std::wstring& title,
    const std::wstring& message, DWORD flags)
{
    // El modulo no tiene icono propio: la notificacion la muestra OLINGUAN
    // con el icono de su bandeja.
    OLINGUANNotificar(title.c_str(), message.c_str(), flags);
}

void TakeScreenshotWithFeedback(HWND hwnd)
{
    std::wstring path;
    std::wstring error;
    if (CapturePrimaryScreen(path, error)) {
        if (g_notificationsEnabled) {
            ShowTrayMessage(hwnd, L"Captura guardada",
                L"Imagen JPG guardada en:\n" + path,
                NIIF_INFO | NIIF_NOSOUND);
        }
    } else {
        MessageBoxW(hwnd, error.c_str(), kAppTitle, MB_OK | MB_ICONERROR);
    }
}

bool PickFolderDialog(HWND owner, const wchar_t* title,
    const std::wstring& currentDirectory, std::wstring& selectedPath)
{
    IFileOpenDialog* dialog = nullptr;
    HRESULT result = CoCreateInstance(CLSID_FileOpenDialog, nullptr,
        CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
    if (FAILED(result) || dialog == nullptr) {
        MessageBoxW(owner,
            L"No se pudo abrir el selector de carpetas de Windows.",
            kAppTitle, MB_OK | MB_ICONERROR);
        return false;
    }

    DWORD options = 0;
    if (SUCCEEDED(dialog->GetOptions(&options))) {
        dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM |
            FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
    }
    dialog->SetTitle(title);
    dialog->SetOkButtonLabel(L"Seleccionar carpeta");

    if (!currentDirectory.empty()) {
        IShellItem* initialFolder = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(currentDirectory.c_str(), nullptr,
                IID_PPV_ARGS(&initialFolder))) && initialFolder != nullptr) {
            dialog->SetFolder(initialFolder);
            initialFolder->Release();
        }
    }

    result = dialog->Show(owner);
    if (result == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
        dialog->Release();
        return false;
    }
    if (FAILED(result)) {
        dialog->Release();
        MessageBoxW(owner,
            L"No se pudo abrir el selector de carpetas de Windows.",
            kAppTitle, MB_OK | MB_ICONERROR);
        return false;
    }

    IShellItem* selectedItem = nullptr;
    result = dialog->GetResult(&selectedItem);
    dialog->Release();

    if (FAILED(result) || selectedItem == nullptr) {
        if (selectedItem != nullptr) {
            selectedItem->Release();
        }
        MessageBoxW(owner,
            L"No se pudo obtener la carpeta seleccionada.",
            kAppTitle, MB_OK | MB_ICONERROR);
        return false;
    }

    PWSTR rawPath = nullptr;
    result = selectedItem->GetDisplayName(SIGDN_FILESYSPATH, &rawPath);
    selectedItem->Release();

    if (FAILED(result) || rawPath == nullptr) {
        if (rawPath != nullptr) {
            CoTaskMemFree(rawPath);
        }
        MessageBoxW(owner,
            L"No se pudo obtener la ruta de la carpeta seleccionada.",
            kAppTitle, MB_OK | MB_ICONERROR);
        return false;
    }

    selectedPath = rawPath;
    CoTaskMemFree(rawPath);

    if (!IsExistingDirectory(selectedPath)) {
        MessageBoxW(owner,
            L"La carpeta seleccionada no está disponible.",
            kAppTitle, MB_OK | MB_ICONERROR);
        return false;
    }

    return true;
}

void ChooseCaptureDirectory(HWND owner)
{
    std::wstring currentDirectory;
    std::wstring ignoredError;
    GetCaptureDirectory(currentDirectory, ignoredError);

    std::wstring selectedPath;
    if (PickFolderDialog(owner, L"Elegir carpeta para guardar las capturas",
            currentDirectory, selectedPath)) {
        g_captureDirectory = selectedPath;
        SaveSettings();
    }
}

void ChooseRecordingDirectory(HWND owner)
{
    std::wstring currentDirectory;
    std::wstring ignoredError;
    GetRecordingDirectory(currentDirectory, ignoredError);

    std::wstring selectedPath;
    if (PickFolderDialog(owner, L"Elegir carpeta para guardar las grabaciones",
            currentDirectory, selectedPath)) {
        g_recordingDirectory = selectedPath;
        SaveSettings();
    }
}

enum class HotkeyPurpose {
    Capture,
    Recording,
};

struct HotkeyDialogState {
    HWND owner = nullptr;
    HotkeyPurpose purpose = HotkeyPurpose::Capture;
    UINT hotkeyId = 0;
    UINT oldModifiers = 0;
    UINT oldVirtualKey = 0;
    UINT pendingModifiers = 0;
    UINT pendingVirtualKey = 0;
    int stage = 0;
    bool completed = false;
};

void SetDialogItemText(HWND dialog, int itemId, const std::wstring& text)
{
    SetDlgItemTextW(dialog, itemId, text.c_str());
}

void CenterDialogOnActiveMonitor(HWND dialog)
{
    POINT cursor = {};
    GetCursorPos(&cursor);

    HMONITOR monitor = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO monitorInfo = {};
    monitorInfo.cbSize = sizeof(monitorInfo);
    if (!GetMonitorInfoW(monitor, &monitorInfo)) {
        return;
    }

    RECT windowRect = {};
    if (!GetWindowRect(dialog, &windowRect)) {
        return;
    }

    const int windowWidth = windowRect.right - windowRect.left;
    const int windowHeight = windowRect.bottom - windowRect.top;
    const int workWidth = monitorInfo.rcWork.right - monitorInfo.rcWork.left;
    const int workHeight = monitorInfo.rcWork.bottom - monitorInfo.rcWork.top;
    const int x = monitorInfo.rcWork.left + (workWidth - windowWidth) / 2;
    const int y = monitorInfo.rcWork.top + (workHeight - windowHeight) / 2;

    SetWindowPos(dialog, nullptr, x, y, 0, 0,
        SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void HandleHotkeyDialogKey(HWND dialog, HotkeyDialogState* state, UINT virtualKey)
{
    if (virtualKey == VK_ESCAPE) {
        DestroyWindow(dialog);
        return;
    }

    UINT modifier = 0;
    const bool isModifier = ModifierFromVirtualKey(virtualKey, modifier);

    if (state->stage == 0) {
        if (!isModifier) {
            SetDialogItemText(dialog, IDC_HOTKEY_PROMPT,
                L"La primera tecla debe ser Ctrl, Alt o Shift.");
            MessageBeep(MB_ICONWARNING);
            return;
        }

        state->pendingModifiers = modifier;
        state->pendingVirtualKey = 0;
        state->stage = 1;
        SetDialogItemText(dialog, IDC_KEY_MODIFIER, ModifierName(modifier));
        SetDialogItemText(dialog, IDC_KEY_MAIN, L"?");
        SetDialogItemText(dialog, IDC_HOTKEY_PROMPT, L"Ahora presioná la segunda tecla.");
        SetDialogItemText(dialog, IDC_HOTKEY_HINT, L"Esc para cancelar.");
        return;
    }

    if (isModifier) {
        SetDialogItemText(dialog, IDC_HOTKEY_PROMPT,
            L"La segunda tecla no puede ser Ctrl, Alt, Shift ni Win.");
        MessageBeep(MB_ICONWARNING);
        return;
    }

    const std::wstring keyName = VirtualKeyName(virtualKey);
    SetDialogItemText(dialog, IDC_KEY_MAIN, keyName);

    if (RegisterHotKey(state->owner, state->hotkeyId,
            state->pendingModifiers | MOD_NOREPEAT, virtualKey)) {
        state->pendingVirtualKey = virtualKey;
        state->completed = true;
        DestroyWindow(dialog);
        return;
    }

    SetDialogItemText(dialog, IDC_KEY_MAIN, L"?");
    SetDialogItemText(dialog, IDC_HOTKEY_PROMPT,
        L"Esa combinación no está disponible. Probá otra segunda tecla.");
    MessageBeep(MB_ICONWARNING);
}

INT_PTR CALLBACK HotkeyDialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam)
{
    auto* state = reinterpret_cast<HotkeyDialogState*>(
        GetWindowLongPtrW(dialog, GWLP_USERDATA));

    switch (message) {
    case WM_INITDIALOG:
        state = reinterpret_cast<HotkeyDialogState*>(lParam);
        SetWindowLongPtrW(dialog, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
        state->stage = 0;
        state->completed = false;
        SetDialogItemText(dialog, IDC_KEY_MODIFIER, L"?");
        SetDialogItemText(dialog, IDC_KEY_MAIN, L"?");
        SetDialogItemText(dialog, IDC_HOTKEY_PROMPT,
            L"Presioná la primera tecla: Ctrl, Alt o Shift.");
        SetDialogItemText(dialog, IDC_HOTKEY_HINT, L"Esc para cancelar.");
        if (g_appIcon != nullptr) {
            SendMessageW(dialog, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(g_appIcon));
            SendMessageW(dialog, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(g_appIcon));
        }
        CenterDialogOnActiveMonitor(dialog);
        SetFocus(dialog);
        return TRUE;

    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (state != nullptr) {
            HandleHotkeyDialogKey(dialog, state, static_cast<UINT>(wParam));
        }
        return TRUE;

    case WM_CHAR:
    case WM_SYSCHAR:
        return TRUE;

    case WM_COMMAND:
        if (LOWORD(wParam) == IDCANCEL) {
            DestroyWindow(dialog);
            return TRUE;
        }
        break;

    case WM_SYSCOMMAND:
        if ((wParam & 0xFFF0) == SC_CLOSE) {
            DestroyWindow(dialog);
            return TRUE;
        }
        break;

    case WM_CLOSE:
        DestroyWindow(dialog);
        return TRUE;

    default:
        break;
    }

    return FALSE;
}

void ShowHotkeyDialog(HWND owner, HotkeyPurpose purpose)
{
    if (g_hotkeyDialogOpen) {
        return;
    }

    HotkeyDialogState state;
    state.owner = owner;
    state.purpose = purpose;
    if (purpose == HotkeyPurpose::Recording) {
        state.hotkeyId = kRecordHotkeyId;
        state.oldModifiers = g_recHotkeyModifiers;
        state.oldVirtualKey = g_recHotkeyVirtualKey;
    } else {
        state.hotkeyId = kHotkeyId;
        state.oldModifiers = g_hotkeyModifiers;
        state.oldVirtualKey = g_hotkeyVirtualKey;
    }

    UnregisterHotKey(owner, state.hotkeyId);

    // Cuadro secuencial compartido (venta::capture_two_key_hotkey, mismo
    // IDD_HOTKEY, mismos textos y mismo RegisterHotKey de PRUEBA que antes
    // de la refactorización): captura solo aporta el estado propio (id y
    // combinación anterior) y, en el caso de éxito, el registro de PRUEBA
    // que el cuadro deja sobre 'owner' con state.hotkeyId ES el definitivo,
    // exactamente como en el flujo previo a la refactorización.
    UINT newModifiers = 0;
    UINT newVirtualKey = 0;
    bool dialogShown = false;
    const bool completed = venta::capture_two_key_hotkey(
        owner, state.hotkeyId,
        purpose == HotkeyPurpose::Recording
            ? L"Cambiar combinación de grabación"
            : L"Cambiar combinación de captura",
        newModifiers, newVirtualKey, &dialogShown);

    if (completed) {
        if (state.purpose == HotkeyPurpose::Recording) {
            g_recHotkeyModifiers = newModifiers;
            g_recHotkeyVirtualKey = newVirtualKey;
            g_recHotkeyRegistered = true;
        } else {
            g_hotkeyModifiers = newModifiers;
            g_hotkeyVirtualKey = newVirtualKey;
        }
        SaveSettings();
        UpdateTrayToolTip();
        return;
    }

    // Cancelación o cuadro no abierto: restituir la combinación anterior
    // (igual que antes de la refactorización en ambos casos). El aviso que
    // corresponde a cada caso lo eligió el núcleo compartido ("No se pudo
    // abrir el cuadro...") o se muestra aquí ("No se pudo restaurar...").
    if (!RegisterHotKey(owner, state.hotkeyId,
            state.oldModifiers | MOD_NOREPEAT, state.oldVirtualKey)) {
        if (dialogShown) {
            // Camino de cancelación (el cuadro se abrió y se cerró sin
            // completar): idéntico al antiguo flujo post-bomba. En el camino
            // de "cuadro no abierto" el código previo a la refactorización
            // tampoco tocaba el flag ni el tooltip, y sigue sin tocarlos.
            if (state.purpose == HotkeyPurpose::Recording) {
                g_recHotkeyRegistered = false;
                UpdateTrayToolTip();
            }
            MessageBoxW(owner,
                L"No se pudo restaurar la combinación de teclas anterior. "
                L"Abrí el menú del icono y elegí otra combinación.",
                kAppTitle, MB_OK | MB_ICONERROR);
        }
    }
}

UINT WindowDpi(HWND hwnd)
{
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32 != nullptr) {
        using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
        auto getDpi = reinterpret_cast<GetDpiForWindowFn>(
            GetProcAddress(user32, "GetDpiForWindow"));
        if (getDpi != nullptr) {
            return getDpi(hwnd);
        }
    }

    UINT dpi = 96;
    HDC dc = GetDC(hwnd);
    if (dc != nullptr) {
        dpi = static_cast<UINT>(GetDeviceCaps(dc, LOGPIXELSX));
        ReleaseDC(hwnd, dc);
    }
    return dpi;
}

void ApplyDisplayAffinityExclusion(HWND hwnd)
{
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32 == nullptr) {
        return;
    }

    using SetWindowDisplayAffinityFn = BOOL(WINAPI*)(HWND, DWORD);
    auto setAffinity = reinterpret_cast<SetWindowDisplayAffinityFn>(
        GetProcAddress(user32, "SetWindowDisplayAffinity"));
    if (setAffinity == nullptr) {
        return;
    }

    // Excluye la ventana del temporizador de toda captura o grabación de
    // pantalla. En Windows anterior a 2004 se usa WDA_MONITOR como respaldo
    // (el área del temporizador queda negra en la grabación).
    if (!setAffinity(hwnd, kDisplayAffinityExcludeFromCapture)) {
        setAffinity(hwnd, WDA_MONITOR);
    }
}

std::wstring FormatRecordingElapsed(unsigned long long totalSeconds)
{
    const unsigned long long hours = totalSeconds / 3600;
    const unsigned long long minutes = (totalSeconds % 3600) / 60;
    const unsigned long long seconds = totalSeconds % 60;

    // El cronometro muestra siempre horas, minutos y segundos (HH:MM:SS).
    wchar_t formatted[32] = {};
    swprintf_s(formatted, L"%02llu:%02llu:%02llu", hours, minutes, seconds);
    return formatted;
}

unsigned long long ElapsedRecordingSeconds()
{
    LARGE_INTEGER frequency = {};
    LARGE_INTEGER now = {};
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&now);

    const double seconds =
        static_cast<double>(now.QuadPart - g_recordingStartTime.QuadPart) /
        static_cast<double>(frequency.QuadPart);
    if (seconds <= 0.0) {
        return 0;
    }
    return static_cast<unsigned long long>(seconds);
}

void UpdateRecordingTimerWindow()
{
    HWND timer = g_timerWindow;
    if (timer == nullptr || !IsWindow(timer)) {
        return;
    }

    const UINT dpi = WindowDpi(timer);
    const std::wstring text = FormatRecordingElapsed(ElapsedRecordingSeconds());

    SIZE textSize = {};
    HFONT font = reinterpret_cast<HFONT>(GetWindowLongPtrW(timer, GWLP_USERDATA));
    HDC measureDc = CreateCompatibleDC(nullptr);
    if (measureDc != nullptr) {
        if (font != nullptr) {
            HGDIOBJ previousFont = SelectObject(measureDc, font);
            GetTextExtentPoint32W(measureDc, text.c_str(),
                static_cast<int>(text.size()), &textSize);
            if (previousFont != nullptr && previousFont != HGDI_ERROR) {
                SelectObject(measureDc, previousFont);
            }
        }
        DeleteDC(measureDc);
    }

    if (textSize.cx <= 0 || textSize.cy <= 0) {
        textSize.cx = 48;
        textSize.cy = 20;
    }

    // Sin cápsula: solo los números rojos, con pequeño margen anti-recorte.
    const int width = textSize.cx + MulDiv(6, dpi, 96);
    const int height = textSize.cy + MulDiv(4, dpi, 96);

    RECT workArea = {};
    HMONITOR monitor = MonitorFromWindow(GetDesktopWindow(), MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO monitorInfo = {};
    monitorInfo.cbSize = sizeof(monitorInfo);
    if (GetMonitorInfoW(monitor, &monitorInfo)) {
        workArea = monitorInfo.rcWork;
    } else {
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    }

    const int margin = MulDiv(16, dpi, 96);
    int x = workArea.left + margin;
    int y = workArea.top + margin;
    if (g_recTimerCorner == kTimerCornerTopRight) {
        x = workArea.right - width - margin;
    } else if (g_recTimerCorner == kTimerCornerBottomLeft) {
        y = workArea.bottom - height - margin;
    } else if (g_recTimerCorner == kTimerCornerBottomRight) {
        x = workArea.right - width - margin;
        y = workArea.bottom - height - margin;
    }

    // Dibuja el texto rojo sobre un DIB transparente y usa el canal rojo como
    // alfa: al ser texto rojo puro antialiased sobre negro, el resultado ya
    // queda premultiplicado para UpdateLayeredWindow con ULW_ALPHA.
    BITMAPINFO bitmapInfo = {};
    bitmapInfo.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmapInfo.bmiHeader.biWidth = width;
    bitmapInfo.bmiHeader.biHeight = -height; // Top-down.
    bitmapInfo.bmiHeader.biPlanes = 1;
    bitmapInfo.bmiHeader.biBitCount = 32;
    bitmapInfo.bmiHeader.biCompression = BI_RGB;

    void* pixels = nullptr;
    HBITMAP dib = CreateDIBSection(nullptr, &bitmapInfo, DIB_RGB_COLORS,
        &pixels, nullptr, 0);
    HDC memoryDc = dib != nullptr ? CreateCompatibleDC(nullptr) : nullptr;
    if (dib == nullptr || memoryDc == nullptr || pixels == nullptr) {
        if (memoryDc != nullptr) {
            DeleteDC(memoryDc);
        }
        if (dib != nullptr) {
            DeleteObject(dib);
        }
        return;
    }

    HGDIOBJ previousBitmap = SelectObject(memoryDc, dib);
    HGDIOBJ previousFont = font != nullptr ? SelectObject(memoryDc, font) : nullptr;
    ZeroMemory(pixels, static_cast<size_t>(width) * height * 4);
    SetBkMode(memoryDc, TRANSPARENT);
    SetTextColor(memoryDc, RGB(255, 0, 0));
    RECT textRect = { 0, 0, width, height };
    DrawTextW(memoryDc, text.c_str(), static_cast<int>(text.size()), &textRect,
        DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    GdiFlush();

    auto* const pixelData = static_cast<DWORD*>(pixels);
    const int pixelCount = width * height;
    for (int i = 0; i < pixelCount; ++i) {
        const BYTE red = static_cast<BYTE>((pixelData[i] >> 16) & 0xFF);
        pixelData[i] = (static_cast<DWORD>(red) << 24) | (pixelData[i] & 0x00FFFFFF);
    }

    POINT zero = { 0, 0 };
    POINT destination = { x, y };
    SIZE windowSize = { width, height };
    BLENDFUNCTION blend = {};
    blend.BlendOp = AC_SRC_OVER;
    blend.SourceConstantAlpha = 255;
    blend.AlphaFormat = AC_SRC_ALPHA;
    UpdateLayeredWindow(timer, nullptr, &destination, &windowSize, memoryDc,
        &zero, 0, &blend, ULW_ALPHA);

    if (previousFont != nullptr && previousFont != HGDI_ERROR) {
        SelectObject(memoryDc, previousFont);
    }
    if (previousBitmap != nullptr && previousBitmap != HGDI_ERROR) {
        SelectObject(memoryDc, previousBitmap);
    }
    DeleteDC(memoryDc);
    DeleteObject(dib);

    SetWindowPos(timer, HWND_TOPMOST, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

LRESULT CALLBACK TimerWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message) {
    case WM_CREATE: {
        const UINT dpi = WindowDpi(hwnd);
        // Consolas: dígitos de ancho fijo, sin oscilación al cambiar los segundos.
        HFONT font = CreateFontW(-MulDiv(20, dpi, 96), 0, 0, 0, FW_BOLD,
            FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
            CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_MODERN, L"Consolas");
        if (font == nullptr) {
            font = static_cast<HFONT>(GetStockObject(SYSTEM_FONT));
        }
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(font));
        return 0;
    }

    case WM_TIMER:
        if (wParam == kTimerTickId) {
            UpdateRecordingTimerWindow();
            return 0;
        }
        break;

    case WM_DESTROY: {
        KillTimer(hwnd, kTimerTickId);
        HFONT font = reinterpret_cast<HFONT>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (font != nullptr) {
            DeleteObject(font);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        }
        g_timerWindow = nullptr;
        return 0;
    }

    default:
        break;
    }

    return DefWindowProcW(hwnd, message, wParam, lParam);
}

void RegisterTimerWindowClass()
{
    static bool registered = false;
    if (registered) {
        return;
    }

    WNDCLASSEXW windowClass = {};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.lpfnWndProc = TimerWindowProc;
    windowClass.hInstance = g_instance;
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.hbrBackground = nullptr;
    windowClass.lpszClassName = kTimerWindowClass;
    registered = RegisterClassExW(&windowClass) != 0;
}

void ShowRecordingTimer()
{
    if (!g_recordingActive.load()) {
        return;
    }

    if (g_timerWindow == nullptr || !IsWindow(g_timerWindow)) {
        RegisterTimerWindowClass();
        g_timerWindow = CreateWindowExW(
            WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW |
            WS_EX_TRANSPARENT | WS_EX_NOACTIVATE,
            kTimerWindowClass, L"", WS_POPUP,
            0, 0, 120, 40, g_mainWindow, nullptr, g_instance, nullptr);
        if (g_timerWindow == nullptr) {
            return;
        }
        ApplyDisplayAffinityExclusion(g_timerWindow);
    }

    SetTimer(g_timerWindow, kTimerTickId, 250, nullptr);
    UpdateRecordingTimerWindow();
}

void HideRecordingTimer()
{
    if (g_timerWindow != nullptr && IsWindow(g_timerWindow)) {
        KillTimer(g_timerWindow, kTimerTickId);
        ShowWindow(g_timerWindow, SW_HIDE);
    }
}

struct RecordingParams {
    std::wstring path;       // Temporal donde escribe el motor (.tmp.mp4/.tmp.avi).
    std::wstring finalPath;  // Nombre definitivo, solo tras un Finalize correcto.
    int captureX = 0;
    int captureY = 0;
    int captureWidth = 0;
    int captureHeight = 0;
    int outputWidth = 0;
    int outputHeight = 0;
    DWORD fps = 30;
    DWORD bitrate = 0;
    unsigned long long maxBytes = 0;
    bool recordAudio = true;
};

struct RecordingOutcome {
    bool succeeded = false;
    bool limitReached = false;
    bool failedDuringSetup = false;
    std::wstring path;
    std::wstring error;
    std::wstring audioNote;
};

// Captura del sonido del sistema (loopback de WASAPI) en el hilo de grabación.
enum class AudioSampleFormat {
    Float32,
    Pcm16,
};

struct AudioCaptureSession {
    IAudioClient* client = nullptr;
    IAudioCaptureClient* capture = nullptr;
    WAVEFORMATEX format = {};       // Formato real del motor (GetMixFormat).
    WAVEFORMATEX outputFormat = {}; // Formato que se entrega al grabador.
    AudioSampleFormat sampleFormat = AudioSampleFormat::Float32;
    bool conversionNeeded = false;
    std::vector<float> conversionBuffer;
    bool active = false;
};

bool IsFloat32Format(const WAVEFORMATEX* format)
{
    if (format->wBitsPerSample != 32) {
        return false;
    }
    if (format->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
        return true;
    }
    if (format->wFormatTag == WAVE_FORMAT_EXTENSIBLE && format->cbSize >= 22) {
        const auto* extensible =
            reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(format);
        return IsEqualGUID(extensible->SubFormat,
            KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) != FALSE;
    }
    return false;
}

bool IsPcm16Format(const WAVEFORMATEX* format)
{
    if (format->wBitsPerSample != 16) {
        return false;
    }
    if (format->wFormatTag == WAVE_FORMAT_PCM) {
        return true;
    }
    if (format->wFormatTag == WAVE_FORMAT_EXTENSIBLE && format->cbSize >= 22) {
        const auto* extensible =
            reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(format);
        return IsEqualGUID(extensible->SubFormat,
            KSDATAFORMAT_SUBTYPE_PCM) != FALSE;
    }
    return false;
}

WAVEFORMATEX MakeFloatFormat(WORD channels, DWORD samplesPerSecond)
{
    WAVEFORMATEX format = {};
    format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    format.nChannels = channels == 0 ? 1 : channels;
    format.nSamplesPerSec = samplesPerSecond;
    format.wBitsPerSample = 32;
    format.nBlockAlign = static_cast<WORD>(format.nChannels * 4);
    format.nAvgBytesPerSec = samplesPerSecond * format.nBlockAlign;
    return format;
}

// El motor puede estar en 5.1/7.1 (o en PCM entero). El grabador trabaja
// siempre con flotante de 32 bits y, si hace falta, downmix a estéreo: así el
// caso estéreo no cambia (no hay conversión) y los equipos multicanal dejan
// de fallar en IAudioClient::Initialize.
void PrepareAudioOutputFormat(AudioCaptureSession& session)
{
    const WORD outputChannels =
        session.format.nChannels > 2 ? 2 : session.format.nChannels;
    session.outputFormat =
        MakeFloatFormat(outputChannels, session.format.nSamplesPerSec);
    session.conversionNeeded =
        session.sampleFormat != AudioSampleFormat::Float32 ||
        session.format.nChannels != session.outputFormat.nChannels;
}

float ReadAudioSample(const BYTE* data, size_t index, AudioSampleFormat format)
{
    if (format == AudioSampleFormat::Float32) {
        return reinterpret_cast<const float*>(data)[index];
    }
    return static_cast<float>(reinterpret_cast<const short*>(data)[index]) /
        32768.0f;
}

float ClampAudioSample(float value)
{
    if (value > 1.0f) {
        return 1.0f;
    }
    if (value < -1.0f) {
        return -1.0f;
    }
    return value;
}

// Convierte un paquete del mix real al formato de salida. El orden de canales
// es el de WAVEFORMATEXTENSIBLE: FL, FR, FC, LFE, BL, BR, SL, SR. Pesos
// habituales de downmix: -3 dB para central/surrounds y -6 dB para el LFE,
// con saturación final para no desbordar la señal.
bool ConvertAudioToOutput(AudioCaptureSession& session, const BYTE* data,
    UINT32 frames)
{
    const WORD inputChannels = session.format.nChannels;
    const WORD outputChannels = session.outputFormat.nChannels;
    if (inputChannels == 0 || outputChannels == 0) {
        return false;
    }

    session.conversionBuffer.resize(
        static_cast<size_t>(frames) * outputChannels);
    float* output = session.conversionBuffer.data();

    for (UINT32 frame = 0; frame < frames; ++frame) {
        const size_t base = static_cast<size_t>(frame) * inputChannels;
        float left = 0.0f;
        float right = 0.0f;

        if (inputChannels == 1) {
            left = right = ReadAudioSample(data, base, session.sampleFormat);
        } else {
            left = ReadAudioSample(data, base, session.sampleFormat);
            right = ReadAudioSample(data, base + 1, session.sampleFormat);
            switch (inputChannels) {
            case 3: {
                const float center = ReadAudioSample(data, base + 2,
                    session.sampleFormat) * 0.70710678f;
                left += center;
                right += center;
                break;
            }
            case 4: // Cuadrafonía: FL, FR, BL, BR.
                left += ReadAudioSample(data, base + 2,
                    session.sampleFormat) * 0.70710678f;
                right += ReadAudioSample(data, base + 3,
                    session.sampleFormat) * 0.70710678f;
                break;
            case 5: { // FL, FR, FC, BL, BR.
                const float center = ReadAudioSample(data, base + 2,
                    session.sampleFormat) * 0.70710678f;
                left += center;
                right += center;
                left += ReadAudioSample(data, base + 3,
                    session.sampleFormat) * 0.70710678f;
                right += ReadAudioSample(data, base + 4,
                    session.sampleFormat) * 0.70710678f;
                break;
            }
            case 6: { // 5.1: FL, FR, FC, LFE, BL, BR.
                const float center = ReadAudioSample(data, base + 2,
                    session.sampleFormat) * 0.70710678f;
                const float lfe = ReadAudioSample(data, base + 3,
                    session.sampleFormat) * 0.5f;
                left += center + lfe;
                right += center + lfe;
                left += ReadAudioSample(data, base + 4,
                    session.sampleFormat) * 0.70710678f;
                right += ReadAudioSample(data, base + 5,
                    session.sampleFormat) * 0.70710678f;
                break;
            }
            case 7: { // 6.1: FL, FR, FC, LFE, BC, SL, SR.
                const float center = ReadAudioSample(data, base + 2,
                    session.sampleFormat) * 0.70710678f;
                const float lfe = ReadAudioSample(data, base + 3,
                    session.sampleFormat) * 0.5f;
                const float back = ReadAudioSample(data, base + 4,
                    session.sampleFormat) * 0.5f;
                left += center + lfe + back;
                right += center + lfe + back;
                left += ReadAudioSample(data, base + 5,
                    session.sampleFormat) * 0.70710678f;
                right += ReadAudioSample(data, base + 6,
                    session.sampleFormat) * 0.70710678f;
                break;
            }
            case 8: { // 7.1: FL, FR, FC, LFE, BL, BR, SL, SR.
                const float center = ReadAudioSample(data, base + 2,
                    session.sampleFormat) * 0.70710678f;
                const float lfe = ReadAudioSample(data, base + 3,
                    session.sampleFormat) * 0.5f;
                left += center + lfe;
                right += center + lfe;
                left += ReadAudioSample(data, base + 4,
                    session.sampleFormat) * 0.70710678f;
                right += ReadAudioSample(data, base + 5,
                    session.sampleFormat) * 0.70710678f;
                left += ReadAudioSample(data, base + 6,
                    session.sampleFormat) * 0.70710678f;
                right += ReadAudioSample(data, base + 7,
                    session.sampleFormat) * 0.70710678f;
                break;
            }
            default:
                for (WORD channel = 2; channel < inputChannels; ++channel) {
                    const float sample = ReadAudioSample(data, base + channel,
                        session.sampleFormat) * 0.5f;
                    left += sample;
                    right += sample;
                }
                break;
            }
        }

        if (outputChannels == 1) {
            output[frame] = ClampAudioSample((left + right) * 0.5f);
        } else {
            output[static_cast<size_t>(frame) * 2] = ClampAudioSample(left);
            output[static_cast<size_t>(frame) * 2 + 1] = ClampAudioSample(right);
        }
    }
    return true;
}

void StopAudioCapture(AudioCaptureSession& session)
{
    if (session.client != nullptr && session.active) {
        session.client->Stop();
    }
    session.active = false;
    session.conversionBuffer.clear();
    if (session.capture != nullptr) {
        session.capture->Release();
        session.capture = nullptr;
    }
    if (session.client != nullptr) {
        session.client->Release();
        session.client = nullptr;
    }
}

bool StartAudioCapture(AudioCaptureSession& session)
{
    IMMDeviceEnumerator* enumerator = nullptr;
    IMMDevice* device = nullptr;
    WAVEFORMATEX* mixFormat = nullptr;
    IAudioClient* client = nullptr;
    IAudioCaptureClient* capture = nullptr;

    const auto cleanup = [&]() {
        if (mixFormat != nullptr) {
            CoTaskMemFree(mixFormat);
        }
        if (capture != nullptr) {
            capture->Release();
        }
        if (client != nullptr) {
            client->Release();
        }
        if (device != nullptr) {
            device->Release();
        }
        if (enumerator != nullptr) {
            enumerator->Release();
        }
    };

    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
            __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator))) ||
        enumerator == nullptr) {
        cleanup();
        return false;
    }

    bool started = false;
    if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) &&
        device != nullptr &&
        SUCCEEDED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
            reinterpret_cast<void**>(&client))) &&
        client != nullptr &&
        SUCCEEDED(client->GetMixFormat(&mixFormat)) &&
        mixFormat != nullptr &&
        mixFormat->nChannels >= 1 &&
        mixFormat->nSamplesPerSec > 0) {

        // En modo compartido hay que abrir el cliente con el mix real del
        // motor: pedir 2 canales fijos falla si el equipo está en 5.1/7.1.
        const bool mixIsFloat = IsFloat32Format(mixFormat);
        const bool mixIsPcm16 = IsPcm16Format(mixFormat);

        HRESULT hr = E_FAIL;
        bool usedMixFormat = false;
        if (mixIsFloat || mixIsPcm16) {
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                AUDCLNT_STREAMFLAGS_LOOPBACK, 10000000, 0, mixFormat, nullptr);
            usedMixFormat = SUCCEEDED(hr);
        }

        // Ultimo recurso para equipos cuyo motor no acepta su propio mix
        // (o formatos exóticos): estéreo flotante, como antes, solo si el
        // mix no supera dos canales.
        WAVEFORMATEX desired = {};
        bool usedDesired = false;
        if (!usedMixFormat && mixFormat->nChannels <= 2) {
            desired = MakeFloatFormat(mixFormat->nChannels,
                mixFormat->nSamplesPerSec);
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                AUDCLNT_STREAMFLAGS_LOOPBACK, 10000000, 0, &desired, nullptr);
            usedDesired = SUCCEEDED(hr);
        }

        if ((usedMixFormat || usedDesired) &&
            SUCCEEDED(client->GetService(__uuidof(IAudioCaptureClient),
                reinterpret_cast<void**>(&capture))) &&
            capture != nullptr &&
            SUCCEEDED(client->Start())) {

            session.client = client;
            session.capture = capture;
            if (usedMixFormat) {
                session.format = *mixFormat;
                session.sampleFormat = mixIsFloat
                    ? AudioSampleFormat::Float32
                    : AudioSampleFormat::Pcm16;
            } else {
                session.format = desired;
                session.sampleFormat = AudioSampleFormat::Float32;
            }
            PrepareAudioOutputFormat(session);
            session.active = true;
            started = true;

            // Transferidos a la sesión: no liberarlos en cleanup.
            client = nullptr;
            capture = nullptr;
        }
    }

    cleanup();
    return started;
}

bool WriteAudioBlock(IMFSinkWriter* writer, DWORD streamIndex, const BYTE* data,
    UINT32 frames, const WAVEFORMATEX& format, unsigned long long& framesWritten,
    HRESULT& failureCode)
{
    const int byteCount = static_cast<int>(frames) * format.nBlockAlign;
    IMFSample* sample = nullptr;
    IMFMediaBuffer* buffer = nullptr;
    bool ok = false;

    if (SUCCEEDED(MFCreateSample(&sample)) &&
        SUCCEEDED(MFCreateMemoryBuffer(byteCount, &buffer))) {
        BYTE* target = nullptr;
        if (SUCCEEDED(buffer->Lock(&target, nullptr, nullptr))) {
            if (data != nullptr) {
                memcpy(target, data, byteCount);
            } else {
                ZeroMemory(target, byteCount);
            }
            buffer->Unlock();
            buffer->SetCurrentLength(byteCount);
            sample->AddBuffer(buffer);
            sample->SetSampleTime(static_cast<LONGLONG>(
                framesWritten * 10000000ULL / format.nSamplesPerSec));
            sample->SetSampleDuration(static_cast<LONGLONG>(
                frames * 10000000ULL / format.nSamplesPerSec));
            const HRESULT hr = writer->WriteSample(streamIndex, sample);
            if (SUCCEEDED(hr)) {
                framesWritten += frames;
                ok = true;
            } else {
                failureCode = hr;
            }
        } else {
            failureCode = E_FAIL;
        }
    } else {
        failureCode = E_FAIL;
    }

    if (buffer != nullptr) {
        buffer->Release();
    }
    if (sample != nullptr) {
        sample->Release();
    }
    return ok;
}

// Destino genérico de bloques de audio: data == nullptr significa silencio.
using AudioBlockSink = std::function<bool(const BYTE* data, UINT32 frames)>;

bool DrainAudioCapture(AudioCaptureSession& session, unsigned long long targetFrames,
    unsigned long long& framesWritten, const AudioBlockSink& writeBlock)
{
    if (!session.active) {
        return true;
    }

    for (;;) {
        UINT32 packetFrames = 0;
        if (FAILED(session.capture->GetNextPacketSize(&packetFrames)) ||
            packetFrames == 0) {
            break;
        }

        BYTE* data = nullptr;
        DWORD flags = 0;
        if (FAILED(session.capture->GetBuffer(&data, &packetFrames, &flags,
                nullptr, nullptr))) {
            break;
        }

        bool ok = true;
        if (packetFrames > 0) {
            const bool silent =
                (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || data == nullptr;
            const BYTE* blockData = silent ? nullptr : data;
            if (!silent && session.conversionNeeded) {
                if (!ConvertAudioToOutput(session, data, packetFrames)) {
                    session.capture->ReleaseBuffer(packetFrames);
                    return false;
                }
                blockData = reinterpret_cast<const BYTE*>(
                    session.conversionBuffer.data());
            }
            ok = writeBlock(blockData, packetFrames);
        }
        session.capture->ReleaseBuffer(packetFrames);
        if (!ok) {
            return false;
        }
    }

    // Rellena con silencio los huecos sin sonido para mantener el audio
    // sincronizado con la línea de tiempo del video.
    if (framesWritten < targetFrames) {
        const unsigned long long chunkFrames =
            session.outputFormat.nSamplesPerSec / 10; // Bloques de 100 ms.
        while (framesWritten < targetFrames) {
            const unsigned long long remaining = targetFrames - framesWritten;
            const UINT32 frames = static_cast<UINT32>(
                remaining > chunkFrames ? chunkFrames : remaining);
            if (!writeBlock(nullptr, frames)) {
                return false;
            }
        }
    }
    return true;
}

RecordingOutcome g_recordingOutcome;

double QualityScaleFactor(int quality)
{
    switch (quality) {
    case kRecordingQualityLow:
        return 0.5;
    case kRecordingQualityMedium:
        return 0.75;
    default:
        return 1.0;
    }
}

int AlignDownToEven(int value)
{
    return value > 2 ? (value & ~1) : 2;
}

DWORD ComputeRecordingBitrate(int width, int height, DWORD fps, int quality)
{
    // Mas bits por pixel que antes: el contenido de pantalla (texto, bordes
    // finos) necesita mas bitrate para no verse suavizado, sobre todo en la
    // calidad nativa. 1080p30 nativo queda alrededor de 22 Mbps.
    double bitsPerPixel = 0.14;
    if (quality == kRecordingQualityMedium) {
        bitsPerPixel = 0.22;
    } else if (quality == kRecordingQualityNative) {
        bitsPerPixel = 0.35;
    }

    double bitrate = static_cast<double>(width) * static_cast<double>(height) *
        static_cast<double>(fps) * bitsPerPixel;
    if (bitrate < 600000.0) {
        bitrate = 600000.0;
    }
    if (bitrate > 80000000.0) {
        bitrate = 80000000.0;
    }
    return static_cast<DWORD>(bitrate);
}

std::wstring RecordingErrorText(const wchar_t* message, HRESULT error)
{
    wchar_t formatted[512] = {};
    swprintf_s(formatted, L"%s (código 0x%08X).", message,
        static_cast<unsigned int>(error));
    return formatted;
}

void AppendRecordingSetupHint(std::wstring& error)
{
    error += L"\n\nSi usás una edición Windows N, instalá el Media Feature Pack de Windows.";
}

// Convierte ticks de QPC a unidades de 100 ns (las que usan los samples de
// Media Foundation). Se usa double para no desbordar en grabaciones largas;
// la precisión sobra para sincronizar audio y video.
LONGLONG QpcElapsedToHundredNanoseconds(const LARGE_INTEGER& now,
    const LARGE_INTEGER& start, const LARGE_INTEGER& frequency)
{
    if (frequency.QuadPart <= 0 || now.QuadPart <= start.QuadPart) {
        return 0;
    }
    const double seconds =
        static_cast<double>(now.QuadPart - start.QuadPart) /
        static_cast<double>(frequency.QuadPart);
    return static_cast<LONGLONG>(seconds * 10000000.0);
}

RecordingOutcome RunRecordingMediaFoundation(const RecordingParams& params)
{
    RecordingOutcome outcome;
    outcome.path = params.path;
    bool setupFailed = false;

    timeBeginPeriod(1);

    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool comInitialized = SUCCEEDED(hr);
    if (!comInitialized) {
        outcome.error = L"No se pudo inicializar COM para grabar la pantalla.";
        setupFailed = true;
    }

    bool mfInitialized = false;
    if (!setupFailed) {
        hr = MFStartup(MF_VERSION, MFSTARTUP_FULL);
        mfInitialized = SUCCEEDED(hr);
        if (!mfInitialized) {
            outcome.error = RecordingErrorText(L"No se pudo inicializar Media Foundation", hr);
            AppendRecordingSetupHint(outcome.error);
            setupFailed = true;
        }
    }

    IMFAttributes* sinkAttributes = nullptr;
    IMFSinkWriter* sinkWriter = nullptr;
    if (!setupFailed) {
        if (SUCCEEDED(MFCreateAttributes(&sinkAttributes, 2))) {
            sinkAttributes->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
            sinkAttributes->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
        }

        hr = MFCreateSinkWriterFromURL(params.path.c_str(), nullptr, sinkAttributes, &sinkWriter);
        if (FAILED(hr)) {
            outcome.error = RecordingErrorText(L"No se pudo crear el archivo de video MP4", hr);
            AppendRecordingSetupHint(outcome.error);
            setupFailed = true;
        }
    }

    IMFMediaType* outputType = nullptr;
    DWORD outputStreamIndex = 0;
    if (!setupFailed) {
        hr = MFCreateMediaType(&outputType);
        if (SUCCEEDED(hr)) {
            outputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            outputType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
            outputType->SetUINT32(MF_MT_AVG_BITRATE, params.bitrate);
            outputType->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
            outputType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
            MFSetAttributeSize(outputType, MF_MT_FRAME_SIZE,
                params.outputWidth, params.outputHeight);
            MFSetAttributeRatio(outputType, MF_MT_FRAME_RATE, params.fps, 1);
            MFSetAttributeRatio(outputType, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
            hr = sinkWriter->AddStream(outputType, &outputStreamIndex);
            if (FAILED(hr)) {
                // Si el codificador no acepta el perfil High, se reintenta sin
                // ese atributo (queda el perfil que elija Windows).
                outputType->DeleteItem(MF_MT_MPEG2_PROFILE);
                hr = sinkWriter->AddStream(outputType, &outputStreamIndex);
            }
        }
        if (FAILED(hr)) {
            outcome.error =
                RecordingErrorText(L"No se pudo configurar el codificador de video H.264", hr);
            AppendRecordingSetupHint(outcome.error);
            setupFailed = true;
        }
    }

    IMFMediaType* inputType = nullptr;
    if (!setupFailed) {
        hr = MFCreateMediaType(&inputType);
        if (SUCCEEDED(hr)) {
            inputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            inputType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
            inputType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
            inputType->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
            inputType->SetUINT32(MF_MT_DEFAULT_STRIDE, params.outputWidth * 4);
            MFSetAttributeSize(inputType, MF_MT_FRAME_SIZE,
                params.outputWidth, params.outputHeight);
            MFSetAttributeRatio(inputType, MF_MT_FRAME_RATE, params.fps, 1);
            MFSetAttributeRatio(inputType, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
            hr = sinkWriter->SetInputMediaType(outputStreamIndex, inputType, nullptr);
        }
        if (FAILED(hr)) {
            outcome.error =
                RecordingErrorText(L"No se pudo configurar el formato de entrada de video", hr);
            setupFailed = true;
        }
    }

    AudioCaptureSession audioSession;
    bool audioEnabled = false;
    DWORD audioStreamIndex = 0;
    unsigned long long audioFramesWritten = 0;
    IMFMediaType* audioOutputType = nullptr;
    IMFMediaType* audioInputType = nullptr;
    if (!setupFailed && params.recordAudio) {
        if (!StartAudioCapture(audioSession)) {
            outcome.audioNote = L"Sin audio: no se pudo acceder al sonido del sistema.";
        } else {
            hr = MFCreateMediaType(&audioOutputType);
            if (SUCCEEDED(hr)) {
                audioOutputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
                audioOutputType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
                audioOutputType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
                audioOutputType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND,
                    audioSession.outputFormat.nSamplesPerSec);
                audioOutputType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS,
                    audioSession.outputFormat.nChannels);
                audioOutputType->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 16000);
                hr = sinkWriter->AddStream(audioOutputType, &audioStreamIndex);
            }
            if (SUCCEEDED(hr)) {
                hr = MFCreateMediaType(&audioInputType);
                if (SUCCEEDED(hr)) {
                    audioInputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
                    audioInputType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
                    audioInputType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 32);
                    audioInputType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND,
                        audioSession.outputFormat.nSamplesPerSec);
                    audioInputType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS,
                        audioSession.outputFormat.nChannels);
                    audioInputType->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT,
                        audioSession.outputFormat.nBlockAlign);
                    audioInputType->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND,
                        audioSession.outputFormat.nAvgBytesPerSec);
                    hr = sinkWriter->SetInputMediaType(audioStreamIndex, audioInputType, nullptr);
                }
            }

            if (SUCCEEDED(hr)) {
                audioEnabled = true;
            } else {
                StopAudioCapture(audioSession);
                outcome.audioNote = L"Sin audio: no se pudo configurar el codificador AAC.";
            }
        }
    }

    if (!setupFailed) {
        hr = sinkWriter->BeginWriting();
        if (FAILED(hr)) {
            outcome.error = RecordingErrorText(L"No se pudo comenzar a escribir el video", hr);
            setupFailed = true;
        }
    }

    HDC screenDc = nullptr;
    HDC memoryDc = nullptr;
    HBITMAP frameBitmap = nullptr;
    void* framePixels = nullptr;
    HGDIOBJ previousBitmap = nullptr;
    bool captureReady = false;

    if (!setupFailed) {
        screenDc = GetDC(nullptr);
        memoryDc = screenDc != nullptr ? CreateCompatibleDC(screenDc) : nullptr;
        if (screenDc != nullptr && memoryDc != nullptr) {
            BITMAPINFO bitmapInfo = {};
            bitmapInfo.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bitmapInfo.bmiHeader.biWidth = params.outputWidth;
            bitmapInfo.bmiHeader.biHeight = -params.outputHeight; // Top-down.
            bitmapInfo.bmiHeader.biPlanes = 1;
            bitmapInfo.bmiHeader.biBitCount = 32;
            bitmapInfo.bmiHeader.biCompression = BI_RGB;

            frameBitmap = CreateDIBSection(screenDc, &bitmapInfo,
                DIB_RGB_COLORS, &framePixels, nullptr, 0);
            if (frameBitmap != nullptr && framePixels != nullptr) {
                previousBitmap = SelectObject(memoryDc, frameBitmap);
                SetStretchBltMode(memoryDc,
                    params.outputWidth == params.captureWidth && params.outputHeight == params.captureHeight
                        ? COLORONCOLOR
                        : HALFTONE);
                captureReady = true;
            }
        }
        if (!captureReady) {
            outcome.error = L"No se pudo preparar la captura de pantalla para grabar.";
            setupFailed = true;
        }
    }

    const int frameBytes = params.outputWidth * 4 * params.outputHeight;
    LARGE_INTEGER frequency = {};
    LARGE_INTEGER startTime = {};
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&startTime);
    const double framePeriod = 1.0 / static_cast<double>(params.fps);

    unsigned long long frameIndex = 0;
    LONGLONG lastSampleTime = -1;
    bool writeFailed = false;
    bool captureFailed = false;
    HRESULT writeError = E_FAIL;

    const AudioBlockSink mediaFoundationAudioSink = [&](const BYTE* data, UINT32 frames) {
        return WriteAudioBlock(sinkWriter, audioStreamIndex, data, frames,
            audioSession.outputFormat, audioFramesWritten, writeError);
    };

    while (!setupFailed && !writeFailed && !captureFailed) {
        if (g_recordingStopRequested.load()) {
            break;
        }

        const BOOL copied = StretchBlt(memoryDc, 0, 0, params.outputWidth, params.outputHeight,
            screenDc, params.captureX, params.captureY, params.captureWidth, params.captureHeight,
            SRCCOPY | CAPTUREBLT);
        GdiFlush();
        if (!copied) {
            captureFailed = true;
            break;
        }

        // Marca de tiempo real del fotograma recién copiado. Antes se usaba
        // frameIndex/fps, así que al perder fotogramas el video se acortaba
        // respecto del audio (que sí sigue el reloj real).
        LARGE_INTEGER frameNow = {};
        QueryPerformanceCounter(&frameNow);
        LONGLONG sampleTime = QpcElapsedToHundredNanoseconds(
            frameNow, startTime, frequency);
        if (sampleTime <= lastSampleTime) {
            sampleTime = lastSampleTime + 1; // Orden estrictamente creciente.
        }
        lastSampleTime = sampleTime;
        const LONGLONG sampleDuration = static_cast<LONGLONG>(
            10000000.0 / static_cast<double>(params.fps));

        IMFSample* sample = nullptr;
        IMFMediaBuffer* buffer = nullptr;
        if (FAILED(MFCreateSample(&sample))) {
            writeFailed = true;
        } else if (FAILED(MFCreateMemoryBuffer(frameBytes, &buffer))) {
            writeFailed = true;
        } else {
            BYTE* target = nullptr;
            if (FAILED(buffer->Lock(&target, nullptr, nullptr))) {
                writeFailed = true;
            } else {
                memcpy(target, framePixels, frameBytes);
                buffer->Unlock();
                buffer->SetCurrentLength(frameBytes);
                sample->AddBuffer(buffer);
                sample->SetSampleTime(sampleTime);
                sample->SetSampleDuration(sampleDuration);
                hr = sinkWriter->WriteSample(outputStreamIndex, sample);
                if (FAILED(hr)) {
                    writeFailed = true;
                    writeError = hr;
                }
            }
        }
        if (buffer != nullptr) {
            buffer->Release();
        }
        if (sample != nullptr) {
            sample->Release();
        }
        if (writeFailed) {
            break;
        }
        ++frameIndex;

        if (audioEnabled) {
            LARGE_INTEGER audioNow = {};
            QueryPerformanceCounter(&audioNow);
            const double audioElapsed =
                static_cast<double>(audioNow.QuadPart - startTime.QuadPart) /
                static_cast<double>(frequency.QuadPart);
            const unsigned long long audioTargetFrames = static_cast<unsigned long long>(
                audioElapsed * audioSession.outputFormat.nSamplesPerSec);
            if (!DrainAudioCapture(audioSession, audioTargetFrames,
                    audioFramesWritten, mediaFoundationAudioSink)) {
                writeFailed = true;
                break;
            }
        }

        if (params.maxBytes != 0 && (frameIndex % 15) == 0) {
            WIN32_FILE_ATTRIBUTE_DATA fileInfo = {};
            if (GetFileAttributesExW(params.path.c_str(), GetFileExInfoStandard, &fileInfo)) {
                const unsigned long long writtenBytes =
                    (static_cast<unsigned long long>(fileInfo.nFileSizeHigh) << 32) |
                    fileInfo.nFileSizeLow;
                if (writtenBytes >= params.maxBytes) {
                    outcome.limitReached = true;
                    break;
                }
            }
        }

        const double nextFrameSeconds = static_cast<double>(frameIndex) * framePeriod;
        for (;;) {
            LARGE_INTEGER now = {};
            QueryPerformanceCounter(&now);
            const double elapsed =
                static_cast<double>(now.QuadPart - startTime.QuadPart) /
                static_cast<double>(frequency.QuadPart);
            const double remaining = nextFrameSeconds - elapsed;
            if (remaining <= 0.002) {
                break;
            }
            DWORD sleepMilliseconds = remaining >= 0.018
                ? 15
                : static_cast<DWORD>(remaining * 1000.0);
            if (sleepMilliseconds == 0) {
                sleepMilliseconds = 1;
            }
            Sleep(sleepMilliseconds);
        }
    }

    if (audioEnabled && !setupFailed) {
        LARGE_INTEGER endNow = {};
        QueryPerformanceCounter(&endNow);
        const double totalElapsed =
            static_cast<double>(endNow.QuadPart - startTime.QuadPart) /
            static_cast<double>(frequency.QuadPart);
        const unsigned long long audioTargetFrames = static_cast<unsigned long long>(
            totalElapsed * audioSession.outputFormat.nSamplesPerSec);
        DrainAudioCapture(audioSession, audioTargetFrames,
            audioFramesWritten, mediaFoundationAudioSink);
    }
    StopAudioCapture(audioSession);

    if (previousBitmap != nullptr && previousBitmap != HGDI_ERROR) {
        SelectObject(memoryDc, previousBitmap);
    }
    if (frameBitmap != nullptr) {
        DeleteObject(frameBitmap);
    }
    if (memoryDc != nullptr) {
        DeleteDC(memoryDc);
    }
    if (screenDc != nullptr) {
        ReleaseDC(nullptr, screenDc);
    }

    if (sinkWriter != nullptr) {
        if (!setupFailed && !writeFailed && !captureFailed && frameIndex > 0) {
            hr = sinkWriter->Finalize();
            if (SUCCEEDED(hr)) {
                outcome.succeeded = true;
            } else {
                outcome.error = RecordingErrorText(L"No se pudo finalizar el archivo de video", hr);
            }
        } else if (frameIndex == 0 && !setupFailed) {
            outcome.error = L"La grabación se detuvo antes de capturar el primer fotograma.";
        } else if (captureFailed && !setupFailed) {
            outcome.error = L"Windows no pudo copiar la imagen de la pantalla durante la grabación.";
        } else if (writeFailed && !setupFailed) {
            outcome.error = RecordingErrorText(
                L"No se pudo escribir un fotograma del video o una muestra de audio",
                writeError);
        }
        sinkWriter->Release();
    }
    if (inputType != nullptr) {
        inputType->Release();
    }
    if (outputType != nullptr) {
        outputType->Release();
    }
    if (audioInputType != nullptr) {
        audioInputType->Release();
    }
    if (audioOutputType != nullptr) {
        audioOutputType->Release();
    }
    if (sinkAttributes != nullptr) {
        sinkAttributes->Release();
    }

    if (mfInitialized) {
        MFShutdown();
    }
    if (comInitialized) {
        CoUninitialize();
    }
    timeEndPeriod(1);

    if (!outcome.succeeded && !outcome.path.empty()) {
        DeleteFileW(outcome.path.c_str());
    }

    outcome.failedDuringSetup = setupFailed;
    return outcome;
}

#ifdef CAPTURA_RECORDING_COMPAT

// ---------------------------------------------------------------------------
// Modo compatible (solo CapturaAltC-Universal): grabación AVI escrita a mano
// con APIs básicas de Windows (GDI+ + WASAPI), usada automáticamente cuando
// Media Foundation o sus codificadores H.264/AAC no están disponibles
// (ediciones Windows N, DLLs de video faltantes, etc.).
// ---------------------------------------------------------------------------

constexpr DWORD kAviFlagHasIndex = 0x00000010;
constexpr DWORD kAviKeyFrame = 0x00000010;
constexpr DWORD kAviFourccMjpeg = 0x47504A4D; // 'MJPG'

struct AviIndexEntry {
    DWORD id = 0;
    DWORD flags = 0;
    DWORD offset = 0;
    DWORD size = 0;
};

struct AviMux {
    HANDLE file = INVALID_HANDLE_VALUE;
    unsigned long long chunkBytes = 0; // Bytes de chunks escritos dentro de 'movi'.
    unsigned long frameCount = 0;
    unsigned long long maxFrameBytes = 0;
    unsigned long long maxAudioChunkBytes = 0;
    unsigned long long audioSamples = 0;
    DWORD moviFourccOffset = 0;
    std::vector<AviIndexEntry> index;
    DWORD patchRiffSize = 0;
    DWORD patchAvihMaxBytesPerSec = 0;
    DWORD patchAvihTotalFrames = 0;
    DWORD patchAvihSuggestedBuffer = 0;
    DWORD patchVideoLength = 0;
    DWORD patchVideoBuffer = 0;
    DWORD patchAudioLength = 0;
    DWORD patchAudioBuffer = 0;
    DWORD patchMoviListSize = 0;
};

void AviPutU16(std::vector<BYTE>& out, unsigned short value)
{
    out.push_back(static_cast<BYTE>(value & 0xFF));
    out.push_back(static_cast<BYTE>((value >> 8) & 0xFF));
}

void AviPutU32(std::vector<BYTE>& out, DWORD value)
{
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<BYTE>((value >> (8 * i)) & 0xFF));
    }
}

void AviPutFourcc(std::vector<BYTE>& out, const char* fourcc)
{
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<BYTE>(fourcc[i]));
    }
}

bool AviPatchU32(const AviMux& mux, DWORD offset, DWORD value)
{
    LARGE_INTEGER position = {};
    position.QuadPart = offset;
    if (!SetFilePointerEx(mux.file, position, nullptr, FILE_BEGIN)) {
        return false;
    }
    return WriteAllToFile(mux.file, &value, sizeof(value));
}

bool AviWriteChunk(AviMux& mux, const char* chunkId, const void* data, DWORD size)
{
    if (!WriteAllToFile(mux.file, chunkId, 4) ||
        !WriteAllToFile(mux.file, &size, sizeof(size))) {
        return false;
    }
    if (size > 0 && !WriteAllToFile(mux.file, data, size)) {
        return false;
    }
    if ((size & 1) != 0) {
        const BYTE pad = 0;
        if (!WriteAllToFile(mux.file, &pad, 1)) {
            return false;
        }
    }

    AviIndexEntry entry = {};
    memcpy(&entry.id, chunkId, sizeof(entry.id));
    entry.flags = kAviKeyFrame;
    entry.offset = 4 + static_cast<DWORD>(mux.chunkBytes); // Relativo a 'movi'.
    entry.size = size;
    mux.index.push_back(entry);

    mux.chunkBytes += 8 + size + (size & 1);
    return true;
}

bool AviMuxOpen(AviMux& mux, const std::wstring& path, int width, int height,
    DWORD fps, bool compressed, bool hasAudio, WORD audioChannels,
    DWORD audioRate, std::wstring& error)
{
    mux.file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (mux.file == INVALID_HANDLE_VALUE) {
        error = L"No se pudo crear el archivo de video compatible.";
        return false;
    }

    std::vector<BYTE> header;
    const auto mark = [&header](DWORD& slot) {
        slot = static_cast<DWORD>(header.size());
    };

    AviPutFourcc(header, "RIFF");
    mark(mux.patchRiffSize);
    AviPutU32(header, 0);
    AviPutFourcc(header, "AVI ");

    AviPutFourcc(header, "LIST");
    const size_t hdrlListSizePos = header.size();
    AviPutU32(header, 0);
    AviPutFourcc(header, "hdrl");
    const size_t hdrlDataStart = header.size();

    // avih: MainAVIHeader (56 bytes).
    AviPutFourcc(header, "avih");
    AviPutU32(header, 56);
    AviPutU32(header, fps > 0 ? static_cast<DWORD>(1000000ULL / fps) : 33333);
    mark(mux.patchAvihMaxBytesPerSec);
    AviPutU32(header, 0);                 // dwPaddingGranularity
    AviPutU32(header, kAviFlagHasIndex);  // dwFlags
    mark(mux.patchAvihTotalFrames);
    AviPutU32(header, 0);                 // dwInitialFrames
    AviPutU32(header, hasAudio ? 2 : 1);  // dwStreams
    mark(mux.patchAvihSuggestedBuffer);
    AviPutU32(header, static_cast<DWORD>(width));
    AviPutU32(header, static_cast<DWORD>(height));
    for (int i = 0; i < 4; ++i) {
        AviPutU32(header, 0);             // dwReserved[4]
    }

    // strl de video.
    AviPutFourcc(header, "LIST");
    const size_t videoListSizePos = header.size();
    AviPutU32(header, 0);
    AviPutFourcc(header, "strl");
    const size_t videoListDataStart = header.size();

    AviPutFourcc(header, "strh");
    AviPutU32(header, 56);
    AviPutFourcc(header, "vids");
    AviPutFourcc(header, compressed ? "MJPG" : "DIB ");
    AviPutU32(header, 0);                 // dwFlags
    AviPutU16(header, 0);                 // wPriority
    AviPutU16(header, 0);                 // wLanguage
    AviPutU32(header, 0);                 // dwInitialFrames
    AviPutU32(header, 1);                 // dwScale
    AviPutU32(header, fps);               // dwRate
    AviPutU32(header, 0);                 // dwStart
    mark(mux.patchVideoLength);           // dwLength
    AviPutU32(header, 0);
    mark(mux.patchVideoBuffer);           // dwSuggestedBufferSize
    AviPutU32(header, 0xFFFFFFFF);        // dwQuality
    AviPutU32(header, 0);                 // dwSampleSize
    AviPutU16(header, 0);                 // rcFrame.left
    AviPutU16(header, 0);                 // rcFrame.top
    AviPutU16(header, static_cast<unsigned short>(width));
    AviPutU16(header, static_cast<unsigned short>(height));

    AviPutFourcc(header, "strf");
    AviPutU32(header, 40);
    AviPutU32(header, 40);                // biSize
    AviPutU32(header, static_cast<DWORD>(width));
    AviPutU32(header, static_cast<DWORD>(height));
    AviPutU16(header, 1);                 // biPlanes
    AviPutU16(header, compressed ? 24 : 32);
    AviPutU32(header, compressed ? kAviFourccMjpeg : 0);
    AviPutU32(header, compressed ? 0 : static_cast<DWORD>(width) * height * 4);
    for (int i = 0; i < 4; ++i) {
        AviPutU32(header, 0);             // PelsPerMeter/ClrUsed/ClrImportant
    }
    const DWORD videoListSize =
        static_cast<DWORD>(header.size() - videoListDataStart);
    for (int i = 0; i < 4; ++i) {
        header[videoListSizePos + i] =
            static_cast<BYTE>((videoListSize >> (8 * i)) & 0xFF);
    }

    if (hasAudio) {
        AviPutFourcc(header, "LIST");
        const size_t audioListSizePos = header.size();
        AviPutU32(header, 0);
        AviPutFourcc(header, "strl");
        const size_t audioListDataStart = header.size();

        const DWORD blockAlign = static_cast<DWORD>(audioChannels) * 2;

        AviPutFourcc(header, "strh");
        AviPutU32(header, 56);
        AviPutFourcc(header, "auds");
        AviPutU32(header, 0);             // fccHandler
        AviPutU32(header, 0);             // dwFlags
        AviPutU16(header, 0);             // wPriority
        AviPutU16(header, 0);             // wLanguage
        AviPutU32(header, 0);             // dwInitialFrames
        AviPutU32(header, blockAlign);    // dwScale
        AviPutU32(header, audioRate * blockAlign); // dwRate
        AviPutU32(header, 0);             // dwStart
        mark(mux.patchAudioLength);       // dwLength (en muestras)
        AviPutU32(header, 0);
        mark(mux.patchAudioBuffer);       // dwSuggestedBufferSize
        AviPutU32(header, 0);             // dwQuality
        AviPutU32(header, blockAlign);    // dwSampleSize
        for (int i = 0; i < 4; ++i) {
            AviPutU16(header, 0);         // rcFrame (no aplica a audio)
        }

        AviPutFourcc(header, "strf");
        AviPutU32(header, 18);
        AviPutU16(header, 1);             // wFormatTag = PCM
        AviPutU16(header, audioChannels);
        AviPutU32(header, audioRate);
        AviPutU32(header, audioRate * blockAlign);
        AviPutU16(header, static_cast<unsigned short>(blockAlign));
        AviPutU16(header, 16);            // wBitsPerSample
        AviPutU16(header, 0);             // cbSize

        const DWORD audioListSize =
            static_cast<DWORD>(header.size() - audioListDataStart);
        for (int i = 0; i < 4; ++i) {
            header[audioListSizePos + i] =
                static_cast<BYTE>((audioListSize >> (8 * i)) & 0xFF);
        }
    }

    const DWORD hdrlListSize =
        static_cast<DWORD>(header.size() - hdrlDataStart);
    for (int i = 0; i < 4; ++i) {
        header[hdrlListSizePos + i] =
            static_cast<BYTE>((hdrlListSize >> (8 * i)) & 0xFF);
    }

    AviPutFourcc(header, "LIST");
    mark(mux.patchMoviListSize);
    AviPutU32(header, 0);
    AviPutFourcc(header, "movi");
    mux.moviFourccOffset = static_cast<DWORD>(header.size() - 4);

    if (!WriteAllToFile(mux.file, header.data(), static_cast<DWORD>(header.size()))) {
        CloseHandle(mux.file);
        mux.file = INVALID_HANDLE_VALUE;
        error = L"No se pudo escribir la cabecera del video compatible.";
        return false;
    }
    return true;
}

bool AviMuxFinish(AviMux& mux, double totalSeconds, std::wstring& error)
{
    std::vector<BYTE> index;
    AviPutFourcc(index, "idx1");
    AviPutU32(index, static_cast<DWORD>(mux.index.size() * 16));
    for (const AviIndexEntry& entry : mux.index) {
        AviPutU32(index, entry.id);
        AviPutU32(index, entry.flags);
        AviPutU32(index, entry.offset);
        AviPutU32(index, entry.size);
    }
    if (!WriteAllToFile(mux.file, index.data(), static_cast<DWORD>(index.size()))) {
        error = L"No se pudo escribir el índice del video compatible.";
        CloseHandle(mux.file);
        mux.file = INVALID_HANDLE_VALUE;
        return false;
    }

    const unsigned long long totalFileBytes =
        static_cast<unsigned long long>(mux.moviFourccOffset) + 4 +
        mux.chunkBytes + index.size();
    if (totalFileBytes > 0xFFFF0000ULL) {
        error = L"El video compatible superó el límite de 4 GB del formato AVI.";
        CloseHandle(mux.file);
        mux.file = INVALID_HANDLE_VALUE;
        return false;
    }

    const double seconds = totalSeconds > 0.5 ? totalSeconds : 0.5;
    const unsigned long long bytesPerSecond = static_cast<unsigned long long>(
        static_cast<double>(mux.chunkBytes + index.size()) / seconds);

    unsigned long long suggested = mux.maxFrameBytes;
    if (mux.maxAudioChunkBytes > suggested) {
        suggested = mux.maxAudioChunkBytes;
    }
    if (suggested == 0) {
        suggested = 1;
    }

    const bool patched =
        AviPatchU32(mux, mux.patchRiffSize,
            static_cast<DWORD>(totalFileBytes - 8)) &&
        AviPatchU32(mux, mux.patchAvihMaxBytesPerSec,
            static_cast<DWORD>(bytesPerSecond > 0xFFFFFFFFULL
                ? 0xFFFFFFFFULL
                : bytesPerSecond)) &&
        AviPatchU32(mux, mux.patchAvihTotalFrames, mux.frameCount) &&
        AviPatchU32(mux, mux.patchAvihSuggestedBuffer,
            static_cast<DWORD>(suggested > 0xFFFFFFFFULL ? 0xFFFFFFFFULL : suggested)) &&
        AviPatchU32(mux, mux.patchVideoLength, mux.frameCount) &&
        AviPatchU32(mux, mux.patchVideoBuffer,
            static_cast<DWORD>(mux.maxFrameBytes == 0 ? 1 : mux.maxFrameBytes)) &&
        AviPatchU32(mux, mux.patchAudioLength, static_cast<DWORD>(mux.audioSamples)) &&
        AviPatchU32(mux, mux.patchAudioBuffer,
            static_cast<DWORD>(mux.maxAudioChunkBytes == 0 ? 1 : mux.maxAudioChunkBytes)) &&
        AviPatchU32(mux, mux.patchMoviListSize,
            static_cast<DWORD>(mux.chunkBytes + 4));

    if (!patched) {
        error = L"No se pudo finalizar la cabecera del video compatible.";
    }
    CloseHandle(mux.file);
    mux.file = INVALID_HANDLE_VALUE;
    return patched;
}

void ConvertFloatToPcm16(const BYTE* floatData, size_t sampleCount,
    std::vector<short>& out)
{
    out.resize(sampleCount);
    const auto* source = reinterpret_cast<const float*>(floatData);
    for (size_t i = 0; i < sampleCount; ++i) {
        float value = source[i];
        if (value > 1.0f) {
            value = 1.0f;
        } else if (value < -1.0f) {
            value = -1.0f;
        }
        const float scaled = value >= 0.0f ? value * 32767.0f : value * 32768.0f;
        long truncated = static_cast<long>(scaled);
        if (truncated > 32767) {
            truncated = 32767;
        } else if (truncated < -32768) {
            truncated = -32768;
        }
        out[i] = static_cast<short>(truncated);
    }
}

void FlipBitmapRows(const void* source, void* destination, int width, int height)
{
    const size_t stride = static_cast<size_t>(width) * 4;
    const auto* src = static_cast<const BYTE*>(source);
    auto* dst = static_cast<BYTE*>(destination);
    for (int row = 0; row < height; ++row) {
        memcpy(dst + static_cast<size_t>(height - 1 - row) * stride,
            src + static_cast<size_t>(row) * stride, stride);
    }
}

bool EncodeJpegFrame(Gdiplus::Bitmap* bitmap, const CLSID& jpegClsid,
    std::vector<BYTE>& output)
{
    IStream* stream = nullptr;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) || stream == nullptr) {
        return false;
    }

    ULONG quality = 90;
    Gdiplus::EncoderParameters parameters = {};
    parameters.Count = 1;
    parameters.Parameter[0].Guid = Gdiplus::EncoderQuality;
    parameters.Parameter[0].Type = Gdiplus::EncoderParameterValueTypeLong;
    parameters.Parameter[0].NumberOfValues = 1;
    parameters.Parameter[0].Value = &quality;

    bool ok = bitmap->Save(stream, &jpegClsid, &parameters) == Gdiplus::Ok;
    if (ok) {
        STATSTG statistics = {};
        ULARGE_INTEGER position = {};
        LARGE_INTEGER zero = {};
        ok = stream->Stat(&statistics, STATFLAG_NONAME) == S_OK &&
            statistics.cbSize.QuadPart > 0 &&
            stream->Seek(zero, STREAM_SEEK_SET, &position) == S_OK;
        if (ok) {
            output.resize(static_cast<size_t>(statistics.cbSize.QuadPart));
            ULONG total = 0;
            while (total < output.size()) {
                ULONG read = 0;
                const HRESULT readResult = stream->Read(
                    output.data() + total,
                    static_cast<ULONG>(output.size() - total), &read);
                if (read == 0) {
                    break;
                }
                if (FAILED(readResult)) {
                    break;
                }
                total += read;
            }
            ok = total == output.size();
        }
    }

    stream->Release();
    return ok;
}

std::wstring MakeCompatAviPath(const std::wstring& mp4Path)
{
    std::wstring base = mp4Path;
    if (base.size() >= 4 &&
        base.compare(base.size() - 4, 4, L".mp4") == 0) {
        base.resize(base.size() - 4);
    }
    base += L".avi";

    if (GetFileAttributesW(base.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return base;
    }
    for (unsigned int suffix = 1;; ++suffix) {
        std::wstring candidate = base.substr(0, base.size() - 4) +
            L"_" + std::to_wstring(suffix) + L".avi";
        if (GetFileAttributesW(candidate.c_str()) == INVALID_FILE_ATTRIBUTES) {
            return candidate;
        }
    }
}

RecordingOutcome RunRecordingCompatAvi(const RecordingParams& params)
{
    RecordingOutcome outcome;
    bool captureFailed = false;
    bool writeFailed = false;

    timeBeginPeriod(1);

    ULONG_PTR gdiplusToken = 0;
    Gdiplus::GdiplusStartupInput gdiplusInput;
    if (Gdiplus::GdiplusStartup(&gdiplusToken, &gdiplusInput, nullptr) != Gdiplus::Ok) {
        outcome.error =
            L"No se pudo inicializar el motor de imágenes de Windows para el modo compatible.";
        timeEndPeriod(1);
        return outcome;
    }

    outcome.path = MakeCompatAviPath(params.path);

    CLSID jpegClsid = {};
    bool useMjpeg = GetJpegEncoderClsid(jpegClsid);

    HDC screenDc = GetDC(nullptr);
    HDC memoryDc = screenDc != nullptr ? CreateCompatibleDC(screenDc) : nullptr;
    HBITMAP frameBitmap = nullptr;
    void* framePixels = nullptr;
    HGDIOBJ previousBitmap = nullptr;
    Gdiplus::Bitmap* frameImage = nullptr;

    if (screenDc != nullptr && memoryDc != nullptr) {
        BITMAPINFO bitmapInfo = {};
        bitmapInfo.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bitmapInfo.bmiHeader.biWidth = params.outputWidth;
        bitmapInfo.bmiHeader.biHeight = -params.outputHeight; // Top-down.
        bitmapInfo.bmiHeader.biPlanes = 1;
        bitmapInfo.bmiHeader.biBitCount = 32;
        bitmapInfo.bmiHeader.biCompression = BI_RGB;

        frameBitmap = CreateDIBSection(screenDc, &bitmapInfo,
            DIB_RGB_COLORS, &framePixels, nullptr, 0);
        if (frameBitmap != nullptr && framePixels != nullptr) {
            previousBitmap = SelectObject(memoryDc, frameBitmap);
            SetStretchBltMode(memoryDc,
                params.outputWidth == params.captureWidth && params.outputHeight == params.captureHeight
                    ? COLORONCOLOR
                    : HALFTONE);
        }
    }

    if (frameBitmap == nullptr || framePixels == nullptr) {
        outcome.error = L"No se pudo preparar la captura de pantalla para grabar.";
        captureFailed = true;
    }

    if (!captureFailed && useMjpeg) {
        frameImage = new Gdiplus::Bitmap(params.outputWidth, params.outputHeight,
            params.outputWidth * 4, PixelFormat32bppRGB,
            static_cast<BYTE*>(framePixels));
        if (frameImage->GetLastStatus() != Gdiplus::Ok) {
            delete frameImage;
            frameImage = nullptr;
            useMjpeg = false; // DIB crudo como último recurso.
        }
    }

    AudioCaptureSession audioSession;
    bool audioEnabled = false;
    if (!captureFailed && params.recordAudio) {
        if (StartAudioCapture(audioSession)) {
            audioEnabled = true;
        } else {
            outcome.audioNote = L"Sin audio: no se pudo acceder al sonido del sistema.";
        }
    }

    AviMux mux;
    if (!captureFailed) {
        if (!AviMuxOpen(mux, outcome.path, params.outputWidth, params.outputHeight,
                params.fps, useMjpeg, audioEnabled,
                audioEnabled ? audioSession.outputFormat.nChannels : 0,
                audioEnabled ? audioSession.outputFormat.nSamplesPerSec : 0,
                outcome.error)) {
            writeFailed = true;
        }
    }

    std::vector<BYTE> flipBuffer;
    if (!writeFailed && !captureFailed && !useMjpeg) {
        flipBuffer.resize(
            static_cast<size_t>(params.outputWidth) * params.outputHeight * 4);
    }

    std::vector<short> pcmBuffer;
    std::vector<BYTE> jpegBuffer;
    unsigned long long audioFramesWritten = 0;

    const AudioBlockSink compatAudioSink = [&](const BYTE* data, UINT32 frames) {
        const size_t sampleCount =
            static_cast<size_t>(frames) * audioSession.outputFormat.nChannels;
        if (data == nullptr) {
            pcmBuffer.assign(sampleCount, 0);
        } else {
            ConvertFloatToPcm16(data, sampleCount, pcmBuffer);
        }
        const DWORD bytes = static_cast<DWORD>(sampleCount * 2);
        if (!AviWriteChunk(mux, "01wb", pcmBuffer.data(), bytes)) {
            return false;
        }
        if (bytes > mux.maxAudioChunkBytes) {
            mux.maxAudioChunkBytes = bytes;
        }
        mux.audioSamples += frames;
        return true;
    };

    LARGE_INTEGER frequency = {};
    LARGE_INTEGER startTime = {};
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&startTime);
    const double framePeriod = 1.0 / static_cast<double>(params.fps);
    unsigned long long frameIndex = 0;

    while (!captureFailed && !writeFailed) {
        if (g_recordingStopRequested.load()) {
            break;
        }

        const BOOL copied = StretchBlt(memoryDc, 0, 0,
            params.outputWidth, params.outputHeight,
            screenDc, params.captureX, params.captureY,
            params.captureWidth, params.captureHeight, SRCCOPY | CAPTUREBLT);
        GdiFlush();
        if (!copied) {
            captureFailed = true;
            break;
        }

        bool frameOk = false;
        const char* videoChunkId = useMjpeg ? "00dc" : "00db";
        const BYTE* videoData = nullptr;
        DWORD videoSize = 0;
        if (useMjpeg) {
            if (EncodeJpegFrame(frameImage, jpegClsid, jpegBuffer)) {
                videoData = jpegBuffer.data();
                videoSize = static_cast<DWORD>(jpegBuffer.size());
                frameOk = AviWriteChunk(mux, videoChunkId, videoData, videoSize);
            }
        } else {
            FlipBitmapRows(framePixels, flipBuffer.data(),
                params.outputWidth, params.outputHeight);
            videoData = flipBuffer.data();
            videoSize = static_cast<DWORD>(flipBuffer.size());
            frameOk = AviWriteChunk(mux, videoChunkId, videoData, videoSize);
        }

        if (!frameOk) {
            writeFailed = true;
            break;
        }
        mux.frameCount++;
        if (!useMjpeg && flipBuffer.size() > mux.maxFrameBytes) {
            mux.maxFrameBytes = flipBuffer.size();
        } else if (useMjpeg && jpegBuffer.size() > mux.maxFrameBytes) {
            mux.maxFrameBytes = jpegBuffer.size();
        }
        ++frameIndex;

        // El AVI es de tasa fija: si un fotograma llegó tarde hay que repetir
        // el anterior para que la duración del video no quede por debajo del
        // audio. Se acota el relleno para no generar miles de fotogramas tras
        // un atasco largo.
        if (videoData != nullptr && params.fps > 0) {
            LARGE_INTEGER fillNow = {};
            QueryPerformanceCounter(&fillNow);
            const double fillElapsed =
                static_cast<double>(fillNow.QuadPart - startTime.QuadPart) /
                static_cast<double>(frequency.QuadPart);
            const unsigned long long expectedFrames =
                static_cast<unsigned long long>(fillElapsed * params.fps);
            unsigned int duplicates = 0;
            while (mux.frameCount < expectedFrames &&
                   duplicates < kMaxCompatFillFrames) {
                if (!AviWriteChunk(mux, videoChunkId, videoData, videoSize)) {
                    writeFailed = true;
                    break;
                }
                mux.frameCount++;
                ++duplicates;
            }
            if (writeFailed) {
                break;
            }
        }

        if (audioEnabled) {
            LARGE_INTEGER audioNow = {};
            QueryPerformanceCounter(&audioNow);
            const double audioElapsed =
                static_cast<double>(audioNow.QuadPart - startTime.QuadPart) /
                static_cast<double>(frequency.QuadPart);
            const unsigned long long audioTargetFrames = static_cast<unsigned long long>(
                audioElapsed * audioSession.outputFormat.nSamplesPerSec);
            if (!DrainAudioCapture(audioSession, audioTargetFrames,
                    audioFramesWritten, compatAudioSink)) {
                writeFailed = true;
                break;
            }
        }

        if (params.maxBytes != 0 && (frameIndex % 15) == 0) {
            WIN32_FILE_ATTRIBUTE_DATA fileInfo = {};
            if (GetFileAttributesExW(outcome.path.c_str(), GetFileExInfoStandard,
                    &fileInfo)) {
                const unsigned long long writtenBytes =
                    (static_cast<unsigned long long>(fileInfo.nFileSizeHigh) << 32) |
                    fileInfo.nFileSizeLow;
                if (writtenBytes >= params.maxBytes) {
                    outcome.limitReached = true;
                    break;
                }
            }
        }

        const double nextFrameSeconds =
            static_cast<double>(mux.frameCount) * framePeriod;
        for (;;) {
            LARGE_INTEGER now = {};
            QueryPerformanceCounter(&now);
            const double elapsed =
                static_cast<double>(now.QuadPart - startTime.QuadPart) /
                static_cast<double>(frequency.QuadPart);
            const double remaining = nextFrameSeconds - elapsed;
            if (remaining <= 0.002) {
                break;
            }
            DWORD sleepMilliseconds = remaining >= 0.018
                ? 15
                : static_cast<DWORD>(remaining * 1000.0);
            if (sleepMilliseconds == 0) {
                sleepMilliseconds = 1;
            }
            Sleep(sleepMilliseconds);
        }
    }

    double totalSeconds = 0.0;
    LARGE_INTEGER endNow = {};
    QueryPerformanceCounter(&endNow);
    totalSeconds = static_cast<double>(endNow.QuadPart - startTime.QuadPart) /
        static_cast<double>(frequency.QuadPart);

    if (audioEnabled && mux.file != INVALID_HANDLE_VALUE) {
        const unsigned long long audioTargetFrames = static_cast<unsigned long long>(
            totalSeconds * audioSession.outputFormat.nSamplesPerSec);
        DrainAudioCapture(audioSession, audioTargetFrames,
            audioFramesWritten, compatAudioSink);
    }
    StopAudioCapture(audioSession);

    if (mux.file != INVALID_HANDLE_VALUE) {
        if (!captureFailed && !writeFailed && frameIndex > 0) {
            if (AviMuxFinish(mux, totalSeconds, outcome.error)) {
                outcome.succeeded = true;
            }
        } else {
            if (frameIndex == 0 && !captureFailed && !writeFailed) {
                outcome.error =
                    L"La grabación se detuvo antes de capturar el primer fotograma.";
            } else if (captureFailed) {
                outcome.error =
                    L"Windows no pudo copiar la imagen de la pantalla durante la grabación.";
            } else if (outcome.error.empty()) {
                outcome.error =
                    L"No se pudo escribir un fotograma del video compatible.";
            }
            if (mux.file != INVALID_HANDLE_VALUE) {
                CloseHandle(mux.file);
                mux.file = INVALID_HANDLE_VALUE;
            }
        }
    }

    if (frameImage != nullptr) {
        delete frameImage;
        frameImage = nullptr;
    }
    if (previousBitmap != nullptr && previousBitmap != HGDI_ERROR) {
        SelectObject(memoryDc, previousBitmap);
    }
    if (frameBitmap != nullptr) {
        DeleteObject(frameBitmap);
    }
    if (memoryDc != nullptr) {
        DeleteDC(memoryDc);
    }
    if (screenDc != nullptr) {
        ReleaseDC(nullptr, screenDc);
    }

    Gdiplus::GdiplusShutdown(gdiplusToken);
    timeEndPeriod(1);

    if (!outcome.succeeded && !outcome.path.empty()) {
        DeleteFileW(outcome.path.c_str());
    }
    return outcome;
}

#endif // CAPTURA_RECORDING_COMPAT

RecordingOutcome RunRecording(const RecordingParams& params)
{
    RecordingOutcome outcome;
#ifdef CAPTURA_RECORDING_COMPAT
    outcome = RunRecordingMediaFoundation(params);
    if (!outcome.succeeded && outcome.failedDuringSetup) {
        // Reintento automático en modo compatible (AVI) cuando este equipo no
        // tiene Media Foundation o sus codificadores H.264/AAC.
        const RecordingOutcome compat = RunRecordingCompatAvi(params);
        if (compat.succeeded) {
            outcome = compat;
            if (compat.audioNote.empty()) {
                outcome.audioNote =
                    L"Modo compatible: grabado en AVI porque este equipo no tiene "
                    L"los componentes de video de Windows (Media Foundation).";
            } else {
                outcome.audioNote =
                    L"Modo compatible: grabado en AVI porque este equipo no tiene "
                    L"los componentes de video de Windows (Media Foundation).\n" +
                    compat.audioNote;
            }
        } else {
            outcome.error +=
                L"\n\nTambién se intentó el modo compatible AVI sin éxito.";
            if (!compat.error.empty()) {
                outcome.error += L"\n" + compat.error;
            }
        }
    }
#else
    outcome = RunRecordingMediaFoundation(params);
#endif

    if (outcome.succeeded && !outcome.path.empty()) {
        // Solo se llega aquí con un Finalize/AviMuxFinish correcto: el
        // temporal pasa a su nombre definitivo. En modo compatible el motor
        // escribe .avi aunque el nombre base sea .mp4, así que se conserva la
        // extensión real del archivo.
        std::wstring desiredPath =
            params.finalPath.empty() ? params.path : params.finalPath;
        const std::wstring workExtension = FileExtensionWithDot(outcome.path);
        if (!workExtension.empty() &&
            workExtension != FileExtensionWithDot(desiredPath)) {
            desiredPath = ReplaceFileExtension(desiredPath, workExtension);
        }

        std::wstring committedPath;
        if (CommitRecordingFile(outcome.path, desiredPath, committedPath)) {
            outcome.path = committedPath;
        }
        // Si el renombrado falla se conserva el temporal: el video es válido
        // y la notificación muestra su ruta real.
    }
    return outcome;
}

struct RecordingThreadContext {
    RecordingParams params;
};

DWORD WINAPI RecordingThreadProc(LPVOID argument)
{
    auto* context = static_cast<RecordingThreadContext*>(argument);
    g_recordingOutcome = RunRecording(context->params);
    delete context;
    PostMessageW(g_mainWindow, WM_RECORDING_DONE, 0, 0);
    return 0;
}

void StartRecording(HWND hwnd)
{
    if (g_recordingActive.load()) {
        return;
    }

    std::wstring folder;
    std::wstring error;
    if (!GetRecordingDirectory(folder, error)) {
        MessageBoxW(hwnd, error.c_str(), kAppTitle, MB_OK | MB_ICONERROR);
        return;
    }

    RECT bounds = {};
    if (!GetPrimaryMonitorBounds(bounds, error)) {
        MessageBoxW(hwnd, error.c_str(), kAppTitle, MB_OK | MB_ICONERROR);
        return;
    }

    RecordingParams params;
    const std::wstring finalPath = MakeUniqueFilePath(folder, L"Grabacion", L"mp4");
    params.path = MakeRecordingWorkPath(finalPath);
    params.finalPath = finalPath;
    // Restos de una grabación interrumpida anterior: el temporal se reutiliza
    // solo como nombre de trabajo, nunca se ofrece como resultado.
    DeleteFileW(params.path.c_str());
    const std::wstring pathForNotification = finalPath;
    params.captureX = bounds.left;
    params.captureY = bounds.top;
    params.captureWidth = bounds.right - bounds.left;
    params.captureHeight = bounds.bottom - bounds.top;

    const double scale = QualityScaleFactor(g_recQuality);
    params.outputWidth = AlignDownToEven(
        static_cast<int>(static_cast<double>(params.captureWidth) * scale));
    params.outputHeight = AlignDownToEven(
        static_cast<int>(static_cast<double>(params.captureHeight) * scale));
    params.fps = g_recFps == 60 ? 60 : 30;
    params.bitrate = ComputeRecordingBitrate(
        params.outputWidth, params.outputHeight, params.fps, g_recQuality);
    params.maxBytes = g_recMaxSizeMb != 0
        ? (static_cast<unsigned long long>(g_recMaxSizeMb) << 20)
        : 0;
    params.recordAudio = g_recAudioEnabled;

    g_sessionEnding.store(false);
    g_recordingStopRequested.store(false);
    g_recordingOutcome = RecordingOutcome{};

    auto* context = new RecordingThreadContext();
    context->params = std::move(params);
    HANDLE thread = CreateThread(nullptr, 0, RecordingThreadProc, context, 0, nullptr);
    if (thread == nullptr) {
        delete context;
        MessageBoxW(hwnd, L"No se pudo iniciar la grabación de pantalla.",
            kAppTitle, MB_OK | MB_ICONERROR);
        return;
    }

    g_recordingThread = thread;
    g_recordingActive.store(true);
    QueryPerformanceCounter(&g_recordingStartTime);

    if (g_recTimerVisible) {
        ShowRecordingTimer();
    }

    if (g_recNotificationsEnabled) {
        ShowTrayMessage(hwnd, L"Grabación iniciada",
            L"Grabando la pantalla del monitor principal en:\n" + pathForNotification,
            NIIF_INFO | NIIF_NOSOUND);
    }
}

void StopRecording()
{
    if (!g_recordingActive.load()) {
        return;
    }
    g_recordingStopRequested.store(true);
}

void ToggleRecording(HWND hwnd)
{
    if (g_recordingActive.load()) {
        StopRecording();
    } else {
        StartRecording(hwnd);
    }
}

void OnRecordingDone(HWND hwnd)
{
    if (g_recordingThread != nullptr) {
        WaitForSingleObject(g_recordingThread, INFINITE);
        CloseHandle(g_recordingThread);
        g_recordingThread = nullptr;
    }
    g_recordingActive.store(false);
    HideRecordingTimer();

    // Durante el cierre de sesión el archivo ya quedó finalizado: no se
    // muestran notificaciones ni cuadros de diálogo que bloqueen el apagado.
    if (g_sessionEnding.load()) {
        return;
    }

    const RecordingOutcome outcome = g_recordingOutcome;
    if (outcome.succeeded) {
        if (g_recNotificationsEnabled) {
            std::wstring message = outcome.limitReached
                ? L"Se alcanzó el tamaño máximo configurado.\nGrabación guardada en:\n" + outcome.path
                : L"Grabación guardada en:\n" + outcome.path;
            if (!outcome.audioNote.empty()) {
                message += L"\n" + outcome.audioNote;
            }
            ShowTrayMessage(hwnd, L"Grabación finalizada", message, NIIF_INFO | NIIF_NOSOUND);
        }
    } else {
        MessageBoxW(hwnd, outcome.error.c_str(), kAppTitle, MB_OK | MB_ICONERROR);
    }
}

// Detiene la grabación en curso y espera (como máximo timeoutMs) a que el
// hilo de grabación escriba el índice y cierre el archivo. Sin avisos: se usa
// en el apagado y en WM_DESTROY, donde un cuadro modal bloquearía el cierre.
void StopRecordingAndWait(DWORD timeoutMs)
{
    if (!g_recordingActive.load() && g_recordingThread == nullptr) {
        return;
    }
    g_recordingStopRequested.store(true);
    if (g_recordingThread != nullptr &&
        WaitForSingleObject(g_recordingThread, timeoutMs) == WAIT_OBJECT_0) {
        CloseHandle(g_recordingThread);
        g_recordingThread = nullptr;
        g_recordingActive.store(false);
    }
    HideRecordingTimer();
}

// Windows va a cerrar la sesión (apagado/reinicio/cierre de sesión): finaliza
// la grabación antes de aceptar para que el MP4/AVI quede con su índice. Si el
// hilo no termina dentro del plazo, el sistema cerrará el proceso igualmente:
// no se fuerza TerminateThread para no dejar el archivo a medio escribir.
void FinalizeRecordingForSessionEnd()
{
    g_sessionEnding.store(true);
    StopRecordingAndWait(kSessionEndRecordingTimeoutMs);
}

struct MaxSizeDialogState {
    bool accepted = false;
    DWORD valueMb = 0;
};

LRESULT CALLBACK MaxSizeDialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message) {
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case IDOK: {
            wchar_t buffer[32] = {};
            GetDlgItemTextW(dialog, IDC_INPUT_EDIT, buffer, ARRAYSIZE(buffer));
            wchar_t* end = nullptr;
            const unsigned long parsed = std::wcstoul(buffer, &end, 10);
            if (buffer[0] == L'\0' || end == nullptr || *end != L'\0') {
                MessageBeep(MB_ICONWARNING);
                SetFocus(GetDlgItem(dialog, IDC_INPUT_EDIT));
                return 0;
            }

            auto* state = reinterpret_cast<MaxSizeDialogState*>(
                GetWindowLongPtrW(dialog, GWLP_USERDATA));
            if (state != nullptr) {
                state->valueMb = parsed > kMaxRecordingSizeMbLimit
                    ? kMaxRecordingSizeMbLimit
                    : static_cast<DWORD>(parsed);
                state->accepted = true;
            }
            DestroyWindow(dialog);
            return 0;
        }

        case IDCANCEL:
            DestroyWindow(dialog);
            return 0;

        default:
            break;
        }
        break;

    case WM_SYSCOMMAND:
        if ((wParam & 0xFFF0) == SC_CLOSE) {
            DestroyWindow(dialog);
            return 0;
        }
        break;

    case WM_CLOSE:
        DestroyWindow(dialog);
        return 0;

    default:
        break;
    }

    return DefWindowProcW(dialog, message, wParam, lParam);
}

void RegisterInputDialogClass()
{
    static bool registered = false;
    if (registered) {
        return;
    }

    WNDCLASSEXW windowClass = {};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.lpfnWndProc = MaxSizeDialogProc;
    windowClass.hInstance = g_instance;
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    windowClass.lpszClassName = kInputDialogClass;
    registered = RegisterClassExW(&windowClass) != 0;
}

void ShowMaxSizeDialog(HWND owner)
{
    RegisterInputDialogClass();

    MaxSizeDialogState state;
    const UINT dpi = WindowDpi(owner);
    const auto scaled = [dpi](int value) { return MulDiv(value, dpi, 96); };

    HWND dialog = CreateWindowExW(WS_EX_DLGMODALFRAME, kInputDialogClass,
        L"Tamaño máximo de la grabación",
        WS_POPUP | WS_CAPTION | WS_SYSMENU,
        CW_USEDEFAULT, CW_USEDEFAULT, scaled(330), scaled(170),
        owner, nullptr, g_instance, nullptr);
    if (dialog == nullptr) {
        MessageBoxW(owner, L"No se pudo abrir el cuadro de tamaño máximo.",
            kAppTitle, MB_OK | MB_ICONERROR);
        return;
    }
    SetWindowLongPtrW(dialog, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state));

    NONCLIENTMETRICSW metrics = {};
    metrics.cbSize = sizeof(metrics);
    HFONT font = nullptr;
    bool createdFont = false;
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0)) {
        font = CreateFontIndirectW(&metrics.lfMessageFont);
        createdFont = font != nullptr;
    }
    if (font == nullptr) {
        font = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
    }

    RECT client = {};
    GetClientRect(dialog, &client);
    const int innerMargin = scaled(14);

    HWND label = CreateWindowExW(0, L"STATIC",
        L"Tamaño máximo en megabytes (0 = sin límite):",
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        innerMargin, scaled(12), client.right - innerMargin * 2, scaled(18),
        dialog, reinterpret_cast<HMENU>(IDC_INPUT_LABEL), g_instance, nullptr);

    HWND edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | ES_NUMBER,
        innerMargin, scaled(36), client.right - innerMargin * 2, scaled(24),
        dialog, reinterpret_cast<HMENU>(IDC_INPUT_EDIT), g_instance, nullptr);

    HWND hint = CreateWindowExW(0, L"STATIC",
        L"Cuando la grabación llegue a ese tamaño se detendrá y el video se guardará.",
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        innerMargin, scaled(66), client.right - innerMargin * 2, scaled(32),
        dialog, reinterpret_cast<HMENU>(IDC_INPUT_HINT), g_instance, nullptr);

    const int buttonWidth = scaled(84);
    const int buttonHeight = scaled(26);
    HWND cancelButton = CreateWindowExW(0, L"BUTTON", L"Cancelar",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        client.right - innerMargin - buttonWidth, client.bottom - innerMargin - buttonHeight,
        buttonWidth, buttonHeight,
        dialog, reinterpret_cast<HMENU>(IDCANCEL), g_instance, nullptr);

    HWND acceptButton = CreateWindowExW(0, L"BUTTON", L"Aceptar",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
        client.right - innerMargin - buttonWidth * 2 - scaled(8),
        client.bottom - innerMargin - buttonHeight,
        buttonWidth, buttonHeight,
        dialog, reinterpret_cast<HMENU>(IDOK), g_instance, nullptr);

    for (HWND child : {label, edit, hint, cancelButton, acceptButton}) {
        if (child != nullptr) {
            SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        }
    }

    SetWindowTextW(edit, std::to_wstring(g_recMaxSizeMb).c_str());

    EnableWindow(owner, FALSE);
    CenterDialogOnActiveMonitor(dialog);
    ShowWindow(dialog, SW_SHOW);
    SetForegroundWindow(dialog);
    SetFocus(edit);
    SendMessageW(edit, EM_SETSEL, 0, -1);

    MSG message = {};
    while (IsWindow(dialog)) {
        const BOOL result = GetMessageW(&message, nullptr, 0, 0);
        if (result <= 0) {
            if (result == 0) {
                PostQuitMessage(static_cast<int>(message.wParam));
            }
            break;
        }
        if (!IsDialogMessageW(dialog, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }

    EnableWindow(owner, TRUE);

    if (createdFont && font != nullptr) {
        DeleteObject(font);
    }

    if (state.accepted) {
        g_recMaxSizeMb = state.valueMb;
        SaveSettings();
    }
}

void BuildContextMenu(HMENU menu)
{
    if (menu == nullptr) {
        return;
    }

    AppendMenuW(menu, MF_STRING, IDM_TOGGLE_NOTIFICATION,
        g_notificationsEnabled
            ? L"Desactivar notificación de captura"
            : L"Activar notificación de captura");

    const std::wstring changeHotkeyText =
        L"Cambiar combinación de captura (" +
        FormatHotkey(g_hotkeyModifiers, g_hotkeyVirtualKey) + L")...";
    AppendMenuW(menu, MF_STRING, IDM_CHANGE_HOTKEY, changeHotkeyText.c_str());
    AppendMenuW(menu, MF_STRING, IDM_CHOOSE_FOLDER, L"Elegir carpeta de capturas...");

    const bool recording = g_recordingActive.load();
    const std::wstring recordHotkeyText =
        FormatHotkey(g_recHotkeyModifiers, g_recHotkeyVirtualKey);
    const DWORD inactiveFlag = recording ? MF_GRAYED : 0;

    HMENU recordMenu = CreatePopupMenu();
    if (recordMenu != nullptr) {
        std::wstring toggleText = recording ? L"Detener grabación (" : L"Iniciar grabación (";
        toggleText += recordHotkeyText;
        toggleText += L")";
        AppendMenuW(recordMenu, MF_STRING, IDM_REC_TOGGLE, toggleText.c_str());

        AppendMenuW(recordMenu, MF_SEPARATOR, 0, nullptr);

        AppendMenuW(recordMenu, MF_STRING | inactiveFlag, IDM_REC_CHANGE_HOTKEY,
            (L"Cambiar combinación de grabación (" + recordHotkeyText + L")...").c_str());
        AppendMenuW(recordMenu, MF_STRING | inactiveFlag, IDM_REC_CHOOSE_FOLDER,
            L"Elegir carpeta de grabaciones...");

        AppendMenuW(recordMenu, MF_SEPARATOR, 0, nullptr);

        AppendMenuW(recordMenu,
            MF_STRING | (g_recNotificationsEnabled ? MF_CHECKED : 0),
            IDM_REC_NOTIFICATION, L"Notificaciones al iniciar y terminar");
        AppendMenuW(recordMenu,
            MF_STRING | (g_recTimerVisible ? MF_CHECKED : 0),
            IDM_REC_TIMER_VISIBLE, L"Mostrar temporizador");

        HMENU positionMenu = CreatePopupMenu();
        if (positionMenu != nullptr) {
            AppendMenuW(positionMenu,
                MF_STRING | (g_recTimerCorner == kTimerCornerTopLeft ? MF_CHECKED : 0),
                IDM_REC_TIMER_TOP_LEFT, L"Arriba a la izquierda");
            AppendMenuW(positionMenu,
                MF_STRING | (g_recTimerCorner == kTimerCornerTopRight ? MF_CHECKED : 0),
                IDM_REC_TIMER_TOP_RIGHT, L"Arriba a la derecha");
            AppendMenuW(positionMenu,
                MF_STRING | (g_recTimerCorner == kTimerCornerBottomLeft ? MF_CHECKED : 0),
                IDM_REC_TIMER_BOTTOM_LEFT, L"Abajo a la izquierda");
            AppendMenuW(positionMenu,
                MF_STRING | (g_recTimerCorner == kTimerCornerBottomRight ? MF_CHECKED : 0),
                IDM_REC_TIMER_BOTTOM_RIGHT, L"Abajo a la derecha");
            AppendMenuW(recordMenu, MF_POPUP,
                reinterpret_cast<UINT_PTR>(positionMenu), L"Posición del temporizador");
        }

        HMENU fpsMenu = CreatePopupMenu();
        if (fpsMenu != nullptr) {
            AppendMenuW(fpsMenu, MF_STRING | (g_recFps == 30 ? MF_CHECKED : 0),
                IDM_REC_FPS_30, L"30");
            AppendMenuW(fpsMenu, MF_STRING | (g_recFps == 60 ? MF_CHECKED : 0),
                IDM_REC_FPS_60, L"60");
            AppendMenuW(recordMenu, MF_POPUP | inactiveFlag,
                reinterpret_cast<UINT_PTR>(fpsMenu), L"FPS de la grabación");
        }

        HMENU qualityMenu = CreatePopupMenu();
        if (qualityMenu != nullptr) {
            AppendMenuW(qualityMenu,
                MF_STRING | (g_recQuality == kRecordingQualityLow ? MF_CHECKED : 0),
                IDM_REC_QUALITY_LOW, L"Baja (mitad de resolución)");
            AppendMenuW(qualityMenu,
                MF_STRING | (g_recQuality == kRecordingQualityMedium ? MF_CHECKED : 0),
                IDM_REC_QUALITY_MEDIUM, L"Media (75% de resolución)");
            AppendMenuW(qualityMenu,
                MF_STRING | (g_recQuality == kRecordingQualityNative ? MF_CHECKED : 0),
                IDM_REC_QUALITY_NATIVE, L"Nativa de la pantalla");
            AppendMenuW(recordMenu, MF_POPUP | inactiveFlag,
                reinterpret_cast<UINT_PTR>(qualityMenu), L"Calidad de la grabación");
        }

        HMENU maxSizeMenu = CreatePopupMenu();
        if (maxSizeMenu != nullptr) {
            static const DWORD kPresetSizes[] = { 0, 50, 100, 250, 500, 1000, 2000 };
            static const UINT kPresetIds[] = {
                IDM_REC_MAXSIZE_NONE, IDM_REC_MAXSIZE_50, IDM_REC_MAXSIZE_100,
                IDM_REC_MAXSIZE_250, IDM_REC_MAXSIZE_500, IDM_REC_MAXSIZE_1000,
                IDM_REC_MAXSIZE_2000,
            };
            static const wchar_t* kPresetLabels[] = {
                L"Sin límite", L"50 MB", L"100 MB", L"250 MB", L"500 MB",
                L"1000 MB", L"2000 MB",
            };

            bool matchesPreset = false;
            for (size_t i = 0; i < ARRAYSIZE(kPresetSizes); ++i) {
                const bool selected = g_recMaxSizeMb == kPresetSizes[i];
                if (selected) {
                    matchesPreset = true;
                }
                AppendMenuW(maxSizeMenu,
                    MF_STRING | (selected ? MF_CHECKED : 0),
                    kPresetIds[i], kPresetLabels[i]);
            }

            std::wstring customLabel = L"Personalizado...";
            if (!matchesPreset) {
                customLabel = L"Personalizado (" +
                    std::to_wstring(g_recMaxSizeMb) + L" MB)...";
            }
            AppendMenuW(maxSizeMenu,
                MF_STRING | (!matchesPreset ? MF_CHECKED : 0),
                IDM_REC_MAXSIZE_CUSTOM, customLabel.c_str());

            AppendMenuW(recordMenu, MF_POPUP | inactiveFlag,
                reinterpret_cast<UINT_PTR>(maxSizeMenu), L"Tamaño máximo");
        }

        AppendMenuW(recordMenu, MF_STRING | inactiveFlag |
                (g_recAudioEnabled ? MF_CHECKED : 0),
            IDM_REC_AUDIO, L"Grabar audio del sistema");

        AppendMenuW(menu, MF_POPUP,
            reinterpret_cast<UINT_PTR>(recordMenu), L"Grabación de pantalla");
    }
}

void RegisterRecordingHotkey(HWND hwnd)
{
    g_recHotkeyRegistered = RegisterHotKey(hwnd, kRecordHotkeyId,
        g_recHotkeyModifiers | MOD_NOREPEAT, g_recHotkeyVirtualKey) != FALSE;

    if (!g_recHotkeyRegistered &&
        (g_recHotkeyModifiers != kDefaultRecordHotkeyModifiers ||
         g_recHotkeyVirtualKey != kDefaultRecordHotkeyVirtualKey)) {
        if (RegisterHotKey(hwnd, kRecordHotkeyId,
                kDefaultRecordHotkeyModifiers | MOD_NOREPEAT,
                kDefaultRecordHotkeyVirtualKey)) {
            g_recHotkeyRegistered = true;
            g_recHotkeyModifiers = kDefaultRecordHotkeyModifiers;
            g_recHotkeyVirtualKey = kDefaultRecordHotkeyVirtualKey;
            SaveSettings();
            MessageBoxW(hwnd,
                L"La combinación de grabación guardada no se pudo activar. "
                L"Se restauró Alt+R como atajo para grabar.",
                kAppTitle, MB_OK | MB_ICONINFORMATION);
            return;
        }
    }

    if (!g_recHotkeyRegistered) {
        MessageBoxW(hwnd,
            L"No se pudo activar la combinación de teclas para grabar.\n\n"
            L"Podés grabar desde el menú del icono de la bandeja "
            L"(Grabación de pantalla) o probar otra combinación desde ese menú.",
            kAppTitle, MB_OK | MB_ICONWARNING);
    }
}

// Trabajo real de la recarga. Se ejecuta siempre en el hilo que posee la
// ventana del modulo (dueño tambien de los atajos y del bucle de mensajes).
// Devuelve false si el fichero no se pudo leer o si el atajo de captura no se
// pudo volver a registrar.
bool ReloadSettingsFromDisk()
{
    // La ruta publica es la misma que usa el cuadro de ajustes unificado;
    // CapturaModuloRutaConfig() inicializa el almacenamiento si hace falta.
    const std::wstring ruta = CapturaModuloRutaConfig();
    if (ruta.empty()) {
        return false;
    }

    // LoadSettings() lee de g_settingsFilePath. Lo apuntamos a la ruta publica
    // y lo dejamos igual que estaba al terminar (incluidos los SaveSettings()
    // de los fallbacks de atajos, que escriben en esa misma ruta).
    const std::wstring rutaAnterior = g_settingsFilePath;
    g_settingsFilePath = ruta;

    if (!LoadSettings()) {
        g_settingsFilePath = rutaAnterior;
        return false;
    }

    bool resultado = true;
    if (g_capturaActivo && g_mainWindow != nullptr && IsWindow(g_mainWindow)) {
        // Hay que quitar primero los atajos viejos: RegisterHotKey con una
        // combinacion/distinta id ya ocupada falla con ERROR_HOTKEY_ALREADY_REGISTERED.
        UnregisterHotKey(g_mainWindow, kHotkeyId);
        UnregisterHotKey(g_mainWindow, kRecordHotkeyId);
        g_recHotkeyRegistered = false;

        resultado = RegisterHotKey(g_mainWindow, kHotkeyId,
            g_hotkeyModifiers | MOD_NOREPEAT, g_hotkeyVirtualKey) != FALSE;
        if (!resultado &&
            (g_hotkeyModifiers != kDefaultHotkeyModifiers ||
             g_hotkeyVirtualKey != kDefaultHotkeyVirtualKey)) {
            if (RegisterHotKey(g_mainWindow, kHotkeyId,
                    kDefaultHotkeyModifiers | MOD_NOREPEAT, kDefaultHotkeyVirtualKey)) {
                resultado = true;
                g_hotkeyModifiers = kDefaultHotkeyModifiers;
                g_hotkeyVirtualKey = kDefaultHotkeyVirtualKey;
                SaveSettings();
            }
        }
        if (!resultado) {
            MessageBoxW(g_mainWindow,
                L"No se pudo activar la combinación de teclas para capturar "
                L"después de aplicar los ajustes.\n\n"
                L"Otra aplicación puede estar usando esa combinación.",
                kAppTitle, MB_OK | MB_ICONERROR);
        }

        // RegisterRecordingHotkey aplica el mismo criterio que al arrancar:
        // re-registra con los valores nuevos y, si fallan, prueba Alt+R y
        // avisa al usuario. Tambien actualiza g_recHotkeyRegistered.
        RegisterRecordingHotkey(g_mainWindow);
        UpdateTrayToolTip();

        // El cronometro y su posicion se leen en vivo; si hay una grabacion en
        // curso hay que reflejar el cambio ahora mismo.
        if (g_recordingActive.load()) {
            if (g_recTimerVisible) {
                ShowRecordingTimer();
            } else {
                HideRecordingTimer();
            }
            UpdateRecordingTimerWindow();
        }
    }

    g_settingsFilePath = rutaAnterior;
    return resultado;
}

LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    if (message == WM_RELOAD_SETTINGS) {
        // lParam transporta la propiedad (un shared_ptr en heap) del contexto.
        // El receptor la toma siempre, incluso si el emisor ya se fue.
        auto* propietario = reinterpret_cast<std::shared_ptr<ReloadSettingsContext>*>(lParam);
        if (propietario != nullptr) {
            std::shared_ptr<ReloadSettingsContext> contexto = std::move(*propietario);
            delete propietario;                 // el wrapper ya no es necesario

            // La recarga se aplica aunque el emisor haya abandonado la espera.
            const bool resultado = ReloadSettingsFromDisk();
            if (!contexto->abandoned.load(std::memory_order_acquire)) {
                contexto->ok.store(resultado, std::memory_order_release);
                if (contexto->doneReceiver != nullptr) {
                    SetEvent(contexto->doneReceiver);
                }
            }
            // El receptor es dueno exclusivo de su handle duplicado.
            if (contexto->doneReceiver != nullptr) {
                CloseHandle(contexto->doneReceiver);
                contexto->doneReceiver = nullptr;
            }
        }
        return 0;
    }

    if (message == WM_RECORDING_DONE) {
        OnRecordingDone(hwnd);
        return 0;
    }

    switch (message) {
    case WM_HOTKEY:
        if (!g_hotkeyDialogOpen) {
            if (wParam == kHotkeyId) {
                TakeScreenshotWithFeedback(hwnd);
            } else if (wParam == kRecordHotkeyId && g_recHotkeyRegistered) {
                ToggleRecording(hwnd);
            }
        }
        return 0;

    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case IDM_TOGGLE_NOTIFICATION:
            g_notificationsEnabled = !g_notificationsEnabled;
            SaveSettings();
            return 0;
        case IDM_CHANGE_HOTKEY:
            if (!g_hotkeyDialogOpen) {
                ShowHotkeyDialog(hwnd, HotkeyPurpose::Capture);
            }
            return 0;
        case IDM_CHOOSE_FOLDER:
            ChooseCaptureDirectory(hwnd);
            return 0;
        case IDM_REC_TOGGLE:
            ToggleRecording(hwnd);
            return 0;
        case IDM_REC_CHANGE_HOTKEY:
            if (!g_hotkeyDialogOpen && !g_recordingActive.load()) {
                ShowHotkeyDialog(hwnd, HotkeyPurpose::Recording);
            }
            return 0;
        case IDM_REC_CHOOSE_FOLDER:
            if (!g_recordingActive.load()) {
                ChooseRecordingDirectory(hwnd);
            }
            return 0;
        case IDM_REC_NOTIFICATION:
            g_recNotificationsEnabled = !g_recNotificationsEnabled;
            SaveSettings();
            return 0;
        case IDM_REC_TIMER_VISIBLE:
            g_recTimerVisible = !g_recTimerVisible;
            SaveSettings();
            if (g_recordingActive.load()) {
                if (g_recTimerVisible) {
                    ShowRecordingTimer();
                } else {
                    HideRecordingTimer();
                }
            }
            return 0;
        case IDM_REC_TIMER_TOP_LEFT:
        case IDM_REC_TIMER_TOP_RIGHT:
        case IDM_REC_TIMER_BOTTOM_LEFT:
        case IDM_REC_TIMER_BOTTOM_RIGHT: {
            int corner = kTimerCornerTopLeft;
            if (LOWORD(wParam) == IDM_REC_TIMER_TOP_RIGHT) {
                corner = kTimerCornerTopRight;
            } else if (LOWORD(wParam) == IDM_REC_TIMER_BOTTOM_LEFT) {
                corner = kTimerCornerBottomLeft;
            } else if (LOWORD(wParam) == IDM_REC_TIMER_BOTTOM_RIGHT) {
                corner = kTimerCornerBottomRight;
            }
            g_recTimerCorner = corner;
            SaveSettings();
            if (g_recordingActive.load() && g_recTimerVisible) {
                UpdateRecordingTimerWindow();
            }
            return 0;
        }
        case IDM_REC_FPS_30:
            g_recFps = 30;
            SaveSettings();
            return 0;
        case IDM_REC_FPS_60:
            g_recFps = 60;
            SaveSettings();
            return 0;
        case IDM_REC_QUALITY_LOW:
            g_recQuality = kRecordingQualityLow;
            SaveSettings();
            return 0;
        case IDM_REC_QUALITY_MEDIUM:
            g_recQuality = kRecordingQualityMedium;
            SaveSettings();
            return 0;
        case IDM_REC_QUALITY_NATIVE:
            g_recQuality = kRecordingQualityNative;
            SaveSettings();
            return 0;
        case IDM_REC_MAXSIZE_NONE:
            g_recMaxSizeMb = 0;
            SaveSettings();
            return 0;
        case IDM_REC_MAXSIZE_50:
        case IDM_REC_MAXSIZE_100:
        case IDM_REC_MAXSIZE_250:
        case IDM_REC_MAXSIZE_500:
        case IDM_REC_MAXSIZE_1000:
        case IDM_REC_MAXSIZE_2000: {
            DWORD sizeMb = 0;
            switch (LOWORD(wParam)) {
            case IDM_REC_MAXSIZE_50: sizeMb = 50; break;
            case IDM_REC_MAXSIZE_100: sizeMb = 100; break;
            case IDM_REC_MAXSIZE_250: sizeMb = 250; break;
            case IDM_REC_MAXSIZE_500: sizeMb = 500; break;
            case IDM_REC_MAXSIZE_1000: sizeMb = 1000; break;
            case IDM_REC_MAXSIZE_2000: sizeMb = 2000; break;
            default: break;
            }
            g_recMaxSizeMb = sizeMb;
            SaveSettings();
            return 0;
        }
        case IDM_REC_MAXSIZE_CUSTOM:
            ShowMaxSizeDialog(hwnd);
            return 0;
        case IDM_REC_AUDIO:
            g_recAudioEnabled = !g_recAudioEnabled;
            SaveSettings();
            return 0;
        case IDM_CLOSE:
            // El modulo se cierra desde el menu de OLINGUAN.
            return 0;
        default:
            break;
        }
        break;

    case WM_QUERYENDSESSION:
        // El sistema pregunta si se puede cerrar la sesión: se responde TRUE
        // solo después de finalizar la grabación en curso (índice incluido).
        FinalizeRecordingForSessionEnd();
        return TRUE;

    case WM_ENDSESSION:
        if (wParam != 0) {
            // Confirmado el cierre; por si no hubo consulta previa.
            FinalizeRecordingForSessionEnd();
        } else {
            // El cierre se canceló: el módulo sigue vivo y puede volver a
            // grabar con notificaciones normales.
            g_sessionEnding.store(false);
        }
        return 0;

    case WM_DESTROY:
        // Sin avisos: la ventana está desapareciendo y un cuadro modal
        // dejaría el archivo sin Finalize si el usuario no lo cierra.
        g_sessionEnding.store(true);
        StopRecordingAndWait(10000);
        if (g_timerWindow != nullptr && IsWindow(g_timerWindow)) {
            DestroyWindow(g_timerWindow);
        }
        UnregisterHotKey(hwnd, kHotkeyId);
        UnregisterHotKey(hwnd, kRecordHotkeyId);
        return 0;

    default:
        break;
    }

    return DefWindowProcW(hwnd, message, wParam, lParam);
}

} // namespace

namespace venta {

// Contrato en captura.h: aplica el DPI awareness una sola vez (la funcion
// real vive en el namespace anonimo de este fichero).
void enable_high_dpi_awareness()
{
    EnableHighDpiAwareness();
}

// Núcleo compartido del cuadro secuencial de DOS teclas (contrato en
// captura.h). Reutiliza sin duplicar la maquinaria del módulo captura:
// HotkeyDialogState, HotkeyDialogProc y HandleHotkeyDialogKey (namespace
// anónimo de este fichero), la plantilla IDD_HOTKEY de hotkey.rc y sus
// textos, y el RegisterHotKey de PRUEBA contra 'parent' que detecta
// conflictos en el paso de la segunda tecla. El flujo de captura
// (ShowHotkeyDialog, arriba) usa este núcleo desde la refactorización y su
// comportamiento no cambia: en éxito el registro de PRUEBA que queda sobre
// el owner con el id del llamador es el registro definitivo, y en
// cancelación/fallo el llamador restituye su combinación anterior.
bool capture_two_key_hotkey(HWND parent, UINT hotkey_test_id,
                            const wchar_t* dialog_title,
                            UINT& out_modifiers, UINT& out_virtual_key,
                            bool* dialog_shown)
{
    if (dialog_shown) *dialog_shown = false;
    out_modifiers = 0;
    out_virtual_key = 0;
    if (g_hotkeyDialogOpen || parent == nullptr) {
        return false;
    }

    HotkeyDialogState state;
    state.owner = parent;
    state.hotkeyId = hotkey_test_id;

    // En el proceso daemon g_instance es la instancia del módulo; en el
    // proceso del configurador el módulo no arrancó y queda en nullptr, así
    // que se resuelve al EXE (el IDD_HOTKEY va embebido en Unified.exe vía
    // hotkey.rc en ambos procesos).
    HINSTANCE instance = g_instance ? g_instance : GetModuleHandleW(nullptr);
    HWND dialog = CreateDialogParamW(instance, MAKEINTRESOURCEW(IDD_HOTKEY),
        parent, HotkeyDialogProc, reinterpret_cast<LPARAM>(&state));
    if (dialog == nullptr) {
        MessageBoxW(parent,
            L"No se pudo abrir el cuadro para cambiar la combinación de teclas.",
            kAppTitle, MB_OK | MB_ICONERROR);
        return false;
    }

    if (dialog_title != nullptr) {
        SetWindowTextW(dialog, dialog_title);
    }
    if (dialog_shown) *dialog_shown = true;

    g_hotkeyDialogOpen = true;
    CenterDialogOnActiveMonitor(dialog);
    ShowWindow(dialog, SW_SHOW);
    SetForegroundWindow(dialog);
    SetFocus(dialog);

    MSG message = {};
    while (IsWindow(dialog)) {
        const BOOL result = GetMessageW(&message, nullptr, 0, 0);
        if (result <= 0) {
            if (result == 0) {
                PostQuitMessage(static_cast<int>(message.wParam));
            }
            break;
        }
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }

    g_hotkeyDialogOpen = false;

    if (IsWindow(dialog)) {
        DestroyWindow(dialog);
    }

    if (!state.completed) {
        return false;
    }
    out_modifiers = state.pendingModifiers;
    out_virtual_key = state.pendingVirtualKey;
    return true;
}

} // namespace venta

bool CapturaModuloIniciar(HINSTANCE instancia)
{
    if (g_capturaActivo) {
        return true;
    }
    if (instancia == nullptr) {
        instancia = g_instance;
    }
    g_instance = instancia;

    if (!InitializeSettingsStorage()) {
        MessageBoxW(nullptr,
            L"No se pudo preparar el archivo de configuración. "
            L"La aplicación continuará con los valores predeterminados.",
            kAppTitle, MB_OK | MB_ICONWARNING);
    } else {
        const bool settingsFileExists =
            GetFileAttributesW(g_settingsFilePath.c_str()) != INVALID_FILE_ATTRIBUTES;
        LoadSettings();
        if (!settingsFileExists && !SaveSettings()) {
            MessageBoxW(nullptr,
                L"No se pudo crear el archivo de configuración. "
                L"Los cambios de configuración no se guardarán.",
                kAppTitle, MB_OK | MB_ICONWARNING);
        }
    }

    Gdiplus::GdiplusStartupInput gdiplusInput;
    if (Gdiplus::GdiplusStartup(&g_gdiplusToken, &gdiplusInput, nullptr) != Gdiplus::Ok) {
        MessageBoxW(nullptr, L"No se pudo inicializar el motor de imágenes de Windows.",
            kAppTitle, MB_OK | MB_ICONERROR);
        return false;
    }

    g_appIcon = LoadIconW(instancia, MAKEINTRESOURCEW(IDI_APP_ICON));
    if (g_appIcon == nullptr) {
        g_appIcon = LoadIconW(nullptr, IDI_APPLICATION);
    }

    static bool windowClassRegistered = false;
    if (!windowClassRegistered) {
        WNDCLASSEXW windowClass = {};
        windowClass.cbSize = sizeof(windowClass);
        windowClass.lpfnWndProc = WindowProc;
        windowClass.hInstance = instancia;
        windowClass.hIcon = g_appIcon;
        windowClass.hIconSm = g_appIcon;
        windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        windowClass.lpszClassName = kWindowClass;
        windowClassRegistered = RegisterClassExW(&windowClass) != 0;
        if (!windowClassRegistered) {
            Gdiplus::GdiplusShutdown(g_gdiplusToken);
            g_gdiplusToken = 0;
            return false;
        }
    }

    HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, kWindowClass, kAppTitle,
        WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, instancia, nullptr);
    if (hwnd == nullptr) {
        Gdiplus::GdiplusShutdown(g_gdiplusToken);
        g_gdiplusToken = 0;
        return false;
    }
    g_mainWindow = hwnd;

    bool hotkeyRegistered = RegisterHotKey(hwnd, kHotkeyId,
        g_hotkeyModifiers | MOD_NOREPEAT, g_hotkeyVirtualKey) != FALSE;
    if (!hotkeyRegistered &&
        (g_hotkeyModifiers != kDefaultHotkeyModifiers ||
         g_hotkeyVirtualKey != kDefaultHotkeyVirtualKey)) {
        if (RegisterHotKey(hwnd, kHotkeyId,
                kDefaultHotkeyModifiers | MOD_NOREPEAT,
                kDefaultHotkeyVirtualKey)) {
            hotkeyRegistered = true;
            g_hotkeyModifiers = kDefaultHotkeyModifiers;
            g_hotkeyVirtualKey = kDefaultHotkeyVirtualKey;
            SaveSettings();
        }
    }

    if (!hotkeyRegistered) {
        // Modo degradado: el atajo de captura no se pudo registrar (otro
        // programa lo tiene tomado). El módulo sigue activo para que la
        // grabación y el resto de funciones no queden también inutilizados;
        // se avisa y se puede capturar desde el menú o elegir otra combinación.
        MessageBoxW(hwnd,
            L"No se pudo activar la combinación de teclas para capturar.\n\n"
            L"Otra aplicación puede estar usando esa combinación. El módulo "
            L"sigue activo: podés capturar desde el menú del icono de la "
            L"bandeja y la grabación funciona con su propio atajo.\n\n"
            L"Para elegir otra combinación, abrí los ajustes de captura.",
            kAppTitle, MB_OK | MB_ICONWARNING);
    }

    RegisterRecordingHotkey(hwnd);
    g_capturaActivo = true;
    return true;
}

void CapturaModuloDetener()
{
    if (!g_capturaActivo) {
        return;
    }
    g_capturaActivo = false;
    if (g_mainWindow != nullptr && IsWindow(g_mainWindow)) {
        DestroyWindow(g_mainWindow);
    }
    g_mainWindow = nullptr;
    if (g_gdiplusToken != 0) {
        Gdiplus::GdiplusShutdown(g_gdiplusToken);
        g_gdiplusToken = 0;
    }
}

bool CapturaModuloActivo()
{
    return g_capturaActivo;
}

bool CapturaModuloRecargarAjustes()
{
    // Sin modulo activo no hay atajos que re-registrar: basta con leer el
    // fichero para que la proxima activacion use los valores ya guardados.
    if (!g_capturaActivo || g_mainWindow == nullptr || !IsWindow(g_mainWindow)) {
        return ReloadSettingsFromDisk();
    }

    // RegisterHotKey asocia el atajo al HILO que lo registra. Llamar desde el
    // hilo de la bandeja (IPC de Ajustes) dejaría los WM_HOTKEY en su cola y
    // el modulo dejaría de reaccionar. Se hace llegar el trabajo al hilo que
    // creo g_mainWindow y bombea su bucle de mensajes, y se espera al resultado.
    if (GetWindowThreadProcessId(g_mainWindow, nullptr) == GetCurrentThreadId()) {
        return ReloadSettingsFromDisk();
    }

    // El contexto no puede vivir en el stack de este hilo: si expira el
    // timeout o se destruye la ventana, el receptor podria escribir en un
    // stack muerto y senalar un handle ya cerrado. Se crea en el heap con
    // propiedad compartida y el evento se duplica para el receptor.
    auto contexto = std::make_shared<ReloadSettingsContext>();
    HANDLE doneEmisor = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (doneEmisor == nullptr) {
        return false;
    }
    if (!DuplicateHandle(GetCurrentProcess(), doneEmisor,
                         GetCurrentProcess(), &contexto->doneReceiver,
                         0, FALSE, DUPLICATE_SAME_ACCESS)) {
        CloseHandle(doneEmisor);
        return false;
    }

    // El mensaje transporta la propiedad de un shared_ptr en heap. Si el
    // PostMessage falla, este hilo recupera la propiedad y libera todo.
    auto* propietario = new std::shared_ptr<ReloadSettingsContext>(contexto);
    if (!PostMessageW(g_mainWindow, WM_RELOAD_SETTINGS, 0,
                      reinterpret_cast<LPARAM>(propietario))) {
        delete propietario;
        CloseHandle(contexto->doneReceiver);
        contexto->doneReceiver = nullptr;
        CloseHandle(doneEmisor);
        return false;
    }

    bool resultado = false;
    const DWORD espera = WaitForSingleObject(doneEmisor, kReloadSettingsTimeoutMs);
    if (espera == WAIT_OBJECT_0) {
        resultado = contexto->ok.load(std::memory_order_acquire);
    } else {
        // Este hilo se va: el receptor sigue siendo dueno del contexto y de su
        // handle duplicado, pero no debe escribir ni senalar nada.
        contexto->abandoned.store(true, std::memory_order_release);
    }
    CloseHandle(doneEmisor);
    return resultado;
}

void CapturaModuloAgregarMenu(HMENU menu)
{
    if (g_capturaActivo) {
        BuildContextMenu(menu);
    }
}

void CapturaModuloComando(UINT comando)
{
    if (g_capturaActivo && g_mainWindow != nullptr) {
        PostMessageW(g_mainWindow, WM_COMMAND, comando, 0);
    }
}

void CapturaModuloObtenerAjustes(CapturaAjustes& ajustes)
{
    ajustes = CapturaAjustes{};
    ajustes.activo = g_capturaActivo;
    ajustes.grabando = g_recordingActive.load();
    ajustes.notificarCaptura = g_notificationsEnabled;
    ajustes.notificarGrabacion = g_recNotificationsEnabled;
    ajustes.mostrarTemporizador = g_recTimerVisible;
    ajustes.posicionTemporizador = g_recTimerCorner;
    ajustes.fps = g_recFps;
    ajustes.calidad = g_recQuality;
    ajustes.grabarAudio = g_recAudioEnabled;
    ajustes.tamanoMaximoMb = g_recMaxSizeMb;
    ajustes.atajoCaptura = FormatHotkey(g_hotkeyModifiers, g_hotkeyVirtualKey);
    ajustes.atajoGrabacion = FormatHotkey(g_recHotkeyModifiers, g_recHotkeyVirtualKey);

    std::wstring error;
    GetCaptureDirectory(ajustes.carpetaCapturas, error);
    error.clear();
    GetRecordingDirectory(ajustes.carpetaGrabaciones, error);
}

void CapturaModuloEstablecerNotificarCaptura(bool activo)
{
    g_notificationsEnabled = activo;
    SaveSettings();
}

void CapturaModuloEstablecerNotificarGrabacion(bool activo)
{
    g_recNotificationsEnabled = activo;
    SaveSettings();
}

void CapturaModuloEstablecerMostrarTemporizador(bool mostrar)
{
    g_recTimerVisible = mostrar;
    SaveSettings();
    if (g_recordingActive.load()) {
        if (mostrar) {
            ShowRecordingTimer();
        } else {
            HideRecordingTimer();
        }
    }
}

void CapturaModuloEstablecerPosicionTemporizador(int posicion)
{
    if (posicion < 0 || posicion > 3) {
        return;
    }
    g_recTimerCorner = posicion;
    SaveSettings();
    if (g_recordingActive.load() && g_recTimerVisible) {
        UpdateRecordingTimerWindow();
    }
}

void CapturaModuloEstablecerFps(DWORD fps)
{
    if (fps != 30 && fps != 60) {
        return;
    }
    g_recFps = fps;
    SaveSettings();
}

void CapturaModuloEstablecerCalidad(int calidad)
{
    if (calidad < kRecordingQualityLow || calidad > kRecordingQualityNative) {
        return;
    }
    g_recQuality = calidad;
    SaveSettings();
}

void CapturaModuloEstablecerGrabarAudio(bool activo)
{
    g_recAudioEnabled = activo;
    SaveSettings();
}

void CapturaModuloEstablecerTamanoMaximo(DWORD megabytes)
{
    if (megabytes > kMaxRecordingSizeMbLimit) {
        megabytes = kMaxRecordingSizeMbLimit;
    }
    g_recMaxSizeMb = megabytes;
    SaveSettings();
}

void CapturaModuloCapturar()
{
    if (g_capturaActivo && g_mainWindow != nullptr) {
        TakeScreenshotWithFeedback(g_mainWindow);
    }
}

void CapturaModuloAlternarGrabacion()
{
    if (g_capturaActivo && g_mainWindow != nullptr) {
        ToggleRecording(g_mainWindow);
    }
}

void CapturaModuloElegirCarpetaCapturas(HWND propietario)
{
    if (g_capturaActivo) {
        ChooseCaptureDirectory(propietario != nullptr ? propietario : g_mainWindow);
    }
}

void CapturaModuloElegirCarpetaGrabaciones(HWND propietario)
{
    if (g_capturaActivo) {
        ChooseRecordingDirectory(propietario != nullptr ? propietario : g_mainWindow);
    }
}

void CapturaModuloCambiarAtajoCaptura(HWND)
{
    if (g_capturaActivo && g_mainWindow != nullptr) {
        ShowHotkeyDialog(g_mainWindow, HotkeyPurpose::Capture);
    }
}

void CapturaModuloCambiarAtajoGrabacion(HWND)
{
    if (g_capturaActivo && g_mainWindow != nullptr && !g_recordingActive.load()) {
        ShowHotkeyDialog(g_mainWindow, HotkeyPurpose::Recording);
    }
}

void CapturaModuloConfigurarTamanoMaximo(HWND propietario)
{
    if (g_capturaActivo) {
        ShowMaxSizeDialog(propietario != nullptr ? propietario : g_mainWindow);
    }
}

// Anadido en la copia (Unified): ruta del archivo de configuracion del modulo
// (%APPDATA%\CapturaAltC\CapturaAltC.cfg), para venta::captura_config_file_path().
std::wstring CapturaModuloRutaConfig()
{
    if (g_settingsFilePath.empty()) {
        if (!InitializeSettingsStorage()) return {};
    }
    return g_settingsFilePath;
}



