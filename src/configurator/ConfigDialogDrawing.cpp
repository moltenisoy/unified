#include "ConfigDialog.h"
#include "ConfigDialogInternal.h"
#include "common/Theme.h"
#include <algorithm>
#include <cmath>
#include <commctrl.h>
#include <cstdint>
#include <iterator>

namespace stage {
namespace {

int px(int value) {
    return config_dialog_px(value);
}

void delete_gdi_object(HGDIOBJ object) {
    if (object) DeleteObject(object);
}

// Paleta de estados derivada del estilo de UI (Vice-GTA VI / Windows 11
// claro / Windows 11 oscuro); los tonos base viven en ConfigDialogWindow.cpp
// (detect_ui_palette) y aquí solo se calculan elevaciones y desactivados.
struct StatePalette {
    COLORREF disabled_text;
    COLORREF muted_text;
    COLORREF surface;
    COLORREF surface_press;
    COLORREF toggle_off;
    COLORREF toggle_knob;
    COLORREF toggle_knob_on;
    COLORREF accent;
    COLORREF accent_press;
    COLORREF nav_selected;
    COLORREF nav_rest;
    COLORREF border;
    COLORREF on_accent_text;
    COLORREF control_text;
    int corner_radius;   // px base 96 para botones/tarjetas
    bool dark;
    bool vice;           // estilo Vice (GTA VI): habilita los efectos neón
};

StatePalette state_palette() {
    StatePalette p{};
    p.dark = config_dialog_dark_palette();
    const UiStyle style = config_dialog_ui_style();
    if (style == UiStyle::Game) {
        // Estilo Vice (GTA VI): noche violeta, acento magenta y degradados
        // de atardecer.  Los tonos canónicos viven en Theme.h.
        p.vice            = true;
        p.accent          = theme::kViceMagenta;
        p.accent_press    = RGB(0xD8, 0x1E, 0x66);
        p.on_accent_text  = RGB(0xFF, 0xFF, 0xFF);
        p.disabled_text   = RGB(0x5E, 0x4A, 0x7A);
        p.muted_text      = theme::kViceMuted;
        p.surface         = theme::kViceCardHi;
        p.surface_press   = RGB(0x2E, 0x19, 0x4E);
        p.toggle_off      = RGB(0x2C, 0x18, 0x46);
        p.toggle_knob     = RGB(0xEF, 0xE6, 0xFF);
        p.toggle_knob_on  = RGB(0xFF, 0xFF, 0xFF);
        p.nav_selected    = RGB(0x2A, 0x15, 0x47);
        p.nav_rest        = RGB(0x13, 0x09, 0x24);
        p.border          = theme::kViceBorder;
        p.control_text    = theme::kViceText;
        p.corner_radius   = 3;
    } else if (p.dark) {
        p.accent          = RGB(0x4C, 0xC2, 0xFF);
        p.accent_press    = RGB(0x3F, 0xB0, 0xEA);
        p.on_accent_text  = RGB(0x10, 0x10, 0x10);
        p.disabled_text   = RGB(0x60, 0x60, 0x60);
        p.muted_text      = RGB(0x9B, 0x9B, 0x9B);
        p.surface         = RGB(0x33, 0x33, 0x33);
        p.surface_press   = RGB(0x3D, 0x3D, 0x3D);
        p.toggle_off      = RGB(0x55, 0x55, 0x55);
        p.toggle_knob     = RGB(0xFF, 0xFF, 0xFF);
        p.toggle_knob_on  = RGB(0xFF, 0xFF, 0xFF);
        p.nav_selected    = RGB(0x2D, 0x2D, 0x2D);
        p.nav_rest        = RGB(0x20, 0x20, 0x20);
        p.border          = RGB(0x3A, 0x3A, 0x3A);
        p.control_text    = RGB(0xFF, 0xFF, 0xFF);
        p.corner_radius   = 6;
    } else {
        p.accent          = RGB(0x00, 0x67, 0xC0);
        p.accent_press    = RGB(0x00, 0x5B, 0xA6);
        p.on_accent_text  = RGB(0xFF, 0xFF, 0xFF);
        p.disabled_text   = RGB(0x9A, 0x9A, 0x9A);
        p.muted_text      = RGB(0x5E, 0x5E, 0x5E);
        p.surface         = RGB(0xFB, 0xFB, 0xFB);
        p.surface_press   = RGB(0xF0, 0xF0, 0xF0);
        p.toggle_off      = RGB(0xC8, 0xC8, 0xC8);
        p.toggle_knob     = RGB(0xFF, 0xFF, 0xFF);
        p.toggle_knob_on  = RGB(0xFF, 0xFF, 0xFF);
        p.nav_selected    = RGB(0xE9, 0xE9, 0xE9);
        p.nav_rest        = RGB(0xF3, 0xF3, 0xF3);
        p.border          = RGB(0xE0, 0xE0, 0xE0);
        p.control_text    = RGB(0x1B, 0x1B, 0x1B);
        p.corner_radius   = 6;
    }
    return p;
}

void fill_round(
    HDC dc,
    const RECT& rect,
    int radius,
    COLORREF fill,
    COLORREF outline) {
    HBRUSH brush = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, (std::max)(1, px(1)), outline);
    bool drawn = false;
    if (brush && pen) {
        const HGDIOBJ old_brush = SelectObject(dc, brush);
        const HGDIOBJ old_pen = SelectObject(dc, pen);
        const bool brush_selected =
            old_brush && old_brush != HGDI_ERROR;
        const bool pen_selected =
            old_pen && old_pen != HGDI_ERROR;
        if (brush_selected && pen_selected) {
            drawn = RoundRect(
                dc, rect.left, rect.top, rect.right, rect.bottom,
                radius, radius) != FALSE;
        }
        if (pen_selected) SelectObject(dc, old_pen);
        if (brush_selected) SelectObject(dc, old_brush);
    }
    if (!drawn && brush) {
        FillRect(dc, &rect, brush);
    }
    delete_gdi_object(pen);
    delete_gdi_object(brush);
}

void stroke_round(HDC dc, const RECT& rect, int radius, COLORREF color,
                  int thickness) {
    HPEN pen = CreatePen(PS_SOLID, (std::max)(1, thickness), color);
    if (!pen) return;
    const HGDIOBJ hollow = GetStockObject(HOLLOW_BRUSH);
    const HGDIOBJ old_brush = hollow ? SelectObject(dc, hollow) : nullptr;
    const HGDIOBJ old_pen = SelectObject(dc, pen);
    if (old_brush && old_brush != HGDI_ERROR &&
        old_pen && old_pen != HGDI_ERROR) {
        RoundRect(
            dc, rect.left, rect.top, rect.right, rect.bottom,
            radius, radius);
    }
    if (old_pen && old_pen != HGDI_ERROR) SelectObject(dc, old_pen);
    if (old_brush && old_brush != HGDI_ERROR) SelectObject(dc, old_brush);
    DeleteObject(pen);
}

void fill_circle(HDC dc, int cx, int cy, int r, COLORREF fill) {
    HBRUSH brush = CreateSolidBrush(fill);
    if (!brush) return;
    // El lápiz del mismo color que el relleno cierra el contorno de la
    // elipse. Sin él, GDI rellena una elipse pequeña dejando picos de 1 px
    // en los cuatro puntos cardinales: el knob de los switches y los puntos
    // de estado se veían como estrellitas de cuatro puntas.
    HPEN pen = CreatePen(PS_SOLID, 1, fill);
    const HGDIOBJ old_brush = SelectObject(dc, brush);
    const HGDIOBJ old_pen = pen
        ? SelectObject(dc, pen)
        : static_cast<HGDIOBJ>(GetStockObject(NULL_PEN));
    if (old_brush && old_brush != HGDI_ERROR &&
        old_pen && old_pen != HGDI_ERROR) {
        Ellipse(dc, cx - r, cy - r, cx + r, cy + r);
    }
    if (old_pen && old_pen != HGDI_ERROR) SelectObject(dc, old_pen);
    if (old_brush && old_brush != HGDI_ERROR) SelectObject(dc, old_brush);
    delete_gdi_object(pen);
    delete_gdi_object(brush);
}

// ---------------------------------------------------------------------------
// Efectos Vice (GTA VI).  Todos son dibujo GDI puro: degradados por bandas,
// halos de neón por pasadas crecientes diluidas hacia el fondo y fases de
// animación derivadas de GetTickCount() (el diálogo repinta las zonas vivas
// desde WM_TIMER, ver ConfigDialogMessages.cpp).
// ---------------------------------------------------------------------------

// Fase 0..100 de una respiración sinusoidal de 1,8 s: alimenta el pulso de
// los halos y muescas de neón.
int vice_pulse(DWORD now_ms) {
    constexpr double kTwoPi = 6.28318530717958647692;
    const double phase =
        static_cast<double>(now_ms % 1800) / 1800.0;
    return static_cast<int>(50.0 + 50.0 * std::sin(phase * kTwoPi));
}

// Sacudida de "glitch" del cartel: tranquila el ~95% del tiempo, con una
// ráfaga de 220 ms cada 4,6 s cuyos saltos decaen.  Determinista (hash del
// paso), sin estado y sin CRT.
void vice_glitch(DWORD now_ms, int& dx, int& dy) {
    dx = 0;
    dy = 0;
    const DWORD cycle = now_ms % 4600;
    if (cycle >= 220) return;
    const uint32_t step = cycle / 20;
    const uint32_t noise = (step * 2654435761u) & 0xFFFFu;
    const int decay = static_cast<int>((220 - cycle) / 55) + 1;
    dx = static_cast<int>(noise & 3u) - 1;
    dy = static_cast<int>((noise >> 3) & 1u);
    dx *= decay;
    dy *= decay;
}

RECT shifted_rect(const RECT& rect, int dx, int dy) {
    return RECT{
        rect.left + dx, rect.top + dy,
        rect.right + dx, rect.bottom + dy};
}

// Degradado por bandas (verticales u horizontales).  Aproximación GDI a los
// degradados del cartel Vice: 160 bandas bastan para gradientes oscuros.
void paint_gradient(
    HDC dc,
    const RECT& rect,
    COLORREF from,
    COLORREF to,
    bool vertical) {
    const LONG span = vertical
        ? rect.bottom - rect.top
        : rect.right - rect.left;
    if (span <= 0) return;
    if (span <= 2) {
        HBRUSH brush = CreateSolidBrush(from);
        if (brush) {
            FillRect(dc, &rect, brush);
            delete_gdi_object(brush);
        }
        return;
    }
    const int step = (std::max)(1, static_cast<int>(span / 160));
    for (int i = 0; i < span; i += step) {
        const int percent = (i * 100) / static_cast<int>(span - 1);
        HBRUSH brush = CreateSolidBrush(
            theme::color_blend(from, to, percent));
        if (!brush) continue;
        RECT band{};
        const LONG advance = static_cast<LONG>(i) + step;
        const LONG far_edge = advance < span ? advance : span;
        if (vertical) {
            band = {
                rect.left, rect.top + i,
                rect.right, rect.top + far_edge};
        } else {
            band = {
                rect.left + i, rect.top,
                rect.left + far_edge, rect.bottom};
        }
        FillRect(dc, &band, brush);
        delete_gdi_object(brush);
    }
}

// Degradado con esquinas redondeadas: recorte por región + bandas + borde
// de 1 px (FrameRgn) del color de contorno.
void fill_gradient_round(
    HDC dc,
    const RECT& rect,
    int radius,
    COLORREF from,
    COLORREF to,
    bool vertical,
    COLORREF outline) {
    if (rect.right <= rect.left || rect.bottom <= rect.top) return;
    HRGN region = CreateRoundRectRgn(
        rect.left, rect.top, rect.right, rect.bottom,
        (std::max)(1, radius) * 2, (std::max)(1, radius) * 2);
    if (!region) {
        paint_gradient(dc, rect, from, to, vertical);
        return;
    }
    const int clip_result = SelectClipRgn(dc, region);
    paint_gradient(dc, rect, from, to, vertical);
    if (clip_result != ERROR) {
        SelectClipRgn(dc, nullptr);
    }
    HBRUSH border_brush = CreateSolidBrush(outline);
    if (border_brush) {
        FrameRgn(dc, region, border_brush, (std::max)(1, px(1)), (std::max)(1, px(1)));
        delete_gdi_object(border_brush);
    }
    DeleteObject(region);
}

// Halo de neón: contornos crecientes con el color diluido hacia el fondo,
// por fuera Y por dentro.  El halo interior importa porque el DC de un
// owner-draw llega recortado al rect del control: la parte externa del
// halo solo se ve cuando el control es más grande que la pieza (píldoras,
// muescas); la interna siempre.
void neon_glow_round(
    HDC dc,
    const RECT& rect,
    int radius,
    COLORREF color,
    COLORREF background) {
    for (int i = 3; i >= 1; --i) {
        RECT halo = rect;
        InflateRect(&halo, i, i);
        stroke_round(
            dc, halo, radius + i * 2,
            theme::color_blend(color, background, 60 + i * 12),
            (std::max)(1, px(1)));
        RECT inner = rect;
        InflateRect(&inner, -i, -i);
        if (inner.right > inner.left && inner.bottom > inner.top) {
            stroke_round(
                dc, inner,
                (std::max)(0, radius - i * 2),
                theme::color_blend(color, background, 64 + i * 10),
                (std::max)(1, px(1)));
        }
    }
}

HFONT control_font(HWND window) {
    const HFONT font = reinterpret_cast<HFONT>(
        SendMessageW(window, WM_GETFONT, 0, 0));
    return font ? font
                : static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
}

void draw_focus_ring(HDC dc, const RECT& rect, COLORREF accent) {
    RECT focus = rect;
    InflateRect(&focus, -px(2), -px(2));
    HPEN pen = CreatePen(PS_SOLID, (std::max)(1, px(1) + 1), accent);
    const HGDIOBJ hollow = GetStockObject(HOLLOW_BRUSH);
    const HGDIOBJ old_pen = pen ? SelectObject(dc, pen) : nullptr;
    const HGDIOBJ old_brush =
        hollow ? SelectObject(dc, hollow) : nullptr;
    if (old_pen && old_pen != HGDI_ERROR &&
        old_brush && old_brush != HGDI_ERROR) {
        RoundRect(
            dc, focus.left, focus.top, focus.right, focus.bottom,
            px(10), px(10));
    }
    if (old_brush && old_brush != HGDI_ERROR) SelectObject(dc, old_brush);
    if (old_pen && old_pen != HGDI_ERROR) SelectObject(dc, old_pen);
    delete_gdi_object(pen);
}

void draw_switch(HDC dc, const RECT& rect, bool checked, const StatePalette& p) {
    const int pill_h = px(16);
    const int pill_w = px(34);
    const int cy = (rect.top + rect.bottom) / 2;
    // El borde derecho de la píldora coincide con el borde derecho de los
    // demás controles de la fila (combos, steppers) menos 2 px de aire.
    const int right = rect.right - px(2);
    RECT pill{right - pill_w, cy - pill_h / 2, right, cy + pill_h / 2};
    if (checked && p.vice) {
        // Interruptor Vice: píldora en degradado magenta→naranja con halo.
        neon_glow_round(
            dc, pill, pill_h / 2, theme::kViceMagenta, p.surface);
        fill_gradient_round(
            dc, pill, pill_h / 2,
            theme::kViceMagenta, theme::kViceOrange, false,
            theme::kViceMagenta);
    } else {
        const COLORREF pill_fill =
            checked ? p.accent : p.toggle_off;
        fill_round(dc, pill, pill_h / 2, pill_fill, pill_fill);
    }

    const int knob_r = px(6);
    const int knob_x = checked
        ? pill.right - knob_r - px(2)
        : pill.left + knob_r + px(2);
    fill_circle(dc, knob_x, cy, knob_r,
                checked ? p.toggle_knob_on : p.toggle_knob);
    if (checked && p.vice) {
        // Anillo interior cálido sobre la perilla encendida.
        fill_circle(
            dc, knob_x, cy, (std::max)(2, knob_r - px(2)),
            theme::kViceAmber);
    }
}

// ---------------------------------------------------------------------------
// Flechas de la pestaña Multitarea: botón circular con chevron dibujado a
// línea (sin depender de glifos de fuente), el mismo lenguaje visual que los
// steppers [−][+]. Vive en el sector superior del diálogo: su fondo es el
// fondo del diálogo, no una tarjeta.
// ---------------------------------------------------------------------------

void draw_arrow_button(
    HDC dc,
    const DRAWITEMSTRUCT& draw,
    const StatePalette& p,
    COLORREF background) {
    RECT rect = draw.rcItem;
    HBRUSH bg = CreateSolidBrush(background);
    if (bg) {
        FillRect(dc, &rect, bg);
        DeleteObject(bg);
    }
    const bool pressed = (draw.itemState & ODS_SELECTED) != 0;
    const int cx = (rect.left + rect.right) / 2;
    const int cy = (rect.top + rect.bottom) / 2;
    const int r = (rect.bottom - rect.top) / 2 - px(1);
    fill_circle(dc, cx, cy, r, pressed ? p.surface_press : p.surface);
    if (p.vice) {
        stroke_round(
            dc, RECT{cx - r, cy - r, cx + r, cy + r}, r * 2,
            theme::color_blend(p.border, theme::kViceMagenta, 30),
            (std::max)(1, px(1)));
    }
    // Chevron a línea: dos segmentos con vértice hacia la dirección.
    const bool right = static_cast<int>(draw.CtlID) == IDC_MT_NEXT;
    const int arm = px(5);
    const int depth = px(3);
    const int tip_x = right ? cx + depth : cx - depth;
    const int tail_x = right ? cx - depth : cx + depth;
    HPEN pen = CreatePen(
        PS_SOLID, (std::max)(2, px(2)),
        p.vice ? p.control_text : p.accent);
    if (pen) {
        const HGDIOBJ old_pen = SelectObject(dc, pen);
        if (old_pen && old_pen != HGDI_ERROR) {
            MoveToEx(dc, tail_x, cy - arm, nullptr);
            LineTo(dc, tip_x, cy);
            LineTo(dc, tail_x, cy + arm);
            SelectObject(dc, old_pen);
        }
        DeleteObject(pen);
    }
    if (draw.itemState & ODS_FOCUS) {
        draw_focus_ring(dc, rect, p.accent);
    }
}

// ---------------------------------------------------------------------------
// Selector de estilo de la ventana (Windows 11 / Vice): tarjeta pequeña con
// muestras de color + nombre + descripción corta.
// ---------------------------------------------------------------------------

void draw_style_card(
    HDC dc,
    const DRAWITEMSTRUCT& draw,
    bool selected,
    const StatePalette& p) {
    RECT rect = draw.rcItem;
    // Fondo de tarjeta: en Win11 es el brush sólido; en Vice, la
    // continuación del degradado (antes un rect plano del tono inferior).
    config_dialog_fill_card_backdrop(dc, draw.hwndItem, rect);
    if (selected && p.vice) {
        const int pulse = vice_pulse(GetTickCount());
        neon_glow_round(
            dc, rect, px(p.corner_radius),
            theme::color_blend(
                theme::kViceMagenta, theme::kViceOrange, pulse),
            p.surface);
        stroke_round(
            dc, rect, px(p.corner_radius),
            theme::color_blend(
                theme::kViceMagenta, theme::kViceOrange, pulse),
            (std::max)(2, px(1) + 1));
    } else {
        stroke_round(
            dc, rect, px(p.corner_radius), selected ? p.accent : p.border,
            selected ? (std::max)(2, px(1) + 1) : (std::max)(1, px(1)));
    }

    // Muestras de color del estilo: fondo, tarjeta y acento.
    const bool is_vice = static_cast<int>(draw.CtlID) == IDC_STYLE_GAME;
    COLORREF chips[3];
    if (is_vice) {
        chips[0] = theme::kViceBackground;
        chips[1] = theme::kViceCardHi;
        chips[2] = theme::kViceMagenta;
    } else {
        chips[0] = RGB(0xF3, 0xF3, 0xF3);
        chips[1] = RGB(0xFF, 0xFF, 0xFF);
        chips[2] = RGB(0x00, 0x67, 0xC0);
    }
    const int chip_w = px(24);
    const int chip_h = px(14);
    int chip_x = rect.left + px(12);
    const int chip_cy = (rect.top + rect.bottom) / 2;
    for (int i = 0; i < 3; ++i) {
        RECT chip{
            chip_x, chip_cy - chip_h / 2,
            chip_x + chip_w, chip_cy + chip_h / 2};
        fill_round(
            dc, chip, px(3), chips[i],
            p.dark ? RGB(0x40, 0x40, 0x40) : RGB(0xC8, 0xC8, 0xC8));
        chip_x += chip_w + px(4);
    }

    wchar_t text[128] = {};
    GetWindowTextW(
        draw.hwndItem, text, static_cast<int>(std::size(text)));
    SelectObject(dc, control_font(draw.hwndItem));
    const int old_mode = SetBkMode(dc, TRANSPARENT);
    const COLORREF old_text_color = SetTextColor(
        dc, selected ? p.accent : p.control_text);
    RECT title_rect{
        rect.left + px(104), rect.top + px(10),
        rect.right - px(8), rect.top + px(30)};
    DrawTextW(
        dc, text, -1, &title_rect,
        DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS |
            DT_NOPREFIX);
    const wchar_t* description = is_vice
        ? L"Neón"
        : L"Claro u oscuro";
    SetTextColor(dc, p.muted_text);
    RECT desc_rect{
        rect.left + px(104), rect.top + px(32),
        rect.right - px(8), rect.bottom - px(6)};
    DrawTextW(
        dc, description, -1, &desc_rect,
        DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS |
            DT_NOPREFIX);
    SetTextColor(dc, old_text_color);
    SetBkMode(dc, old_mode);
}

void draw_navigation(
    HDC dc,
    const DRAWITEMSTRUCT& draw,
    bool selected,
    const StatePalette& p) {
    RECT rect = draw.rcItem;
    if (p.vice) {
        if (selected) {
            // Navegación activa: placa violeta elevada, muesca de neón en
            // degradado magenta→naranja y halo que respira.
            fill_round(
                dc, rect, px(3), p.nav_selected, p.nav_selected);
            const int pulse = vice_pulse(GetTickCount());
            RECT notch{
                rect.left + px(6), rect.top + px(9),
                rect.left + px(6) + px(3), rect.bottom - px(9)};
            fill_gradient_round(
                dc, notch, px(1),
                theme::color_blend(
                    theme::kViceMagenta, theme::kViceOrange, pulse),
                theme::color_blend(
                    theme::kViceOrange, theme::kViceAmber, pulse),
                true,
                theme::kViceMagenta);
            // Halo del contorno con la misma fase de la muesca.
            stroke_round(
                dc, rect, px(3),
                theme::color_blend(
                    p.border,
                    theme::color_blend(
                        theme::kViceMagenta, theme::kViceOrange, pulse),
                    20 + pulse / 5),
                (std::max)(1, px(1)));
        } else {
            fill_round(
                dc, rect, px(3), p.nav_rest, p.nav_rest);
        }
    } else {
        fill_round(dc, rect, px(config_dialog_ui_style() == UiStyle::Game ? 4 : 8),
                   selected ? p.nav_selected : p.nav_rest,
                   selected ? p.nav_selected : p.nav_rest);
        if (selected) {
            RECT notch{
                rect.left + px(6), rect.top + px(9),
                rect.left + px(6) + px(3), rect.bottom - px(9)};
            HBRUSH accent = CreateSolidBrush(p.accent);
            if (accent) {
                const HGDIOBJ old = SelectObject(dc, accent);
                const HGDIOBJ null_pen = GetStockObject(NULL_PEN);
                const HGDIOBJ old_pen =
                    null_pen ? SelectObject(dc, null_pen) : nullptr;
                if (old && old != HGDI_ERROR &&
                    old_pen && old_pen != HGDI_ERROR) {
                    RoundRect(
                        dc, notch.left, notch.top, notch.right, notch.bottom,
                        px(2), px(2));
                }
                if (old_pen && old_pen != HGDI_ERROR) SelectObject(dc, old_pen);
                if (old && old != HGDI_ERROR) SelectObject(dc, old);
                delete_gdi_object(accent);
            }
        }
    }

    wchar_t text[128] = {};
    GetWindowTextW(
        draw.hwndItem, text, static_cast<int>(std::size(text)));
    wchar_t number[16] = {};
    wchar_t* label = text;
    if (wchar_t* split = wcschr(text, L'\t')) {
        const ptrdiff_t digits = split - text;
        if (digits > 0 && digits < 15) {
            wcsncpy_s(number, text, static_cast<size_t>(digits));
        }
        label = split + 1;
    }
    SelectObject(dc, control_font(draw.hwndItem));
    const int old_mode = SetBkMode(dc, TRANSPARENT);
    const COLORREF old_text_color = SetTextColor(
        dc, selected ? p.accent : p.muted_text);
    RECT number_rect{
        rect.left + px(16), rect.top,
        rect.left + px(16) + px(24), rect.bottom};
    DrawTextW(
        dc, number, -1, &number_rect,
        DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
    SetTextColor(
        dc,
        selected ? p.control_text : p.muted_text);
    RECT label_rect{
        rect.left + px(46), rect.top, rect.right - px(8), rect.bottom};
    // Soporte de etiqueta en DOS líneas ('\n' en el texto de la entrada,
    // tras el '\t' del número): cada línea se dibuja DT_SINGLELINE sin
    // elipsis, apiladas verticalmente y centradas dentro de su mitad del
    // botón de nav. Lo usan las entradas 04 "Captura y\ngrabación" (el
    // dueño la pidió en dos líneas porque no se veía completa) y 02
    // "Programas\nignorados" (en una sola línea quedaba recortada con
    // elipsis en ambos estilos: ~123-126 px de etiqueta para ~114 px de
    // botón). El número "NN" y todos los estados se conservan.
    if (wchar_t* line_break = wcschr(label, L'\n')) {
        const int first_length =
            static_cast<int>(line_break - label);
        const int half_height = (rect.bottom - rect.top) / 2;
        RECT first_line{
            label_rect.left, rect.top, label_rect.right,
            rect.top + half_height};
        RECT second_line{
            label_rect.left, rect.top + half_height, label_rect.right,
            rect.bottom};
        DrawTextW(
            dc, label, first_length, &first_line,
            DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
        DrawTextW(
            dc, line_break + 1, -1, &second_line,
            DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
    } else {
        DrawTextW(
            dc, label, -1, &label_rect,
            DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS |
                DT_NOPREFIX);
    }
    SetTextColor(dc, old_text_color);
    SetBkMode(dc, old_mode);
}

// ---------------------------------------------------------------------------
// Barra lateral Vice: noche en degradado, scanlines sutiles, cartel con
// aberración cromática (magenta/cian) y ráfagas de glitch, línea de
// horizonte en neón con resplandor animado.
// ---------------------------------------------------------------------------

void paint_vice_scanlines(HDC dc, const RECT& sidebar) {
    // Cada 5 px, una línea de 1 px apenas más clara que su fondo: textura
    // CRT de HUD retro sin ruido.
    const LONG height = sidebar.bottom - sidebar.top;
    if (height <= 1) return;
    for (LONG y = sidebar.top + 3; y < sidebar.bottom; y += 5) {
        const int percent = static_cast<int>(
            ((y - sidebar.top) * 100) / (height - 1));
        const COLORREF base = theme::color_blend(
            theme::kViceNightTop, theme::kViceNightBottom, percent);
        HBRUSH brush = CreateSolidBrush(
            theme::color_blend(base, RGB(0xFF, 0xFF, 0xFF), 4));
        if (!brush) continue;
        RECT line{sidebar.left, y, sidebar.right, y + 1};
        FillRect(dc, &line, brush);
        delete_gdi_object(brush);
    }
}

void paint_vice_horizon(HDC dc, const RECT& sidebar, int y) {
    // La franja de horizonte del cartel GTA VI: magenta→naranja→ámbar con
    // resplandor que respira por encima y por debajo.
    const DWORD now = GetTickCount();
    const int pulse = vice_pulse(now);
    RECT line{
        px(24), y, sidebar.right - px(24), y + (std::max)(2, px(2))};
    for (int i = 2; i >= 0; --i) {
        RECT glow = line;
        InflateRect(&glow, 0, i);
        paint_gradient(
            dc, glow,
            theme::color_blend(
                theme::kViceMagenta, theme::kViceNightTop, 82 - i * 4),
            theme::color_blend(
                theme::kViceAmber, theme::kViceNightTop, 82 - i * 4),
            false);
    }
    // Trazo nítido con la fase del pulso mezclando los tres neones.
    paint_gradient(
        dc, line,
        theme::color_blend(
            theme::kViceMagenta, theme::kViceOrange, pulse / 2),
        theme::color_blend(
            theme::kViceOrange, theme::kViceAmber, pulse / 2),
        false);
}

// ---------------------------------------------------------------------------
// Fondo de tarjeta bajo los steppers [−][valor][+].  La página nunca repinta
// el rect de un control hijo (WS_CLIPCHILDREN) y el borrado del BUTTON
// owner-draw usa el brush sólido de WM_CTLCOLORBTN: sobre la tarjeta Vice en
// degradado ese rectángulo sólido quedaba visible alrededor del glifo
// "−/+".  La rama is_stepper rellena el rect completo con la continuación
// exacta del fondo de la tarjeta antes de dibujar el círculo, de modo que
// cada WM_DRAWITEM es autocontenido (también limpia restos de estados
// previos como el anillo de foco).
// ---------------------------------------------------------------------------

// Rect de tarjeta en píxeles de dispositivo, con la misma expresión que
// draw_card_chrome (ConfigDialogPage.cpp).
RECT card_rect_px(const StageCardSpec& card) {
    int height = kCardHdrH;
    for (int i = 0; i < card.row_count; ++i) height += card.row_hs[i];
    height += kCardPadBottom;
    return RECT{
        px(card.x), px(card.y),
        px(card.x + card.w), px(card.y + height)};
}

// Tarjeta que contiene el centro del control, en coordenadas de su página, y
// su alto. Compartido por fill_card_backdrop y el color local de los STATIC.
bool vice_card_for_control(HWND control, RECT& card_rect, int& span) {
    if (!control) return false;
    HWND page = GetParent(control);
    if (!page) return false;
    SetLastError(ERROR_SUCCESS);
    const LONG_PTR page_data = GetWindowLongPtrW(page, GWLP_USERDATA);
    RECT local{};
    if (!GetWindowRect(control, &local)) return false;
    // Coordenadas del rect del control en la página contenedora:
    // MapWindowPoints devuelve 0 con desplazamiento nulo, mismo patrón que
    // draw_focus_rings (ConfigDialogPage.cpp).
    const int mapped = MapWindowPoints(
        HWND_DESKTOP, page, reinterpret_cast<POINT*>(&local), 2);
    const bool mapped_ok =
        mapped != 0 || GetLastError() == ERROR_SUCCESS;
    if (!mapped_ok || page_data < 1 || page_data > 7) return false;
    const auto& range = kPageCards[static_cast<int>(page_data) - 1];
    const POINT center{
        (local.left + local.right) / 2, (local.top + local.bottom) / 2};
    for (int i = 0; i < range.count; ++i) {
        const RECT candidate = card_rect_px(kStageCards[range.first + i]);
        if (PtInRect(&candidate, center)) {
            card_rect = candidate;
            span = static_cast<int>(candidate.bottom - candidate.top);
            return span > 0;
        }
    }
    return false;
}

void fill_card_backdrop(HDC dc, HWND control, const RECT& rect) {
    HBRUSH solid = config_dialog_card_brush();
    if (!solid) solid = GetSysColorBrush(COLOR_WINDOW);
    // Win11 claro/oscuro: la tarjeta es un rectángulo sólido pintado con
    // config_dialog_card_brush (draw_card_chrome); el mismo brush es la
    // continuación exacta del fondo.
    RECT card_rect{};
    int span = 0;
    if (config_dialog_ui_style() != UiStyle::Game || !control ||
        !vice_card_for_control(control, card_rect, span)) {
        FillRect(dc, &rect, solid);
        return;
    }
    if (span <= 2) {
        // Mismo caso especial que paint_bands: degradado de una sola pieza.
        HBRUSH from = CreateSolidBrush(theme::kViceCardHi);
        if (from) {
            FillRect(dc, &rect, from);
            DeleteObject(from);
        } else {
            FillRect(dc, &rect, solid);
        }
        return;
    }
    RECT local = rect;
    MapWindowPoints(
        control, GetParent(control),
        reinterpret_cast<POINT*>(&local), 2);
    // Bandas idénticas a paint_bands (ConfigDialogPage.cpp): paso span/96 y
    // color por índice de banda, para que el rect del control continúe el
    // degradado de la tarjeta píxel a píxel sin costura en su borde.
    const int step = (std::max)(1, span / 96);
    for (int y = rect.top; y < rect.bottom; ++y) {
        const int offset = y - rect.top;
        int index = (local.top - card_rect.top) + offset;
        index = index < 0 ? 0 : (index > span - 1 ? span - 1 : index);
        const int band = index - (index % step);
        const int percent = (band * 100) / (span - 1);
        RECT row{rect.left, y, rect.right, y + 1};
        HBRUSH brush = CreateSolidBrush(theme::color_blend(
            theme::kViceCardHi, theme::kViceCard, percent));
        if (!brush) continue;
        FillRect(dc, &row, brush);
        DeleteObject(brush);
    }
}

}

// Relleno público (ConfigDialogPage.cpp: slider propio) y color local de los
// STATIC sobre la tarjeta Vice.
void config_dialog_fill_card_backdrop(
    HDC dc, HWND control, const RECT& rect) {
    fill_card_backdrop(dc, control, rect);
}

bool config_dialog_vice_card_color(HWND control, COLORREF* color) {
    if (!color || !control) return false;
    if (config_dialog_ui_style() != UiStyle::Game) return false;
    RECT card_rect{};
    int span = 0;
    if (!vice_card_for_control(control, card_rect, span)) return false;
    if (span <= 2) {
        *color = theme::kViceCardHi;
        return true;
    }
    RECT local{};
    if (!GetWindowRect(control, &local)) return false;
    MapWindowPoints(
        HWND_DESKTOP, GetParent(control),
        reinterpret_cast<POINT*>(&local), 2);
    int index = static_cast<int>(
        (local.top + local.bottom) / 2 - card_rect.top);
    index = index < 0 ? 0 : (index > span - 1 ? span - 1 : index);
    const int step = (std::max)(1, span / 96);
    const int band = index - (index % step);
    const int percent = (band * 100) / (span - 1);
    *color = theme::color_blend(
        theme::kViceCardHi, theme::kViceCard, percent);
    return true;
}

void ConfigDialog::paint_background(HDC dc) {
    if (!dc || !dlg_) return;

    RECT client{};
    if (!GetClientRect(dlg_, &client)) return;
    if (!bg_brush_) bg_brush_ = CreateSolidBrush(bg_color_);
    FillRect(
        dc, &client,
        bg_brush_ ? bg_brush_ : GetSysColorBrush(COLOR_WINDOW));

    RECT sidebar{0, 0, px(kSidebarW), client.bottom};
    const bool game = ui_style_ == UiStyle::Game;
    if (game) {
        // Noche Vice: degradado vertical (violeta alto → negro profundo) y
        // scanlines sutiles.  El área de contenido permanece plana: los
        // STATIC de cabecera borran con bg_brush_ y un degradado dejaría
        // rectángulos visibles.
        paint_gradient(
            dc, sidebar,
            theme::kViceNightTop, theme::kViceNightBottom, true);
        paint_vice_scanlines(dc, sidebar);
    } else {
        if (!sidebar_brush_)
            sidebar_brush_ = CreateSolidBrush(sidebar_color_);
        if (sidebar_brush_) FillRect(dc, &sidebar, sidebar_brush_);
    }

    // Identidad de la barra lateral: wordmark pintado (sin controles) como
    // en las UI de consola. Petición del dueño: la cabecera izquierda dice
    // solo "CONFIGURACION" — se eliminaron el wordmark "STAGE", la tagline
    // "CONTROL DE MINIATURAS", el eyebrow "AJUSTES" y el pie "VICE EDITION
    // · v1.0". El resto de la decoración (horizonte de neón, halos) se
    // conserva.
    const int old_mode = SetBkMode(dc, TRANSPARENT);
    const COLORREF old_text = SetTextColor(
        dc, game ? accent_color_
                 : (dark_mode_ ? RGB(0xFF, 0xFF, 0xFF) : RGB(0x1B, 0x1B, 0x1B)));
    if (wordmark_font_) SelectObject(dc, wordmark_font_);
    RECT brand{px(24), px(24), px(kSidebarW) - px(8), px(56)};
    // Entrelínea adaptativo: el aire sobrante del cartel se reparte entre
    // los caracteres del wordmark (hasta px(5), el tracking del wordmark
    // antiguo) para que las 13 mayúsculas quepan completas en los 168 px
    // del cartel en ambos estilos, sin recortes ni elipsis.
    SIZE wordmark_extent{};
    int tracking = px(5);
    if (GetTextExtentPoint32W(
            dc, kSidebarWordmark, kSidebarWordmarkLength,
            &wordmark_extent) &&
        wordmark_extent.cx > 0) {
        const int room =
            brand.right - brand.left - wordmark_extent.cx;
        tracking = (std::clamp)(
            room / kSidebarWordmarkLength, 0, px(5));
    }
    SetTextCharacterExtra(dc, tracking);
    if (game) {
        // Cartel GTA VI: triple trazo cromático (cian y magenta por debajo,
        // texto claro encima) con sacudidas de glitch periódicas. Se
        // conserva el estilo del wordmark antiguo, ahora con
        // "CONFIGURACION".
        int glitch_dx = 0;
        int glitch_dy = 0;
        vice_glitch(GetTickCount(), glitch_dx, glitch_dy);
        const int layer = (std::max)(1, px(1));
        RECT cyan_layer =
            shifted_rect(brand, -layer - glitch_dx, -glitch_dy);
        RECT magenta_layer =
            shifted_rect(brand, layer + glitch_dx, layer + glitch_dy);
        SetTextColor(dc, theme::kViceCyan);
        DrawTextW(
            dc, kSidebarWordmark, -1, &cyan_layer,
            DT_SINGLELINE | DT_VCENTER | DT_LEFT);
        SetTextColor(dc, theme::kViceMagenta);
        DrawTextW(
            dc, kSidebarWordmark, -1, &magenta_layer,
            DT_SINGLELINE | DT_VCENTER | DT_LEFT);
        SetTextColor(dc, theme::kViceText);
        DrawTextW(
            dc, kSidebarWordmark, -1, &brand,
            DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    } else {
        DrawTextW(
            dc, kSidebarWordmark, -1, &brand,
            DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    }
    if (game) {
        // Línea de horizonte de neón separando la navegación del pie: el
        // "suelo" del cartel GTA VI, con resplandor que respira.
        paint_vice_horizon(dc, sidebar, client.bottom - px(54));
    }
    SetTextCharacterExtra(dc, 0);
    SetTextColor(dc, old_text);
    SetBkMode(dc, old_mode);
}

void ConfigDialog::draw_control(const DRAWITEMSTRUCT& draw) {
    if (!draw.hDC || !draw.hwndItem) return;
    if (draw.CtlType != ODT_BUTTON) return;

    HDC dc = draw.hDC;
    RECT rect = draw.rcItem;
    const int id = static_cast<int>(draw.CtlID);
    const bool pressed = (draw.itemState & ODS_SELECTED) != 0;
    const bool disabled = (draw.itemState & ODS_DISABLED) != 0;
    const bool focused = (draw.itemState & ODS_FOCUS) != 0;
    const StatePalette p = state_palette();

    const bool is_navigation =
        id >= IDC_NAV_HOME && id <= IDC_NAV_RECIENTES;
    const bool is_arrow = id == IDC_MT_PREV || id == IDC_MT_NEXT;
    const bool is_step_chip =
        id >= IDC_CAR_STEP_L0 && id <= IDC_CAR_STEP_L4;
    const bool is_style_card =
        id == IDC_STYLE_WIN11 || id == IDC_STYLE_GAME;
    const bool is_primary = id == IDC_OK;
    const bool is_apply = id == IDC_APPLY;
    const bool is_color_button = id == IDC_IMM_BG_COLOR;
    // Tanda D + Tanda E: botones planos dentro de tarjetas (Archivos
    // recientes y pestaña Captura y grabación). Como los steppers, rellenan
    // antes el rect completo con la continuación del fondo de la tarjeta
    // (fill_card_backdrop) para que el borrado sólido del BUTTON owner-draw
    // no deje el cuadrado visible sobre el degradado Vice (mismo criterio
    // que la tarjeta contenedora); en Win11 el relleno es inocuo.
    const bool is_card_button =
        id == IDC_REC_HOTKEY_CHANGE || id == IDC_REC_HOTKEY_CLEAR ||
        id == IDC_REC_SHOW_NOW ||
        id == IDC_CAP_HOTKEY_CHANGE || id == IDC_CAP_HOTKEY_CLEAR ||
        id == IDC_CAP_GRAB_HOTKEY_CHANGE || id == IDC_CAP_GRAB_HOTKEY_CLEAR ||
        id == IDC_CAP_TOGGLE || id == IDC_CAP_REC_TOGGLE ||
        // Tanda F · "Deshacer transparencia y fijado de ventanas" de la
        // pestaña Venta · Gestos (mismo patrón de botón plano de tarjeta).
        id == IDC_VENTA_REVERT_ALL;
    const bool is_stepper_minus =
        id >= kStepperMinusBase && id < kStepperMinusBase + 10000;
    const bool is_stepper_plus =
        id >= kStepperPlusBase && id < kStepperPlusBase + 10000;
    const bool is_stepper = is_stepper_minus || is_stepper_plus;
    const LONG_PTR toggle_state =
        GetWindowLongPtrW(draw.hwndItem, GWLP_USERDATA);
    const bool is_toggle = (toggle_state == 1 || toggle_state == 2);
    // Nav de 5 entradas contiguas: la pestaña 01 Multitarea agrupa las tres
    // diapositivas (pages_ 0..2), el resto mapea idx-2.
    const int active_nav = active_page_ <= 2 ? 0 : active_page_ - 2;
    int nav_page = -1;
    if (is_navigation) nav_page = id - IDC_NAV_HOME;
    const bool selected_navigation =
        is_navigation && nav_page >= 0 && active_nav == nav_page;

    if (is_navigation) {
        draw_navigation(dc, draw, selected_navigation, p);
        if (focused) {
            RECT ring = rect;
            InflateRect(&ring, -px(2), -px(2));
            draw_focus_ring(dc, ring, p.accent);
        }
        return;
    }

    if (is_arrow) {
        // Flecha circular del sector superior de la pestaña Multitarea:
        // sobre el fondo del diálogo (no de tarjeta).
        draw_arrow_button(dc, draw, p, bg_color_);
        return;
    }

    if (is_style_card) {
        draw_style_card(dc, draw, ui_style_ ==
            (id == IDC_STYLE_GAME ? UiStyle::Game : UiStyle::Win11), p);
        if (focused) draw_focus_ring(dc, rect, p.accent);
        return;
    }

    if (is_step_chip) {
        // Chip del selector segmentado "Pasos por rueda" (5 niveles, fila
        // "Pasos por rueda" de la tarjeta "Navegación con la rueda"). Como
        // los steppers, el rect completo se rellena primero con la
        // continuación del fondo de la tarjeta. Estados: normal (superficie
        // neutra), hover/pulsado (superficie presionada; el hover lo rastrea
        // el subclass de ConfigDialogPage.cpp) y seleccionado (acento del
        // tema: degradado de atardecer con neón en Vice, relleno de acento
        // en Win11). El nivel activo se deriva de cfg_.carousel.scroll_steps
        // con config_dialog_step_level.
        fill_card_backdrop(dc, draw.hwndItem, rect);
        const int level = id - IDC_CAR_STEP_L0;
        const bool selected =
            config_dialog_step_level(cfg_.carousel.scroll_steps) == level;
        const bool hovered = config_dialog_chip_hovered(draw.hwndItem);
        const int radius = px(p.corner_radius);
        if (selected && p.vice) {
            fill_gradient_round(
                dc, rect, radius,
                pressed
                    ? theme::color_blend(
                        theme::kViceMagenta, RGB(0, 0, 0), 25)
                    : theme::kViceMagenta,
                pressed
                    ? theme::color_blend(
                        theme::kViceOrange, RGB(0, 0, 0), 25)
                    : theme::kViceOrange,
                false,
                theme::kViceMagenta);
            neon_glow_round(dc, rect, radius, theme::kViceMagenta, p.surface);
        } else if (selected) {
            fill_round(
                dc, rect, radius,
                pressed ? p.accent_press : p.accent,
                pressed ? p.accent_press : p.accent);
        } else {
            const COLORREF fill =
                pressed || hovered ? p.surface_press : p.surface;
            fill_round(dc, rect, radius, fill, p.border);
        }
        wchar_t text[16] = {};
        GetWindowTextW(
            draw.hwndItem, text, static_cast<int>(std::size(text)));
        SelectObject(dc, control_font(draw.hwndItem));
        const int old_mode = SetBkMode(dc, TRANSPARENT);
        const COLORREF old_text = SetTextColor(
            dc,
            disabled ? p.disabled_text
                     : selected ? p.on_accent_text : p.control_text);
        DrawTextW(
            dc, text, -1, &rect,
            DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
        SetTextColor(dc, old_text);
        SetBkMode(dc, old_mode);
        if (focused) draw_focus_ring(dc, rect, p.accent);
        return;
    }

    if (is_toggle) {
        // Interruptor de píldora: igual que los steppers, el rect completo
        // se rellena primero con la continuación del fondo de la tarjeta
        // (o del fondo de página si el control no cuelga de una). Sin esto,
        // el borrado del BUTTON owner-draw con brush sólido dejaba un
        // cuadrado visible alrededor del texto y de la píldora sobre la
        // tarjeta Vice en degradado, en ambos estilos.
        fill_card_backdrop(dc, draw.hwndItem, rect);
        wchar_t text[256] = {};
        GetWindowTextW(
            draw.hwndItem, text, static_cast<int>(std::size(text)));
        const COLORREF text_color =
            disabled ? p.disabled_text : p.control_text;
        const int old_mode = SetBkMode(dc, TRANSPARENT);
        const COLORREF old_text = SetTextColor(dc, text_color);
        SelectObject(dc, control_font(draw.hwndItem));
        RECT label = rect;
        label.left += px(2);
        label.right -= px(56);
        DrawTextW(
            dc, text, -1, &label,
            DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        draw_switch(dc, rect, toggle_state == 2, p);
        SetTextColor(dc, old_text);
        SetBkMode(dc, old_mode);
        if (focused) draw_focus_ring(dc, rect, p.accent);
        return;
    }

    if (is_stepper) {
        // Botón circular "−/+" del stepper. Antes del círculo se rellena el
        // rect completo con la continuación del fondo de la tarjeta: la
        // página no repinta bajo los hijos (WS_CLIPCHILDREN) y el borrado del
        // sistema con brush sólido dejaba un cuadrado visible alrededor del
        // glifo sobre el degradado Vice. Con esto cada WM_DRAWITEM es
        // autocontenido: sin restos de estados previos ni del borrado.
        fill_card_backdrop(dc, draw.hwndItem, rect);
        const int cx = (rect.left + rect.right) / 2;
        const int cy = (rect.top + rect.bottom) / 2;
        const int r = (rect.bottom - rect.top) / 2 - px(1);
        fill_circle(
            dc, cx, cy, r, pressed ? p.surface_press : p.surface);
        if (p.vice && !disabled) {
            // Aro de neón fino alrededor del stepper.
            stroke_round(
                dc, RECT{cx - r, cy - r, cx + r, cy + r}, r * 2,
                theme::color_blend(
                    p.border, theme::kViceMagenta, 30),
                (std::max)(1, px(1)));
        }
        const COLORREF glyph_color =
            disabled ? p.disabled_text
                     : p.vice ? p.control_text : p.muted_text;
        const wchar_t glyph = is_stepper_plus ? L'+' : L'\x2212';
        SelectObject(dc, control_font(draw.hwndItem));
        const int old_mode = SetBkMode(dc, TRANSPARENT);
        const COLORREF old_text = SetTextColor(dc, glyph_color);
        RECT glyph_rect{cx - r, cy - r, cx + r, cy + r};
        DrawTextW(
            dc, &glyph, 1, &glyph_rect,
            DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
        SetTextColor(dc, old_text);
        SetBkMode(dc, old_mode);
        // Sin anillo de foco en los steppers: el botón se queda con el foco
        // tras el clic y cualquier anillo dibujado alrededor de un control de
        // 20x20 px se percibe como un artefacto pegado al glifo. El foco de
        // teclado se mantiene visible con el cambio de superficie al pulsar.
        return;
    }

    // Botones de acción: primario (Guardar) relleno de acento, resto en
    // superficie elevada.
    if (is_primary && p.vice) {
        // Botón Guardar Vice: relleno en degradado de atardecer, halo de
        // neón (interior, tras el relleno) y destello que recorre el botón
        // cada 2,4 s.
        const int pulse = vice_pulse(GetTickCount());
        const COLORREF hot = theme::color_blend(
            theme::kViceMagenta, theme::kViceOrange, pulse);
        fill_gradient_round(
            dc, rect, px(p.corner_radius),
            pressed ? theme::color_blend(
                theme::kViceMagenta, RGB(0, 0, 0), 25)
                    : theme::kViceMagenta,
            pressed ? theme::color_blend(
                theme::kViceOrange, RGB(0, 0, 0), 25)
                    : theme::kViceOrange,
            false,
            hot);
        neon_glow_round(
            dc, rect, px(p.corner_radius), hot,
            theme::color_blend(hot, theme::kViceMagenta, 55));
        // Destello: banda vertical clara que barre el ancho del botón.
        const int width = rect.right - rect.left;
        if (width > px(24)) {
            const int sweep =
                static_cast<int>((GetTickCount() % 2400) * width / 2400);
            const int band_w = (std::max)(px(6), width / 5);
            const int band_start =
                (std::min)(rect.left + sweep, rect.right - band_w / 2);
            RECT band{
                band_start, rect.top + px(2),
                band_start + band_w, rect.bottom - px(2)};
            HRGN clip = CreateRoundRectRgn(
                rect.left, rect.top, rect.right, rect.bottom,
                px(p.corner_radius) * 2, px(p.corner_radius) * 2);
            if (clip) {
                if (SelectClipRgn(dc, clip) != ERROR) {
                    paint_gradient(
                        dc, band,
                        theme::color_blend(hot, RGB(0xFF, 0xFF, 0xFF), 55),
                        theme::color_blend(hot, RGB(0xFF, 0xFF, 0xFF), 5),
                        false);
                    SelectClipRgn(dc, nullptr);
                }
                DeleteObject(clip);
            }
        }
        wchar_t text[128] = {};
        GetWindowTextW(
            draw.hwndItem, text, static_cast<int>(std::size(text)));
        SelectObject(dc, control_font(draw.hwndItem));
        const int old_mode = SetBkMode(dc, TRANSPARENT);
        const COLORREF old_text = SetTextColor(dc, RGB(0xFF, 0xFF, 0xFF));
        RECT text_rect = rect;
        DrawTextW(
            dc, text, -1, &text_rect,
            DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_END_ELLIPSIS |
                DT_NOPREFIX);
        SetTextColor(dc, old_text);
        SetBkMode(dc, old_mode);
        if (focused) draw_focus_ring(dc, rect, theme::kViceText);
        return;
    }

    COLORREF fill = p.surface;
    COLORREF outline = p.border;
    COLORREF text_color = p.control_text;
    if (is_card_button) {
        // Continuación del fondo de la tarjeta bajo el botón redondeado (la
        // esquina del fill_round no cubre los 4 puntos de las esquinas).
        fill_card_backdrop(dc, draw.hwndItem, rect);
    }
    if (is_primary) {
        fill = pressed ? p.accent_press : p.accent;
        outline = fill;
        text_color = p.on_accent_text;
    } else if (is_apply && p.vice) {
        // Aplicar: contorno de neón en lugar del gris estándar.
        fill = pressed ? p.surface_press : p.surface;
        outline = theme::color_blend(
            p.border, theme::kViceMagenta, 40);
        text_color = theme::color_blend(
            p.control_text, theme::kViceMagenta, 22);
    } else if (pressed) {
        fill = p.surface_press;
        outline = fill;
    }
    if (disabled) text_color = p.disabled_text;
    fill_round(dc, rect, px(p.corner_radius), fill, outline);

    wchar_t text[128] = {};
    GetWindowTextW(
        draw.hwndItem, text, static_cast<int>(std::size(text)));
    SelectObject(dc, control_font(draw.hwndItem));
    const int old_mode = SetBkMode(dc, TRANSPARENT);
    const COLORREF old_text = SetTextColor(dc, text_color);
    RECT text_rect = rect;
    if (is_color_button) {
        // Muestra del color inmersivo actual junto a la etiqueta.
        const uint32_t color = cfg_.immersive.background_color & 0xFFFFFF;
        const int swatch = px(14);
        RECT swatch_rect{
            rect.left + px(10),
            rect.top + ((rect.bottom - rect.top) - swatch) / 2,
            rect.left + px(10) + swatch,
            rect.top + ((rect.bottom - rect.top) + swatch) / 2};
        HBRUSH color_brush = CreateSolidBrush(RGB(
            (color >> 16) & 0xFF, (color >> 8) & 0xFF, color & 0xFF));
        if (color_brush) {
            FillRect(dc, &swatch_rect, color_brush);
            delete_gdi_object(color_brush);
        }
        HBRUSH border = CreateSolidBrush(p.border);
        if (border) {
            FrameRect(dc, &swatch_rect, border);
            delete_gdi_object(border);
        }
        text_rect.left += px(32);
        text_rect.right -= px(8);
    }
    DrawTextW(
        dc, text, -1, &text_rect,
        DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_END_ELLIPSIS |
            DT_NOPREFIX);
    SetTextColor(dc, old_text);
    SetBkMode(dc, old_mode);
    if (focused) draw_focus_ring(dc, rect, p.accent);
}

}
