#include <windows.h>
#include <commctrl.h>
#include <cwchar>
#include <exception>
#include <fstream>
#include <shellapi.h>
#include <winrt/base.h>

#include "common/Ipc.h"
#include "daemon/TrayApp.h"
#include "configurator/ConfigDialog.h"

#if defined(UNIFIED_INTEGRATED)
#include "gestures/GestureEngine.h"
#include "capture/captura.h"
#include "recent/RecientesModule.h"
#endif

extern "C" int run_recientes(HINSTANCE);

static bool has_argument(const wchar_t* expected) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return false;
    bool found = false;
    for (int i = 1; i < argc; ++i) {
        if (_wcsicmp(argv[i], expected) == 0) { found = true; break; }
    }
    LocalFree(argv);
    return found;
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int) {
#if defined(UNIFIED_INTEGRATED)
    // PRIMERA linea del proceso: DPI awareness antes de crear cualquier
    // ventana, inicializar COM o InitCommonControls. Una sola vez.
    venta::enable_high_dpi_awareness();
#endif

    // Recientes standalone debug mode (kept for compatibility).
    if (has_argument(L"--recientes")) {
        return run_recientes(hInst);
    }

    // Config mode
    if (has_argument(L"--config") || has_argument(L"--settings")) {
        // Requires comctl32.dll v6 (ICC_STANDARD_CLASSES = 0x4000 is a v6
        // flag): without the dependency declared in unified.exe.manifest
        // (embedded by unified.rc) the process loads comctl32 v5.82 and this
        // call returns FALSE. Do not remove the manifest resource.
        INITCOMMONCONTROLSEX icc{ static_cast<DWORD>(sizeof(icc)),
            ICC_STANDARD_CLASSES | ICC_BAR_CLASSES | ICC_UPDOWN_CLASS | ICC_LISTVIEW_CLASSES };
        if (!InitCommonControlsEx(&icc)) {
            MessageBoxW(nullptr, L"No se pudieron inicializar los controles.", L"Unified", MB_OK | MB_ICONERROR);
            return 1;
        }
        // ConfigDialog::show() crea IFileOpenDialog (FOS_PICKFOLDERS) y usa
        // SHCreateItemFromParsingName: ambas API requieren un apartamento COM.
        // Init STA aqui, antes del dialogo, y liberarlo en TODAS las salidas.
        // La rama daemon (mas abajo) usa MTA; son ramas distintas, por lo que
        // COM nunca se inicializa dos veces en el mismo proceso.
        try {
            winrt::init_apartment(winrt::apartment_type::single_threaded);
        } catch (...) {
            MessageBoxW(nullptr, L"No se pudo inicializar COM.", L"Unified", MB_OK | MB_ICONERROR);
            return 1;
        }

        int config_exit_code = 1;
        try {
            stage::ConfigDialog dlg(hInst);
            config_exit_code = dlg.show() ? 0 : 1;
        } catch (...) {
            MessageBoxW(nullptr, L"Excepcion en ConfigDialog", L"Unified", MB_OK | MB_ICONERROR);
        }
        winrt::uninit_apartment();
        return config_exit_code;
    }

    // Daemon mode (single unified process)
    if (!stage::ipc_acquire_single_instance()) {
        const stage::IpcCommand command = has_argument(L"--settings")
            ? stage::IpcCommand::ShowSettings
            : stage::IpcCommand::Ping;
        return stage::ipc_send_command(command, 2000) ? 0 : 1;
    }
    try { winrt::init_apartment(winrt::apartment_type::multi_threaded); }
    catch (...) { stage::ipc_release_single_instance(); return 1; }

    int exit_code = 0;
    try {
        stage::TrayApp app(hInst);

#if defined(UNIFIED_INTEGRATED)
        // Start in-process gesture/capture engine first, then recientes.
        bool venta_ok = false;
        try {
            venta_ok = venta::start(hInst);
        } catch (...) {
            venta_ok = false;
        }
        if (!venta_ok) {
            OutputDebugStringW(L"Unified: venta::start devolvio false (mutex ocupado o fallo de init); recientes puede funcionar sin gestos.\n");
        }
        try {
            recientes::start(hInst);
        } catch (...) {
            OutputDebugStringW(L"Unified: recientes::start lanzo excepcion.\n");
        }
#endif

        exit_code = app.run();

#if defined(UNIFIED_INTEGRATED)
        try { venta::stop(); } catch (...) {}
        try { recientes::stop(); } catch (...) {}
#endif
    } catch (...) { exit_code = 1; }
    winrt::uninit_apartment();
    stage::ipc_destroy_hidden_window();
    stage::ipc_release_single_instance();
    return exit_code;
}