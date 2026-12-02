#include "ConfigDialog.h"
#include "ConfigDialogInternal.h"

#include <climits>
#include <commctrl.h>
#include <initializer_list>
#include <uxtheme.h>

namespace stage {
namespace {

int px(int value) { return config_dialog_px(value); }

bool set_window_value(HWND window, int index, LONG_PTR value) {
    if (!window) return false;
    SetLastError(ERROR_SUCCESS);
    const LONG_PTR previous = SetWindowLongPtrW(window, index, value);
    return previous != 0 || GetLastError() == ERROR_SUCCESS;
}

void discard_control(HWND control) {
    if (control) DestroyWindow(control);
}

HWND make_btn(
    HWND parent, int id, const wchar_t* text, int x, int y, int w, int h) {
    return CreateWindowExW(
        0, L"BUTTON", text,
        WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_TABSTOP |
            BS_OWNERDRAW,
        px(x), px(y), px(w), px(h), parent,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
        nullptr, nullptr);
}

HWND make_chk(
    HWND parent, int id, const wchar_t* text, int x, int y, int w, int h) {
    HWND control = make_btn(parent, id, text, x, y, w, h);
    if (control && !set_window_value(control, GWLP_USERDATA, 1)) {
        discard_control(control);
        return nullptr;
    }
    return control;
}

HWND make_lbl(
    HWND parent, const wchar_t* text, int x, int y, int w, int h) {
    return CreateWindowExW(
        0, L"STATIC", text,
        WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | SS_LEFT,
        px(x), px(y), px(w), px(h), parent, nullptr, nullptr, nullptr);
}

HWND make_note(
    HWND parent, const wchar_t* text, int x, int y, int w, int h,
    LONG_PTR role = kTextMuted) {
    HWND control = make_lbl(parent, text, x, y, w, h);
    if (control && !set_window_value(control, GWLP_USERDATA, role)) {
        discard_control(control);
        return nullptr;
    }
    return control;
}

HWND make_ed(HWND parent, int id, int x, int y, int w, int h, bool center) {
    HWND control = CreateWindowExW(
        0, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL |
            (center ? ES_CENTER : 0),
        px(x), px(y), px(w), px(h), parent,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
        nullptr, nullptr);
    if (control) {
        SendMessageW(control, EM_SETLIMITTEXT, 63, 0);
        SetWindowTheme(
            control,
            config_dialog_dark_palette() ? L"DarkMode_CFD" : L"Explorer",
            nullptr);
    }
    return control;
}

HWND make_combo(HWND parent, int id, int x, int y, int w, int dropdown_h) {
    HWND control = CreateWindowExW(
        0, L"COMBOBOX", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
        px(x), px(y), px(w), px(dropdown_h), parent,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
        nullptr, nullptr);
    if (control) {
        // El desplegable puede ser más ancho que el control cerrado.
        SendMessageW(
            control, CB_SETDROPPEDWIDTH,
            static_cast<WPARAM>(px(w + 130)), 0);
        SetWindowTheme(
            control,
            config_dialog_dark_palette() ? L"DarkMode_CFD" : L"Explorer",
            nullptr);
    }
    return control;
}

HWND make_slider(
    HWND parent, int id, int x, int y, int w, int h) {
    return CreateWindowExW(
        0, L"StageSlider", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS,
        px(x), px(y), px(w), px(h), parent,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
        nullptr, nullptr);
}

bool combo_add_all(
    HWND combo, std::initializer_list<const wchar_t*> entries) {
    if (!combo) return false;
    for (const wchar_t* text : entries) {
        if (!text) return false;
        // CB_ADDSTRING puede fallar con CB_ERR (-1) o CB_ERRSPACE (-2):
        // cualquier indice negativo es fallo (CB_ERRSPACE se trataba como
        // exito y dejaba el combo incompleto).
        if (SendMessageW(
                combo, CB_ADDSTRING, 0,
                reinterpret_cast<LPARAM>(text)) < 0) {
            return false;
        }
    }
    return true;
}

bool register_page_class(HINSTANCE instance) {
    if (!instance) return false;
    WNDCLASSW wc{};
    // CS_HREDRAW|CS_VREDRAW: al reescalar por cambio de DPI la pagina se
    // invalida entera y no quedan pixeles viejos del tamano anterior.
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = config_dialog_page_proc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = L"StageConfigPage";
    if (RegisterClassW(&wc)) return true;
    if (GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    WNDCLASSW existing{};
    return GetClassInfoW(instance, wc.lpszClassName, &existing) &&
           existing.lpfnWndProc == config_dialog_page_proc;
}

bool require_combo(HWND combo, std::initializer_list<const wchar_t*> entries) {
    return combo && combo_add_all(combo, entries);
}

// ---------------------------------------------------------------------------
// Constructores de fila de ajuste: etiqueta a la izquierda, control a la
// derecha, dentro de la tarjeta y fila indicadas.
// ---------------------------------------------------------------------------

int row_top(const StageCardSpec& card, int row) {
    int y = card.y + kCardHdrH;
    for (int i = 0; i < row; ++i) y += card.row_hs[i];
    return y;
}

int row_height(const StageCardSpec& card, int row) {
    return card.row_hs[row];
}

int card_right(const StageCardSpec& card) {
    return card.x + card.w - kCardPadX;
}

HWND row_label(
    HWND page, const wchar_t* text, const StageCardSpec& card, int row,
    int label_w) {
    const int y = row_top(card, row);
    const int h = row_height(card, row);
    return make_lbl(
        page, text, card.x + kCardPadX, y + (h - 16) / 2, label_w, 16);
}

HWND row_combo(
    HWND page, int id, const StageCardSpec& card, int row, int w) {
    const int y = row_top(card, row);
    const int h = row_height(card, row);
    return make_combo(
        page, id, card_right(card) - w, y + (h - 24) / 2, w, 220);
}

// Stepper compacto [−][valor][+]: controles de 20 px para que el texto
// llene el recuadro; los botones circulares reutilizan el id del edit.
HWND row_stepper(HWND page, int edit_id, const StageCardSpec& card, int row) {
    constexpr int kKnob = 20;
    constexpr int kGap = 2;
    constexpr int kEditW = 64;
    const int total = kKnob + kGap + kEditW + kGap + kKnob;
    const int y = row_top(card, row);
    const int h = row_height(card, row);
    const int control_y = y + (h - kKnob) / 2;
    const int minus_x = card_right(card) - total;
    HWND minus = make_btn(
        page, kStepperMinusBase + edit_id, L"\x2212",
        minus_x, control_y, kKnob, kKnob);
    HWND edit = make_ed(
        page, edit_id, minus_x + kKnob + kGap, control_y, kEditW, kKnob,
        true);
    HWND plus = make_btn(
        page, kStepperPlusBase + edit_id, L"+",
        minus_x + kKnob + kGap + kEditW + kGap, control_y, kKnob, kKnob);
    if (!minus || !edit || !plus) {
        discard_control(minus);
        discard_control(edit);
        discard_control(plus);
        return nullptr;
    }
    // El borrado del BUTTON owner-draw (WM_CTLCOLORBTN con brush sólido)
    // dejaba un cuadrado visible alrededor del glifo "−/+" al pulsar, sobre
    // la tarjeta Vice en degradado: los steppers se saltan su WM_ERASEBKGND
    // y la rama is_stepper de draw_control pinta el fondo de la tarjeta
    // dentro del WM_DRAWITEM. Si la instalación falla no es fatal: el
    // relleno del WM_DRAWITEM sigue cubriendo el rect completo.
    (void)config_dialog_install_stepper_erase(minus);
    (void)config_dialog_install_stepper_erase(plus);
    return edit;
}

// Interruptor de píldora sin texto (la etiqueta es un static de la fila).
// x_off lo desplaza desde el borde derecho (p. ej. para dejar sitio al combo).
HWND row_switch(
    HWND page, int id, const StageCardSpec& card, int row, int w,
    int x_off = 0) {
    const int y = row_top(card, row);
    const int h = row_height(card, row);
    return make_chk(
        page, id, L"", card_right(card) - w - x_off, y + (h - 24) / 2, w, 24);
}

// Interruptor con texto propio que ocupa la fila (etiqueta + píldora).
HWND row_switch_full(
    HWND page, int id, const wchar_t* text, const StageCardSpec& card,
    int row, int w) {
    const int y = row_top(card, row);
    const int h = row_height(card, row);
    return make_chk(page, id, text, card.x + kCardPadX, y, w, h);
}

HWND row_slider(
    HWND page, int id, int value_id, const StageCardSpec& card, int row,
    int slider_w, int value_w) {
    const int y = row_top(card, row);
    const int h = row_height(card, row);
    const int control_y = y + (h - 24) / 2;
    HWND value = make_note(
        page, L"", card_right(card) - value_w, y + (h - 16) / 2,
        value_w, 16, kTextAccent);
    if (value && !set_window_value(value, GWLP_ID, value_id)) {
        discard_control(value);
        value = nullptr;
    }
    HWND slider = make_slider(
        page, id, card_right(card) - value_w - 8 - slider_w,
        control_y, slider_w, 24);
    if (slider) {
        // Sin rango explícito el slider propio queda en 0-100 y el guardado
        // corrompe [thumb]/size (auditoría R5.238). Ambos sliders creados
        // aquí controlan el tamaño de miniatura.
        SendMessageW(
            slider, TBM_SETRANGE, TRUE,
            MAKELPARAM(kThumbnailSizeMin, kThumbnailSizeMax));
    }
    if (!slider || !value) {
        discard_control(slider);
        discard_control(value);
        return nullptr;
    }
    return slider;
}

HWND row_note(
    HWND page, const wchar_t* text, const StageCardSpec& card, int row,
    int w, LONG_PTR role = kTextMuted, int x_off = 0) {
    const int y = row_top(card, row);
    const int h = row_height(card, row);
    return make_note(
        page, text, card.x + kCardPadX + x_off, y + (h - 16) / 2, w, 16,
        role);
}

constexpr StageCardSpec spec(StageCardId id) {
    return kStageCards[id];
}

}  // namespace

bool ConfigDialog::build_controls() {
    if (!inst_ || !dlg_ || !register_page_class(inst_) ||
        !config_dialog_register_slider(inst_)) {
        return false;
    }
    const auto d = [](int value) { return px(value); };

    // Host recortador de la pestaña Multitarea: sus tres hijas son las
    // diapositivas deslizables (CARRUSEL / INMERSIVO / MULTITAREA
    // DESACTIVADA). WS_CLIPCHILDREN del host limita el dibujo de las
    // diapositivas a kPageW×kPageH durante la transición para que no
    // asomen sobre la barra lateral ni el pie del diálogo.
    HWND slide_host = CreateWindowExW(
        WS_EX_CONTROLPARENT, L"StageConfigPage", L"",
        WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
        d(kPageX), d(kPageY), d(kPageW), d(kPageH), dlg_, nullptr,
        inst_, nullptr);
    if (!slide_host ||
        !set_window_value(slide_host, GWLP_USERDATA, kSlideHostUserData)) {
        return false;
    }
    for (int i = 0; i < 7; ++i) {
        const bool slide = i <= 2;
        pages_[i] = CreateWindowExW(
            WS_EX_CONTROLPARENT, L"StageConfigPage", L"",
            WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
            slide ? 0 : d(kPageX),
            slide ? 0 : d(kPageY),
            d(kPageW), d(kPageH),
            slide ? slide_host : dlg_, nullptr, inst_, nullptr);
        if (!pages_[i] || !set_window_value(pages_[i], GWLP_USERDATA, i + 1)) {
            return false;
        }
    }
    HWND slide_car = pages_[0];
    HWND slide_imm = pages_[1];
    HWND slide_off = pages_[2];
    HWND apps = pages_[3];
    HWND venta = pages_[4];
    HWND captura = pages_[5];
    HWND recientes = pages_[6];

    // Cabecera de página (título + subtítulo) sobre el fondo del diálogo.
    HWND title = make_lbl(
        dlg_, L"CARRUSEL", kHeaderX, kTitleY, 500, 34);
    if (!title || !set_window_value(title, GWLP_ID, IDC_PAGE_TITLE)) {
        return false;
    }
    HWND subtitle = make_note(
        dlg_, L"", kHeaderX, kSubtitleY, 640, 18);
    if (!subtitle || !set_window_value(subtitle, GWLP_ID, IDC_PAGE_SUBTITLE)) {
        return false;
    }

    // Flechas del sector superior de la pestaña Multitarea: botones
    // owner-draw circulares con chevron, junto al borde derecho del área de
    // página. La visibilidad por diapositiva la fija set_page_header.
    if (!make_btn(
            dlg_, IDC_MT_PREV, L"",
            kPageX + kPageW - 2 * 40 - 8, 18, 40, 40)) {
        return false;
    }
    if (!make_btn(
            dlg_, IDC_MT_NEXT, L"",
            kPageX + kPageW - 40, 18, 40, 40)) {
        return false;
    }

    // Navegación lateral: número + sección, fila seleccionada tipo pastilla.
    // 5 entradas: la 01 agrupa las tres diapositivas Multitarea. Las
    // entradas con '\n' se dibujan en DOS líneas (draw_navigation,
    // ConfigDialogDrawing.cpp): la 04 porque el dueño la pidió en dos líneas
    // ("no se ve completa"), la 02 porque su etiqueta en una sola línea
    // (~123-126 px con ui_font) desbordaba los ~114 px del botón y quedaba
    // recortada con elipsis en ambos estilos, y la 05 por petición del dueño
    // (Tanda D): "ARCHIVOS" arriba y "RECIENTES" abajo. El corte equilibra
    // ambas líneas ("Captura y" / "grabación", "Programas" / "ignorados").
    struct NavEntry { int id; const wchar_t* text; };
    const NavEntry nav_entries[] = {
        {IDC_NAV_HOME,      L"01\tMultitarea"},
        {IDC_NAV_PROC,      L"02\tProgramas\nignorados"},
        {IDC_NAV_VENTA,     L"03\tGestos"},
        {IDC_NAV_CAPTURA,   L"04\tCaptura y\ngrabación"},
        {IDC_NAV_RECIENTES, L"05\tArchivos\nRecientes"},
    };
    for (int i = 0; i < 5; ++i) {
        navigation_[i] = make_btn(
            dlg_, nav_entries[i].id, nav_entries[i].text,
            kNavX, kNavY + i * (kNavH + kNavGap), kNavW, kNavH);
        if (!navigation_[i]) return false;
    }

    // Pie de diálogo: acciones alineadas a la derecha sin divisor.
    make_btn(dlg_, IDC_CANCEL, L"Cancelar", 784, 752, 88, 36);
    make_btn(dlg_, IDC_APPLY, L"Aplicar", 880, 752, 96, 36);
    make_btn(dlg_, IDC_OK, L"Guardar", 984, 752, 104, 36);

    // ------------------------------------------------------------------
    // Diapositiva A · CARRUSEL (por defecto) — TODAS las opciones con
    // efecto sobre el carrusel clásico, en dos columnas de kSlideW px:
    // activación, rueda, miniaturas y Alt+Tab a la izquierda; zoom, marco,
    // capas e imagen alternativa a la derecha. El modo se selecciona con
    // las diapositivas mismas: aquí no hay tarjetas ni toggles de modo.
    // ------------------------------------------------------------------
    {
        const StageCardSpec c = spec(CARD_MT_ACT);
        row_label(slide_car, L"Método", c, 0, 120);
        if (!require_combo(
                row_combo(slide_car, IDC_ACT_METHOD, c, 0, 200),
                {L"Doble clic de rueda", L"Zona en el borde", L"Presión sostenida del botón central"})) return false;
        row_label(slide_car, L"Borde de pantalla", c, 1, 140);
        if (!require_combo(
                row_combo(slide_car, IDC_CAR_EDGE, c, 1, 200),
                {L"Izquierdo", L"Derecho", L"Superior", L"Inferior"})) {
            return false;
        }
        row_label(slide_car, L"Profundidad", c, 2, 120);
        if (!row_stepper(slide_car, IDC_ACT_DEPTH, c, 2)) return false;
        row_label(slide_car, L"Retardo (ms)", c, 3, 120);
        if (!row_stepper(slide_car, IDC_ACT_DELAY, c, 3)) return false;
        row_label(slide_car, L"Segundos de presión", c, 4, 150);
        if (!row_stepper(slide_car, IDC_ACT_HOLD_SECS, c, 4)) return false;
    }
    {
        const StageCardSpec c = spec(CARD_MT_NAV);
        row_label(slide_car, L"Suavidad", c, 0, 120);
        if (!row_stepper(slide_car, IDC_CAR_SMOOTH, c, 0)) return false;
        // Selector segmentado de 5 NIVELES para "Pasos por rueda": sustituye
        // al stepper IDC_CAR_STEPS con la misma función (fija [carousel]
        // scroll_steps = 120 × nivel, ver kCarouselStepLevels). Chips
        // owner-draw en la columna derecha —la de combos y steppers— y UNA
        // pista corta debajo; el nivel activo se resalta con el acento.
        constexpr int kChipCount = 5;
        constexpr int kChipW = 44;
        constexpr int kChipGap = 4;
        constexpr int kChipH = 22;
        const int chips_row_y = row_top(c, 1);
        const int chips_total =
            kChipCount * kChipW + (kChipCount - 1) * kChipGap;
        const int chips_x = card_right(c) - chips_total;
        make_lbl(
            slide_car, L"Pasos por rueda",
            c.x + kCardPadX, chips_row_y + (kChipH - 16) / 2, 140, 16);
        static const wchar_t* const kStepChipLabels[kChipCount] = {
            L"\x00BD", L"1", L"1\x00BD", L"2", L"2\x00BD" };
        for (int i = 0; i < kChipCount; ++i) {
            HWND chip = make_btn(
                slide_car, IDC_CAR_STEP_L0 + i, kStepChipLabels[i],
                chips_x + i * (kChipW + kChipGap),
                chips_row_y + 1, kChipW, kChipH);
            if (!chip) return false;
            // Hover no es vital: si el subclass falla, el chip solo pierde
            // el estado de hover (mismo criterio que el borrado de steppers).
            (void)config_dialog_install_chip_hover(chip);
        }
        HWND steps_hint = make_note(
            slide_car, L"miniaturas por paso",
            chips_x, chips_row_y + kChipH + 3, chips_total, 16, kTextMuted);
        if (!steps_hint ||
            !set_window_value(steps_hint, GWLP_ID, IDC_CAR_STEP_HINT)) {
            return false;
        }
        row_label(slide_car, L"Zona de rueda", c, 2, 130);
        if (!row_stepper(slide_car, IDC_CAR_WHEELZONE, c, 2)) return false;
        row_label(slide_car, L"Animación de desplazamiento", c, 3, 150);
        if (!require_combo(
                row_combo(slide_car, IDC_TH_SCROLL_STYLE, c, 3, 190),
                {L"Directo", L"Suave", L"Cinematográfico"})) return false;
    }
    {
        const StageCardSpec c = spec(CARD_MT_DENS);
        row_label(slide_car, L"Espaciado", c, 0, 120);
        if (!row_stepper(slide_car, IDC_TH_SP, c, 0)) return false;
        row_label(slide_car, L"Margen exterior", c, 1, 140);
        if (!row_stepper(slide_car, IDC_TH_MG, c, 1)) return false;
        row_label(slide_car, L"Resolución de captura", c, 2, 170);
        if (!require_combo(
                row_combo(slide_car, IDC_TH_QUALITY, c, 2, 200),
                {L"Nativa - 100%", L"Equilibrada - 75%",
                 L"Rendimiento - 50%"})) return false;
        if (!row_switch_full(
                slide_car, IDC_TH_PRELOAD,
                L"Precargar miniaturas al ocultar",
                c, 3, kSlideW - kCardPadX * 2)) return false;
    }
    {
        const StageCardSpec c = spec(CARD_MT_ANIM);
        row_label(slide_car, L"Animación de entrada", c, 0, 170);
        if (!row_switch(slide_car, IDC_TH_ANIM, c, 0, 60)) return false;
        row_label(slide_car, L"Estilo de entrada", c, 1, 150);
        if (!require_combo(
                row_combo(slide_car, IDC_TH_ENTRY_STYLE, c, 1, 190),
                {L"Deslizar", L"Escalar", L"Deslizar + escalar"})) {
            return false;
        }
    }
    {
        const StageCardSpec c = spec(CARD_MT_IMG);
        HWND path = row_note(slide_car, L"", c, 0, 384);
        if (!path ||
            !set_window_value(path, GWLP_ID, IDC_TH_FALLBACK_PATH)) {
            return false;
        }
        if (!make_btn(
                slide_car, IDC_TH_FALLBACK_SELECT, L"Elegir imagen",
                c.x + kCardPadX, row_top(c, 1), 130, 24)) return false;
        if (!make_btn(
                slide_car, IDC_TH_FALLBACK_CLEAR, L"Usar icono",
                c.x + kCardPadX + 138, row_top(c, 1), 130, 24)) {
            return false;
        }
    }
    {
        const StageCardSpec c = spec(CARD_MT_ZOOM);
        row_label(slide_car, L"Visualización", c, 0, 120);
        if (!require_combo(
                row_combo(slide_car, IDC_CAR_ZOOM_MODE, c, 0, 220),
                {L"Sin zoom", L"Zoom solo en la miniatura centrada",
                 L"Zoom esférico en toda la pila"})) return false;
        row_label(slide_car, L"Factor de zoom", c, 1, 130);
        if (!row_stepper(slide_car, IDC_CAR_ZOOMF, c, 1)) return false;
        row_label(slide_car, L"Tamaño base", c, 2, 130);
        if (!row_slider(
                slide_car, IDC_TH_SIZE, IDC_TH_SIZE_VALUE, c, 2,
                170, 56)) return false;
    }
    {
        const StageCardSpec c = spec(CARD_MT_FRAME);
        row_label(slide_car, L"Mostrar marco", c, 0, 140);
        if (!row_switch(slide_car, IDC_TH_FRAME, c, 0, 60)) return false;
        row_label(slide_car, L"Estilo de marco", c, 1, 140);
        if (!require_combo(
                row_combo(slide_car, IDC_TH_FRAME_STYLE, c, 1, 200),
                {L"Minimal", L"Esquinas", L"Studio"})) return false;
        row_label(slide_car, L"Borde de enfoque", c, 2, 150);
        if (!row_switch(slide_car, IDC_TH_BORDER, c, 2, 60)) return false;
        row_label(slide_car, L"Grosor del borde", c, 3, 150);
        if (!row_stepper(slide_car, IDC_TH_BTHICK, c, 3)) return false;
    }
    {
        const StageCardSpec c = spec(CARD_MT_CAPAS);
        constexpr int kLayerComboW = 190;
        row_label(slide_car, L"Nombre", c, 0, 120);
        if (!row_switch(slide_car, IDC_TH_NAME, c, 0, 48, kLayerComboW + 8))
            return false;
        row_label(slide_car, L"Botón cerrar", c, 1, 120);
        if (!row_switch(slide_car, IDC_TH_CLOSE, c, 1, 48, kLayerComboW + 8))
            return false;
        row_label(slide_car, L"Memoria RAM", c, 2, 120);
        if (!row_switch(slide_car, IDC_TH_RAM, c, 2, 48, kLayerComboW + 8))
            return false;
        if (!require_combo(
                row_combo(slide_car, IDC_TH_NAME_POS, c, 0, kLayerComboW),
                {L"Dentro (barra inferior)", L"Fuera - Izquierda",
                 L"Fuera - Derecha", L"Fuera - Arriba", L"Fuera - Abajo"})) {
            return false;
        }
        if (!require_combo(
                row_combo(slide_car, IDC_TH_CLOSE_POS, c, 1, kLayerComboW),
                {L"Dentro (esquina sup. der.)", L"Fuera - Izquierda",
                 L"Fuera - Derecha", L"Fuera - Arriba", L"Fuera - Abajo"})) {
            return false;
        }
        if (!require_combo(
                row_combo(slide_car, IDC_TH_RAM_POS, c, 2, kLayerComboW),
                {L"Dentro (esquina inf. izq.)", L"Fuera - Izquierda",
                 L"Fuera - Derecha", L"Fuera - Arriba", L"Fuera - Abajo"})) {
            return false;
        }
    }
    {
        // Alt+Tab ([alttab]): reemplazo del selector nativo disponible en el
        // modo clásico (en el inmersivo el daemon lo fuerza activado). La
        // secuencia de uso de la antigua pestaña Atajos se conserva como
        // nota multilínea dentro de esta tarjeta.
        const StageCardSpec c = spec(CARD_MT_ALT);
        row_note(
            slide_car,
            L"Usa el carrusel como selector de ventanas del teclado.",
            c, 0, 384);
        if (!row_switch_full(
                slide_car, IDC_ALT_EN,
                L"Reemplazar el selector nativo de Windows",
                c, 1, kSlideW - kCardPadX * 2)) return false;
        if (!row_switch_full(
                slide_car, IDC_ALT_HOLD,
                L"Mantener Alt y avanzar con cada pulsación de Tab",
                c, 2, kSlideW - kCardPadX * 2)) return false;
        HWND steps = make_note(
            slide_car,
            L"Mantén Alt para abrir el carrusel. Pulsa Tab para mover el "
            L"foco entre ventanas. Suelta Alt para activar la selección.",
            c.x + kCardPadX, row_top(c, 3), 384, 44, kTextMuted);
        if (!steps) return false;
        row_note(
            slide_car,
            L"Si desactivas esta función, Windows conserva su selector "
            L"original.",
            c, 4, 384);
    }

    // ------------------------------------------------------------------
    // Diapositiva B · INMERSIVO — solo opciones con efecto sobre el modo
    // inmersivo. Los duplicados de miniaturas (tamaño, calidad y toggles
    // de capas IDC_IMM_*) se eliminaron: ambas modalidades leen el mismo
    // ThumbnailCfg compartido y el aspecto de las tarjetas se configura una
    // sola vez en la diapositiva CARRUSEL.
    // ------------------------------------------------------------------
    {
        const StageCardSpec c = spec(CARD_IM_FONDO);
        if (!row_switch_full(
                slide_imm, IDC_IMM_REFLECT, L"Efecto de reflejo",
                c, 0, kPageW - kCardPadX * 2)) return false;
        row_label(slide_imm, L"Opacidad (0.0 - 1.0)", c, 1, 160);
        if (!row_stepper(slide_imm, IDC_IMM_BG_OPACITY, c, 1)) {
            return false;
        }
        row_label(slide_imm, L"Color de fondo", c, 2, 120);
        HWND color_value = row_note(
            slide_imm, L"", c, 2, 200, kTextAccent);
        if (!color_value ||
            !set_window_value(
                color_value, GWLP_ID, IDC_IMM_BG_COLOR_VALUE)) {
            return false;
        }
        MoveWindow(
            color_value,
            d(card_right(c) - 118 - 8 - 64), d(row_top(c, 2) + 6),
            d(64), d(16), TRUE);
        if (!make_btn(
                slide_imm, IDC_IMM_BG_COLOR, L"Elegir color",
                card_right(c) - 118, row_top(c, 2) + 2, 118, 24)) {
            return false;
        }
        row_label(slide_imm, L"Imagen de fondo", c, 3, 120);
        if (!make_btn(
                slide_imm, IDC_IMM_BG_IMAGE_SELECT, L"Elegir imagen",
                card_right(c) - 118, row_top(c, 3) + 2, 118, 24)) {
            return false;
        }
        if (!make_btn(
                slide_imm, IDC_IMM_BG_IMAGE_CLEAR, L"Quitar",
                card_right(c) - 118 - 8 - 80, row_top(c, 3) + 2, 80, 24)) {
            return false;
        }
        HWND path = row_note(slide_imm, L"", c, 4, 384);
        if (!path ||
            !set_window_value(path, GWLP_ID, IDC_IMM_BG_IMAGE_PATH)) {
            return false;
        }
    }
    // En el modo inmersivo la posición de las capas es fija (X arriba,
    // nombre bajo la figura, RAM bajo el nombre) y el nombre/cerrar/RAM se
    // comparten con el carrusel: aquí solo quedan las capas propias del
    // modo (immersive.*), cada una como interruptor on/off.
    {
        const StageCardSpec c = spec(CARD_IM_CAPAS);
        const struct { int check; const wchar_t* label; } layers[] = {
            {IDC_IMM_BORDER, L"Borde de enfoque"},
            {IDC_IMM_FLOAT_LABELS, L"Etiqueta flotante"},
            {IDC_IMM_SETTLE_LAYERS, L"Capas al detenerse"},
            {IDC_IMM_OVERLAY_FADE, L"Fundido de capas"},
        };
        for (int i = 0; i < 4; ++i) {
            row_label(slide_imm, layers[i].label, c, i, 190);
            if (!row_switch(slide_imm, layers[i].check, c, i, 48)) {
                return false;
            }
        }
        row_note(
            slide_imm,
            L"El aspecto de las tarjetas (tamaño, marco, capas) se comparte "
            L"con el carrusel: configúralo en la diapositiva CARRUSEL.",
            c, 4, 700);
    }

    // ------------------------------------------------------------------
    // Diapositiva C · MULTITAREA DESACTIVADA — ajustes globales que aplican
    // cuando NINGUNO de los dos modos está activo: sistema (inicio con
    // Windows y bandeja), atajos globales, estilo de esta ventana, acciones
    // y acerca de.
    // ------------------------------------------------------------------
    {
        const StageCardSpec c = spec(CARD_OFF_SYS);
        const int row_w = kPageW - kCardPadX * 2;
        if (!row_switch_full(slide_off, IDC_GEN_STARTUP,
                             L"Iniciar con Windows", c, 0, row_w)) {
            return false;
        }
        if (!row_switch_full(slide_off, IDC_GEN_TRAY,
                             L"Mostrar icono en la bandeja", c, 1, row_w)) {
            return false;
        }
    }
    {
        const StageCardSpec c = spec(CARD_OFF_HK);
        // Combinaciones de [hotkeys] registradas por el daemon con
        // RegisterHotKey (auditoría 176, parte controles).
        row_label(slide_off, L"Alternar modo automático", c, 0, 190);
        if (!make_ed(
                slide_off, IDC_HK_TOGGLE_AUTO, card_right(c) - 200,
                row_top(c, 0) + (row_height(c, 0) - 24) / 2, 200, 24,
                false)) return false;
        row_label(slide_off, L"Abrir configurador", c, 1, 190);
        if (!make_ed(
                slide_off, IDC_HK_OPEN_SETTINGS, card_right(c) - 200,
                row_top(c, 1) + (row_height(c, 1) - 24) / 2, 200, 24,
                false)) return false;
        row_note(
            slide_off,
            L"Formato Mod+Tecla (Ctrl, Alt, Shift o Win) y letra, dígito o "
            L"F1-F24; vacío desactiva el atajo.",
            c, 2, 700);
    }
    {
        const StageCardSpec c = spec(CARD_OFF_STYLE);
        // y en el borde superior de la fila (no +6): las tarjetas de estilo
        // miden justo kStyleCardH y con el desplazamiento anterior tocaban el
        // borde inferior de la tarjeta; así quedan 6 px de aire
        // (kCardPadBottom).
        const int style_y = row_top(c, 0);
        if (!make_btn(
                slide_off, IDC_STYLE_WIN11, L"Windows 11",
                c.x + kCardPadX, style_y, kStyleCardW, kStyleCardH)) {
            return false;
        }
        if (!make_btn(
                slide_off, IDC_STYLE_GAME, L"Vice",
                c.x + kCardPadX + kStyleCardW + 12, style_y,
                kStyleCardW, kStyleCardH)) {
            return false;
        }
        HWND note = make_note(
            slide_off,
            L"El estilo solo cambia el aspecto de esta ventana.",
            c.x + kCardPadX + 2 * (kStyleCardW + 12) + 12,
            style_y + (kStyleCardH - 16) / 2, 300, 16);
        if (!note) return false;
    }
    {
        const StageCardSpec c = spec(CARD_OFF_ACCION);
        // Emite IpcCommand::RestoreAllWindows: el daemon ejecuta la misma
        // rutina del item de bandeja "Restaurar todas las ventanas".
        if (!make_btn(
                slide_off, IDC_MT_RESTORE_ALL, L"Restaurar todas las ventanas",
                (kPageW - 260) / 2, row_top(c, 0) + 3, 260, 28)) {
            return false;
        }
    }
    {
        const StageCardSpec c = spec(CARD_OFF_ABOUT);
        // "Acerca de" de la suite: tres líneas cortas dentro de la tarjeta
        // (nombre y versión, descripción y repositorio). No se inventa
        // numeración: v1.0.0 es la versión del proyecto (CMake).
        if (!make_note(
                slide_off, L"Unified v1.0.0",
                c.x + kCardPadX, row_top(c, 0) + 3, 700, 16,
                kTextAccent)) {
            return false;
        }
        if (!make_note(
                slide_off,
                L"Miniaturas en vivo, gestos, brillo, captura y archivos "
                L"recientes.",
                c.x + kCardPadX, row_top(c, 1) + 3, 700, 16,
                kTextMuted)) {
            return false;
        }
        if (!make_note(
                slide_off, L"github.com/moltenisoy/unified",
                c.x + kCardPadX, row_top(c, 2) + 3, 700, 16,
                kTextMuted)) {
            return false;
        }
    }

    // ------------------------------------------------------------------
    // Pestaña 02 · Programas ignorados — la antigua "Ventanas" más el
    // interruptor de ocultar la ventana en primer plano (migrado de la
    // antigua pestaña Inicio).
    // ------------------------------------------------------------------
    build_process_controls(apps);
    {
        const StageCardSpec c = spec(CARD_HIDE_FG);
        if (!row_switch_full(
                apps, IDC_GEN_HIDE_FG,
                L"Ocultar la ventana en primer plano", c, 0,
                kPageW - kCardPadX * 2)) return false;
    }

    // ------------------------------------------------------------------
    // Pestaña 03 · Venta · Gestos.
    // ------------------------------------------------------------------
    {
        const StageCardSpec c = spec(CARD_VENTA_GESTOS);
        const int row_w = kPageW - kCardPadX * 2;
        const wchar_t* labels[] = {
            L"Anclar arriba de todo (topmost)",
            L"Opacidad con la rueda",
            L"Gesto de brillo",
            L"Gesto de volumen",
            L"Scroll lateral",
            L"Navegación lateral",
            L"Permitir rueda inyectada"
        };
        const int ids[] = {
            IDC_VENTA_PIN_TOPMOST, IDC_VENTA_WHEEL_OPACITY,
            IDC_VENTA_BRIGHTNESS, IDC_VENTA_VOLUME,
            IDC_VENTA_SIDE_SCROLL, IDC_VENTA_SIDE_NAV,
            IDC_VENTA_ALLOW_INJECTED
        };
        for (int i = 0; i < 7; ++i) {
            if (!row_switch_full(venta, ids[i], labels[i], c, i, row_w)) {
                return false;
            }
        }
        // Tanda F · fila de acción de la tarjeta "Venta · Gestos": botón
        // "Deshacer transparencia y fijado de ventanas". Es la función REAL
        // de venta (RevertAll del motor de gestos: restaura los estilos
        // WS_EX_LAYERED/alpha originales de las ventanas tocadas por el
        // gesto de rueda y desfija la ventana pineada), distinta de la
        // rutina de stage "Restaurar todas las ventanas" (minimizadas vía
        // SC_RESTORE, IpcCommand::RestoreAllWindows). Etiqueta diferenciada
        // por petición del dueño (auditoría E). Emite
        // IpcCommand::VentaRevertAll y el daemon ejecuta
        // venta::handle_menu_command(venta::kVentaRevertAllMenuId), el mismo
        // camino del item de bandeja IDM_RESTORE retirado. Centrado con el
        // patrón de IDC_MT_RESTORE_ALL (fila de 34 px, botón 340×28 en +3).
        if (!make_btn(
                venta, IDC_VENTA_REVERT_ALL,
                L"Deshacer transparencia y fijado de ventanas",
                (kPageW - 340) / 2, row_top(c, 7) + 3, 340, 28)) {
            return false;
        }
    }

    // ------------------------------------------------------------------
    // Pestaña 04 · Captura y grabación. Tanda E: los atajos dejan de ser
    // EDIT de texto libre y usan el MISMO flujo de DOS teclas que la pestaña
    // Archivos recientes (venta::capture_two_key_hotkey, plantilla
    // IDD_HOTKEY, registros de PRUEBA 4 y 5): STATIC con la etiqueta
    // formateada (stage::hotkey_to_label) + "Cambiar..." + "Quitar",
    // disposición espejada de la fila "Atajo para mostrar" (Tanda D). Se
    // añade la tarjeta "Acciones" con los dos botones de runtime del módulo
    // captura (los items "Activar captura y grabación..." e "Iniciar/
    // Detener grabación" del antiguo menú de bandeja), vía IPC.
    // ------------------------------------------------------------------
    {
        const StageCardSpec c = spec(CARD_CAP_ATAJOS);
        row_label(captura, L"Atajo de captura", c, 0, 150);
        HWND cap_hotkey = row_note(captura, L"", c, 0, 170, kTextAccent);
        if (!cap_hotkey ||
            !set_window_value(cap_hotkey, GWLP_ID, IDC_CAP_HOTKEY)) {
            return false;
        }
        MoveWindow(
            cap_hotkey,
            d(card_right(c) - 80 - 8 - 96 - 8 - 170),
            d(row_top(c, 0) + (row_height(c, 0) - 16) / 2),
            d(170), d(16), TRUE);
        if (!make_btn(captura, IDC_CAP_HOTKEY_CHANGE, L"Cambiar...",
                      card_right(c) - 80 - 8 - 96,
                      row_top(c, 0) + (row_height(c, 0) - 24) / 2,
                      96, 24)) return false;
        if (!make_btn(captura, IDC_CAP_HOTKEY_CLEAR, L"Quitar",
                      card_right(c) - 80,
                      row_top(c, 0) + (row_height(c, 0) - 24) / 2,
                      80, 24)) return false;
        row_label(captura, L"Atajo de grabación", c, 1, 150);
        HWND cap_grab_hotkey = row_note(captura, L"", c, 1, 170, kTextAccent);
        if (!cap_grab_hotkey ||
            !set_window_value(cap_grab_hotkey, GWLP_ID, IDC_CAP_GRAB_HOTKEY)) {
            return false;
        }
        MoveWindow(
            cap_grab_hotkey,
            d(card_right(c) - 80 - 8 - 96 - 8 - 170),
            d(row_top(c, 1) + (row_height(c, 1) - 16) / 2),
            d(170), d(16), TRUE);
        if (!make_btn(captura, IDC_CAP_GRAB_HOTKEY_CHANGE, L"Cambiar...",
                      card_right(c) - 80 - 8 - 96,
                      row_top(c, 1) + (row_height(c, 1) - 24) / 2,
                      96, 24)) return false;
        if (!make_btn(captura, IDC_CAP_GRAB_HOTKEY_CLEAR, L"Quitar",
                      card_right(c) - 80,
                      row_top(c, 1) + (row_height(c, 1) - 24) / 2,
                      80, 24)) return false;
    }
    {
        const StageCardSpec c = spec(CARD_CAP_GRAB);
        if (!row_switch_full(captura, IDC_CAP_NOTIF,
                             L"Notificación al capturar", c, 0,
                             kPageW - kCardPadX * 2)) return false;
        if (!row_switch_full(captura, IDC_CAP_NOTIF_GRAB,
                             L"Notificación al grabar", c, 1,
                             kPageW - kCardPadX * 2)) return false;
        if (!row_switch_full(captura, IDC_CAP_TIMER,
                             L"Mostrar temporizador", c, 2,
                             kPageW - kCardPadX * 2)) return false;
        row_label(captura, L"Posición del temporizador", c, 3, 180);
        if (!require_combo(row_combo(captura, IDC_CAP_TIMER_POS, c, 3, 180),
                           {L"Arriba izquierda", L"Arriba derecha",
                            L"Abajo izquierda", L"Abajo derecha"})) return false;
        row_label(captura, L"FPS", c, 4, 80);
        if (!require_combo(row_combo(captura, IDC_CAP_FPS, c, 4, 120),
                           {L"30", L"60"})) return false;
        row_label(captura, L"Calidad", c, 5, 90);
        if (!require_combo(row_combo(captura, IDC_CAP_CALIDAD, c, 5, 160),
                           {L"Baja", L"Media", L"Nativa"})) return false;
        row_label(captura, L"Límite MB (0 = sin límite)", c, 6, 220);
        if (!row_stepper(captura, IDC_CAP_MAXMB, c, 6)) return false;
        if (!row_switch_full(captura, IDC_CAP_AUDIO, L"Audio", c, 7,
                             kPageW - kCardPadX * 2)) return false;
    }
    {
        const StageCardSpec c = spec(CARD_CAP_CARPETAS);
        row_label(captura, L"Carpeta de capturas", c, 0, 160);
        if (!make_ed(captura, IDC_CAP_CARPETA_CAP, card_right(c) - 120 - 8 - 320,
                     row_top(c, 0) + (row_height(c, 0) - 24) / 2, 320, 24,
                     false)) return false;
        if (!make_btn(captura, IDC_CAP_CARPETA_CAP_SEL, L"Elegir",
                      card_right(c) - 120, row_top(c, 0) + (row_height(c, 0) - 24) / 2,
                      120, 24)) return false;
        row_label(captura, L"Carpeta de grabaciones", c, 1, 160);
        if (!make_ed(captura, IDC_CAP_CARPETA_GRAB, card_right(c) - 120 - 8 - 320,
                     row_top(c, 1) + (row_height(c, 1) - 24) / 2, 320, 24,
                     false)) return false;
        if (!make_btn(captura, IDC_CAP_CARPETA_GRAB_SEL, L"Elegir",
                      card_right(c) - 120, row_top(c, 1) + (row_height(c, 1) - 24) / 2,
                      120, 24)) return false;
    }
    {
        // Tanda E · tarjeta "Acciones": los dos items de RUNTIME del menú de
        // bandeja que no eran ajustes persistidos en CapturaAltC.cfg (el
        // estado del módulo vive en memoria, no en claves). Emiten
        // IpcCommand::CapturaToggleActive / GrabacionToggle y el daemon
        // ejecuta venta::handle_menu_command (mismos caminos que el menú
        // retirado; ver Ipc.h). Centrados como "Restaurar todas las
        // ventanas" de la diapositiva MULTITAREA DESACTIVADA.
        const StageCardSpec c = spec(CARD_CAP_ACCIONES);
        constexpr int kActBtnW = 250;
        constexpr int kRecBtnW = 210;
        constexpr int kActGap = 12;
        const int act_x =
            c.x + (kPageW - (kActBtnW + kActGap + kRecBtnW)) / 2;
        if (!make_btn(captura, IDC_CAP_TOGGLE,
                      L"Activar o desactivar captura y grabación",
                      act_x, row_top(c, 0) + 5, kActBtnW, 24)) {
            return false;
        }
        if (!make_btn(captura, IDC_CAP_REC_TOGGLE,
                      L"Iniciar o detener grabación",
                      act_x + kActBtnW + kActGap, row_top(c, 0) + 5,
                      kRecBtnW, 24)) {
            return false;
        }
    }

    // ------------------------------------------------------------------
    // Pestaña 05 · Archivos recientes (nav "05 · Archivos/Recientes").
    // ------------------------------------------------------------------
    {
        const StageCardSpec c = spec(CARD_REC_CFG);
        row_label(recientes, L"Máximo de archivos", c, 0, 160);
        if (!row_stepper(recientes, IDC_REC_MAXFILES, c, 0)) return false;
        if (!row_switch_full(recientes, IDC_REC_SHOW_LOCATION,
                             L"Mostrar ubicación", c, 1,
                             kPageW - kCardPadX * 2)) return false;
        if (!row_switch_full(recientes, IDC_REC_BG,
                             L"Ejecutar en segundo plano", c, 2,
                             kPageW - kCardPadX * 2)) return false;
        row_label(recientes, L"Intervalo de refresco (s)", c, 3, 200);
        if (!row_stepper(recientes, IDC_REC_REFRESH, c, 3)) return false;
        row_label(recientes, L"Duración hold (s)", c, 4, 160);
        if (!row_stepper(recientes, IDC_REC_HOLD, c, 4)) return false;

        // Tanda D · fila "Atajo para mostrar": STATIC con la etiqueta
        // formateada del combo (mismo formato que captura, vía
        // hotkey_to_label) y los botones "Cambiar..." / "Quitar". El cuadro
        // secuencial de DOS teclas es el MISMO que usa captura
        // (venta::capture_two_key_hotkey, plantilla IDD_HOTKEY); el
        // registro real del atajo lo hace el daemon al aplicar
        // ApplyRecientesSettings. Disposición espejada de la fila
        // "Carpeta de capturas": [STATIC][Cambiar...][Quitar] contra el
        // borde derecho de la tarjeta, con 8 px de aire entre controles.
        row_label(recientes, L"Atajo para mostrar", c, 5, 160);
        HWND rec_hotkey = row_note(recientes, L"", c, 5, 170, kTextAccent);
        if (!rec_hotkey ||
            !set_window_value(rec_hotkey, GWLP_ID, IDC_REC_HOTKEY)) {
            return false;
        }
        MoveWindow(
            rec_hotkey,
            d(card_right(c) - 80 - 8 - 96 - 8 - 170),
            d(row_top(c, 5) + (row_height(c, 5) - 16) / 2),
            d(170), d(16), TRUE);
        if (!make_btn(recientes, IDC_REC_HOTKEY_CHANGE, L"Cambiar...",
                      card_right(c) - 80 - 8 - 96,
                      row_top(c, 5) + (row_height(c, 5) - 24) / 2,
                      96, 24)) return false;
        if (!make_btn(recientes, IDC_REC_HOTKEY_CLEAR, L"Quitar",
                      card_right(c) - 80,
                      row_top(c, 5) + (row_height(c, 5) - 24) / 2,
                      80, 24)) return false;

        // Tanda E (preparación) · botón "Mostrar ahora": todas las opciones
        // de la bandeja deben vivir en ajustes. Emite IpcCommand::ShowRecientes
        // y el daemon ejecuta recientes::show_window() (misma acción que el
        // item de bandeja, sin toggle). Centrado como "Restaurar todas las
        // ventanas" (diapositiva MULTITAREA DESACTIVADA).
        if (!make_btn(recientes, IDC_REC_SHOW_NOW, L"Mostrar ahora",
                      (kPageW - 180) / 2, row_top(c, 6) + 2, 180, 24)) {
            return false;
        }
    }

    static constexpr int kRequiredControls[] = {
        IDC_GEN_STARTUP, IDC_GEN_TRAY, IDC_GEN_HIDE_FG,
        IDC_STYLE_WIN11, IDC_STYLE_GAME,
        IDC_CAR_EDGE, IDC_CAR_SMOOTH,
        IDC_CAR_STEP_L0, IDC_CAR_STEP_L1, IDC_CAR_STEP_L2, IDC_CAR_STEP_L3,
        IDC_CAR_STEP_L4, IDC_CAR_STEP_HINT,
        IDC_CAR_ZOOM_MODE, IDC_CAR_ZOOMF, IDC_CAR_WHEELZONE,
        IDC_TH_PRELOAD, IDC_TH_SIZE, IDC_TH_SIZE_VALUE, IDC_TH_SP, IDC_TH_MG,
        IDC_TH_ANIM, IDC_TH_ENTRY_STYLE, IDC_TH_SCROLL_STYLE,
        IDC_TH_FRAME_STYLE, IDC_TH_BORDER, IDC_TH_BTHICK, IDC_TH_FRAME,
        IDC_TH_NAME, IDC_TH_CLOSE, IDC_TH_RAM, IDC_TH_QUALITY,
        IDC_TH_NAME_POS, IDC_TH_CLOSE_POS, IDC_TH_RAM_POS,
        IDC_TH_FALLBACK_PATH, IDC_TH_FALLBACK_SELECT, IDC_TH_FALLBACK_CLEAR,
        IDC_IMM_REFLECT, IDC_IMM_BORDER, IDC_IMM_FLOAT_LABELS,
        IDC_IMM_SETTLE_LAYERS, IDC_IMM_OVERLAY_FADE, IDC_IMM_BG_OPACITY,
        IDC_IMM_BG_COLOR, IDC_IMM_BG_COLOR_VALUE, IDC_IMM_BG_IMAGE_PATH,
        IDC_IMM_BG_IMAGE_SELECT, IDC_IMM_BG_IMAGE_CLEAR, IDC_ALT_EN,
        IDC_ALT_HOLD, IDC_HK_TOGGLE_AUTO, IDC_HK_OPEN_SETTINGS,
        IDC_ACT_METHOD, IDC_ACT_DEPTH, IDC_ACT_DELAY, IDC_ACT_HOLD_SECS,
        IDC_PROC_LIST, IDC_PROC_REFRESH, IDC_PROC_IGNORE, IDC_PROC_UNIGNORE,
        IDC_PROC_IGNLIST, IDC_APPLY, IDC_OK, IDC_CANCEL, IDC_NAV_HOME,
        IDC_NAV_PROC, IDC_NAV_VENTA, IDC_NAV_CAPTURA, IDC_NAV_RECIENTES,
        IDC_MT_PREV, IDC_MT_NEXT, IDC_MT_RESTORE_ALL,
        IDC_PAGE_TITLE, IDC_PAGE_SUBTITLE,
        IDC_VENTA_PIN_TOPMOST, IDC_VENTA_WHEEL_OPACITY, IDC_VENTA_BRIGHTNESS,
        IDC_VENTA_VOLUME, IDC_VENTA_SIDE_SCROLL, IDC_VENTA_SIDE_NAV,
        IDC_VENTA_ALLOW_INJECTED, IDC_VENTA_REVERT_ALL,
        IDC_CAP_NOTIF, IDC_CAP_HOTKEY, IDC_CAP_NOTIF_GRAB, IDC_CAP_GRAB_HOTKEY,
        IDC_CAP_HOTKEY_CHANGE, IDC_CAP_HOTKEY_CLEAR,
        IDC_CAP_GRAB_HOTKEY_CHANGE, IDC_CAP_GRAB_HOTKEY_CLEAR,
        IDC_CAP_TIMER, IDC_CAP_TIMER_POS, IDC_CAP_FPS, IDC_CAP_CALIDAD,
        IDC_CAP_MAXMB, IDC_CAP_AUDIO, IDC_CAP_CARPETA_CAP,
        IDC_CAP_CARPETA_CAP_SEL, IDC_CAP_CARPETA_GRAB,
        IDC_CAP_CARPETA_GRAB_SEL, IDC_CAP_TOGGLE, IDC_CAP_REC_TOGGLE,
        IDC_REC_MAXFILES, IDC_REC_SHOW_LOCATION, IDC_REC_BG, IDC_REC_REFRESH,
        IDC_REC_HOLD, IDC_REC_HOTKEY, IDC_REC_HOTKEY_CHANGE,
        IDC_REC_HOTKEY_CLEAR, IDC_REC_SHOW_NOW
    };
    for (int id : kRequiredControls) {
        if (!child(id)) return false;
    }

    if (ui_font_) {
        SendMessageW(dlg_, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font_), TRUE);
        EnumChildWindows(dlg_, [](HWND window, LPARAM font) -> BOOL {
            SendMessageW(window, WM_SETFONT, static_cast<WPARAM>(font), TRUE);
            return TRUE;
        }, reinterpret_cast<LPARAM>(ui_font_));
    }
    struct FontRoles { HFONT section; HFONT meta; } roles{section_font_, meta_font_};
    EnumChildWindows(dlg_, [](HWND window, LPARAM data) -> BOOL {
        const auto* fonts = reinterpret_cast<const FontRoles*>(data);
        const LONG_PTR role = GetWindowLongPtrW(window, GWLP_USERDATA);
        if ((role == kTextSection || role == kTextAccent || role == kTextBrand) && fonts->section) {
            SendMessageW(window, WM_SETFONT, reinterpret_cast<WPARAM>(fonts->section), TRUE);
        } else if (role == kTextMuted && fonts->meta) {
            SendMessageW(window, WM_SETFONT, reinterpret_cast<WPARAM>(fonts->meta), TRUE);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&roles));
    if (title && title_font_) SendMessageW(title, WM_SETFONT, reinterpret_cast<WPARAM>(title_font_), TRUE);

    load_from_config();
    // La diapositiva inicial se deriva de la config guardada: multitarea
    // desactivada → C; layout inmersivo → B; en cualquier otro caso (incluida
    // la primera ejecución, auto activado y layout Classic por defecto) → A
    // "CARRUSEL".
    int initial_slide = 0;
    if (!cfg_.auto_mode_enabled) {
        initial_slide = 2;
    } else if (cfg_.carousel.layout == CarouselLayoutMode::Immersive) {
        initial_slide = 1;
    }
    switch_page(initial_slide);
    return true;
}

void ConfigDialog::build_process_controls(HWND page) {
    const StageCardSpec avail = spec(CARD_APPS_DISP);
    const StageCardSpec ign = spec(CARD_APPS_IGN);

    row_note(
        page, L"Selecciona una ventana abierta para excluir su aplicación.",
        avail, 0, 700);
    HWND available = CreateWindowExW(
        WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL |
            LVS_SHOWSELALWAYS | LVS_NOCOLUMNHEADER,
        px(avail.x + kCardPadX), px(row_top(avail, 1)),
        px(avail.w - kCardPadX * 2), px(row_height(avail, 1)), page,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_PROC_LIST)), inst_,
        nullptr);
    if (available) {
        ListView_SetExtendedListViewStyle(available, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        LVCOLUMNW first{};
        first.mask = LVCF_TEXT | LVCF_WIDTH;
        first.cx = px(230);
        first.pszText = const_cast<LPWSTR>(L"Aplicación");
        if (ListView_InsertColumn(available, 0, &first) != 0) {
            discard_control(available);
            available = nullptr;
        }
    }
    if (available) {
        LVCOLUMNW second{};
        second.mask = LVCF_TEXT | LVCF_WIDTH;
        second.cx = px(avail.w - kCardPadX * 2 - 230);
        second.pszText = const_cast<LPWSTR>(L"Ventana");
        if (ListView_InsertColumn(available, 1, &second) != 1) {
            discard_control(available);
            available = nullptr;
        }
    }
    if (available) {
        ListView_SetBkColor(available, card_color_);
        ListView_SetTextBkColor(available, card_color_);
        ListView_SetTextColor(available, text_color_);
        SetWindowTheme(available, dark_mode_ ? L"DarkMode_Explorer" : L"Explorer", nullptr);
    }
    make_btn(page, IDC_PROC_REFRESH, L"Actualizar lista",
             card_right(avail) - 150 - 8 - 150, row_top(avail, 2) + 3, 150, 28);
    make_btn(page, IDC_PROC_IGNORE, L"Ignorar selección",
             card_right(avail) - 150, row_top(avail, 2) + 3, 150, 28);

    HWND ignored = CreateWindowExW(
        WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL |
            LVS_SHOWSELALWAYS | LVS_NOCOLUMNHEADER,
        px(ign.x + kCardPadX), px(row_top(ign, 0)),
        px(ign.w - kCardPadX * 2), px(row_height(ign, 0)), page,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_PROC_IGNLIST)), inst_,
        nullptr);
    if (ignored) {
        ListView_SetExtendedListViewStyle(ignored, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        LVCOLUMNW column{};
        column.mask = LVCF_TEXT | LVCF_WIDTH;
        column.cx = px(ign.w - kCardPadX * 2 - 8);
        column.pszText = const_cast<LPWSTR>(L"Aplicación");
        if (ListView_InsertColumn(ignored, 0, &column) != 0) {
            discard_control(ignored);
            ignored = nullptr;
        }
    }
    if (ignored) {
        ListView_SetBkColor(ignored, card_color_);
        ListView_SetTextBkColor(ignored, card_color_);
        ListView_SetTextColor(ignored, text_color_);
        SetWindowTheme(ignored, dark_mode_ ? L"DarkMode_Explorer" : L"Explorer", nullptr);
    }
    make_note(page, L"Se aplica por ejecutable. La tecla Supr también quita.",
              ign.x + kCardPadX, row_top(ign, 1) + 3, 400, 16);
    // 22 px de alto (no 28): con 28 el botón tocaba el borde inferior de la
    // tarjeta; así quedan los 6 px de aire de kCardPadBottom.
    make_btn(page, IDC_PROC_UNIGNORE, L"Volver a incluir",
             card_right(ign) - 150, row_top(ign, 1), 150, 22);
}

}  // namespace stage
