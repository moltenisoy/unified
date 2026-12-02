#include "ConfigDialog.h"
#include "ConfigDialogInternal.h"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <commctrl.h>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <iterator>
#include <limits>
#include <memory>
#include <windowsx.h>

namespace stage {

static HBRUSH s_page_brush = nullptr;
static HBRUSH s_edit_brush = nullptr;
static HBRUSH s_card_brush = nullptr;
// Fondos de borrado de los botones owner-draw (WM_CTLCOLORBTN): cacheados
// en vez de borrar/recrear por mensaje (auditoría R5.245).
static HBRUSH s_btn_tab_brush = nullptr;
static HBRUSH s_btn_card_brush = nullptr;
static COLORREF s_page_color = RGB(0xF1, 0xF5, 0xF7);
static COLORREF s_card_color = RGB(0xFF, 0xFF, 0xFF);
static COLORREF s_edit_color = RGB(0xFA, 0xFC, 0xFD);
static COLORREF s_border_color = RGB(0xC7, 0xD6, 0xDC);
static COLORREF s_separator_color = RGB(0xE4, 0xE9, 0xEF);
static COLORREF s_page_text = RGB(0x12, 0x20, 0x2A);
static COLORREF s_muted_text = RGB(0x58, 0x6C, 0x78);
static COLORREF s_accent = RGB(0x00, 0x7C, 0x74);
static bool s_dark = false;
static UiStyle s_ui_style = UiStyle::Win11;
static UINT s_dpi = 96;
// Única fuente de página con consumidor (draw_card_chrome); las antiguas
// s_font_body/title/meta no tenían lector alguno (auditoría 166).
static HFONT s_font_section = nullptr;

namespace {

int px(int value) {
    const long long scaled =
        static_cast<long long>(value) *
        static_cast<long long>(s_dpi);
    const long long rounded =
        scaled >= 0 ? scaled + 48 : scaled - 48;
    const long long result = rounded / 96;
    return static_cast<int>((std::clamp)(
        result,
        static_cast<long long>((std::numeric_limits<int>::min)()),
        static_cast<long long>((std::numeric_limits<int>::max)())));
}

// kCardPadBottom vive en ConfigDialogInternal.h: draw_card_chrome y el
// cálculo del rect de tarjeta para el fondo de los steppers
// (ConfigDialogDrawing.cpp) comparten el mismo valor.

int stage_card_height(const StageCardSpec& card) {
    int height = kCardHdrH;
    for (int i = 0; i < card.row_count; ++i) {
        height += card.row_hs[i];
    }
    return height + kCardPadBottom;
}

void fill_round_rect(
    HDC dc,
    const RECT& rect,
    int radius,
    HBRUSH brush,
    HPEN pen) {
    const HGDIOBJ old_brush = brush ? SelectObject(dc, brush) : nullptr;
    const HGDIOBJ old_pen = pen ? SelectObject(dc, pen) : nullptr;
    const bool brush_selected =
        old_brush && old_brush != HGDI_ERROR;
    const bool pen_selected = old_pen && old_pen != HGDI_ERROR;
    if (brush_selected && pen_selected) {
        RoundRect(
            dc, rect.left, rect.top, rect.right, rect.bottom,
            radius, radius);
    }
    if (pen_selected && old_pen) SelectObject(dc, old_pen);
    if (brush_selected && old_brush) SelectObject(dc, old_brush);
}

void stroke_round_rect(
    HDC dc,
    const RECT& rect,
    int radius,
    COLORREF color,
    int thickness) {
    HPEN pen = CreatePen(PS_SOLID, (std::max)(1, thickness), color);
    if (!pen) return;
    const HGDIOBJ hollow = GetStockObject(HOLLOW_BRUSH);
    const HGDIOBJ old_brush =
        hollow ? SelectObject(dc, hollow) : nullptr;
    const HGDIOBJ old_pen = SelectObject(dc, pen);
    const bool brush_selected =
        old_brush && old_brush != HGDI_ERROR;
    const bool pen_selected =
        old_pen && old_pen != HGDI_ERROR;
    if (brush_selected && pen_selected) {
        RoundRect(
            dc, rect.left, rect.top, rect.right, rect.bottom,
            radius, radius);
    }
    if (pen_selected && old_pen) SelectObject(dc, old_pen);
    if (brush_selected && old_brush) SelectObject(dc, old_brush);
    DeleteObject(pen);
}

// Degradado vertical por bandas entre dos colores (efectos Vice).
void paint_bands(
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
            DeleteObject(brush);
        }
        return;
    }
    const int step = (std::max)(1, static_cast<int>(span / 96));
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
        DeleteObject(brush);
    }
}

// Relleno redondeado con degradado: recorte por región + bandas + borde.
void fill_gradient_card(
    HDC dc,
    const RECT& rect,
    int radius,
    COLORREF from,
    COLORREF to,
    COLORREF outline) {
    if (rect.right <= rect.left || rect.bottom <= rect.top) return;
    HRGN region = CreateRoundRectRgn(
        rect.left, rect.top, rect.right, rect.bottom,
        (std::max)(1, radius) * 2, (std::max)(1, radius) * 2);
    if (!region) {
        paint_bands(dc, rect, from, to, true);
        return;
    }
    const int clip_result = SelectClipRgn(dc, region);
    paint_bands(dc, rect, from, to, true);
    if (clip_result != ERROR) {
        SelectClipRgn(dc, nullptr);
    }
    HBRUSH border_brush = CreateSolidBrush(outline);
    if (border_brush) {
        FrameRgn(
            dc, region, border_brush,
            (std::max)(1, px(1)), (std::max)(1, px(1)));
        DeleteObject(border_brush);
    }
    DeleteObject(region);
}

