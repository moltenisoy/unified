#include "common/Ipc.h"
#include <windows.h>
#include <cstring>
#include <iterator>

namespace stage {

static HWND          g_hidden_wnd = nullptr;
static IpcCallback   g_cb         = nullptr;
static HANDLE        g_mutex      = nullptr;
static HWND          g_sender_wnd = nullptr;
static constexpr ULONG_PTR kProtocolSignature = 0x53544147;


static constexpr const wchar_t* kStageMutexName =
    L"Local\\StageThumbnails.Mutex";

static constexpr const wchar_t* kStageIpcSenderWnd =
    L"StageThumbnailsIpcSenderWnd";

struct IpcMessage {
    IpcCommand cmd;
};

static bool valid_command(IpcCommand cmd) {
    switch (cmd) {
    case IpcCommand::ReloadConfig:
    case IpcCommand::ShowSettings:
    case IpcCommand::ToggleAutoMode:
    case IpcCommand::Quit:
    case IpcCommand::ApplyConfig:
    case IpcCommand::Ping:
    case IpcCommand::ApplyVentaSettings:
    case IpcCommand::ApplyRecientesSettings:
    case IpcCommand::RestoreAllWindows:
    case IpcCommand::ShowRecientes:
    // Tanda E · acciones de la pestaña "Captura y grabación".
    case IpcCommand::CapturaToggleActive:
    case IpcCommand::GrabacionToggle:
    // Tanda F · "Deshacer transparencia y fijado de ventanas" de la pestaña
    // "Venta · Gestos" (venta RevertAll, ver Ipc.h).
    case IpcCommand::VentaRevertAll:
        return true;
    }
    return false;
}

static HWND find_hidden_window(DWORD timeout_ms) {
    const ULONGLONG start = GetTickCount64();
    for (;;) {
        if (HWND target = FindWindowW(kStageHiddenWnd, nullptr)) return target;
        const ULONGLONG elapsed = GetTickCount64() - start;
        if (elapsed >= timeout_ms) return nullptr;
        const DWORD remaining =
            timeout_ms - static_cast<DWORD>(elapsed);
        Sleep(remaining < 50 ? remaining : 50);
    }
}

// Ventana message-only que identifica al proceso emisor en el wParam del
// WM_COPYDATA. Se crea perezosamente en el primer envio y vive mientras el
// proceso emisor; como el envio es sincrono (SendMessageTimeoutW), no
// necesita bomba de mensajes.
static HWND ensure_sender_window() {
    if (g_sender_wnd && IsWindow(g_sender_wnd)) {
        return g_sender_wnd;
    }
    g_sender_wnd = nullptr;
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc   = DefWindowProcW;
    wc.hInstance      = instance;
    wc.lpszClassName = kStageIpcSenderWnd;
    const ATOM atom = RegisterClassW(&wc);
    if (!atom && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return nullptr;
    }
    g_sender_wnd = CreateWindowExW(
        0, kStageIpcSenderWnd, L"", WS_POPUP, 0, 0, 0, 0,
        HWND_MESSAGE, nullptr, instance, nullptr);
    return g_sender_wnd;
}

// Comprueba que la ventana pertenece a un proceso cuyo ejecutable es ESTE
// mismo archivo. El nombre de clase del IPC es adivinable; sin esta comprobacion
// un proceso local podria crear una ventana con el mismo nombre y recibir los
// comandos (o suplantar al emisor). Acepta el propio PID para los casos en los
// que el configurador y el daemon comparten proceso en pruebas.
static bool same_executable(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return false;
    DWORD pid = 0;
    if (!GetWindowThreadProcessId(hwnd, &pid) || pid == 0) return false;
    if (pid == GetCurrentProcessId()) return true;

    HANDLE process = OpenProcess(
        PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    wchar_t other[32768] = {};
    DWORD other_len = static_cast<DWORD>(std::size(other));
    const bool other_ok =
        QueryFullProcessImageNameW(process, 0, other, &other_len) != FALSE;
    CloseHandle(process);
    if (!other_ok) return false;

    wchar_t self[32768] = {};
    const DWORD self_len =
        GetModuleFileNameW(nullptr, self, static_cast<DWORD>(std::size(self)));
    if (self_len == 0 || self_len >= std::size(self)) return false;
    return _wcsicmp(self, other) == 0;
}

static LRESULT CALLBACK hidden_wnd_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_COPYDATA) {
        const HWND sender = reinterpret_cast<HWND>(wp);
        if (!sender || !IsWindow(sender)) {
            return FALSE;
        }
        DWORD sender_pid = 0;
        if (!GetWindowThreadProcessId(sender, &sender_pid)) {
            return FALSE;
        }
        if (sender_pid == GetCurrentProcessId()) {
            return FALSE;
        }
        // Higiene del canal: solo el MISMO ejecutable puede enviar comandos.
        // WM_COPYDATA es local y sin autenticacion fuerte; comprobar la ruta
        // del emisor evita que cualquier proceso que adivine el nombre de la
        // ventana pueda cerrar el daemon o abrir ajustes.
        if (!same_executable(sender)) {
            return FALSE;
        }

        const COPYDATASTRUCT* cds = reinterpret_cast<const COPYDATASTRUCT*>(lp);


        if (cds && cds->dwData == kProtocolSignature &&
            cds->cbData == sizeof(IpcMessage) && cds->lpData) {
            IpcMessage message{};
            std::memcpy(&message, cds->lpData, sizeof(message));
            if (!valid_command(message.cmd)) return FALSE;
            if (!g_cb) return FALSE;
            try {
                g_cb(message.cmd);
                return TRUE;
            } catch (...) {
            }
            return FALSE;
        }
        return FALSE;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

bool ipc_register_hidden_window(HINSTANCE hInst, IpcCallback cb) {
    if (!hInst || !cb) {
        return false;
    }
    if (g_hidden_wnd && IsWindow(g_hidden_wnd)) {
        return false;
    }
    g_hidden_wnd = nullptr;
    g_cb = cb;
    WNDCLASSW wc{};
    wc.lpfnWndProc   = hidden_wnd_proc;
    wc.hInstance      = hInst;
    wc.lpszClassName  = kStageHiddenWnd;
    ATOM atom = RegisterClassW(&wc);
    if (!atom) {
        const DWORD error = GetLastError();
        if (error != ERROR_CLASS_ALREADY_EXISTS) {
            g_cb = nullptr;
            return false;
        }
    }


    g_hidden_wnd = CreateWindowExW(0, kStageHiddenWnd, L"",
                                   WS_POPUP, 0, 0, 0, 0,
                                   nullptr, nullptr, hInst, nullptr);
    if (!g_hidden_wnd) {
        g_cb = nullptr;
        return false;
    }
    return true;
}

void ipc_destroy_hidden_window() {


    g_cb = nullptr;
    if (!g_hidden_wnd) return;
    HWND wnd = g_hidden_wnd;
    g_hidden_wnd = nullptr;
    if (IsWindow(wnd)) DestroyWindow(wnd);
}

bool ipc_send_command(IpcCommand cmd, DWORD discovery_timeout_ms) {
    if (!valid_command(cmd)) {
        return false;
    }


    HWND target = find_hidden_window(discovery_timeout_ms);
    if (!target) {
        return false;
    }
    if (!same_executable(target)) {
        return false;   // ventana con el nombre del IPC pero de otro binario
    }
    HWND sender = ensure_sender_window();
    if (!sender) {
        return false;
    }
    IpcMessage m{ cmd };
    COPYDATASTRUCT cds{};
    cds.dwData = kProtocolSignature;
    cds.cbData = sizeof(m);
    cds.lpData = &m;
    DWORD_PTR result = 0;
    SetLastError(ERROR_SUCCESS);
    // 500 ms + SMTO_NORMAL: con SMTO_BLOCK|2000 ms un timeout expiraba con
    // el WM_COPYDATA ya encolado (se entregaria igual), produciendo un
    // reintento duplicado y un falso fallo ante el llamador. El hilo
    // receptor bombea mensajes en normal; SMTO_ABORTIFHUNG sigue cubriendo
    // el caso de ventana colgada.
    LRESULT sent = SendMessageTimeoutW(
        target, WM_COPYDATA, reinterpret_cast<WPARAM>(sender),
        reinterpret_cast<LPARAM>(&cds),
        SMTO_NORMAL | SMTO_ABORTIFHUNG | SMTO_ERRORONEXIT, 500, &result);
    if (!sent) {
        return false;
    }
    if (result == FALSE) {
        return false;
    }
    return true;
}

bool ipc_acquire_single_instance() {
    if (g_mutex) return true;
    g_mutex = CreateMutexW(nullptr, TRUE, kStageMutexName);
    if (!g_mutex) {
        return false;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(g_mutex);
        g_mutex = nullptr;
        return false;
    }
    return true;
}

void ipc_release_single_instance() {
    if (g_mutex) {
        ReleaseMutex(g_mutex);
        CloseHandle(g_mutex);
        g_mutex = nullptr;
    }
}

}
