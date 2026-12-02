#include "common/Win32Util.h"
#include <windows.h>
#include <vector>
#include <algorithm>
#include <utility>

namespace stage {

static std::wstring current_exe_path() {
    std::vector<wchar_t> buf(512);
    for (;;) {
        SetLastError(ERROR_SUCCESS);
        DWORD len = GetModuleFileNameW(
            nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) return L"";
        if (len < buf.size() - 1 ||
            (len < buf.size() && GetLastError() != ERROR_INSUFFICIENT_BUFFER)) {
            return std::wstring(buf.data(), len);
        }
        if (buf.size() >= 32768) return L"";
        buf.resize((std::min)(buf.size() * 2, static_cast<size_t>(32768)));
    }
}

std::wstring current_exe_dir() {
    std::wstring p = current_exe_path();
    size_t pos = p.find_last_of(L"\\/");
    if (pos != std::wstring::npos) return p.substr(0, pos);
    return p;
}

std::wstring config_exe_path() {
    // Producto unificado: el configurador vive en el MISMO Unified.exe
    // (`--config`). No se busca un StageConfig.exe suelto para no abrir por
    // error un binario viejo que hubiera quedado junto al ejecutable.
    return current_exe_path();
}

bool query_window_process_identity(HWND hwnd,
                                   DWORD& process_id,
                                   std::wstring& process_name) {
    process_id = 0;
    process_name.clear();
    if (!hwnd || !IsWindow(hwnd)) return false;

    DWORD resolved_pid = 0;
    const DWORD resolved_thread =
        GetWindowThreadProcessId(hwnd, &resolved_pid);
    if (!resolved_thread || !resolved_pid) return false;

    HANDLE h = OpenProcess(
        PROCESS_QUERY_LIMITED_INFORMATION, FALSE, resolved_pid);
    if (!h) return false;
    std::wstring resolved_name;
    std::vector<wchar_t> buffer(512, L'\0');
    for (;;) {
        DWORD chars = static_cast<DWORD>(buffer.size());
        if (QueryFullProcessImageNameW(h, 0, buffer.data(), &chars)) {
            std::wstring full(buffer.data(), chars);
            const size_t pos = full.find_last_of(L"\\/");
            resolved_name = (pos != std::wstring::npos)
                ? full.substr(pos + 1)
                : std::move(full);
            break;
        }
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER ||
            buffer.size() >= 32768) {
            break;
        }
        buffer.resize((std::min)(buffer.size() * 2,
                                  static_cast<size_t>(32768)),
                      L'\0');
    }
    CloseHandle(h);
    if (resolved_name.empty()) return false;

    DWORD verified_pid = 0;
    const DWORD verified_thread =
        GetWindowThreadProcessId(hwnd, &verified_pid);
    if (!IsWindow(hwnd) ||
        verified_thread != resolved_thread ||
        verified_pid != resolved_pid) {
        return false;
    }

    process_id = resolved_pid;
    process_name = std::move(resolved_name);
    return true;
}

bool is_stage_process_name(const std::wstring& process_name) {
    // "Unified.exe" es el proceso del propio producto: el daemon ya se
    // excluye por PID, pero el diálogo de ajustes corre en OTRO proceso
    // Unified.exe y no debe aparecer como miniatura del carrusel.
    return _wcsicmp(process_name.c_str(), L"StageDaemon.exe") == 0 ||
           _wcsicmp(process_name.c_str(), L"StageConfig.exe") == 0 ||
           _wcsicmp(process_name.c_str(), L"Unified.exe") == 0;
}

bool is_system_infrastructure_process_name(
    const std::wstring& process_name) {
    static const wchar_t* const kInfrastructure[] = {
        L"dwm.exe",
        L"svchost.exe",
        L"csrss.exe",
        L"winlogon.exe",
        L"services.exe",
        L"lsass.exe",
        L"smss.exe",
        L"wininit.exe",
        L"fontdrvhost.exe",
        L"audiodg.exe",
        L"spoolsv.exe",
        L"WmiPrvSE.exe",
        L"taskhostw.exe",
        L"RuntimeBroker.exe",
        L"dllhost.exe",
        L"sihost.exe",
        L"ctfmon.exe",
        L"backgroundTaskHost.exe",
        L"ShellExperienceHost.exe",
        L"StartMenuExperienceHost.exe",
        L"SearchHost.exe",
        L"SearchApp.exe",
        L"LockApp.exe",
        L"TextInputHost.exe",
        L"SystemSettingsBroker.exe",
        L"SecurityHealthService.exe",
        L"Widgets.exe",
        L"WidgetService.exe",
        L"MoUsoCoreWorker.exe",
        L"TiWorker.exe",
        L"TrustedInstaller.exe",
        L"WerFault.exe"
    };
    for (const wchar_t* blocked : kInfrastructure) {
        if (_wcsicmp(process_name.c_str(), blocked) == 0) return true;
    }
    return false;
}