// Esquina de cartel GTA VI: doble diagonal de neón (magenta y naranja)
// recortada dentro de la tarjeta, junto a la esquina superior derecha.
void draw_vice_corner(HDC dc, const RECT& rect) {
    const int inset = px(1);
    const int arm = px(14);
    const int right = rect.right - inset;
    const int top = rect.top + inset;
    HPEN pen = CreatePen(
        PS_SOLID, (std::max)(1, px(1)), theme::kViceMagenta);
    if (pen) {
        const HGDIOBJ old_pen = SelectObject(dc, pen);
        if (old_pen && old_pen != HGDI_ERROR) {
            MoveToEx(dc, right - arm, top, nullptr);
            LineTo(dc, right, top + arm);
            SelectObject(dc, old_pen);
        }
        DeleteObject(pen);
    }
    HPEN halo = CreatePen(
        PS_SOLID, (std::max)(1, px(1)),
        theme::color_blend(theme::kViceOrange, s_card_color, 35));
    if (halo) {
        const HGDIOBJ old_pen = SelectObject(dc, halo);
        if (old_pen && old_pen != HGDI_ERROR) {
            MoveToEx(dc, right - arm + px(3), top, nullptr);
            LineTo(dc, right, top + arm - px(3));
            SelectObject(dc, old_pen);
        }
        DeleteObject(halo);
    }
}

void draw_card_chrome(HDC dc, const StageCardSpec& card) {
    const int height = stage_card_height(card);
    const RECT rect{
        px(card.x), px(card.y),
        px(card.x + card.w), px(card.y + height)};
    if (s_ui_style == UiStyle::Game) {
        // Tarjeta Vice: degradado nocturno vertical, borde violeta y
        // esquina de cartel recortada en neón.
        fill_gradient_card(
            dc, rect, px(3),
            theme::kViceCardHi, theme::kViceCard, s_border_color);
        draw_vice_corner(dc, rect);
    } else {
        HBRUSH brush = config_dialog_card_brush();
        if (!brush) return;
        HPEN pen = CreatePen(
            PS_SOLID, (std::max)(1, px(1)), s_border_color);
        if (pen) {
            fill_round_rect(
                dc, rect, px(10), brush, pen);
            DeleteObject(pen);
        } else {
            FillRect(dc, &rect, brush);
        }
    }

    // Marca de sección: en Vice es una píldora vertical en degradado
    // magenta→naranja con halo; en Win11, la barra de acento clásica.
    RECT tick{
        rect.left + px(kCardPadX), rect.top + px(12),
        rect.left + px(kCardPadX) + px(3), rect.top + px(22)};
    if (s_ui_style == UiStyle::Game) {
        RECT halo = tick;
        InflateRect(&halo, px(1), px(1));
        HBRUSH halo_brush = CreateSolidBrush(
            theme::color_blend(
                theme::kViceMagenta, s_card_color, 72));
        if (halo_brush) {
            FillRect(dc, &halo, halo_brush);
            DeleteObject(halo_brush);
        }
        paint_bands(
            dc, tick,
            theme::color_blend(
                theme::kViceMagenta, theme::kViceOrange, 20),
            theme::kViceOrange, true);
    } else {
        HBRUSH accent = CreateSolidBrush(s_accent);
        if (accent) {
            const HGDIOBJ old = SelectObject(dc, accent);
            const HGDIOBJ null_pen = SelectObject(dc, GetStockObject(NULL_PEN));
            const bool selected = old && old != HGDI_ERROR &&
                null_pen && null_pen != HGDI_ERROR;
            if (selected) RoundRect(dc, tick.left, tick.top, tick.right, tick.bottom, px(2), px(2));
            if (null_pen && null_pen != HGDI_ERROR) SelectObject(dc, null_pen);
            if (old && old != HGDI_ERROR) SelectObject(dc, old);
            DeleteObject(accent);
        }
    }

    wchar_t header[128] = {};
    wcsncpy_s(header, card.header, _TRUNCATE);
    CharUpperBuffW(header, static_cast<DWORD>(wcslen(header)));
    if (s_font_section) SelectObject(dc, s_font_section);
    const int previous_mode = SetBkMode(dc, TRANSPARENT);
    const COLORREF previous_text = SetTextColor(dc, s_muted_text);
    SetTextCharacterExtra(dc, px(2));
    RECT text_rect{
        tick.right + px(10), rect.top + px(8),
        rect.right - px(kCardPadX), rect.top + px(26)};
    DrawTextW(
        dc, header, -1, &text_rect,
        DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    SetTextCharacterExtra(dc, 0);
    SetTextColor(dc, previous_text);
    SetBkMode(dc, previous_mode);

    // Separadores finos entre filas de ajuste.
    HPEN line_pen = CreatePen(
        PS_SOLID, (std::max)(1, px(1)), s_separator_color);
    if (line_pen) {
        const HGDIOBJ old_pen = SelectObject(dc, line_pen);
        if (old_pen && old_pen != HGDI_ERROR) {
            int y = card.y + kCardHdrH;
            for (int i = 0; i + 1 < card.row_count; ++i) {
                y += card.row_hs[i];
                MoveToEx(dc, px(card.x + kCardPadX), px(y), nullptr);
                LineTo(dc, px(card.x + card.w - kCardPadX), px(y));
            }
            SelectObject(dc, old_pen);
        }
        DeleteObject(line_pen);
    }
}

void draw_focus_rings(HWND window, HDC dc) {
    const HWND focused = GetFocus();
    if (!focused || !IsChild(window, focused)) return;

    wchar_t class_name[32] = {};
    if (GetClassNameW(
            focused, class_name,
            static_cast<int>(std::size(class_name))) <= 0) {
        return;
    }
    const bool is_edit = _wcsicmp(class_name, L"EDIT") == 0;
    const bool is_combo = _wcsicmp(class_name, L"COMBOBOX") == 0;
    if (!is_edit && !is_combo) return;

    RECT rect{};
    if (!GetWindowRect(focused, &rect)) return;
    SetLastError(ERROR_SUCCESS);
    MapWindowPoints(HWND_DESKTOP, window, reinterpret_cast<POINT*>(&rect), 2);
    InflateRect(&rect, px(3), px(3));
    stroke_round_rect(dc, rect, px(8), s_accent, (std::max)(2, px(1)));
}

void draw_list_borders(HWND window, HDC dc) {
    const int ids[] = {IDC_PROC_LIST, IDC_PROC_IGNLIST};
    for (int id : ids) {
        HWND list = FindWindowExW(window, nullptr, WC_LISTVIEWW, nullptr);
        for (; list; list = FindWindowExW(window, list, WC_LISTVIEWW, nullptr)) {
            if (GetDlgCtrlID(list) != id) continue;
            RECT rect{};
            if (!GetWindowRect(list, &rect)) break;
            SetLastError(ERROR_SUCCESS);
            MapWindowPoints(
                HWND_DESKTOP, window, reinterpret_cast<POINT*>(&rect), 2);
            InflateRect(&rect, px(2), px(2));
            stroke_round_rect(
                dc, rect, px(8), s_border_color, (std::max)(1, px(1)));
            break;
        }
    }
}

void paint_page(HWND window, HDC dc) {
    if (!window || !dc) return;

    RECT client{};
    if (!GetClientRect(window, &client)) {
        return;
    }
    if (!s_page_brush) {
        s_page_brush = CreateSolidBrush(s_page_color);
    }
    HBRUSH page_brush = s_page_brush;
    if (!page_brush) {
        page_brush = GetSysColorBrush(COLOR_WINDOW);
    }
    FillRect(dc, &client, page_brush);

    SetLastError(ERROR_SUCCESS);
    const LONG_PTR page_data =
        GetWindowLongPtrW(window, GWLP_USERDATA);
    if (page_data == 0 && GetLastError() != ERROR_SUCCESS) {
        return;
    }
    // Páginas reales: 1..7 (0..2 diapositivas Multitarea + 4 pestañas). El
    // host recortador de diapositivas usa kSlideHostUserData (100) y pinta
    // solo el fondo de página, sin tarjetas.
    if (page_data < 1 || page_data > 7) return;
    const int page = static_cast<int>(page_data - 1);
    if (page < 0 || page >= 7) return;

    const auto& range = kPageCards[page];
    for (int i = 0; i < range.count; ++i) {
        draw_card_chrome(dc, kStageCards[range.first + i]);
    }
    draw_list_borders(window, dc);
    draw_focus_rings(window, dc);
}

}  // namespace

