#pragma once

#include <windows.h>
#include <string>

#include "common/Config.h"

namespace stage {

enum ConfigDialogControlId : int {
    IDC_STYLE_WIN11   = 2110,
    IDC_STYLE_GAME    = 2111,
    IDC_CAR_EDGE      = 2001,
    IDC_CAR_SMOOTH    = 2002,
    // El id 2003 quedó libre: el stepper IDC_CAR_STEPS ("Pasos por rueda")
    // se sustituyó por el selector segmentado de 5 niveles IDC_CAR_STEP_L0..
    // L4, con la misma función (fija [carousel] scroll_steps).
    IDC_CAR_ZOOMF     = 2005,
    IDC_CAR_WHEELZONE = 2007,
    IDC_CAR_ZOOM_MODE = 2008,
    // Selector segmentado "Pasos por rueda" (diapositiva CARRUSEL, tarjeta
    // "Navegación con la rueda"): 5 chips contiguos + la pista corta
    // "miniaturas por paso" (static, sin WM_COMMAND: el id existe solo para
    // poder invalidarla cuando cambia el nivel).
    IDC_CAR_STEP_L0   = 2101,
    IDC_CAR_STEP_L1   = 2102,
    IDC_CAR_STEP_L2   = 2103,
    IDC_CAR_STEP_L3   = 2104,
    IDC_CAR_STEP_L4   = 2105,
    IDC_CAR_STEP_HINT = 2106,
    IDC_GEN_STARTUP   = 1001,
    IDC_GEN_TRAY      = 1002,
    IDC_GEN_HIDE_FG   = 1004,
    IDC_TH_SIZE       = 4001,
    IDC_TH_SIZE_VALUE = 4002,
    IDC_TH_SP         = 4003,
    IDC_TH_MG         = 4004,
    IDC_TH_ANIM       = 4005,
    IDC_TH_BORDER     = 4006,
    IDC_TH_BTHICK     = 4007,
    IDC_TH_ENTRY_STYLE = 4008,
    IDC_TH_SCROLL_STYLE = 4009,
    IDC_TH_FRAME      = 4010,
    IDC_TH_NAME       = 4011,
    IDC_TH_CLOSE      = 4012,
    IDC_TH_RAM        = 4013,
    IDC_TH_FRAME_STYLE = 4014,
    IDC_TH_CLOSE_POS  = 4018,
    IDC_TH_NAME_POS   = 4019,
    IDC_TH_RAM_POS    = 4020,
    IDC_TH_QUALITY    = 4022,
    IDC_TH_FALLBACK_PATH   = 4023,
    IDC_TH_FALLBACK_SELECT = 4024,
    IDC_TH_FALLBACK_CLEAR  = 4025,
    IDC_TH_PRELOAD         = 4026,
    IDC_IMM_REFLECT   = 4036,
    IDC_IMM_BG_OPACITY = 4037,
    IDC_IMM_BG_COLOR  = 4038,
    IDC_IMM_BG_COLOR_VALUE = 4039,
    IDC_IMM_BG_IMAGE_PATH   = 4040,
    IDC_IMM_BG_IMAGE_SELECT = 4041,
    IDC_IMM_BG_IMAGE_CLEAR  = 4042,
    IDC_IMM_BORDER          = 4043,
    IDC_IMM_FLOAT_LABELS    = 4044,
    IDC_IMM_SETTLE_LAYERS   = 4045,
    IDC_IMM_OVERLAY_FADE    = 4046,
    IDC_ACT_METHOD    = 5003,
    IDC_ACT_DEPTH     = 5005,
    IDC_ACT_DELAY     = 5006,
    IDC_ACT_HOLD_SECS = 5007,
    IDC_ALT_EN        = 5001,
    IDC_ALT_HOLD      = 5002,
    IDC_HK_TOGGLE_AUTO  = 5041,
    IDC_HK_OPEN_SETTINGS = 5042,
    IDC_PROC_LIST     = 6001,
    IDC_PROC_REFRESH  = 6002,
    IDC_PROC_IGNORE   = 6003,
    IDC_PROC_UNIGNORE = 6004,
    IDC_PROC_IGNLIST  = 6010,
    IDC_APPLY         = 9001,
    IDC_OK            = 9002,
    IDC_CANCEL        = 9003,
    // Navegación lateral: 5 entradas contiguas (la pestaña 01 Multitarea
    // contiene las 3 diapositivas deslizables; el resto mapea 1:1).
    IDC_NAV_HOME      = 9101,
    IDC_NAV_PROC      = 9102,
    IDC_NAV_VENTA     = 9103,
    IDC_NAV_CAPTURA   = 9104,
    IDC_NAV_RECIENTES = 9105,
    IDC_PAGE_TITLE    = 9107,
    IDC_PAGE_SUBTITLE = 9108,
    // Flechas del sector superior de la pestaña Multitarea (deslizan entre
    // las diapositivas CARRUSEL / INMERSIVO / MULTITAREA DESACTIVADA) y el
    // botón "Restaurar todas las ventanas" de la diapositiva desactivada.
    IDC_MT_PREV        = 9112,
    IDC_MT_NEXT        = 9113,
    IDC_MT_RESTORE_ALL = 9114,
    // Venta · Gestos (OLINGUAN.ini)
    IDC_VENTA_PIN_TOPMOST = 7001,
    IDC_VENTA_WHEEL_OPACITY = 7002,
    IDC_VENTA_BRIGHTNESS = 7003,
    IDC_VENTA_VOLUME = 7004,
    IDC_VENTA_SIDE_SCROLL = 7005,
    IDC_VENTA_SIDE_NAV = 7006,
    IDC_VENTA_ALLOW_INJECTED = 7007,
    // Tanda F · botón de acción "Deshacer transparencia y fijado de
    // ventanas" de la pestaña Venta · Gestos: reenvía por IPC
    // IpcCommand::VentaRevertAll y el daemon ejecuta
    // venta::handle_menu_command(40001) (RevertAll del motor de gestos:
    // restaura WS_EX_LAYERED/alpha originales de las ventanas tocadas por el
    // gesto de rueda y desfija la pineada). Función real de venta, distinta
    // del botón de stage "Restaurar todas las ventanas"
    // (IpcCommand::RestoreAllWindows).
    IDC_VENTA_REVERT_ALL = 7008,
    // Captura y grabación (CapturaAltC.cfg)
    IDC_CAP_NOTIF = 7101,
    // 7102/7104 (IDC_CAP_HOTKEY / IDC_CAP_GRAB_HOTKEY) ya no son EDIT de
    // texto libre (Tanda E): son el STATIC con la etiqueta formateada del
    // atajo, como IDC_REC_HOTKEY. Las combinaciones se eligen con el cuadro
    // secuencial de DOS teclas (venta::capture_two_key_hotkey, ids de
    // PRUEBA 4 y 5) y se guardan en las claves HotkeyModifiers/
    // HotkeyVirtualKey y GrabHotkeyModifiers/GrabHotkeyVirtualKey.
    IDC_CAP_HOTKEY = 7102,
    IDC_CAP_NOTIF_GRAB = 7103,
    IDC_CAP_GRAB_HOTKEY = 7104,
    IDC_CAP_TIMER = 7105,
    IDC_CAP_TIMER_POS = 7106,
    IDC_CAP_FPS = 7107,
    IDC_CAP_CALIDAD = 7108,
    IDC_CAP_MAXMB = 7109,
    IDC_CAP_AUDIO = 7110,
    IDC_CAP_CARPETA_CAP = 7111,
    IDC_CAP_CARPETA_CAP_SEL = 7112,
    IDC_CAP_CARPETA_GRAB = 7113,
    IDC_CAP_CARPETA_GRAB_SEL = 7114,
    // Tanda E: botones "Cambiar..." / "Quitar" de las dos filas de atajos y
    // acciones de RUNTIME del módulo (sin clave en CapturaAltC.cfg) que
    // reenvían IPC al daemon (IpcCommand::CapturaToggleActive /
    // GrabacionToggle): los mismos caminos que los items retirados del menú
    // de bandeja ("Activar captura y grabación...", "Iniciar/Detener
    // grabación").
    IDC_CAP_HOTKEY_CHANGE = 7115,
    IDC_CAP_HOTKEY_CLEAR = 7116,
    IDC_CAP_GRAB_HOTKEY_CHANGE = 7117,
    IDC_CAP_GRAB_HOTKEY_CLEAR = 7118,
    IDC_CAP_TOGGLE = 7119,
    IDC_CAP_REC_TOGGLE = 7120,
    // Recientes (RECIENTES.txt)
    IDC_REC_MAXFILES = 7201,
    IDC_REC_SHOW_LOCATION = 7202,
    IDC_REC_BG = 7203,
    IDC_REC_REFRESH = 7204,
    IDC_REC_HOLD = 7205,
    // Tanda D, fila "Atajo para mostrar" (claves hotkey_modifiers /
    // hotkey_virtual_key de RECIENTES.txt) y botón de apertura inmediata:
    // STATIC con la etiqueta formateada ("Alt+R" / "(sin atajo)") más los
    // botones "Cambiar..." (cuadro secuencial de DOS teclas compartido con
    // captura) y "Quitar"; IDC_REC_SHOW_NOW emite IpcCommand::ShowRecientes.
    IDC_REC_HOTKEY = 7206,
    IDC_REC_HOTKEY_CHANGE = 7207,
    IDC_REC_HOTKEY_CLEAR = 7208,
    IDC_REC_SHOW_NOW = 7209
};

// Los steppers "−/+" reutilizan el id del edit asociado: botón − =
// kStepperMinusBase + edit_id y botón + = kStepperPlusBase + edit_id.
// Las bases deben caber en 16 bits: WM_COMMAND entrega el id del control en
// LOWORD(wParam) y una base >= 65536 lo trunca, de modo que ningún stepper
// respondía al clic. Bases lejos de los rangos normales (1001-9108) y entre
// sí (el mayor id de edit conocido es IDC_PAGE_SUBTITLE = 9108).
constexpr int kStepperMinusBase = 30000;
constexpr int kStepperPlusBase  = 40000;

// Temporizador de la animación Vice (GTA VI): repinta a ~30 fps las zonas
// vivas de la barra lateral (cartel con glitch, horizonte de neón) y los
// botones con halo respirante o barrido de brillo.  Solo actúa con el estilo
// Game; con Win11 el tick se descarta inmediatamente.
constexpr UINT_PTR kViceAnimTimer = 0x5356;
constexpr UINT kViceAnimIntervalMs = 33;

// Transición de las diapositivas de la pestaña Multitarea: WM_TIMER a ~60 fps
// durante ~220 ms con easing suave. Id distinto de kViceAnimTimer.
constexpr UINT_PTR kSlideAnimTimer = 0x5357;
constexpr UINT kSlideAnimIntervalMs = 16;
constexpr UINT kSlideAnimDurationMs = 220;

// GWLP_USERDATA del host que recorta las diapositivas de la pestaña
// Multitarea. Los validadores de página (paint_page, fill_card_backdrop)
// aceptan 1..7 para páginas reales; cualquier otro valor (p. ej. 100) pinta
// solo el fondo de página, sin tarjetas.
constexpr LONG_PTR kSlideHostUserData = 100;

constexpr LONG_PTR kTextSection = 100;
constexpr LONG_PTR kTextMuted = 101;
constexpr LONG_PTR kTextAccent = 102;
constexpr LONG_PTR kTextBrand = 103;

// Wordmark de la barra lateral. Petición del dueño: la cabecera izquierda
// dice solo "CONFIGURACION" (mayúsculas, sin tilde); se eliminaron el
// wordmark "STAGE", la tagline "CONTROL DE MINIATURAS", el eyebrow "AJUSTES"
// y el pie "VICE EDITION · v1.0".
constexpr wchar_t kSidebarWordmark[] = L"CONFIGURACION";
constexpr int kSidebarWordmarkLength = 13;
static_assert(
    kSidebarWordmarkLength ==
        sizeof(kSidebarWordmark) / sizeof(kSidebarWordmark[0]) - 1,
    "La longitud del wordmark debe coincidir con el literal");

// ---------------------------------------------------------------------------
// Retícula de diseño (píxeles base 96 DPI; todo se escala con config_dialog_px).
// Reorganización Tanda B: la primera pestaña es "Multitarea" con tres
// diapositivas deslizables (CARRUSEL / INMERSIVO / MULTITAREA DESACTIVADA)
// recortadas por un host propio; el selector de modo son las diapositivas
// mismas (no hay tarjetas ni toggles de modo). La diapositiva CARRUSEL usa
// dos columnas de kSlideW px para que quepan activación, rueda, zoom,
// miniaturas y Alt+Tab sin perder ninguna opción.
// ---------------------------------------------------------------------------
constexpr int kSidebarW = 200;
constexpr int kNavX = 16;
constexpr int kNavW = 168;
constexpr int kNavY = 100;
constexpr int kNavH = 38;
constexpr int kNavGap = 8;
constexpr int kHeaderX = 232;
constexpr int kTitleY = 22;
constexpr int kSubtitleY = 60;
constexpr int kPageX = 232;
constexpr int kPageY = 92;
constexpr int kPageW = 856;
constexpr int kPageH = 644;
constexpr int kCardHdrH = 28;        // zona de cabecera de la tarjeta
constexpr int kCardPadX = 18;        // margen interior lateral
constexpr int kCardPadBottom = 6;    // aire bajo la última fila de la tarjeta
constexpr int kRowH = 28;            // fila de ajuste estándar
constexpr int kSliderRowH = 38;      // fila con slider + valor
constexpr int kNoteRowH = 22;        // fila de nota/ayuda
// Fila compacta de las diapositivas: 24 px deja aire suficiente para los
// controles (combos/steppers 20-24 px) y permite encajar la fila del
// selector segmentado sin que la columna izquierda de la diapositiva
// CARRUSEL desborde kPageH (auditoría B: "Imagen alternativa" terminaba en
// 648 > 644).
constexpr int kRowS = 24;
// Fila del selector segmentado "Pasos por rueda": línea de chips (22 px)
// con la pista corta "miniaturas por paso" (16 px) debajo.
constexpr int kChipRowH = 42;
constexpr int kSlideW = 420;         // ancho de columna en la diapositiva CARRUSEL
constexpr int kSlideGapX = 16;       // aire entre las dos columnas
constexpr int kStyleCardW = 236;     // tarjeta del selector de estilo de UI
constexpr int kStyleCardH = 62;

// Niveles del selector segmentado "Pasos por rueda" → valor INI de
// [carousel] scroll_steps. Punto fijo: el nivel "1 miniatura por paso"
// (120) reproduce el comportamiento por defecto actual.
// Justificación basada en el daemon (src/daemon/AutoModeLayout.cpp,
// AutoModeController::scroll, líneas 179-182, que NO se modifica):
//     notches = wheel_delta / WHEEL_DELTA;
//     step    = scroll_steps / WHEEL_DELTA;   // WHEEL_DELTA == 120
//     advance = notches * step;
// → miniaturas por paso = scroll_steps / 120, de modo que el nivel N se
//   escribe como 120 × N: ½ = 60, 1 = 120, 1½ = 180, 2 = 240, 2½ = 300.
// Los valores viejos arbitrarios se redondean al nivel más cercano al
// cargar (config_dialog_step_level) y el clamp 1..10000 de Config.cpp:502
// y AutoModeController.cpp:493 sigue siendo compatible.
constexpr int kCarouselStepLevels[5] = {60, 120, 180, 240, 300};

// Índice de tarjeta dentro de kStageCards.
enum StageCardId {
    // Diapositiva A · CARRUSEL (columna izquierda + derecha).
    CARD_MT_ACT = 0,
    CARD_MT_NAV,
    CARD_MT_DENS,
    CARD_MT_ANIM,
    CARD_MT_IMG,
    CARD_MT_ZOOM,
    CARD_MT_FRAME,
    CARD_MT_CAPAS,
    CARD_MT_ALT,
    // Diapositiva B · INMERSIVO.
    CARD_IM_FONDO,
    CARD_IM_CAPAS,
    // Diapositiva C · MULTITAREA DESACTIVADA.
    CARD_OFF_SYS,
    CARD_OFF_HK,
    CARD_OFF_STYLE,
    CARD_OFF_ACCION,
    CARD_OFF_ABOUT,
    // Pestaña 02 · Programas ignorados.
    CARD_APPS_DISP,
    CARD_APPS_IGN,
    CARD_HIDE_FG,
    // Pestaña 03 · Venta · Gestos.
    CARD_VENTA_GESTOS,
    // Pestaña 04 · Captura y grabación.
    CARD_CAP_ATAJOS,
    CARD_CAP_GRAB,
    CARD_CAP_CARPETAS,
    CARD_CAP_ACCIONES,
    // Pestaña 05 · Archivos recientes (nav "05 · Archivos/Recientes").
    CARD_REC_CFG,
    CARD_COUNT
};

struct StageCardSpec {
    int x;
    int y;
    int w;
    const wchar_t* header;
    int row_count;
    const int* row_hs;
};

constexpr int kRowsMtAct[]   = {kRowS, kRowS, kRowS, kRowS, kRowS};
constexpr int kRowsMtNav[]   = {kRowS, kChipRowH, kRowS, kRowS};
constexpr int kRowsMtDens[]  = {kRowS, kRowS, kRowS, kRowS};
constexpr int kRowsMtAnim[]  = {kRowS, kRowS};
constexpr int kRowsMtImg[]   = {kNoteRowH, kRowS};
constexpr int kRowsMtZoom[]  = {kRowS, kRowS, kSliderRowH};
constexpr int kRowsMtFrame[] = {kRowS, kRowS, kRowS, kRowS};
constexpr int kRowsMtCapas[] = {kRowS, kRowS, kRowS};
constexpr int kRowsMtAlt[]   = {kNoteRowH, kRowS, kRowS, 44, kNoteRowH};
constexpr int kRowsImFondo[] = {kRowH, kRowH, kRowH, kRowH, kNoteRowH};
constexpr int kRowsImCapas[] = {kRowH, kRowH, kRowH, kRowH, kNoteRowH};
constexpr int kRowsOffSys[]    = {kRowH, kRowH};
constexpr int kRowsOffHk[]     = {kRowH, kRowH, kNoteRowH};
constexpr int kRowsOffStyle[]  = {kStyleCardH};
constexpr int kRowsOffAccion[] = {34};
// Tanda G · "Acerca de": tres líneas (nombre y versión, descripción breve de
// la suite y URL del repositorio). La tarjeta cierra en 506 px, muy dentro de
// kPageH=644 y sin solapes con la diapositiva siguiente (otra página).
constexpr int kRowsOffAbout[]  = {kNoteRowH, kNoteRowH, kNoteRowH};
constexpr int kRowsAppsDisp[]  = {kNoteRowH, 230, 34};
constexpr int kRowsAppsIgn[]   = {80, kNoteRowH};
constexpr int kRowsHideFg[]    = {kRowH};
constexpr int kRowsVenta[]     = {kRowH, kRowH, kRowH, kRowH, kRowH, kRowH, kRowH, 34};
constexpr int kRowsCapAtajos[] = {kRowH, kRowH};
constexpr int kRowsCapGrab[]   = {kRowH, kRowH, kRowH, kRowH, kRowH, kRowH, kRowH, kRowH};
constexpr int kRowsCapCarpetas[]= {kRowH, kRowH};
// Tanda E: tarjeta "Acciones" de la pestaña Captura y grabación (misma
// altura de fila que CARD_OFF_ACCION de la diapositiva MULTITAREA
// DESACTIVADA): los dos botones de RUNTIME del módulo captura cuyo estado
// no está persistido en CapturaAltC.cfg.
constexpr int kRowsCapAccion[] = {34};
// Tanda D: la tarjeta de Recientes añade la fila "Atajo para mostrar"
// (STATIC + "Cambiar..." + "Quitar") y la fila del botón "Mostrar ahora".
constexpr int kRowsRecCfg[]    = {kRowH, kRowH, kRowH, kRowH, kRowH, kRowH, kRowH};

constexpr StageCardSpec kStageCards[CARD_COUNT] = {
    // Diapositiva A · CARRUSEL — todo lo que afecta al modo clásico:
    // activación, rueda, densidad/animación de miniaturas e Alt+Tab a la
    // izquierda; zoom, marco, capas e imagen alternativa a la derecha.
    {0,   8, kSlideW, L"Activación", 5, kRowsMtAct},
    {0, 170, kSlideW, L"Navegación con la rueda", 4, kRowsMtNav},
    {0, 326, kSlideW, L"Densidad", 4, kRowsMtDens},
    {0, 464, kSlideW, L"Animación de entrada", 2, kRowsMtAnim},
    // Imagen alternativa: terminaba en 648 > kPageH=644 (auditoría B).
    // Con kRowS=24 la columna cierra en 634, dentro del área de página.
    {0, 554, kSlideW, L"Imagen alternativa", 2, kRowsMtImg},
    {kSlideW + kSlideGapX,   8, kSlideW, L"Zoom y tamaño", 3, kRowsMtZoom},
    {kSlideW + kSlideGapX, 140, kSlideW, L"Marco y borde", 4, kRowsMtFrame},
    {kSlideW + kSlideGapX, 286, kSlideW, L"Capas de información", 3, kRowsMtCapas},
    {kSlideW + kSlideGapX, 406, kSlideW, L"Alt+Tab y teclado", 5, kRowsMtAlt},
    // Diapositiva B · INMERSIVO — solo opciones inmersivas (el aspecto de
    // las tarjetas es el compartido de la diapositiva CARRUSEL).
    {0,   8, kPageW, L"Fondo", 5, kRowsImFondo},
    {0, 184, kPageW, L"Capas de información 3D", 5, kRowsImCapas},
    // Diapositiva C · MULTITAREA DESACTIVADA — globales sin ningún modo.
    {0,   8, kPageW, L"Sistema", 2, kRowsOffSys},
    {0, 106, kPageW, L"Atajos globales", 3, kRowsOffHk},
    {0, 226, kPageW, L"Estilo de esta ventana", 1, kRowsOffStyle},
    {0, 330, kPageW, L"Acciones", 1, kRowsOffAccion},
    {0, 406, kPageW, L"Acerca de", 3, kRowsOffAbout},
    // Pestaña 02 · Programas ignorados (antes "Ventanas").
    {0,   8, kPageW, L"Ventanas disponibles", 3, kRowsAppsDisp},
    {0, 336, kPageW, L"Aplicaciones ignoradas", 2, kRowsAppsIgn},
    {0, 480, kPageW, L"Comportamiento", 1, kRowsHideFg},
    // Pestaña 03 · Venta · Gestos. Tanda F: 8 filas — los 7 interruptores de
    // OLINGUAN.ini más la fila de acción (34 px, misma altura que
    // CARD_OFF_ACCION / CARD_CAP_ACCIONES) del botón "Deshacer transparencia
    // y fijado de ventanas" (venta RevertAll, vía IPC). La tarjeta cierra en
    // 8 + 28 de cabecera + 7×28 + 34 + 6 de aire = 272 px, dentro de
    // kPageH=644, sin solapes (única tarjeta de la página).
    {0, 8, kPageW, L"Gestos del ratón", 8, kRowsVenta},
    // Pestaña 04 · Captura y grabación. Tanda E: las filas de atajos usan
    // el mismo patrón que la fila "Atajo para mostrar" de Recientes (STATIC
    // + "Cambiar..." + "Quitar") y se añade la tarjeta "Acciones" con los
    // dos botones de runtime del módulo. La pestaña cierra en 540 px (última
    // tarjeta 472 + 28 de cabecera + 34 de fila + 6 de aire), dentro de
    // kPageH=644, sin solapes entre tarjetas.
    {0,   8, kPageW, L"Atajos de captura", 2, kRowsCapAtajos},
    {0, 110, kPageW, L"Grabación", 8, kRowsCapGrab},
    {0, 370, kPageW, L"Carpetas", 2, kRowsCapCarpetas},
    {0, 472, kPageW, L"Acciones", 1, kRowsCapAccion},
    // Pestaña 05 · Archivos recientes (nav "05 · Archivos/Recientes").
    // 7 filas: 28 px de cabecera + 7×28 + 6 de aire = 230; con y=8 la
    // tarjeta cierra en 238, muy dentro de kPageH=644.
    {0, 8, kPageW, L"Recientes", 7, kRowsRecCfg},
};

// Rango [primera, cantidad] de tarjetas por índice de página:
// 0..2 = diapositivas Multitarea (CARRUSEL / INMERSIVO / DESACTIVADA),
// 3 = Programas ignorados, 4 = Venta · Gestos,
// 5 = Captura y grabación, 6 = Recientes.
constexpr struct { int first; int count; } kPageCards[7] = {
    {CARD_MT_ACT, 9}, {CARD_IM_FONDO, 2}, {CARD_OFF_SYS, 5},
    {CARD_APPS_DISP, 3}, {CARD_VENTA_GESTOS, 1}, {CARD_CAP_ATAJOS, 4},
    {CARD_REC_CFG, 1},
};
static_assert(
    sizeof(kPageCards) / sizeof(kPageCards[0]) == 7,
    "La pestaña Multitarea (3 diapositivas) mas 4 pestanas hacen 7 paginas");

[[nodiscard]] int config_dialog_px(int value);
[[nodiscard]] bool config_dialog_dark_palette();
[[nodiscard]] UiStyle config_dialog_ui_style();
void config_dialog_set_ui_style(UiStyle style);
[[nodiscard]] bool config_dialog_has_spin_spec(int edit_id);
[[nodiscard]] std::wstring
config_dialog_lower_exe(std::wstring value) noexcept;
[[nodiscard]] RECT config_dialog_work_area_for_rect(const RECT* hint);
[[nodiscard]] SIZE config_dialog_window_size(UINT layout_dpi, UINT window_dpi);
[[nodiscard]] UINT config_dialog_fitting_layout_dpi(
    UINT window_dpi, const RECT& work);
void config_dialog_set_page_palette(
    COLORREF background,
    COLORREF card,
    COLORREF border,
    COLORREF text,
    COLORREF muted,
    COLORREF accent,
    bool dark,
    UINT dpi);
void config_dialog_set_page_fonts(HFONT section);
void config_dialog_release_page_brush();
void config_dialog_rescale_child_tree(
    HWND parent, UINT old_dpi, UINT new_dpi);
[[nodiscard]] HBRUSH config_dialog_card_brush();
[[nodiscard]] COLORREF config_dialog_edit_color();
[[nodiscard]] HBRUSH config_dialog_edit_brush();
// Relleno del fondo de una tarjeta bajo un control hijo: sólido con
// config_dialog_card_brush en Win11 y continuación exacta del degradado Vice
// en UiStyle::Game (misma rutina que usan steppers, toggles y chips).
void config_dialog_fill_card_backdrop(
    HDC dc, HWND control, const RECT& rect);
// Color del degradado Vice en el centro del control (para los STATIC, que
// solo admiten un brush sólido): evita el rectángulo plano del tono inferior
// de la tarjeta sobre el degradado. Devuelve false en Win11 o si el control
// no cuelga de una tarjeta.
[[nodiscard]] bool config_dialog_vice_card_color(
    HWND control, COLORREF* color);
// ¿El texto de un edit numérico (spec de Page.cpp) es válido? Acepta coma
// decimal y rechaza vacío, texto no numérico, separadores repetidos y valores
// fuera del rango del spec (lo/hi) para no recortarlos en silencio.
[[nodiscard]] bool config_dialog_numeric_text_valid(
    int edit_id, const std::wstring& text);
// Aplica ±1 paso del spec numérico al edit indicado (steppers dibujados).
void config_dialog_nudge_value(HWND edit, int edit_id, double direction);
// Nivel (0..4) del selector segmentado más cercano a un valor dado de
// [carousel] scroll_steps: snap de valores viejos arbitrarios al nivel
// más próximo de kCarouselStepLevels.
[[nodiscard]] int config_dialog_step_level(int scroll_steps);
// Seguimiento de hover de los chips del selector segmentado (los BUTTON
// owner-draw no exponen hover en DRAWITEMSTRUCT) y consulta para la rama
// de dibujo: estados normal/hover/seleccionado.
[[nodiscard]] bool config_dialog_install_chip_hover(HWND chip);
[[nodiscard]] bool config_dialog_chip_hovered(HWND control);
// Registra la clase del slider propio.
[[nodiscard]] bool config_dialog_register_slider(HINSTANCE instance);
// Suprime el borrado de fondo del BUTTON owner-draw de un stepper: el brush
// sólido de WM_CTLCOLORBTN dejaba un cuadrado visible alrededor del glifo
// "−/+" sobre la tarjeta Vice en degradado. El único pintor del rect pasa a
// ser la rama is_stepper de draw_control, que rellena el rect completo con
// el fondo de la tarjeta (fill_card_backdrop, ConfigDialogDrawing.cpp).
[[nodiscard]] bool config_dialog_install_stepper_erase(HWND button);
LRESULT CALLBACK config_dialog_slider_proc(
    HWND window, UINT message, WPARAM wparam, LPARAM lparam);
LRESULT CALLBACK config_dialog_page_proc(
    HWND window, UINT message, WPARAM wparam, LPARAM lparam);

}