bool is_forbidden_thumbnail_source(HWND hwnd) {
    DWORD process_id = 0;
    std::wstring process;
    if (!query_window_process_identity(hwnd, process_id, process)) return true;
    return process_id == GetCurrentProcessId() ||
           is_stage_process_name(process) ||
           is_system_infrastructure_process_name(process);
}

static const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t* kRunValue = L"Unified";
static const wchar_t* kLegacyRunValue = L"StageThumbnails";
static constexpr DWORD kMaxRunValueBytes = 32768u * sizeof(wchar_t);

// Arranque con Windows: el producto distribuido es UN solo Unified.exe, asi
// que la entrada del Registro apunta a la ruta real del ejecutable actual (no
// a un StageDaemon.exe que ya no se distribuye). Se limpia la entrada
// heredada "StageThumbnails" para no dejar dos arranques duplicados.
bool set_run_on_startup(bool enable) {
    std::wstring startup_command;
    if (enable) {
        const std::wstring exe = current_exe_path();
        if (exe.empty()) return false;
        startup_command = L"\"" + exe + L"\"";
    }

    HKEY hKey = nullptr;
    const LSTATUS key_status = enable
        ? RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0,
                          KEY_SET_VALUE, nullptr, &hKey, nullptr)
        : RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0,
                        KEY_SET_VALUE, &hKey);
    if (!enable &&
        (key_status == ERROR_FILE_NOT_FOUND ||
         key_status == ERROR_PATH_NOT_FOUND)) {
        return true;
    }
    if (key_status != ERROR_SUCCESS) {
        return false;
    }
    bool ok = false;
    if (enable) {
        ok = RegSetValueExW(hKey, kRunValue, 0, REG_SZ,
                            reinterpret_cast<const BYTE*>(
                                startup_command.c_str()),
                            static_cast<DWORD>(
                                (startup_command.size() + 1) *
                                sizeof(wchar_t))) == ERROR_SUCCESS;
        // Migracion silenciosa: la entrada vieja apuntaba a StageDaemon.exe.
        RegDeleteValueW(hKey, kLegacyRunValue);
    } else {
        LSTATUS status = RegDeleteValueW(hKey, kRunValue);
        ok = status == ERROR_SUCCESS || status == ERROR_FILE_NOT_FOUND;
        RegDeleteValueW(hKey, kLegacyRunValue);
    }
    const LSTATUS close_status = RegCloseKey(hKey);
    if (close_status != ERROR_SUCCESS) {
        ok = false;
    }
    return ok;
}

bool is_run_on_startup() {
    const std::wstring expected_path = current_exe_path();
    if (expected_path.empty()) return false;
    const std::wstring expected_command = L"\"" + expected_path + L"\"";

    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_READ, &hKey) != ERROR_SUCCESS)
        return false;

    DWORD type = 0;
    DWORD bytes = 0;
    LSTATUS status = RegQueryValueExW(
        hKey, kRunValue, nullptr, &type, nullptr, &bytes);
    bool matches = false;
    if (status == ERROR_SUCCESS &&
        type == REG_SZ &&
        bytes >= sizeof(wchar_t) &&
        bytes <= kMaxRunValueBytes &&
        bytes % sizeof(wchar_t) == 0) {
        std::vector<wchar_t> value(
            bytes / sizeof(wchar_t) + 1, L'\0');
        status = RegQueryValueExW(
            hKey,
            kRunValue,
            nullptr,
            &type,
            reinterpret_cast<LPBYTE>(value.data()),
            &bytes);
        if (status == ERROR_SUCCESS && type == REG_SZ) {
            matches =
                _wcsicmp(value.data(), expected_command.c_str()) == 0 ||
                _wcsicmp(value.data(), expected_path.c_str()) == 0;
        }
    }
    RegCloseKey(hKey);
    return matches;
}

// Cota de la espera de cancelación: las callbacks de estos timers son
// triviales (post de un mensaje o try_lock), así que 2 s ya es un margen
// enorme para su finalización.
static constexpr DWORD kTimerCancelWaitMs = 2000;

void cancel_timer_queue_timer_safe(HANDLE& timer) {
    if (!timer) return;


    // Sin INVALID_HANDLE_VALUE: esa variante espera sin cota a que la
    // callback termine y puede congelar al hilo UI (dueño de los hooks LL).
    // Con un evento propio la espera queda acotada.
    HANDLE completed = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const BOOL deleted = DeleteTimerQueueTimer(
        nullptr, timer, completed ? completed : nullptr);
    const DWORD error = GetLastError();
    if (completed) {
        if (!deleted && error == ERROR_IO_PENDING) {
            // ERROR_IO_PENDING aún significa que Windows aceptó la
            // cancelación y la callback está terminando.
            if (WaitForSingleObject(completed, kTimerCancelWaitMs) ==
                WAIT_OBJECT_0) {
                CloseHandle(completed);
            }
            // Si expira la espera, el evento se filtra a propósito: el
            // sistema puede señalarlo más tarde y cerrarlo reciclaría un
            // handle pendiente.
        } else {
            // TRUE (u otro error): no queda ninguna callback en vuelo que
            // vaya a señalar el evento.
            CloseHandle(completed);
        }
    }
    timer = nullptr;
}

}