// ---------------------------------------------------------------------------
// Slider propio: pista fina con relleno de acento y perilla circular,
// imitando el lenguaje de Steam Deck / PS5. Acepta los mensajes TBM_*
// que ya usa el diálogo para que el resto del código no cambie.
// ---------------------------------------------------------------------------

struct SliderState {
    int lo = 0;
    int hi = 100;
    int pos = 0;
    bool dragging = false;
};

SliderState* slider_state(HWND window) {
    return reinterpret_cast<SliderState*>(
        GetWindowLongPtrW(window, GWLP_USERDATA));
}

void slider_notify_parent(HWND window) {
    HWND parent = GetParent(window);
    if (!parent) return;
    const SliderState* state = slider_state(window);
    if (!state) return;
    SendMessageW(
        parent,
        WM_HSCROLL,
        MAKEWPARAM(TB_THUMBPOSITION, state->pos),
        reinterpret_cast<LPARAM>(window));
}

void slider_set_pos(HWND window, int pos, bool redraw) {
    SliderState* state = slider_state(window);
    if (!state) return;
    state->pos = (std::clamp)(pos, state->lo, state->hi);
    if (redraw) InvalidateRect(window, nullptr, TRUE);
}

int slider_pos_from_x(HWND window, int x) {
    const SliderState* state = slider_state(window);
    if (!state) return 0;
    RECT client{};
    if (!GetClientRect(window, &client)) return state->pos;
    const int margin = px(10);
    const int track = client.right - client.left - margin * 2;
    if (track <= 0) return state->pos;
    const double ratio = static_cast<double>(x - margin) / track;
    const int span = state->hi - state->lo;
    return state->lo + static_cast<int>(std::lround(
        (std::clamp)(ratio, 0.0, 1.0) * span));
}

