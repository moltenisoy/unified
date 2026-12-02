#pragma once
#include <windows.h>

namespace stage {

constexpr const wchar_t* kStageHiddenWnd = L"StageThumbnailsHiddenWnd";


enum class IpcCommand : DWORD {
    ReloadConfig = 1,
    ShowSettings = 2,
    ToggleAutoMode = 3,
    Quit = 5,
    ApplyConfig = 6,
    Ping = 7,
    ApplyVentaSettings = 8,
    ApplyRecientesSettings = 9,
    // Botón "Restaurar todas las ventanas" de la diapositiva MULTITAREA
    // DESACTIVADA: el daemon ejecuta TrayApp::restore_all_windows (la misma
    // rutina que el item de bandeja "Restaurar todas las ventanas", retirado
    // en la Tanda E junto con el resto del menú reducido a dos opciones).
    RestoreAllWindows = 10,
    // Botón "Mostrar ahora" de la pestaña ARCHIVOS/RECIENTES (Tanda D):
    // el daemon ejecuta recientes::show_window() sin alternar.
    ShowRecientes = 11,
    // Tanda E · botones de acción de la pestaña "Captura y grabación" del
    // configurador (acciones de RUNTIME del módulo captura, sin clave en
    // CapturaAltC.cfg). El daemon ejecuta venta::handle_menu_command con los
    // mismos ids de menú que los items retirados de la bandeja:
    //   CapturaToggleActive -> kCapturaToggleMenuId (IDM_CAPTURA_TOGGLE,
    //       40004: CapturaModuloIniciar/CapturaModuloDetener en el hilo del
    //       motor de gestos),
    //   GrabacionToggle     -> kGrabacionToggleMenuId (IDM_REC_TOGGLE, 1005:
    //       CapturaModuloComando -> ToggleRecording).
    CapturaToggleActive = 12,
    GrabacionToggle = 13,
    // Tanda F · botón "Deshacer transparencia y fijado de ventanas" de la
    // pestaña "Venta · Gestos" del configurador: el daemon ejecuta
    // venta::handle_menu_command(venta::kVentaRevertAllMenuId), el MISMO
    // camino del item de bandeja IDM_RESTORE (40001) retirado en la Tanda E
    // (RevertAll del motor de gestos: restaura WS_EX_LAYERED/alpha
    // originales de las ventanas tocadas por el gesto de rueda y desfija la
    // pineada). NO es la rutina de stage RestoreAllWindows (= 10, ventanas
    // minimizadas vía SC_RESTORE).
    VentaRevertAll = 14
};

using IpcCallback = void (*)(IpcCommand cmd);

bool ipc_register_hidden_window(HINSTANCE hInst, IpcCallback cb);
void ipc_destroy_hidden_window();
bool ipc_send_command(IpcCommand cmd, DWORD discovery_timeout_ms = 0);
bool ipc_acquire_single_instance();
void ipc_release_single_instance();

}
