#include "ConfigDialog.h"
#include "ConfigDialogInternal.h"
#include "common/Ipc.h"
#include "common/Theme.h"
#include "common/Win32Util.h"
// Tanda D: cuadro secuencial de DOS teclas compartido con captura (el núcleo
// venta::capture_two_key_hotkey y su id de prueba viven en src/gestures, que
// solo participa del build unificado; el target standalone stage_config no
// tiene ese include dir ni enlaza Captura.cpp, mismo criterio que el guard
// de venta/recientes en ConfigDialog.cpp).
#if defined(UNIFIED_INTEGRATED)
#include "captura.h"
#endif

#include <algorithm>
#include <commctrl.h>
#include <commdlg.h>
#include <shobjidl.h>
#include <cstdint>
#include <cwchar>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <vector>

namespace stage {
namespace {

int px(int value) {
    return config_dialog_px(value);
}

constexpr LONG_PTR kToggleOff = 1;
constexpr LONG_PTR kToggleOn = 2;
constexpr std::size_t kMaximumListText = 65536;
static_assert(
    IDC_NAV_RECIENTES - IDC_NAV_HOME == 4,
    "Los IDs de navegacion deben ocupar cinco valores contiguos");

bool destroy_config_dialog(HWND window) noexcept {
    return window && DestroyWindow(window) != FALSE;
}

void invalidate_control(HWND control) noexcept {
    if (!control) return;
    InvalidateRect(control, nullptr, TRUE);
}

void show_error_message(
    HWND owner,
    const wchar_t* message) noexcept {
    MessageBoxW(
        owner,
        message,
        L"Unified",
        MB_OK | MB_ICONERROR);
}

std::wstring list_view_item_text(
    HWND list,
    int item,
    int subitem = 0) {
    if (!list || item < 0 || subitem < 0) return {};

    const int item_count = ListView_GetItemCount(list);
    if (item_count < 0 || item >= item_count) {
        return {};
    }

    std::size_t capacity = MAX_PATH;
    for (;;) {
        std::vector<wchar_t> buffer(capacity);
        LVITEMW item_info{};
        item_info.iSubItem = subitem;
        item_info.pszText = buffer.data();
        item_info.cchTextMax = static_cast<int>(buffer.size());
        const LRESULT copied_result = SendMessageW(
            list,
            LVM_GETITEMTEXTW,
            static_cast<WPARAM>(item),
            reinterpret_cast<LPARAM>(&item_info));
        if (copied_result >
            static_cast<LRESULT>((std::numeric_limits<int>::max)())) {
            return {};
        }
        const int copied = static_cast<int>(copied_result);
        if (copied < 0) {
            return {};
        }
        if (static_cast<std::size_t>(copied) < buffer.size() - 1) {
            return std::wstring(
                buffer.data(),
                static_cast<std::size_t>(copied));
        }
        if (capacity == kMaximumListText) {
            return {};
        }
        capacity = (std::min)(capacity * 2, kMaximumListText);
    }
}

void set_dc_text_color(HDC dc, COLORREF color) noexcept {
    SetTextColor(dc, color);
}

void set_dc_background(
    HDC dc,
    COLORREF color,
    int mode) noexcept {
    SetBkColor(dc, color);
    SetBkMode(dc, mode);
}

}

std::wstring config_dialog_lower_exe(std::wstring value) noexcept {
    if (!value.empty()) {
        if (value.size() > MAXDWORD) {
            // Sin lanzar: una excepcion aqui moria en el catch(...) de
            // handle() y dejaba el clic de Guardar/Aplicar mudo, o caia
            // dentro de save_to_config abortando el guardado sin feedback.
            return value;
        }
        const DWORD length = static_cast<DWORD>(value.size());
        if (CharLowerBuffW(value.data(), length) != length) {
            // Se conserva el valor con su caso original: las comparaciones
            // quedan consistentes entre si y normalize_ignored_processes no
            // pierde entradas del usuario.
            return value;
        }
    }
    return value;
}

INT_PTR ConfigDialog::handle(UINT msg, WPARAM wp, LPARAM lp) try {
    switch (msg) {
    case WM_CREATE:
        if (!build_controls()) return -1;
        // Animación Vice: el tick repinta solo las zonas vivas (ver
        // WM_TIMER); con el estilo Win11 el tick se descarta al instante.
        SetTimer(dlg_, kViceAnimTimer, kViceAnimIntervalMs, nullptr);
        return 0;
    case WM_TIMER: {
        // Transición deslizante de las diapositivas Multitarea.
        if (static_cast<UINT_PTR>(wp) == kSlideAnimTimer) {
            slide_anim_tick();
            return 0;
        }
        if (static_cast<UINT_PTR>(wp) != kViceAnimTimer) break;
        if (ui_style_ != UiStyle::Game || !dlg_ || !IsWindow(dlg_)) {
            return 0;
        }
        // Cartel: ráfagas cromáticas de glitch (capas ±4 px como máximo).
        RECT brand{0, px(18), px(kSidebarW), px(62)};
        InvalidateRect(dlg_, &brand, FALSE);
        // Horizonte de neón del pie: franja del resplandor.
        RECT client{};
        if (GetClientRect(dlg_, &client) && client.bottom > px(64)) {
            RECT horizon{
                px(20), client.bottom - px(60),
                px(kSidebarW) - px(20), client.bottom - px(48)};
            InvalidateRect(dlg_, &horizon, FALSE);
        }
        // Navegación activa: halo que respira.
        const int active_nav = active_page_ <= 2 ? 0 : active_page_ - 2;
        if (active_nav >= 0 && active_nav < 5 &&
            navigation_[active_nav]) {
            InvalidateRect(navigation_[active_nav], nullptr, TRUE);
        }
        // Tarjeta de estilo (solo visible en la diapositiva DESACTIVADA):
        // marco de neón que respira. InvalidateRect sobre páginas ocultas
        // no opera.
        if (HWND style = child(IDC_STYLE_GAME)) {
            InvalidateRect(style, nullptr, TRUE);
        }
        // Botón Guardar: degradado + barrido de brillo.
        if (HWND ok = child(IDC_OK)) {
            InvalidateRect(ok, nullptr, TRUE);
        }
        return 0;
    }
    case WM_HSCROLL: {
        HWND slider = reinterpret_cast<HWND>(lp);
        if (!slider || !IsChild(dlg_, slider)) return 0;
        const int slider_id = GetDlgCtrlID(slider);
        if (slider_id == IDC_TH_SIZE) {
            // Único slider de tamaño de miniatura (compartido por ambos
            // modos: ImmersiveCarousel lee config.thumb.size).
            const int value =
                static_cast<int>(
                    SendMessageW(slider, TBM_GETPOS, 0, 0));
            const std::wstring text = std::to_wstring(value) + L" px";
            set_text(IDC_TH_SIZE_VALUE, text);
        }
        return 0;
    }
    case WM_NOTIFY: {
        const NMHDR* header = reinterpret_cast<const NMHDR*>(lp);
        if (header && header->code == LVN_KEYDOWN) {
            const auto* keys = reinterpret_cast<const NMLVKEYDOWN*>(lp);
            if (keys && keys->wVKey == VK_DELETE &&
                header->hwndFrom == child(IDC_PROC_IGNLIST)) {
                std::wstring executable;
                const int selected =
                    ListView_GetNextItem(
                        header->hwndFrom, -1, LVNI_SELECTED);
                if (selected >= 0) {
                    executable = config_dialog_lower_exe(
                        list_view_item_text(header->hwndFrom, selected));
                }
                if (!executable.empty()) {
                    cfg_.processes.ignored.erase(
                        std::remove_if(
                            cfg_.processes.ignored.begin(),
                            cfg_.processes.ignored.end(),
                            [&](const std::wstring& current) {
                                return config_dialog_lower_exe(current) ==
                                    executable;
                            }),
                        cfg_.processes.ignored.end());
                    refresh_process_lists();
                }
                return 0;
            }
        }
        if (header && header->code == NM_CUSTOMDRAW &&
            header->hwndFrom &&
            IsChild(dlg_, header->hwndFrom) &&
            static_cast<UINT_PTR>(
                GetDlgCtrlID(header->hwndFrom)) == header->idFrom &&
            (header->idFrom == IDC_PROC_LIST ||
             header->idFrom == IDC_PROC_IGNLIST)) {
            auto* custom = reinterpret_cast<NMLVCUSTOMDRAW*>(lp);
            if (custom->nmcd.dwDrawStage == CDDS_PREPAINT)
                return CDRF_NOTIFYITEMDRAW;
            if (custom->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                custom->clrText = text_color_;
                custom->clrTextBk = card_color_;
                return CDRF_NEWFONT;
            }
        }
        return 0;
    }
    case WM_GETDLGCODE:
        // IsDialogMessageW descarta las flechas si la ventana con el foco no
        // las pide (DLGC_WANTARROWS). El diálogo las pide —igual que el
        // slider propio y las páginas (ConfigDialogPage.cpp)— para que el
        // cambio de diapositiva por teclado (WM_KEYDOWN, caso siguiente) sea
        // alcanzable también con el foco en el diálogo mismo.
        return DLGC_WANTARROWS;
    case WM_KEYDOWN:
        // Teclado de las diapositivas Multitarea (restaurado): izquierda y
        // derecha cambian de diapositiva reutilizando start_slide_switch,
        // que ignora la llamada en plena animación (guard) y fuera de la
        // pestaña Multitarea. No interfiere con los EDIT de texto: el
        // control de edición pide las flechas en su WM_GETDLGCODE, las
        // consume para mover el cursor y nunca las reenvía al padre; el
        // guard adicional evita actuar aunque un EDIT reenviara la tecla.
        if (dlg_ && active_page_ >= 0 && active_page_ <= 2 &&
            (wp == VK_LEFT || wp == VK_RIGHT)) {
            const HWND focused = GetFocus();
            wchar_t class_name[16] = {};
            if (focused &&
                GetClassNameW(
                    focused, class_name,
                    static_cast<int>(std::size(class_name))) > 0 &&
                _wcsicmp(class_name, L"EDIT") == 0) {
                break;
            }
            start_slide_switch(
                wp == VK_RIGHT ? active_page_ + 1 : active_page_ - 1);
            return 0;
        }
        break;
    case WM_DRAWITEM: {
        const auto* draw = reinterpret_cast<DRAWITEMSTRUCT*>(lp);
        if (!draw || draw->CtlType != ODT_BUTTON ||
            !draw->hDC || !draw->hwndItem ||
            !IsChild(dlg_, draw->hwndItem) ||
            GetDlgCtrlID(draw->hwndItem) !=
                static_cast<int>(draw->CtlID)) {
            return FALSE;
        }
        draw_control(*draw);
        return TRUE;
    }
    case WM_COMMAND: {
        const int id = LOWORD(wp);
        const int notification = HIWORD(wp);
        HWND source = reinterpret_cast<HWND>(lp);
        const bool source_matches =
            source &&
            IsChild(dlg_, source) &&
            GetDlgCtrlID(source) == id;
        if (notification == BN_CLICKED &&
            source_matches) {
            const LONG_PTR state =
                GetWindowLongPtrW(source, GWLP_USERDATA);
            if (state == kToggleOff || state == kToggleOn) {
                if (SetWindowLongPtrW(
                        source,
                        GWLP_USERDATA,
                        state == kToggleOn
                            ? kToggleOff
                            : kToggleOn) != 0) {
                    invalidate_control(source);
                }
            }
        }

        if (notification == BN_CLICKED &&
            source_matches) {
            // Steppers dibujados [−][valor][+]: el botón codifica el id del
            // edit asociado y aplica ±1 paso del spec numérico. Tras el
            // cambio se repinta el EDIT y AMBOS botones: el dibujo del knob
            // es autocontenido (fondo de tarjeta incluido) y así no quedan
            // restos del estado de pulsado ni del borrado del sistema.
            if (id >= kStepperMinusBase && id < kStepperMinusBase + 10000) {
                const int edit_id = id - kStepperMinusBase;
                config_dialog_nudge_value(child(edit_id), edit_id, -1.0);
                invalidate_control(child(edit_id));
                invalidate_control(source);
                invalidate_control(child(kStepperPlusBase + edit_id));
                return 0;
            }
            if (id >= kStepperPlusBase && id < kStepperPlusBase + 10000) {
                const int edit_id = id - kStepperPlusBase;
                config_dialog_nudge_value(child(edit_id), edit_id, 1.0);
                invalidate_control(child(edit_id));
                invalidate_control(child(kStepperMinusBase + edit_id));
                invalidate_control(source);
                return 0;
            }
            // Selector segmentado "Pasos por rueda": el clic fija el nivel
            // (scroll_steps = 120 × nivel, ver kCarouselStepLevels en
            // ConfigDialogInternal.h) y repinta los 5 chips y la pista.
            if (id >= IDC_CAR_STEP_L0 && id <= IDC_CAR_STEP_L4) {
                cfg_.carousel.scroll_steps =
                    kCarouselStepLevels[id - IDC_CAR_STEP_L0];
                for (int chip = IDC_CAR_STEP_L0; chip <= IDC_CAR_STEP_L4;
                     ++chip) {
                    invalidate_control(child(chip));
                }
                invalidate_control(child(IDC_CAR_STEP_HINT));
                return 0;
            }
        }

        if (notification == EN_SETFOCUS || notification == EN_KILLFOCUS ||
            notification == CBN_SETFOCUS || notification == CBN_KILLFOCUS) {
            // El anillo de foco lo pinta la página contenedora en su WM_PAINT:
            // invalidar el diálogo no repinta a las hijas (WS_CLIPCHILDREN).
            if (HWND page = GetParent(source)) invalidate_control(page);
            return 0;
        }

        auto apply_changes = [&]() {
            const bool previous_startup = cfg_.start_with_system;
            // save_to_config valida los edits numéricos antes de tocar cfg_:
            // si algún valor no es válido ya avisó y no se guarda nada.
            if (!save_to_config()) return false;
            const bool startup_changed =
                cfg_.start_with_system != previous_startup;

            if (startup_changed &&
                !set_run_on_startup(cfg_.start_with_system)) {
                cfg_.start_with_system = previous_startup;
                set_cb(IDC_GEN_STARTUP, previous_startup);
                show_error_message(
                    dlg_,
                    L"No se pudo modificar el inicio con Windows.");
                return false;
            }

            if (!cfg_.save()) {
                bool startup_restored = true;
                if (startup_changed) {
                    startup_restored =
                        set_run_on_startup(previous_startup);
                }
                const bool effective_startup = startup_restored
                    ? previous_startup
                    : is_run_on_startup();
                cfg_.start_with_system = effective_startup;
                set_cb(IDC_GEN_STARTUP, effective_startup);
                show_error_message(
                    dlg_,
                    startup_restored
                        ? L"No se pudo guardar la configuración."
                        : L"No se pudo guardar la configuración ni "
                          L"revertir el inicio con Windows. El "
                          L"interruptor muestra el estado actual.");
                return false;
            }


            load_from_config();
            // La recarga en vivo evita que cualquier toggle posterior del
            // daemon revierta los campos editados aquí; el retorno del IPC
            // no puede descartarse en silencio (auditoría 149). Reintentar
            // una vez y avisar si sigue fallando.
            if (!ipc_send_command(IpcCommand::ApplyConfig) &&
                !ipc_send_command(IpcCommand::ApplyConfig)) {
                show_error_message(
                    dlg_,
                    L"No se pudo avisar al daemon para recargar la "
                    L"configuración. Los cambios quedaron guardados y se "
                    L"aplicarán la próxima vez que se inicie Unified.");
            }
            return true;
        };

        // Flechas de la pestaña Multitarea: deslizan entre las diapositivas
        // CARRUSEL (A) / INMERSIVO (B) / MULTITAREA DESACTIVADA (C). La
        // diapositiva visible determina el modo; start_slide_switch ignora
        // la llamada mientras dura la animación.
        if (notification == BN_CLICKED && source_matches &&
            (id == IDC_MT_PREV || id == IDC_MT_NEXT)) {
            const int current =
                active_page_ >= 0 && active_page_ <= 2 ? active_page_ : 0;
            const int target = id == IDC_MT_NEXT ? current + 1 : current - 1;
            start_slide_switch(target);
            return 0;
        }

        if (notification == BN_CLICKED && source_matches &&
            id == IDC_MT_RESTORE_ALL) {
            // "Restaurar todas las ventanas" de la diapositiva MULTITAREA
            // DESACTIVADA: misma rutina que el antiguo item de bandeja
            // (retirado en la Tanda E), vía IPC (el daemon ejecuta
            // TrayApp::restore_all_windows).
            if (!ipc_send_command(IpcCommand::RestoreAllWindows)) {
                show_error_message(
                    dlg_,
                    L"No se pudo avisar al daemon para restaurar las "
                    L"ventanas.");
            }
            return 0;
        }

        if (notification == BN_CLICKED && source_matches &&
            id == IDC_VENTA_REVERT_ALL) {
            // Tanda F · "Deshacer transparencia y fijado de ventanas" de la
            // pestaña Venta · Gestos: hogar del RevertAll de venta (el item
            // de bandeja IDM_RESTORE=40001 se retiró con el menú reducido de
            // la Tanda E). Emite IpcCommand::VentaRevertAll con el MISMO
            // patrón de este bloque: el daemon ejecuta
            // venta::handle_menu_command(venta::kVentaRevertAllMenuId), que
            // aplica RevertAll() directo (protegido por StateLock) en el
            // hilo principal de TrayApp, igual que el handler del menú
            // original. No toca la rutina de stage RestoreAllWindows.
            if (!ipc_send_command(IpcCommand::VentaRevertAll)) {
                show_error_message(
                    dlg_,
                    L"No se pudo avisar al daemon para deshacer la "
                    L"transparencia y el fijado de ventanas.");
            }
            return 0;
        }

        if (notification == BN_CLICKED && source_matches &&
            id == IDC_REC_SHOW_NOW) {
            // Tanda E (preparación) · "Mostrar ahora" de la pestaña Archivos
            // recientes: muestra la ventana sin alternarla (misma acción que
            // recientes::show_window, no el toggle del item de bandeja), vía
            // IPC con el patrón de IDC_MT_RESTORE_ALL.
            if (!ipc_send_command(IpcCommand::ShowRecientes)) {
                show_error_message(
                    dlg_,
                    L"No se pudo avisar al daemon para mostrar la ventana "
                    L"de archivos recientes.");
            }
            return 0;
        }

#if defined(UNIFIED_INTEGRATED)
        if (notification == BN_CLICKED && source_matches &&
            id == IDC_REC_HOTKEY_CHANGE) {
            // Tanda D · "Cambiar..." de la fila "Atajo para mostrar": abre el
            // cuadro secuencial de DOS teclas compartido con captura
            // (IDD_HOTKEY, mismos textos y mismo RegisterHotKey de PRUEBA).
            // La prueba se registra sobre dlg_ en ESTE proceso y se
            // desregistra al leer el combo: quien registra el atajo real es
            // el daemon, al aplicar ApplyRecientesSettings después de
            // guardar (RegisterHotKey es afin al hilo que lo registra).
            UINT mods = 0;
            UINT vk = 0;
            if (venta::capture_two_key_hotkey(
                    dlg_, venta::kRecientesHotkeyTestId,
                    L"Cambiar combinación de recientes", mods, vk)) {
                UnregisterHotKey(dlg_, venta::kRecientesHotkeyTestId);
                rec_hotkey_modifiers_ = static_cast<int>(mods);
                rec_hotkey_vk_ = static_cast<int>(vk);
                set_rec_hotkey_label();
            }
            return 0;
        }
#endif

        if (notification == BN_CLICKED && source_matches &&
            id == IDC_REC_HOTKEY_CLEAR) {
            // Tanda D · "Quitar": deja la pestaña sin atajo (0/0 en
            // RECIENTES.txt al Aplicar/Guardar; el daemon no registra nada).
            rec_hotkey_modifiers_ = 0;
            rec_hotkey_vk_ = 0;
            set_rec_hotkey_label();
            return 0;
        }

#if defined(UNIFIED_INTEGRATED)
        if (notification == BN_CLICKED && source_matches &&
            id == IDC_CAP_HOTKEY_CHANGE) {
            // Tanda E · "Cambiar..." de la fila "Atajo de captura": MISMO
            // cuadro secuencial de DOS teclas que recientes y el módulo
            // captura (IDD_HOTKEY), con el id de PRUEBA 4 sobre dlg_ en ESTE
            // proceso (desregistrado al leer el combo). Quien registra el
            // atajo real es el daemon al aplicar ApplyVentaSettings después
            // de guardar (CapturaModuloRecargarAjustes re-registra los dos
            // RegisterHotKey; RegisterHotKey es afin al hilo que lo
            // registra).
            UINT mods = 0;
            UINT vk = 0;
            if (venta::capture_two_key_hotkey(
                    dlg_, venta::kCapturaHotkeyTestId,
                    L"Cambiar combinación de captura", mods, vk)) {
                UnregisterHotKey(dlg_, venta::kCapturaHotkeyTestId);
                cap_hotkey_modifiers_ = static_cast<int>(mods);
                cap_hotkey_vk_ = static_cast<int>(vk);
                set_cap_hotkey_label();
            }
            return 0;
        }
        if (notification == BN_CLICKED && source_matches &&
            id == IDC_CAP_GRAB_HOTKEY_CHANGE) {
            // Tanda E · "Cambiar..." de la fila "Atajo de grabación": mismo
            // flujo con el id de PRUEBA 5. Las claves guardadas son
            // GrabHotkeyModifiers / GrabHotkeyVirtualKey (CapturaAltC.cfg).
            UINT mods = 0;
            UINT vk = 0;
            if (venta::capture_two_key_hotkey(
                    dlg_, venta::kCapturaGrabHotkeyTestId,
                    L"Cambiar combinación de grabación", mods, vk)) {
                UnregisterHotKey(dlg_, venta::kCapturaGrabHotkeyTestId);
                cap_grab_hotkey_modifiers_ = static_cast<int>(mods);
                cap_grab_hotkey_vk_ = static_cast<int>(vk);
                set_cap_grab_hotkey_label();
            }
            return 0;
        }
#endif

        if (notification == BN_CLICKED && source_matches &&
            id == IDC_CAP_HOTKEY_CLEAR) {
            // Tanda E · "Quitar" del atajo de captura: CapturaAltC.cfg no
            // admite "sin atajo" (save_captura_native reescala combos
            // inválidos al default), así que "Quitar" restablece el default
            // del módulo Alt+C (MOD_ALT=1, 'C'=67) y la etiqueta lo muestra
            // de inmediato.
            cap_hotkey_modifiers_ = 1;
            cap_hotkey_vk_ = 67;
            set_cap_hotkey_label();
            return 0;
        }
        if (notification == BN_CLICKED && source_matches &&
            id == IDC_CAP_GRAB_HOTKEY_CLEAR) {
            // Tanda E · "Quitar" del atajo de grabación: restablece el
            // default del módulo Alt+R (MOD_ALT=1, 'R'=82), el mismo
            // fallback que aplica Captura.cpp cuando el registro falla.
            cap_grab_hotkey_modifiers_ = 1;
            cap_grab_hotkey_vk_ = 82;
            set_cap_grab_hotkey_label();
            return 0;
        }

        if (notification == BN_CLICKED && source_matches &&
            id == IDC_CAP_TOGGLE) {
            // Tanda E · "Activar o desactivar captura y grabación": en el
            // antiguo menú de bandeja era una ACCIÓN de runtime sin clave en
            // CapturaAltC.cfg, así que aquí es un botón que emite IPC (mismo
            // patrón que "Mostrar ahora"). El daemon ejecuta
            // venta::handle_menu_command(kCapturaToggleMenuId), el mismo
            // camino del item IDM_CAPTURA_TOGGLE retirado
            // (CapturaModuloIniciar/Detener en el hilo del motor).
            if (!ipc_send_command(IpcCommand::CapturaToggleActive)) {
                show_error_message(
                    dlg_,
                    L"No se pudo avisar al daemon para activar o "
                    L"desactivar la captura y grabación.");
            }
            return 0;
        }
        if (notification == BN_CLICKED && source_matches &&
            id == IDC_CAP_REC_TOGGLE) {
            // Tanda E · "Iniciar o detener grabación": mismo patrón, vía
            // IpcCommand::GrabacionToggle (CapturaModuloComando ->
            // ToggleRecording en la ventana del módulo captura).
            if (!ipc_send_command(IpcCommand::GrabacionToggle)) {
                show_error_message(
                    dlg_,
                    L"No se pudo avisar al daemon para iniciar o detener "
                    L"la grabación.");
            }
            return 0;
        }

        if (notification == BN_CLICKED && source_matches) {
            // Nav de 5 entradas: la 01 Multitarea muestra la última
            // diapositiva visible; las demás mapean 1:1 (idx = nav + 2).
            int target_page = -1;
            if (id >= IDC_NAV_HOME && id <= IDC_NAV_RECIENTES) {
                const int nav_index = id - IDC_NAV_HOME;
                target_page = nav_index == 0 ? active_slide_ : nav_index + 2;
            }
            if (target_page >= 0) {
                // Ignora SOLO los clics de navegación en plena animación; el
                // guard afectaba antes a cualquier BN_CLICKED (Guardar,
                // Aplicar, Cancelar, atajos...) y los dejaba mudos durante
                // los 220 ms de la transición.
                if (slide_anim_) return 0;
                switch_page(target_page);
                return 0;
            }
        }

        // Estilo visual de la ventana: cambia en caliente y queda pendiente
        // de guardar como cualquier otra opción.
        if (notification == BN_CLICKED && source_matches &&
            (id == IDC_STYLE_WIN11 || id == IDC_STYLE_GAME)) {
            set_ui_style(
                id == IDC_STYLE_GAME ? UiStyle::Game : UiStyle::Win11);
            return 0;
        }

        // Los duplicados inmersivos de miniaturas (IDC_IMM_NAME/CLOSE/RAM y
        // posiciones) se eliminaron junto con su código de sincronización:
        // la apariencia de las tarjetas se configura una sola vez en la
        // diapositiva CARRUSEL y ambas modalidades leen el mismo
        // ThumbnailCfg.

        if (id == IDC_CAR_ZOOM_MODE &&
            notification == CBN_SELCHANGE &&
            source_matches) {
            set_classic_zoom_factor_enabled(
                combo(IDC_CAR_ZOOM_MODE) !=
                    static_cast<int>(ClassicZoomMode::None));
            return 0;
        }
        if (id == IDC_ACT_METHOD &&
            notification == CBN_SELCHANGE &&
            source_matches) {
            set_activation_edge_enabled(
                combo(IDC_ACT_METHOD) ==
                static_cast<int>(ActivationMethod::HoverZone));
            return 0;
        }

        if (notification == BN_CLICKED &&
            ((id == IDC_OK && source_matches) ||
             (id == IDOK && (!source || source_matches)))) {
            if (apply_changes()) destroy_config_dialog(dlg_);
            return 0;
        }
        if (id == IDC_APPLY &&
            notification == BN_CLICKED &&
            source_matches) {
            // Sin aviso emergente de éxito: el fallo ya avisa dentro de
            // apply_changes con su propio mensaje de error.
            apply_changes();
            return 0;
        }
        if (notification == BN_CLICKED &&
            ((id == IDC_CANCEL && source_matches) ||
             (id == IDCANCEL && (!source || source_matches)))) {
            destroy_config_dialog(dlg_);
            return 0;
        }

        if (id == IDC_TH_FALLBACK_SELECT &&
            notification == BN_CLICKED &&
            source_matches) {
            std::vector<wchar_t> selected_path(32768, L'\0');
            if (cfg_.thumb.fallback_image_path.size() <
                selected_path.size()) {
                std::copy(
                    cfg_.thumb.fallback_image_path.begin(),
                    cfg_.thumb.fallback_image_path.end(),
                    selected_path.begin());
            }
            OPENFILENAMEW open{};
            open.lStructSize = sizeof(open);
            open.hwndOwner = dlg_;
            open.lpstrFilter =
                L"Imágenes compatibles\0"
                L"*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.tif;*.tiff\0"
                L"Todos los archivos\0*.*\0\0";
            open.lpstrFile = selected_path.data();
            open.nMaxFile =
                static_cast<DWORD>(selected_path.size());
            open.Flags =
                OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST |
                OFN_NOCHANGEDIR | OFN_DONTADDTORECENT;
            if (GetOpenFileNameW(&open)) {
                cfg_.thumb.fallback_image_path = selected_path.data();
                const wchar_t* file_name = selected_path.data();
                for (const wchar_t* cursor = selected_path.data();
                     *cursor;
                     ++cursor) {
                    if (*cursor == L'\\' || *cursor == L'/')
                        file_name = cursor + 1;
                }
                set_text(IDC_TH_FALLBACK_PATH, file_name);
            } else {
                const DWORD dialog_error = CommDlgExtendedError();
                if (dialog_error != 0) {
                    show_error_message(
                        dlg_,
                        L"No se pudo abrir el selector de imagen.");
                }
            }
            return 0;
        }
        if (id == IDC_TH_FALLBACK_CLEAR &&
            notification == BN_CLICKED &&
            source_matches) {
            cfg_.thumb.fallback_image_path.clear();
            set_text(
                IDC_TH_FALLBACK_PATH, L"Ícono predeterminado");
            return 0;
        }
        if (id == IDC_IMM_BG_IMAGE_SELECT &&
            notification == BN_CLICKED &&
            source_matches) {
            std::vector<wchar_t> selected_path(32768, L'\0');
            if (cfg_.immersive.background_image_path.size() <
                selected_path.size()) {
                std::copy(
                    cfg_.immersive.background_image_path.begin(),
                    cfg_.immersive.background_image_path.end(),
                    selected_path.begin());
            }
            OPENFILENAMEW open{};
            open.lStructSize = sizeof(open);
            open.hwndOwner = dlg_;
            open.lpstrFilter =
                L"Imágenes compatibles\0"
                L"*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.tif;*.tiff\0"
                L"Todos los archivos\0*.*\0\0";
            open.lpstrFile = selected_path.data();
            open.nMaxFile =
                static_cast<DWORD>(selected_path.size());
            open.Flags =
                OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST |
                OFN_NOCHANGEDIR | OFN_DONTADDTORECENT;
            if (GetOpenFileNameW(&open)) {
                cfg_.immersive.background_image_path =
                    selected_path.data();
                const wchar_t* file_name = selected_path.data();
                for (const wchar_t* cursor = selected_path.data();
                     *cursor;
                     ++cursor) {
                    if (*cursor == L'\\' || *cursor == L'/')
                        file_name = cursor + 1;
                }
                set_text(IDC_IMM_BG_IMAGE_PATH, file_name);
            } else {
                const DWORD dialog_error = CommDlgExtendedError();
                if (dialog_error != 0) {
                    show_error_message(
                        dlg_,
                        L"No se pudo abrir el selector de imagen.");
                }
            }
            return 0;
        }
        if (id == IDC_IMM_BG_IMAGE_CLEAR &&
            notification == BN_CLICKED &&
            source_matches) {
            cfg_.immersive.background_image_path.clear();
            set_text(IDC_IMM_BG_IMAGE_PATH, L"Sin imagen de fondo");
            return 0;
        }
        if (id == IDC_IMM_BG_COLOR &&
            notification == BN_CLICKED &&
            source_matches) {
            COLORREF color = RGB(
                (cfg_.immersive.background_color >> 16) & 0xFF,
                (cfg_.immersive.background_color >> 8) & 0xFF,
                cfg_.immersive.background_color & 0xFF);
            CHOOSECOLORW picker{};
            // Las muestras inicial y de acento duplican los colores por
            // defecto de Config y derivan del Theme.h canónico (auditoría
            // 177); el resto son tonos neutros propios del selector.
            static COLORREF custom_colors[16] = {
                theme::kImmersiveBackgroundColorRef,
                RGB(0x10, 0x20, 0x2D),
                RGB(0x18, 0x2C, 0x3B), theme::kAccentColorRef,
                RGB(0x20, 0x30, 0x40), RGB(0x30, 0x40, 0x50),
                RGB(0x40, 0x50, 0x60), RGB(0x50, 0x60, 0x70),
                RGB(0x00, 0x00, 0x00), RGB(0xFF, 0xFF, 0xFF),
                RGB(0xE0, 0xE0, 0xE0), RGB(0x60, 0x70, 0x80),
                RGB(0x80, 0x90, 0xA0), RGB(0xA0, 0xB0, 0xC0),
                RGB(0xC0, 0xD0, 0xE0), RGB(0xF0, 0xF0, 0xF0),
            };
            picker.lStructSize = sizeof(picker);
            picker.hwndOwner = dlg_;
            picker.rgbResult = color;
            picker.lpCustColors = custom_colors;
            picker.Flags = CC_FULLOPEN | CC_ANYCOLOR | CC_RGBINIT;
            if (ChooseColorW(&picker)) {
                cfg_.immersive.background_color =
                    0xFF000000u |
                    (static_cast<uint32_t>(GetRValue(
                        picker.rgbResult)) << 16) |
                    (static_cast<uint32_t>(GetGValue(
                        picker.rgbResult)) << 8) |
                    static_cast<uint32_t>(GetBValue(
                        picker.rgbResult));
                wchar_t color_text[32] = {};
                const int color_written = swprintf(
                    color_text, 32, L"#%06X",
                    cfg_.immersive.background_color & 0xFFFFFF);
                if (color_written > 0 && color_written < 32) {
                    set_text(
                        IDC_IMM_BG_COLOR_VALUE, color_text);
                }
            }
            return 0;
        }

        auto pick_folder = [&](int edit_id) {
            IFileOpenDialog* dialog = nullptr;
            HRESULT hr = CoCreateInstance(
                CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(&dialog));
            if (FAILED(hr) || !dialog) {
                show_error_message(dlg_, L"No se pudo abrir el selector de carpetas.");
                return;
            }
            DWORD options = 0;
            if (SUCCEEDED(dialog->GetOptions(&options))) {
                dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM |
                                   FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
            }
            dialog->SetTitle(L"Seleccionar carpeta");
            dialog->SetOkButtonLabel(L"Seleccionar carpeta");
            std::wstring current = get_text(edit_id);
            if (!current.empty()) {
                IShellItem* initial = nullptr;
                if (SUCCEEDED(SHCreateItemFromParsingName(
                        current.c_str(), nullptr, IID_PPV_ARGS(&initial))) &&
                    initial) {
                    dialog->SetFolder(initial);
                    initial->Release();
                }
            }
            hr = dialog->Show(dlg_);
            if (hr == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
                dialog->Release();
                return;
            }
            if (FAILED(hr)) {
                dialog->Release();
                show_error_message(dlg_, L"No se pudo abrir el selector de carpetas.");
                return;
            }
            IShellItem* selected = nullptr;
            hr = dialog->GetResult(&selected);
            dialog->Release();
            if (FAILED(hr) || !selected) {
                if (selected) selected->Release();
                show_error_message(dlg_, L"No se pudo obtener la carpeta seleccionada.");
                return;
            }
            PWSTR raw = nullptr;
            hr = selected->GetDisplayName(SIGDN_FILESYSPATH, &raw);
            selected->Release();
            if (FAILED(hr) || !raw) {
                if (raw) CoTaskMemFree(raw);
                show_error_message(dlg_, L"No se pudo obtener la ruta de la carpeta seleccionada.");
                return;
            }
            set_text(edit_id, raw);
            CoTaskMemFree(raw);
        };

        if (id == IDC_CAP_CARPETA_CAP_SEL &&
            notification == BN_CLICKED && source_matches) {
            pick_folder(IDC_CAP_CARPETA_CAP);
            return 0;
        }
        if (id == IDC_CAP_CARPETA_GRAB_SEL &&
            notification == BN_CLICKED && source_matches) {
            pick_folder(IDC_CAP_CARPETA_GRAB);
            return 0;
        }

        if (id == IDC_PROC_REFRESH &&
            notification == BN_CLICKED &&
            source_matches) {
            refresh_process_lists();
            return 0;
        }

        auto selected_exe = [&]() -> std::wstring {
            HWND available = child(IDC_PROC_LIST);
            if (!available) return L"";
            const int selected =
                ListView_GetNextItem(
                    available, -1, LVNI_SELECTED);
            if (selected < 0) return L"";
            return list_view_item_text(available, selected);
        };
        if (id == IDC_PROC_IGNORE &&
            notification == BN_CLICKED &&
            source_matches) {
            std::wstring executable =
                config_dialog_lower_exe(selected_exe());
            if (!executable.empty()) {
                bool found = false;
                for (const auto& ignored : cfg_.processes.ignored) {
                    if (config_dialog_lower_exe(ignored) ==
                        executable) {
                        found = true;
                        break;
                    }
                }
                if (!found)
                    cfg_.processes.ignored.push_back(executable);
                refresh_process_lists();
            }
            return 0;
        }
        if (id == IDC_PROC_UNIGNORE &&
            notification == BN_CLICKED &&
            source_matches) {
            std::wstring executable;
            HWND ignored = child(IDC_PROC_IGNLIST);
            if (ignored) {
                const int selected =
                    ListView_GetNextItem(
                        ignored, -1, LVNI_SELECTED);
                if (selected >= 0) {
                    executable = config_dialog_lower_exe(
                        list_view_item_text(ignored, selected));
                }
            }
            if (!executable.empty()) {
                cfg_.processes.ignored.erase(
                    std::remove_if(
                        cfg_.processes.ignored.begin(),
                        cfg_.processes.ignored.end(),
                        [&](const std::wstring& current) {
                            return config_dialog_lower_exe(current) ==
                                executable;
                        }),
                    cfg_.processes.ignored.end());
                refresh_process_lists();
            }
            return 0;
        }
        return 0;
    }
    case WM_CLOSE:
        destroy_config_dialog(dlg_);
        return 0;
    case WM_DPICHANGED: {
        const UINT window_dpi = HIWORD(wp);
        const RECT* suggested = reinterpret_cast<const RECT*>(lp);
        const RECT work =
            config_dialog_work_area_for_rect(suggested);
        const UINT new_dpi =
            config_dialog_fitting_layout_dpi(window_dpi, work);
        if (new_dpi != dpi_) {
            const UINT old_dpi = dpi_;
            config_dialog_rescale_child_tree(
                dlg_, old_dpi, new_dpi);
            dpi_ = new_dpi;
            config_dialog_set_page_palette(
                bg_color_,
                card_color_,
                border_color_,
                text_color_,
                muted_color_,
                accent_color_,
                dark_mode_,
                dpi_);
            create_fonts();

            // Mismas expresiones de creación (ConfigDialogLayout): el ancho
            // disponible lo da el propio ListView ya reescalado.
            if (HWND available = child(IDC_PROC_LIST)) {
                RECT arc = {};
                GetWindowRect(available, &arc);
                const int list_w = arc.right - arc.left;
                ListView_SetColumnWidth(available, 0, px(230));
                ListView_SetColumnWidth(available, 1, list_w - px(230));
            }
            if (HWND ignored = child(IDC_PROC_IGNLIST)) {
                RECT irc = {};
                GetWindowRect(ignored, &irc);
                ListView_SetColumnWidth(ignored, 0, (irc.right - irc.left) - px(8));
            }
        }
        const SIZE window_size =
            config_dialog_window_size(new_dpi, window_dpi);
        if (window_size.cx <= 0 || window_size.cy <= 0) {
            return 0;
        }
        const std::int64_t max_x = (std::max)(
            static_cast<std::int64_t>(work.left),
            static_cast<std::int64_t>(work.right) - window_size.cx);
        const std::int64_t max_y = (std::max)(
            static_cast<std::int64_t>(work.top),
            static_cast<std::int64_t>(work.bottom) - window_size.cy);
        const int suggested_x =
            suggested ? suggested->left : work.left;
        const int suggested_y =
            suggested ? suggested->top : work.top;
        const int window_x = static_cast<int>((std::clamp)(
            static_cast<std::int64_t>(suggested_x),
            static_cast<std::int64_t>(work.left),
            max_x));
        const int window_y = static_cast<int>((std::clamp)(
            static_cast<std::int64_t>(suggested_y),
            static_cast<std::int64_t>(work.top),
            max_y));
        SetWindowPos(
            dlg_,
            nullptr,
            window_x,
            window_y,
            window_size.cx,
            window_size.cy,
            SWP_NOZORDER | SWP_NOACTIVATE);
        invalidate_control(dlg_);
        return 0;
    }
    case WM_DESTROY:
        if (bg_brush_) {
            if (DeleteObject(bg_brush_)) {
                bg_brush_ = nullptr;
            }
        }
        if (sidebar_brush_) {
            if (DeleteObject(sidebar_brush_)) {
                sidebar_brush_ = nullptr;
            }
        }
        config_dialog_release_page_brush();
        PostQuitMessage(0);
        return 0;
    case WM_NCDESTROY: {
        HWND destroyed_window = dlg_;
        if (!destroyed_window) {
            return 0;
        }
        const LRESULT result = DefWindowProcW(
            destroyed_window, msg, wp, lp);
        dlg_ = nullptr;
        return result;
    }
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(dlg_, &paint);
        if (!dc) {
            return 0;
        }
        try {
            paint_background(dc);
        } catch (...) {
            EndPaint(dlg_, &paint);
            throw;
        }
        EndPaint(dlg_, &paint);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    }

    if (msg == WM_CTLCOLORDLG || msg == WM_CTLCOLORSTATIC ||
        msg == WM_CTLCOLORBTN || msg == WM_CTLCOLORLISTBOX) {
        HDC dc = reinterpret_cast<HDC>(wp);
        if (!dc) {
            return DefWindowProcW(dlg_, msg, wp, lp);
        }
        HWND control = reinterpret_cast<HWND>(lp);
        const LONG_PTR role = control
            ? GetWindowLongPtrW(control, GWLP_USERDATA)
            : 0;
        COLORREF foreground =
            role == kTextMuted
                ? muted_color_
                : role == kTextAccent
                    ? accent_color_
                    : text_color_;
        if (msg == WM_CTLCOLORSTATIC && control) {
            POINT origin{};
            SetLastError(ERROR_SUCCESS);
            const int mapped =
                MapWindowPoints(control, dlg_, &origin, 1);
            const bool origin_available =
                mapped != 0 || GetLastError() == ERROR_SUCCESS;
            COLORREF surface = bg_color_;
            HBRUSH brush = bg_brush_;
            if (origin_available && origin.x < px(kSidebarW)) {
                if (sidebar_brush_) {
                    surface = sidebar_color_;
                    brush = sidebar_brush_;
                }
            }
            if (!brush) {
                surface = GetSysColor(COLOR_WINDOW);
                foreground = GetSysColor(COLOR_WINDOWTEXT);
                brush = GetSysColorBrush(COLOR_WINDOW);
            }
            set_dc_text_color(dc, foreground);
            set_dc_background(dc, surface, OPAQUE);
            return reinterpret_cast<INT_PTR>(brush);
        }
        HBRUSH brush = bg_brush_;
        COLORREF surface = bg_color_;
        if (!brush) {
            brush = GetSysColorBrush(COLOR_WINDOW);
            surface = GetSysColor(COLOR_WINDOW);
            foreground = GetSysColor(COLOR_WINDOWTEXT);
        }
        set_dc_text_color(dc, foreground);
        set_dc_background(dc, surface, TRANSPARENT);
        return reinterpret_cast<INT_PTR>(
            brush);
    }
    if (msg == WM_CTLCOLOREDIT || msg == WM_CTLCOLORMSGBOX) {
        HDC dc = reinterpret_cast<HDC>(wp);
        if (!dc) {
            return DefWindowProcW(dlg_, msg, wp, lp);
        }
        if (HBRUSH edit_brush = config_dialog_edit_brush()) {
            set_dc_text_color(
                dc,
                dark_mode_
                    ? RGB(0xFF, 0xFF, 0xFF)
                    : RGB(0x1A, 0x1A, 0x1A));
            set_dc_background(
                dc,
                config_dialog_edit_color(),
                OPAQUE);
            return reinterpret_cast<INT_PTR>(edit_brush);
        }
        set_dc_text_color(dc, GetSysColor(COLOR_WINDOWTEXT));
        set_dc_background(
            dc,
            GetSysColor(COLOR_WINDOW),
            OPAQUE);
        return reinterpret_cast<INT_PTR>(
            GetSysColorBrush(COLOR_WINDOW));
    }
    return DefWindowProcW(dlg_, msg, wp, lp);
} catch (...) {
    return msg == WM_CREATE ? -1 : 0;
}

}