void slider_paint(HWND window, HDC dc) {
    const SliderState* state = slider_state(window);
    if (!state) return;
    RECT client{};
    if (!GetClientRect(window, &client)) return;

    // El slider vive sobre una tarjeta: replica su fondo. En Vice se pinta la
    // continuación exacta del degradado (antes era un rect plano del tono
    // inferior visible contra la tarjeta).
    config_dialog_fill_card_backdrop(dc, window, client);

    const int center_y = (client.top + client.bottom) / 2;
    const int margin = px(10);
    const int track_left = client.left + margin;
    const int track_right = client.right - margin;
    const int track_h = (std::max)(3, px(4));
    RECT track{
        track_left, center_y - track_h / 2,
        track_right, center_y + track_h / 2 + track_h % 2};
    int span = state->hi - state->lo;
    if (span <= 0) span = 1;
    const double ratio =
        static_cast<double>(state->pos - state->lo) / span;
    const int thumb_x = track_left + static_cast<int>(std::lround(
        ratio * (track_right - track_left)));

    HPEN null_pen = CreatePen(PS_NULL, 0, 0);
    const bool vice = s_ui_style == UiStyle::Game;
    HBRUSH track_brush = CreateSolidBrush(
        vice ? RGB(0x2C, 0x18, 0x46)
            : s_dark ? RGB(0x45, 0x45, 0x45) : RGB(0xD5, 0xD5, 0xD5));
    HBRUSH fill_brush = CreateSolidBrush(s_accent);
    const HGDIOBJ old_pen =
        null_pen ? SelectObject(dc, null_pen) : nullptr;
    if (track_brush) {
        const HGDIOBJ old = SelectObject(dc, track_brush);
        if (old && old != HGDI_ERROR)
            RoundRect(dc, track.left, track.top, track.right, track.bottom,
                      track_h, track_h);
        if (old && old != HGDI_ERROR) SelectObject(dc, old);
    }
    if (thumb_x > track_left) {
        if (vice && fill_brush) {
            // Relleno del carril en degradado magenta→naranja: la firma
            // del atardecer Vice en los sliders.
            RECT fill{
                track.left, track.top, thumb_x, track.bottom};
            paint_bands(
                dc, fill, theme::kViceMagenta, theme::kViceOrange, false);
        } else if (fill_brush) {
            const HGDIOBJ old = SelectObject(dc, fill_brush);
            if (old && old != HGDI_ERROR)
                RoundRect(dc, track.left, track.top, thumb_x, track.bottom,
                          track_h, track_h);
            if (old && old != HGDI_ERROR) SelectObject(dc, old);
        }
    }
    if (track_brush) DeleteObject(track_brush);
    if (fill_brush) DeleteObject(fill_brush);

    // Perilla: disco claro con anillo de acento (en Vice, con halo cálido).
    const int r = px(7);
    if (vice) {
        HBRUSH halo = CreateSolidBrush(theme::color_blend(
            theme::kViceMagenta, s_card_color, 68));
        if (halo) {
            const HGDIOBJ old = SelectObject(dc, halo);
            if (old && old != HGDI_ERROR) {
                Ellipse(dc, thumb_x - r - px(2), center_y - r - px(2),
                        thumb_x + r + px(2), center_y + r + px(2));
            }
            if (old && old != HGDI_ERROR) SelectObject(dc, old);
            DeleteObject(halo);
        }
    }
    HBRUSH knob = CreateSolidBrush(
        s_dark ? RGB(0xF4, 0xF7, 0xFB) : RGB(0xFF, 0xFF, 0xFF));
    if (knob) {
        const HGDIOBJ old = SelectObject(dc, knob);
        if (old && old != HGDI_ERROR) {
            Ellipse(dc, thumb_x - r, center_y - r, thumb_x + r, center_y + r);
        }
        if (old && old != HGDI_ERROR) SelectObject(dc, old);
        DeleteObject(knob);
    }
    HPEN ring_pen = CreatePen(
        PS_SOLID, (std::max)(1, px(2)),
        vice ? theme::kViceMagenta : s_accent);
    if (ring_pen) {
        const HGDIOBJ old = SelectObject(dc, ring_pen);
        const HGDIOBJ hollow = SelectObject(dc, GetStockObject(HOLLOW_BRUSH));
        if (old && old != HGDI_ERROR && hollow && hollow != HGDI_ERROR) {
            Ellipse(dc, thumb_x - r, center_y - r, thumb_x + r, center_y + r);
        }
        if (hollow && hollow != HGDI_ERROR) SelectObject(dc, hollow);
        if (old && old != HGDI_ERROR) SelectObject(dc, old);
        DeleteObject(ring_pen);
    }
    if (GetFocus() == window) {
        RECT focus{client.left, center_y - r - px(4),
                   client.right, center_y + r + px(4)};
        stroke_round_rect(
            dc, focus, px(10), s_accent, (std::max)(1, px(1)));
    }
    if (null_pen) {
        // Restaurar el lápiz original deja a null_pen fuera del DC; no
        // re-seleccionarlo (la re-selección dejaba el DeleteObject en
        // fracaso y filtraba un HPEN por WM_PAINT — auditoría R5.241).
        if (old_pen && old_pen != HGDI_ERROR) {
            SelectObject(dc, old_pen);
        }
        DeleteObject(null_pen);
    }
}

LRESULT CALLBACK config_dialog_slider_proc(
    HWND window,
    UINT message,
    WPARAM wparam,
    LPARAM lparam) try {
    switch (message) {
    case WM_CREATE: {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
        if (!create) return -1;
        auto* state = new (std::nothrow) SliderState();
        if (!state) return -1;
        SetWindowLongPtrW(
            window, GWLP_USERDATA,
            reinterpret_cast<LONG_PTR>(state));
        return 0;
    }
    case TBM_SETRANGE: {
        SliderState* state = slider_state(window);
        if (state) {
            state->lo = static_cast<short>(LOWORD(lparam));
            state->hi = static_cast<short>(HIWORD(lparam));
            if (state->lo > state->hi) std::swap(state->lo, state->hi);
            state->pos = (std::clamp)(state->pos, state->lo, state->hi);
            if (wparam) InvalidateRect(window, nullptr, TRUE);
        }
        return 0;
    }
    case TBM_SETPOS: {
        slider_set_pos(window, static_cast<int>(lparam), wparam != 0);
        return 0;
    }
    case TBM_GETPOS:
        if (const SliderState* state = slider_state(window)) {
            return state->pos;
        }
        return 0;
    case WM_LBUTTONDOWN: {
        SetCapture(window);
        if (SliderState* state = slider_state(window)) state->dragging = true;
        slider_set_pos(
            window, slider_pos_from_x(window, GET_X_LPARAM(lparam)), TRUE);
        slider_notify_parent(window);
        SetFocus(window);
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (slider_state(window) &&
            slider_state(window)->dragging &&
            GetCapture() == window) {
            slider_set_pos(
                window, slider_pos_from_x(window, GET_X_LPARAM(lparam)), TRUE);
            slider_notify_parent(window);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        if (GetCapture() == window) ReleaseCapture();
        if (SliderState* state = slider_state(window)) state->dragging = false;
        return 0;
    }
    case WM_KEYDOWN: {
        const SliderState* state = slider_state(window);
        if (!state) break;
        const int span = (std::max)(1, (state->hi - state->lo) / 20);
        int delta = 0;
        switch (wparam) {
        case VK_LEFT: case VK_DOWN: delta = -1; break;
        case VK_RIGHT: case VK_UP: delta = 1; break;
        case VK_HOME: slider_set_pos(window, state->lo, TRUE);
            slider_notify_parent(window); return 0;
        case VK_END: slider_set_pos(window, state->hi, TRUE);
            slider_notify_parent(window); return 0;
        default: return 0;
        }
        slider_set_pos(
            window,
            slider_state(window)->pos + delta * span,
            TRUE);
        slider_notify_parent(window);
        return 0;
    }
    case WM_GETDLGCODE:
        return DLGC_WANTARROWS;
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        InvalidateRect(window, nullptr, TRUE);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(window, &paint);
        if (!dc) return 0;
        slider_paint(window, dc);
        EndPaint(window, &paint);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_DESTROY: {
        auto* state = slider_state(window);
        delete state;
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        return 0;
    }
    }
    return DefWindowProcW(window, message, wparam, lparam);
} catch (...) {
    return message == WM_CREATE ? -1 : 0;
}

bool config_dialog_register_slider(HINSTANCE instance) {
    if (!instance) return false;
    WNDCLASSW wc{};
    // CS_HREDRAW|CS_VREDRAW: al reescalar por cambio de DPI la ventana se
    // invalida entera y no quedan pixeles viejos del tamano anterior.
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = config_dialog_slider_proc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursor(nullptr, IDC_HAND);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = L"StageSlider";
    if (RegisterClassW(&wc)) return true;
    if (GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    WNDCLASSW existing{};
    return GetClassInfoW(instance, wc.lpszClassName, &existing) &&
           existing.lpfnWndProc == config_dialog_slider_proc;
}

namespace {

constexpr UINT_PTR kStepperEraseSubclassId = 2;

// El BUTTON owner-draw borra su fondo con el brush sólido de WM_CTLCOLORBTN
// antes de cada WM_DRAWITEM; sobre la tarjeta Vice en degradado ese
// rectángulo sólido quedaba visible alrededor del glifo "−/+" justo al
// pulsar el botón (la página no repinta bajo los hijos por WS_CLIPCHILDREN).
// Los steppers declaran su rect como ya borrado (return 1): el único pintor
// de su rect pasa a ser la rama is_stepper de draw_control, que rellena el
// rect completo con la continuación del fondo de la tarjeta.
LRESULT CALLBACK config_dialog_stepper_erase_proc(
    HWND window,
    UINT message,
    WPARAM wparam,
    LPARAM lparam,
    UINT_PTR subclass_id,
    DWORD_PTR ref_data) {
    (void)subclass_id;
    (void)ref_data;
    if (message == WM_ERASEBKGND) return 1;
    return DefSubclassProc(window, message, wparam, lparam);
}

}  // namespace

bool config_dialog_install_stepper_erase(HWND button) {
    if (!button || !IsWindow(button)) return false;
    return SetWindowSubclass(
               button,
               config_dialog_stepper_erase_proc,
               kStepperEraseSubclassId,
               0) != FALSE;
}

namespace {

// Hover de los chips del selector segmentado "Pasos por rueda": los BUTTON
// owner-draw no exponen estado de hover en DRAWITEMSTRUCT, así que un
// subclass ligero (mismo patrón que el borrado de los steppers) rastrea
// WM_MOUSEMOVE/WM_MOUSELEAVE con TrackMouseEvent y guarda la última chip
// bajo el cursor; draw_control la consulta para pintar el estado hover.
constexpr UINT_PTR kStepChipSubclassId = 5;
HWND s_step_chip_hovered = nullptr;

LRESULT CALLBACK config_dialog_step_chip_proc(
    HWND window,
    UINT message,
    WPARAM wparam,
    LPARAM lparam,
    UINT_PTR subclass_id,
    DWORD_PTR ref_data) {
    (void)subclass_id;
    (void)ref_data;
    switch (message) {
    case WM_MOUSEMOVE:
        if (s_step_chip_hovered != window) {
            const HWND previous = s_step_chip_hovered;
            s_step_chip_hovered = window;
            if (previous) InvalidateRect(previous, nullptr, TRUE);
            InvalidateRect(window, nullptr, TRUE);
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window, 0};
            TrackMouseEvent(&track);
        }
        break;
    case WM_MOUSELEAVE:
        if (s_step_chip_hovered == window) {
            s_step_chip_hovered = nullptr;
            InvalidateRect(window, nullptr, TRUE);
        }
        break;
    case WM_NCDESTROY:
        if (s_step_chip_hovered == window) s_step_chip_hovered = nullptr;
        break;
    }
    return DefSubclassProc(window, message, wparam, lparam);
}

}  // namespace

bool config_dialog_install_chip_hover(HWND chip) {
    if (!chip || !IsWindow(chip)) return false;
    return SetWindowSubclass(
               chip,
               config_dialog_step_chip_proc,
               kStepChipSubclassId,
               0) != FALSE;
}

bool config_dialog_chip_hovered(HWND control) {
    return control && s_step_chip_hovered == control;
}

int config_dialog_step_level(int scroll_steps) {
    // Snap al nivel más cercano de kCarouselStepLevels {60,120,180,240,300}:
    // nivel = scroll_steps/60 - 1 redondeado al entero más próximo (los
    // valores equidistantes, 90 y 150, van al nivel superior). El clamp
    // cubre el rango completo 1..10000 que fija Config.cpp.
    const double level =
        static_cast<double>(scroll_steps) / 60.0 - 1.0;
    return (std::clamp)(
        static_cast<int>(std::llround(level)), 0, 4);
}

namespace {

// ---------------------------------------------------------------------------
// Especificaciones numéricas (spin) compartidas por los steppers dibujados.
// ---------------------------------------------------------------------------
struct SpinSpec {
    int id;
    bool decimal;
    double lo;
    double hi;
    double step;
};

constexpr SpinSpec kSpinSpecs[] = {
    {IDC_CAR_SMOOTH, true,
     kCarouselSmoothnessMin, kCarouselSmoothnessMax, 0.10},
    // El stepper IDC_CAR_STEPS ("Pasos por rueda") se sustituyó por el
    // selector segmentado IDC_CAR_STEP_L0..L4: ya no hay edit ni spec spin.
    {IDC_CAR_WHEELZONE, false, 1.0, 10000.0, 10.0},
    {IDC_CAR_ZOOMF, true, 1.0, 10.0, 0.10},
    {IDC_TH_SP, false, 0.0, 10000.0, 4.0},
    {IDC_TH_MG, false, 0.0, 10000.0, 4.0},
    {IDC_TH_BTHICK, false, 0.0, 500.0, 1.0},
    {IDC_ACT_DEPTH, false, 1.0, 10000.0, 10.0},
    {IDC_ACT_DELAY, false, 1.0, 3600000.0, 25.0},
    {IDC_ACT_HOLD_SECS, true, 0.25, 2.0, 0.25},
    {IDC_IMM_BG_OPACITY, true, 0.0, 1.0, 0.05},
    {IDC_CAP_MAXMB, false, 0.0, 1000000.0, 1.0},
    {IDC_REC_MAXFILES, false, 1.0, 500.0, 1.0},
    {IDC_REC_REFRESH, false, 10.0, 86400.0, 10.0},
    {IDC_REC_HOLD, true, 0.25, 2.0, 0.25},
};

const SpinSpec* find_spin_spec(int edit_id) {
    for (const SpinSpec& spec : kSpinSpecs) {
        if (spec.id == edit_id) return &spec;
    }
    return nullptr;
}

bool parse_decimal_strict(const wchar_t* text, double& value) {
    if (!text) return false;
    // Coma decimal: en teclado español "0,82" debe valer 0.82. wcstod con
    // locale "C" corta en la coma y el valor se descartaba (caía al mínimo
    // del spec). Se normaliza a punto antes de parsear; un segundo
    // separador sigue siendo inválido porque wcstod deja de leer.
    wchar_t normalized[64] = {};
    size_t length = 0;
    for (; text[length] != L'\0'; ++length) {
        if (length + 1 >= std::size(normalized)) return false;
        normalized[length] =
            text[length] == L',' ? L'.' : text[length];
    }
    normalized[length] = L'\0';
    wchar_t* end = nullptr;
    errno = 0;
    const double parsed = std::wcstod(normalized, &end);
    if (end == normalized || errno == ERANGE || !std::isfinite(parsed)) {
        return false;
    }
    while (*end && std::iswspace(*end)) ++end;
    if (*end != L'\0') return false;
    value = parsed;
    return true;
}

bool parse_integer_strict(
    const wchar_t* text, long long& value) {
    if (!text) return false;
    wchar_t* end = nullptr;
    errno = 0;
    const long long parsed = std::wcstoll(text, &end, 10);
    if (end == text || errno == ERANGE) return false;
    while (*end && std::iswspace(*end)) ++end;
    if (*end != L'\0') return false;
    value = parsed;
    return true;
}

bool read_numeric_text(
    HWND edit,
    wchar_t (&buffer)[64]) {
    if (!edit) return false;

    SetLastError(ERROR_SUCCESS);
    const int length = GetWindowTextLengthW(edit);
    const DWORD length_error = GetLastError();
    if (length < 0 ||
        (length == 0 && length_error != ERROR_SUCCESS)) {
        return false;
    }
    if (length >= static_cast<int>(std::size(buffer))) {
        return false;
    }

    const int copied = GetWindowTextW(
        edit,
        buffer,
        static_cast<int>(std::size(buffer)));
    if (copied != length) {
        return false;
    }
    return true;
}

LRESULT forward_to_config_dialog(
    HWND window,
    UINT message,
    WPARAM wparam,
    LPARAM lparam) {
    HWND parent = window ? GetParent(window) : nullptr;
    if (!parent) {
        return 0;
    }
    return SendMessageW(parent, message, wparam, lparam);
}

}  // namespace

static bool release_brush(HBRUSH& brush) {
    if (!brush) return true;

    if (DeleteObject(brush)) {
        brush = nullptr;
        return true;
    }
    return false;
}

void config_dialog_nudge_value(HWND edit, int edit_id, double direction) {
    const SpinSpec* spec = find_spin_spec(edit_id);
    if (!edit || !spec) return;

    wchar_t buffer[64] = {};
    if (!read_numeric_text(edit, buffer)) return;

    const double adjustment = direction * spec->step;
    if (spec->decimal) {
        double current = spec->lo;
        parse_decimal_strict(buffer, current);
        const double next = (std::clamp)(
            current + adjustment, spec->lo, spec->hi);
        wchar_t output[32] = {};
        const int formatted =
            swprintf(output, std::size(output), L"%.3f", next);
        if (formatted < 0 ||
            formatted >= static_cast<int>(std::size(output))) {
            return;
        }
        SetWindowTextW(edit, output);
    } else {
        long long parsed =
            static_cast<long long>(std::llround(spec->lo));
        parse_integer_strict(buffer, parsed);
        const double current = static_cast<double>(parsed);
        const long next = static_cast<long>(std::llround(
            (std::clamp)(
                current + adjustment,
                spec->lo,
                spec->hi)));
        wchar_t output[32] = {};
        const int formatted =
            swprintf(output, std::size(output), L"%ld", next);
        if (formatted < 0 ||
            formatted >= static_cast<int>(std::size(output))) {
            return;
        }
        SetWindowTextW(edit, output);
    }
}

static HBRUSH create_solid_brush(COLORREF color) {
    return CreateSolidBrush(color);
}

int config_dialog_px(int value) {
    return px(value);
}

bool config_dialog_dark_palette() {
    return s_dark;
}

void config_dialog_set_page_palette(COLORREF bg,
                                    COLORREF card,
                                    COLORREF border,
                                    COLORREF text,
                                    COLORREF muted,
                                    COLORREF accent,
                                    bool dark,
                                    UINT dpi) {
    // Los brushes nuevos se crean ANTES de tocar el estado y se intercambian
    // en bloque: si DeleteObject fallase no quedaria media paleta (brush con
    // color viejo junto a border/text/accent nuevos). Los viejos se liberan
    // al final; si la creacion falla, la paleta vigente no se altera.
    const COLORREF next_edit_color =
        s_ui_style == UiStyle::Game
            ? RGB(0x14, 0x0A, 0x24)
            : dark ? RGB(0x38, 0x38, 0x38) : RGB(0xFA, 0xFA, 0xFA);
    HBRUSH next_page = create_solid_brush(bg);
    HBRUSH next_card = create_solid_brush(card);
    HBRUSH next_edit = create_solid_brush(next_edit_color);
    if (!next_page || !next_card || !next_edit) {
        release_brush(next_page);
        release_brush(next_card);
        release_brush(next_edit);
        return;
    }
    HBRUSH old_page = s_page_brush;
    HBRUSH old_card = s_card_brush;
    HBRUSH old_edit = s_edit_brush;
    s_page_brush = next_page;
    s_card_brush = next_card;
    s_edit_brush = next_edit;
    release_brush(old_page);
    release_brush(old_card);
    release_brush(old_edit);
    s_page_color = bg;
    s_card_color = card;
    s_edit_color = next_edit_color;
    // Los fondos de botón dependen de los colores que cambian aquí:
    // liberarlos para que se recreen con la paleta vigente.
    release_brush(s_btn_tab_brush);
    release_brush(s_btn_card_brush);
    s_border_color = border;
    s_page_text = text;
    s_muted_text = muted;
    s_accent = accent;
    s_dark = dark;
    s_dpi = dpi ? dpi : 96;
    s_separator_color =
        s_ui_style == UiStyle::Game
            ? RGB(0x2A, 0x15, 0x46)
            : dark ? RGB(0x38, 0x38, 0x38) : RGB(0xE8, 0xE8, 0xE8);
}

UiStyle config_dialog_ui_style() {
    return s_ui_style;
}

void config_dialog_set_ui_style(UiStyle style) {
    s_ui_style = style;
}

void config_dialog_set_page_fonts(HFONT section) {
    s_font_section = section;
}

void config_dialog_release_page_brush() {
    release_brush(s_page_brush);
    release_brush(s_edit_brush);
    release_brush(s_card_brush);
    release_brush(s_btn_tab_brush);
    release_brush(s_btn_card_brush);
}

HBRUSH config_dialog_card_brush() {
    if (!s_card_brush) {
        s_card_brush = create_solid_brush(s_card_color);
    }
    return s_card_brush;
}

COLORREF config_dialog_edit_color() {
    return s_edit_color;
}

HBRUSH config_dialog_edit_brush() {
    if (!s_edit_brush) {
        s_edit_brush = create_solid_brush(s_edit_color);
    }
    return s_edit_brush;
}

bool config_dialog_has_spin_spec(int edit_id) {
    return find_spin_spec(edit_id) != nullptr;
}

bool config_dialog_numeric_text_valid(
    int edit_id, const std::wstring& text) {
    const SpinSpec* spec = find_spin_spec(edit_id);
    if (!spec) return true;
    // Parseo estricto (coma decimal admitida) Y rango del spec: un valor
    // fuera de rango se avisa en vez de recortarse en silencio al mínimo.
    if (spec->decimal) {
        double value = 0.0;
        if (!parse_decimal_strict(text.c_str(), value)) return false;
        return value >= spec->lo && value <= spec->hi;
    }
    long long value = 0;
    if (!parse_integer_strict(text.c_str(), value)) return false;
    const double as_double = static_cast<double>(value);
    return as_double >= spec->lo && as_double <= spec->hi;
}

LRESULT CALLBACK config_dialog_page_proc(
    HWND window,
    UINT message,
    WPARAM wparam,
    LPARAM lparam) try {
    switch (message) {
    case WM_COMMAND:
    case WM_DRAWITEM:
    case WM_MEASUREITEM:
    case WM_VSCROLL:
    case WM_HSCROLL:
    case WM_KEYDOWN:
        return forward_to_config_dialog(
            window, message, wparam, lparam);
    case WM_GETDLGCODE:
        // IsDialogMessageW descarta las flechas si la ventana con el foco no
        // las pide (DLGC_WANTARROWS). Las páginas las piden para que el
        // WM_KEYDOWN —reenviado al diálogo por el caso de arriba— cambie de
        // diapositiva Multitarea cuando el foco está en el fondo de la
        // página. TAB y ENTER no se ven afectados (DLGC_WANTARROWS solo
        // concierne a las flechas).
        return DLGC_WANTARROWS;
    case WM_NOTIFY:
        return forward_to_config_dialog(
            window, message, wparam, lparam);
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(window, &paint);
        if (!dc) {
            return 0;
        }
        try {
            paint_page(window, dc);
        } catch (...) {
            EndPaint(window, &paint);
            throw;
        }
        EndPaint(window, &paint);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_CTLCOLORSTATIC: {
        HDC dc = reinterpret_cast<HDC>(wparam);
        if (!dc) {
            return DefWindowProcW(
                window, message, wparam, lparam);
        }
        HWND control = reinterpret_cast<HWND>(lparam);
        const LONG_PTR role = control
            ? GetWindowLongPtrW(control, GWLP_USERDATA)
            : 0;
        COLORREF foreground =
            role == kTextMuted
                ? s_muted_text
                : role == kTextAccent
                    ? s_accent
                    : s_page_text;
        // Vice: sobre la tarjeta en degradado, el brush sólido del tono
        // inferior dejaba un rectángulo plano alrededor del texto (P1). El
        // STATIC solo admite un brush, así que se usa DC_BRUSH con el color
        // exacto del degradado en su posición: el rectángulo desaparece sin
        // tocar la estética. En Win11 se conserva el brush de tarjeta.
        if (s_ui_style == UiStyle::Game && control) {
            COLORREF local = s_card_color;
            if (config_dialog_vice_card_color(control, &local)) {
                SetTextColor(dc, foreground);
                SetDCBrushColor(dc, local);
                SetBkColor(dc, local);
                SetBkMode(dc, OPAQUE);
                return reinterpret_cast<LRESULT>(
                    GetStockObject(DC_BRUSH));
            }
        }
        HBRUSH brush = config_dialog_card_brush();
        COLORREF background = s_card_color;
        if (!brush) {
            brush = GetSysColorBrush(COLOR_WINDOW);
            foreground = GetSysColor(COLOR_WINDOWTEXT);
            background = GetSysColor(COLOR_WINDOW);
        }
        SetTextColor(dc, foreground);
        SetBkColor(dc, background);
        SetBkMode(dc, OPAQUE);
        return reinterpret_cast<LRESULT>(brush);
    }
    case WM_CTLCOLORDLG: {
        HDC dc = reinterpret_cast<HDC>(wparam);
        if (!dc) {
            return DefWindowProcW(
                window, message, wparam, lparam);
        }
        if (!s_page_brush) {
            s_page_brush = create_solid_brush(s_page_color);
        }
        SetTextColor(dc, s_page_text);
        SetBkColor(dc, s_page_color);
        SetBkMode(dc, TRANSPARENT);
        return reinterpret_cast<LRESULT>(
            s_page_brush ? s_page_brush : GetSysColorBrush(COLOR_WINDOW));
    }
    case WM_CTLCOLORBTN: {
        // Fondo de borrado de los botones owner-draw: todos los botones que
        // cuelgan de una página viven sobre tarjetas.
        HDC dc = reinterpret_cast<HDC>(wparam);
        if (!dc) {
            return DefWindowProcW(
                window, message, wparam, lparam);
        }
        if (!s_btn_card_brush) {
            s_btn_card_brush = create_solid_brush(s_card_color);
        }
        SetBkMode(dc, TRANSPARENT);
        return reinterpret_cast<LRESULT>(
            s_btn_card_brush ? s_btn_card_brush : GetSysColorBrush(COLOR_BTNFACE));
    }
    case WM_CTLCOLOREDIT: {
        HDC dc = reinterpret_cast<HDC>(wparam);
        if (!dc) {
            return DefWindowProcW(
                window, message, wparam, lparam);
        }
        if (HBRUSH brush = config_dialog_edit_brush()) {
            SetTextColor(
                dc,
                s_dark
                    ? RGB(0xFF, 0xFF, 0xFF)
                    : RGB(0x1A, 0x1A, 0x1A));
            SetBkColor(dc, s_edit_color);
            SetBkMode(dc, OPAQUE);
            return reinterpret_cast<LRESULT>(brush);
        }
        SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
        SetBkColor(
            dc,
            GetSysColor(COLOR_WINDOW));
        SetBkMode(dc, OPAQUE);
        return reinterpret_cast<LRESULT>(
            GetSysColorBrush(COLOR_WINDOW));
    }
    }
    return DefWindowProcW(window, message, wparam, lparam);
} catch (...) {
    return message == WM_NCCREATE ? FALSE : 0;
}

int ConfigDialog::ed_int(int id) const {
    long long parsed = 0;
    const bool valid =
        parse_integer_strict(get_text(id).c_str(), parsed);
    if (const SpinSpec* spec = find_spin_spec(id)) {
        const double value =
            valid ? static_cast<double>(parsed) : spec->lo;
        return static_cast<int>(std::llround(
            (std::clamp)(value, spec->lo, spec->hi)));
    }
    if (!valid) return 0;
    return static_cast<int>((std::clamp)(
        parsed,
        static_cast<long long>((std::numeric_limits<int>::min)()),
        static_cast<long long>((std::numeric_limits<int>::max)())));
}

double ConfigDialog::ed_dbl(int id) const {
    double value = 0.0;
    const bool valid =
        parse_decimal_strict(get_text(id).c_str(), value);
    if (const SpinSpec* spec = find_spin_spec(id)) {
        if (!valid) value = spec->lo;
        value = (std::clamp)(value, spec->lo, spec->hi);
    } else if (!valid) {
        value = 0.0;
    }
    return value;
}

}
