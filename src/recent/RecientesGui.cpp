// ============================================================================
// RecientesGui.cpp - the visual layer: a full-fidelity Win32 port of
// recientes_gui.py (the LOOK). All drawing is owner-painted in WM_PAINT
// (pure GDI, double-buffered through a memory DC - no flicker).
//
// Python -> here mapping (recientes_gui.py unless noted):
//   16-50   color constants                    -> kColor* table below
//   52-61   CATEGORY_COLORS                    -> kCatVisual
//   63-71   layout metrics (680x500 etc.)      -> calc_layout(), RS() scaling
//   74-141  FileRowWidget (circle, icon, two-line rows, hover, sep line) -> paint_rows()
//   144-232 ScrollableFileList (rounded scrollbar, wheel, drag)          -> paint_scrollbar(), mouse handlers
//   257-260 empty-state message                        -> paint empty text
//   283-301 icon font resolution + per-category glyphs -> rec_build_fonts(), paint icon
//   341-361 toggle show/hide (run_in_background)       -> rec_do_toggle()
//   363-369 center window                              -> rec_center_window()
//   371-378 title-bar drag-to-move                     -> WM_LBUTTONDOWN/WM_MOUSEMOVE
//   380-427 window chrome (title gradient, accent line, status bar) -> paint_chrome()
//   428-447 run(): withdraw, timer, listener           -> recientes::start()
//
// Deliberate, task-ordered differences from the Python:
//   * Right-click shows a context menu with "Abrir ubicacion" (the Python
//     calls open_file_location directly, gui.py:139-141).
//   * Esc and focus-loss hide the window (Python has no such bindings - the
//     task asked to check gui.py and ordered the hide behavior anyway).
//   * Text that overflows a row is ellipsized instead of wrapped past the
//     row bounds like Tk canvas text would (rows are only 42px tall).
//   * WS_EX_TOPMOST is set (task order; the Python window is not topmost).
// ============================================================================
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "RecientesModule.h"
#include "RecientesPrivate.h"

#include <windows.h>
#include <windowsx.h>
#include <cmath>
#include <cwchar>
#include <set>


using namespace recientes_impl;

namespace recientes_impl {

// ===========================================================================
// Palette - recientes_gui.py:16-50 (hex converted to COLORREF)
// ===========================================================================
static COLORREF hexcr(unsigned long rgb) {  // 0xRRGGBB -> COLORREF 0x00BBGGRR
    return RGB((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF);
}
static const COLORREF C_ACCENT_PRIMARY      = hexcr(0x7B2FBE);  // gui.py:16
static const COLORREF C_ACCENT_SECONDARY    = hexcr(0x9B59B6);  // gui.py:17 (defined in Python; unused there too)
static const COLORREF C_ACCENT_GLOW         = hexcr(0xA855F7);  // gui.py:18
static const COLORREF C_BG_DEEP             = hexcr(0x0D0B12);  // gui.py:19
static const COLORREF C_BG_SURFACE          = hexcr(0x161222);  // gui.py:20
static const COLORREF C_BG_ELEVATED         = hexcr(0x1E1A2E);  // gui.py:21
static const COLORREF C_BG_CARD             = hexcr(0x231F35);  // gui.py:22 (defined in Python; unused there too)
static const COLORREF C_BORDER_SUBTLE       = hexcr(0x2A2440);  // gui.py:23
static const COLORREF C_BORDER_ACCENT       = hexcr(0x7B2FBE);  // gui.py:24
static const COLORREF C_TEXT_PRIMARY        = hexcr(0xF0ECF6);  // gui.py:25
static const COLORREF C_TEXT_SECONDARY      = hexcr(0x9B95A8);  // gui.py:26 (defined in Python; unused there too)
static const COLORREF C_TEXT_MUTED          = hexcr(0x6B6580);  // gui.py:27
static const COLORREF C_HOVER_ROW           = hexcr(0x2A1F45);  // gui.py:28
static const COLORREF C_SELECTED_ROW        = hexcr(0x3D2A6E);  // gui.py:29 (defined in Python; unused there too)
static const COLORREF C_TITLE_GRAD_START    = hexcr(0x1A1528);  // gui.py:30
static const COLORREF C_TITLE_GRAD_END      = hexcr(0x251E3A);  // gui.py:31
static const COLORREF C_SB_TROUGH           = hexcr(0x161222);  // gui.py:32
static const COLORREF C_SB_THUMB            = hexcr(0x3D2A6E);  // gui.py:33
static const COLORREF C_SB_THUMB_HOVER      = hexcr(0x7B2FBE);  // gui.py:34

// CATEGORY_COLORS (gui.py:52-61, colors from 35-50): per-category (circle bg, icon fg).
struct CatVisual { COLORREF bg, fg; };
static const CatVisual kCatVisual[CAT_COUNT] = {
    { hexcr(0x1C3A2A), hexcr(0x4ADE80) },  // Ejecutables  gui.py:35-36
    { hexcr(0x1C2A3A), hexcr(0x60A5FA) },  // Imágenes     gui.py:37-38
    { hexcr(0x3A2A1C), hexcr(0xFBBF24) },  // Comprimidos  gui.py:39-40
    { hexcr(0x2A1C3A), hexcr(0xC084FC) },  // Audio        gui.py:41-42
    { hexcr(0x3A1C2A), hexcr(0xFB7185) },  // Video        gui.py:43-44
    { hexcr(0x1C3A3A), hexcr(0x2DD4BF) },  // Código       gui.py:45-46
    { hexcr(0x2A2A1C), hexcr(0xFCD34D) },  // Documentos   gui.py:47-48
    { hexcr(0x2A2A2A), hexcr(0x94A3B8) },  // Varios       gui.py:49-50
};

// ===========================================================================
// Icon tables - recientes_logic.py:73-93
// ===========================================================================
static const wchar_t kMdl2Glyph[CAT_COUNT] = {           // CATEGORY_ICONS_SEGOE_MDL2 (logic.py:73-82)
    0xE7C3, 0xEB9F, 0xE8DC, 0xE8D6, 0xE714, 0xE943, 0xE160, 0xE132
};
// CATEGORY_ICONS_UNICODE (logic.py:84-93); codepoints above BMP are kept as
// explicit UTF-16 surrogate pairs.
struct UnicodeIcon { const wchar_t* text; };
static const UnicodeIcon kUnicodeIcon[CAT_COUNT] = {
    { L"\u2699" },                                        // engranaje  (logic.py:85)
    { L"\U0001F5BC" },                                    // imagen     (logic.py:86)
    { L"\U0001F4E6" },                                    // paquete    (logic.py:87)
    { L"\U0001F3B5" },                                    // musica     (logic.py:88)
    { L"\U0001F3AC" },                                    // video      (logic.py:89)
    { L"\u2328" },                                        // teclado    (logic.py:90)
    { L"\U0001F4C4" },                                    // documento  (logic.py:91)
    { L"\U0001F4CE" },                                    // adjunto    (logic.py:92)
};

// ===========================================================================
// Layout metrics - recientes_gui.py:63-71 and _build_ui (380-417)
// ===========================================================================
struct Layout {
    int winW, winH;
    int border;                       // 1px ACCENT ring (gui.py:389-393)
    int titleTop, titleH;             // 44 (gui.py:65)
    int accentTop, accentH;           // 2 (gui.py:404-405)
    int statusTop, statusH;           // 28 (gui.py:410-411)
    int listLeft, listRight, listTop, listBottom;    // row canvas viewport
    int sbLeft, sbRight, sbTop, sbBottom;            // scrollbar (width 6, padx 2, pady 4 - gui.py:153)
    int rowH;                         // 42 (gui.py:66)
    int rowW;                         // row canvas width = viewport width
    int iconCx, iconCy, iconR;        // 26 / 21 / 17 (gui.py:106-108)
    int textX;                        // ICON_AREA_WIDTH + 10 = 62 (gui.py:67, 113)
    int textMaxW;                     // width - textX - 16 (gui.py:117)
};

static int RS(int v) { return (int)lround(v * (double)g_r.dpi / 96.0); }

static Layout calc_layout() {
    Layout L{};
    L.winW = RS(680);                                  // gui.py:63
    L.winH = RS(500);                                  // gui.py:64
    L.border = RS(1);
    L.titleH = RS(44);                                 // gui.py:65
    L.accentH = RS(2);                                 // gui.py:404-405
    L.statusH = RS(28);                                // gui.py:410-411
    L.titleTop = L.border;
    L.accentTop = L.titleTop + L.titleH;
    L.listTop = L.accentTop + L.accentH;
    L.statusTop = L.winH - L.border - L.statusH;
    L.listBottom = L.statusTop;
    L.listLeft = L.border;
    L.listRight = L.winW - L.border - RS(2) - RS(6);   // canvas packs LEFT, scrollbar RIGHT padx 2 (gui.py:152-153)
    L.rowH = RS(42);                                   // gui.py:66
    L.rowW = L.listRight - L.listLeft;
    L.iconR = RS(17);                                  // gui.py:108
    L.iconCx = L.listLeft + RS(26);                    // gui.py:106
    L.iconCy = L.rowH / 2;                             // gui.py:107 (row-local y)
    L.textX = RS(52 + 10);                             // gui.py:113
    L.textMaxW = L.rowW - L.textX - RS(16);            // gui.py:117
    // scrollbar strip: width 6, padx (0,2) right, pady 4 (gui.py:149,153)
    L.sbRight = L.winW - L.border - RS(2);
    L.sbLeft = L.sbRight - RS(6);
    L.sbTop = L.listTop + RS(4);
    L.sbBottom = L.listBottom - RS(4);
    return L;
}

// Content height of the row canvas (Python scrollregion = bbox("all")):
// rows stack at ROW_HEIGHT each; the empty-state label adds pady=40 (gui.py:258).
static int content_height(const Layout& L) {
    if (g_r.rows.empty()) {
        int lineH = RS(22);   // approx line height of "Segoe UI" 12pt
        if (g_r.fontEmpty) {
            TEXTMETRICW tm;
            HDC dc = GetDC(g_r.hwnd);
            HFONT old = (HFONT)SelectObject(dc, g_r.fontEmpty);
            GetTextMetricsW(dc, &tm);
            SelectObject(dc, old);
            ReleaseDC(g_r.hwnd, dc);
            lineH = tm.tmHeight;
        }
        return RS(40) * 2 + lineH;
    }
    return (int)g_r.rows.size() * L.rowH;
}

static int max_scroll_offset(const Layout& L) {
    int ch = content_height(L);
    int view = L.listBottom - L.listTop;
    return (ch > view) ? (ch - view) : 0;
}

// Python canvas.yview() fractions (gui.py:219): [first, last] with last
// clamped to 1.0 (when everything fits, Tk reports [0,1]).
static void yview_fractions(const Layout& L, double& first, double& last) {
    int ch = content_height(L);
    int view = L.listBottom - L.listTop;
    if (ch <= 0) { first = 0.0; last = 1.0; return; }
    first = (double)g_r.scrollOffset / (double)ch;
    last = first + (double)view / (double)ch;
    if (last > 1.0) last = 1.0;
}

// ===========================================================================
// GDI helpers
// ===========================================================================
static HBRUSH brush_for(COLORREF c) {
    for (auto& p : g_r.brushCache) if (p.first == c) return p.second;
    HBRUSH b = CreateSolidBrush(c);
    g_r.brushCache.emplace_back(c, b);
    return b;
}

static void fill_rect(HDC dc, int x0, int y0, int x1, int y1, COLORREF c) {
    RECT rc = { x0, y0, x1, y1 };
    FillRect(dc, &rc, brush_for(c));
}

static void draw_text_centered_at(HDC dc, int x, int yCenter, const wchar_t* text,
                                  HFONT font, COLORREF color, int maxW) {
    // Tk create_text(..., anchor='w'/'center') equivalent: single line,
    // vertically centered at yCenter, left-aligned at x, ellipsized to maxW.
    RECT rc = { x, yCenter - RS(60), x + maxW, yCenter + RS(60) };
    HFONT old = (HFONT)SelectObject(dc, font);
    SetTextColor(dc, color);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, text, -1, &rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    SelectObject(dc, old);
}

// ===========================================================================
// Icon font resolution - gui.py:283-296
// ===========================================================================
static std::wstring gui_lower_ascii(const std::wstring& s) {
    std::wstring r = s;
    for (auto& c : r) c = (wchar_t)towlower(c);
    return r;
}

// Tk's tkfont.families() equivalent (gui.py:286 uses lowercase comparison).
static std::set<std::wstring>* g_fontFamilySink = nullptr;
static int CALLBACK font_family_cb(const ENUMLOGFONTEXW* lpelf, const TEXTMETRICW*, DWORD, LPARAM) {
    if (g_fontFamilySink && lpelf) g_fontFamilySink->insert(gui_lower_ascii(lpelf->elfFullName));
    return 1;   // continue enumeration
}
static std::set<std::wstring> enum_font_families() {
    std::set<std::wstring> fams;
    HDC dc = GetDC(nullptr);
    LOGFONTW lf = {};
    lf.lfCharSet = DEFAULT_CHARSET;
    g_fontFamilySink = &fams;
    // On x64 MSVC ignores __stdcall on function declarators while the SDK
    // typedef keeps it, so the pointer needs an explicit cast (single
    // calling convention on x64 - safe).
    EnumFontFamiliesExW(dc, &lf, reinterpret_cast<FONTENUMPROCW>(&font_family_cb), 0, 0);
    g_fontFamilySink = nullptr;
    ReleaseDC(nullptr, dc);
    return fams;
}

static HFONT make_font(const wchar_t* family, int ptSize, int weight) {
    // Tk font size N means N points; CreateFont height is negative points at
    // the window's DPI (best-effort DPI, task quality bar).
    int h = -MulDiv(ptSize, (int)g_r.dpi, 72);
    LOGFONTW lf = {};
    lf.lfHeight = h;
    lf.lfWeight = weight;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = CLEARTYPE_QUALITY;
    wcsncpy_s(lf.lfFaceName, family, _TRUNCATE);
    return CreateFontIndirectW(&lf);
}

static bool glyph_exists(HFONT font, wchar_t ch) {
    if (!font) return false;
    HDC dc = GetDC(g_r.hwnd);
    HFONT old = (HFONT)SelectObject(dc, font);
    WORD gi = 0xFFFF;
    GetGlyphIndicesW(dc, &ch, 1, &gi, GGI_MARK_NONEXISTING_GLYPHS);
    SelectObject(dc, old);
    ReleaseDC(g_r.hwnd, dc);
    return gi != 0xFFFF;
}

// _resolve_icon_font (gui.py:283-296): "Segoe MDL2 Assets" preferred, then
// "Segoe UI Symbol" (still MDL2 codepoints), else unicode-emoji mode.
void rec_build_fonts() {
    rec_destroy_fonts();
    auto fams = enum_font_families();

    const wchar_t* iconFamily = nullptr;
    if (fams.count(L"segoe mdl2 assets")) {           // gui.py:287-289
        g_r.iconFontMode = 0;
        iconFamily = L"Segoe MDL2 Assets";
    } else if (fams.count(L"segoe ui symbol")) {      // gui.py:290-294
        g_r.iconFontMode = 0;
        iconFamily = L"Segoe UI Symbol";
    } else {                                          // gui.py:295-296
        g_r.iconFontMode = 1;
        iconFamily = L"Arial";
    }

    g_r.fontIcon = make_font(iconFamily, 18, FW_NORMAL);      // ICON_FONT_SIZE 18 (gui.py:68)
    // Fallback font for missing glyphs: Tk resolves emoji through font
    // linking; GDI needs an explicit emoji font when available.
    const wchar_t* fbFamily = fams.count(L"segoe ui emoji") ? L"Segoe UI Emoji" : L"Arial";
    g_r.fontIconFb = make_font(fbFamily, 18, FW_NORMAL);

    // Per-category glyph check (task: "fallback emoji text if glyph missing").
    for (int c = 0; c < CAT_COUNT; ++c) {
        g_r.catUseUnicode[c] = (g_r.iconFontMode != 0) || !glyph_exists(g_r.fontIcon, kMdl2Glyph[c]);
    }

    g_r.fontTitleGlyph = make_font(L"Segoe UI", 14, FW_NORMAL);        // gui.py:425
    g_r.fontTitle      = make_font(L"Segoe UI Semibold", 12, FW_SEMIBOLD);  // gui.py:426
    g_r.fontName       = make_font(L"Segoe UI", 11, FW_NORMAL);        // FILENAME_FONT_SIZE (gui.py:69)
    g_r.fontLoc        = make_font(L"Segoe UI", 9,  FW_NORMAL);        // LOCATION_FONT_SIZE (gui.py:70)
    g_r.fontStatus     = make_font(L"Segoe UI", 8,  FW_NORMAL);        // gui.py:416
    g_r.fontEmpty      = make_font(L"Segoe UI", 12, FW_NORMAL);        // gui.py:258
}

void rec_destroy_fonts() {
    HFONT* fonts[] = { &g_r.fontTitleGlyph, &g_r.fontTitle, &g_r.fontName, &g_r.fontLoc,
                       &g_r.fontStatus, &g_r.fontEmpty, &g_r.fontIcon, &g_r.fontIconFb };
    for (auto* f : fonts) { if (*f) { DeleteObject(*f); *f = nullptr; } }
}

// ===========================================================================
// Painting
// ===========================================================================

// _draw_title_bar (gui.py:419-426): the Python "gradient" is two solid
// rectangles split at width//2, plus the \u2726 glyph and the caption.
static void paint_title_bar(HDC dc, const Layout& L) {
    int x0 = L.border, x1 = L.winW - L.border;
    int mid = x0 + (x1 - x0) / 2;                      // gui.py:422 mid = width // 2
    fill_rect(dc, x0, L.titleTop, mid, L.accentTop, C_TITLE_GRAD_START);   // gui.py:423
    fill_rect(dc, mid, L.titleTop, x1, L.accentTop, C_TITLE_GRAD_END);     // gui.py:424

    int centerY = L.titleTop + L.titleH / 2;           // gui.py:425-426 center anchor
    // \u2726 at x=16, Segoe UI 14, ACCENT_GLOW
    if (glyph_exists(g_r.fontTitleGlyph, 0x2726)) {
        draw_text_centered_at(dc, L.border + RS(16), centerY, L"\u2726", g_r.fontTitleGlyph, C_ACCENT_GLOW, RS(20));
    } else if (glyph_exists(g_r.fontTitle, 0x2726)) {
        draw_text_centered_at(dc, L.border + RS(16), centerY, L"\u2726", g_r.fontTitle, C_ACCENT_GLOW, RS(20));
    }
    // "ARCHIVOS RECIENTES" at x=36, Segoe UI Semibold 12, TEXT_PRIMARY
    draw_text_centered_at(dc, L.border + RS(36), centerY, L"ARCHIVOS RECIENTES",
                          g_r.fontTitle, C_TEXT_PRIMARY, x1 - L.border - RS(36) - RS(8));
}

// Row painting - FileRowWidget._draw (gui.py:101-125).
static void paint_rows(HDC dc, const Layout& L, bool showLocation) {
    int viewTop = L.listTop, viewBottom = L.listBottom;
    int rowH = L.rowH;

    for (size_t i = 0; i < g_r.rows.size(); ++i) {
        int yTop = viewTop + (int)i * rowH - g_r.scrollOffset;
        if (yTop + rowH <= viewTop || yTop >= viewBottom) continue;
        const RecientesRow& row = g_r.rows[i];

        bool hovered = ((int)i == g_r.hoverRow);
        // row background: HOVER_ROW when hovered else BG_SURFACE (gui.py:103-104)
        fill_rect(dc, L.listLeft, yTop, L.listLeft + L.rowW, yTop + rowH,
                  hovered ? C_HOVER_ROW : C_BG_SURFACE);

        const CatVisual& vis = kCatVisual[row.category >= 0 && row.category < CAT_COUNT ? row.category : CAT_VARIOS];
        int cx = L.iconCx;
        int cy = yTop + L.iconCy;   // gui.py:107 icon_y = ROW_HEIGHT // 2
        int r = L.iconR;            // gui.py:108 icon_radius = 17

        if (hovered) {
            // gui.py:109-110: glow ring outline ACCENT_GLOW (width 1.5 in Tk; GDI pen width is integer)
            HPEN pen = CreatePen(PS_SOLID, 1, C_ACCENT_GLOW);
            HPEN oldP = (HPEN)SelectObject(dc, pen);
            HBRUSH oldB = (HBRUSH)SelectObject(dc, GetStockObject(NULL_BRUSH));
            Ellipse(dc, cx - r - RS(1), cy - r - RS(1), cx + r + RS(1), cy + r + RS(1));
            SelectObject(dc, oldB);
            SelectObject(dc, oldP);
            DeleteObject(pen);
        }
        // colored category circle (gui.py:111): fill cat_bg, outline BORDER_SUBTLE
        {
            HPEN pen = CreatePen(PS_SOLID, 1, C_BORDER_SUBTLE);
            HPEN oldP = (HPEN)SelectObject(dc, pen);
            HBRUSH oldB = (HBRUSH)SelectObject(dc, brush_for(vis.bg));
            Ellipse(dc, cx - r, cy - r, cx + r, cy + r);
            SelectObject(dc, oldB);
            SelectObject(dc, oldP);
            DeleteObject(pen);
        }
        // category icon (gui.py:112): MDL2 glyph or unicode-emoji fallback
        int cat = row.category;
        if (g_r.iconFontMode == 0 && !g_r.catUseUnicode[cat]) {
            wchar_t ch[2] = { kMdl2Glyph[cat], 0 };
            draw_text_centered_at(dc, cx, cy, ch, g_r.fontIcon, vis.fg, RS(34));
        } else {
            draw_text_centered_at(dc, cx, cy, kUnicodeIcon[cat].text, g_r.fontIconFb, vis.fg, RS(34));
        }

        // text (gui.py:113-124); show_location from a lock-guarded snapshot
        int tx = L.listLeft + L.textX;
        if (showLocation) {
            // two-line row: name at ROW_HEIGHT//2 - 8, location at ROW_HEIGHT//2 + 10 (gui.py:115-119)
            draw_text_centered_at(dc, tx, yTop + L.rowH / 2 - RS(8), row.name.c_str(),
                                  g_r.fontName, C_TEXT_PRIMARY, L.textMaxW);
            draw_text_centered_at(dc, tx, yTop + L.rowH / 2 + RS(10), row.location.c_str(),
                                  g_r.fontLoc, C_TEXT_MUTED, L.textMaxW);
        } else {
            draw_text_centered_at(dc, tx, yTop + L.rowH / 2, row.name.c_str(),
                                  g_r.fontName, C_TEXT_PRIMARY, L.textMaxW);
        }

        // separator line (gui.py:124-125): y = ROW_HEIGHT-1, from ICON_AREA_WIDTH+10 to width-10
        {
            HPEN pen = CreatePen(PS_SOLID, 1, C_BORDER_SUBTLE);
            HPEN oldP = (HPEN)SelectObject(dc, pen);
            MoveToEx(dc, L.listLeft + L.textX, yTop + rowH - 1, nullptr);
            LineTo(dc, L.listLeft + L.rowW - RS(10), yTop + rowH - 1);
            SelectObject(dc, oldP);
            DeleteObject(pen);
        }
    }
}

// Empty state - add_empty_message (gui.py:257-260).
static void paint_empty_state(HDC dc, const Layout& L) {
    if (!g_r.rows.empty()) return;
    RECT rc = { L.listLeft, L.listTop + RS(40), L.listLeft + L.rowW, L.listBottom };
    HFONT old = (HFONT)SelectObject(dc, g_r.fontEmpty);
    SetTextColor(dc, C_TEXT_MUTED);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, L"No se encontraron archivos recientes.", -1, &rc,
              DT_CENTER | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, old);
}

// Scrollbar - ScrollableFileList._update_scrollbar_thumb (gui.py:213-232).
static void paint_scrollbar(HDC dc, const Layout& L) {
    // trough: canvas width 6, bg SCROLLBAR_TROUGH (gui.py:149)
    fill_rect(dc, L.sbLeft, L.sbTop, L.sbRight, L.sbBottom, C_SB_TROUGH);

    double first, last;
    yview_fractions(L, first, last);
    if (last - first >= 1.0) return;                   // gui.py:220-221: thumb hidden when everything fits
    int sbH = L.sbBottom - L.sbTop;
    int thumbH = (int)lround((last - first) * sbH);
    if (thumbH < RS(24)) thumbH = RS(24);              // gui.py:222: min thumb height 24
    int thumbY = L.sbTop + (int)lround(first * sbH);   // gui.py:223
    if (thumbY + thumbH > L.sbBottom) thumbY = L.sbBottom - thumbH;

    COLORREF thumb = (g_r.scrollbarHover || g_r.scrollbarDrag) ? C_SB_THUMB_HOVER : C_SB_THUMB;  // gui.py:224
    // rounded thumb: rect + two ovals (gui.py:230-232) == GDI RoundRect with
    // ellipse corners of radius sb_width/2, inset 1px (gui.py:226-228)
    int x0 = L.sbLeft + RS(1), x1 = L.sbRight - RS(1);
    int radius = (x1 - x0);
    HBRUSH oldB = (HBRUSH)SelectObject(dc, brush_for(thumb));
    HPEN oldP = (HPEN)SelectObject(dc, GetStockObject(NULL_PEN));
    RoundRect(dc, x0, thumbY, x1 + 1, thumbY + thumbH + 1, radius, radius);
    SelectObject(dc, oldP);
    SelectObject(dc, oldB);
}

// Window chrome: outer accent border + accent line + status bar
// (_build_ui gui.py:389-417).
static void paint_chrome(HDC dc, const Layout& L) {
    // 1px ACCENT border around everything (gui.py:389-393 outer_frame/main_frame padx=pady=1)
    fill_rect(dc, 0, 0, L.winW, L.border, C_BORDER_ACCENT);
    fill_rect(dc, 0, L.winH - L.border, L.winW, L.winH, C_BORDER_ACCENT);
    fill_rect(dc, 0, 0, L.border, L.winH, C_BORDER_ACCENT);
    fill_rect(dc, L.winW - L.border, 0, L.winW, L.winH, C_BORDER_ACCENT);

    // accent line under the title (gui.py:404-405)
    fill_rect(dc, L.border, L.accentTop, L.winW - L.border, L.accentTop + L.accentH, C_ACCENT_PRIMARY);

    // status bar (gui.py:410-417): BG_ELEVATED, green dot, "Activo"
    fill_rect(dc, L.border, L.statusTop, L.winW - L.border, L.winH - L.border, C_BG_ELEVATED);
    // status_dot canvas 8x8 at padx (12,4) pady 10; oval (1,1)-(7,7) filled ICON_FG_EJECUTABLES (gui.py:415)
    int dotX = L.border + RS(12) + RS(1);
    int dotY = L.statusTop + RS(10) + RS(1);
    HBRUSH oldB = (HBRUSH)SelectObject(dc, brush_for(kCatVisual[CAT_EJECUTABLES].fg));
    HPEN oldP = (HPEN)SelectObject(dc, GetStockObject(NULL_PEN));
    Ellipse(dc, dotX, dotY, dotX + RS(6), dotY + RS(6));
    SelectObject(dc, oldP);
    SelectObject(dc, oldB);
    // "Activo" label, Segoe UI 8, TEXT_MUTED (gui.py:416)
    int labelX = L.border + RS(12) + RS(8) + RS(4);
    draw_text_centered_at(dc, labelX, L.statusTop + L.statusH / 2, L"Activo",
                          g_r.fontStatus, C_TEXT_MUTED, RS(100));
}

static void paint_all(HDC dc) {
    RECT rc;
    GetClientRect(g_r.hwnd, &rc);
    Layout L = calc_layout();

    // config snapshot under lock (reload_config may run on another thread)
    bool showLocation;
    EnterCriticalSection(&g_r.cfgLock);
    showLocation = g_r.cfg.show_location;
    LeaveCriticalSection(&g_r.cfgLock);

    fill_rect(dc, 0, 0, L.winW, L.winH, C_BG_DEEP);     // gui.py:384 root bg

    // Clip the row area so rows/empty text never bleed into chrome.
    RECT listClip = { L.listLeft, L.listTop, L.listRight, L.listBottom };
    SaveDC(dc);
    IntersectClipRect(dc, listClip.left, listClip.top, listClip.right, listClip.bottom);
    fill_rect(dc, L.listLeft, L.listTop, L.listRight, L.listBottom, C_BG_SURFACE);  // gui.py:147-148 canvas bg
    paint_rows(dc, L, showLocation);
    paint_empty_state(dc, L);
    RestoreDC(dc, -1);

    paint_scrollbar(dc, L);
    paint_title_bar(dc, L);
    paint_chrome(dc, L);
}

// ===========================================================================
// Row rebuild - _populate_list (gui.py:303-327)
// ===========================================================================
void rec_populate_rows() {
    g_r.rows.clear();
    for (const auto& path : g_r.paths) {
        RecientesRow row;
        row.path = path;
        row.name = py_name_of(path);          // gui.py:311
        row.location = py_parent_of(path);    // gui.py:312
        row.category = rec_category_for_path(path);   // gui.py:313
        g_r.rows.push_back(std::move(row));
    }
    Layout L = calc_layout();
    if (g_r.scrollOffset > max_scroll_offset(L)) g_r.scrollOffset = max_scroll_offset(L);
    if (g_r.scrollOffset < 0) g_r.scrollOffset = 0;
}

// ===========================================================================
// Window helpers
// ===========================================================================

// _center_window (gui.py:363-369): center on the monitor under the cursor.
// En multi-monitor, centrar siempre en el primario hacia que la ventana
// apareciera en otra pantalla distinta a la del gesto.
static RECT rec_target_work_area() {
    POINT cursor{};
    if (GetCursorPos(&cursor)) {
        HMONITOR monitor = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (monitor && GetMonitorInfoW(monitor, &info)) {
            return info.rcWork;
        }
    }
    RECT fallback{};
    fallback.right = GetSystemMetrics(SM_CXSCREEN);
    fallback.bottom = GetSystemMetrics(SM_CYSCREEN);
    return fallback;
}

void rec_center_window(HWND hwnd) {
    RECT rc;
    GetWindowRect(hwnd, &rc);
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    const RECT work = rec_target_work_area();
    const int sw = work.right - work.left;
    const int sh = work.bottom - work.top;
    SetWindowPos(hwnd, nullptr, work.left + (sw - w) / 2,
                 work.top + (sh - h) / 2, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

bool rec_register_window_class(HINSTANCE hInst) {
    static bool done = false;
    if (done) return true;
    WNDCLASSW wc = {};
    wc.style = CS_DBLCLKS;               // rows react to double-click (gui.py:91)
    wc.lpfnWndProc = rec_wndproc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;          // everything painted in WM_PAINT
    wc.lpszClassName = L"RecientesUnifiedWnd";
    if (!RegisterClassW(&wc)) return false;
    done = true;
    return true;
}

// _build_ui window setup (gui.py:381-386) + task: WS_EX_TOOLWINDOW (no
// taskbar button) and WS_EX_TOPMOST.
bool rec_create_window(HINSTANCE hInst) {
    // best-effort DPI: size the window with the system DPI, then read the
    // real window DPI after creation (task quality bar)
    HDC sdc = GetDC(nullptr);
    g_r.dpi = (UINT)GetDeviceCaps(sdc, LOGPIXELSX);
    ReleaseDC(nullptr, sdc);
    Layout L = calc_layout();
    // center like _center_window before first show (gui.py:433)
    const RECT work = rec_target_work_area();
    const int sw = work.right - work.left;
    const int sh = work.bottom - work.top;
    int x = work.left + (sw - L.winW) / 2;
    int y = work.top + (sh - L.winH) / 2;
    HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
                                L"RecientesUnifiedWnd", L"",
                                WS_POPUP,                        // overrideredirect(True), gui.py:383
                                x, y, L.winW, L.winH,
                                nullptr, nullptr, hInst, nullptr);
    if (!hwnd) return false;
    g_r.hwnd = hwnd;
    UINT winDpi = GetDpiForWindow(hwnd);
    if (winDpi != g_r.dpi) {
        g_r.dpi = winDpi;
        Layout L2 = calc_layout();
        SetWindowPos(hwnd, nullptr, 0, 0, L2.winW, L2.winH, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    rec_build_fonts();      // build at the real window DPI
    return true;
}

// ===========================================================================
// _toggle_visibility_main_thread (gui.py:341-361)
// ===========================================================================
void rec_do_toggle(HWND hwnd) {
    if (g_r.visible) {
        g_r.visible = false;
        // En el modulo Python (gui.py:346-353) run_in_background=false hacia
        // DestroyWindow + stop del listener y salia del proceso. Aqui el modulo
        // vive dentro de Unified.exe: destruir la ventana y dar de baja el
        // listener dejaba el gesto irrecuperable (el siguiente hold no tenia
        // ni callback ni hwnd al que postear RMWM_TOGGLE). Se oculta la ventana
        // en ambos modos y el listener permanece attachado; solo recientes::stop()
        // lo da de baja (ver RecientesModule.cpp).
        ShowWindow(hwnd, SW_HIDE);                   // withdraw, gui.py:344-345
        bool bg;
        EnterCriticalSection(&g_r.cfgLock);
        bg = g_r.cfg.run_in_background;
        LeaveCriticalSection(&g_r.cfgLock);
        if (!bg) {
            // Solo se cancela el refresco automatico; la ventana y el listener
            // se conservan. Con run_in_background=true el timer sigue vivo
            // exactamente como en gui.py:435-439.
            KillTimer(hwnd, RM_TIMER_REFRESH);
            g_r.timerIntervalMs = 0;
        }
    } else {
        g_r.visible = true;
        rec_kick_scan();                             // gui.py:356 fresh scan (async here; Python scans before showing)
        rec_populate_rows();                         // current data shown immediately, refreshed on scan done
        InvalidateRect(hwnd, nullptr, FALSE);
        ShowWindow(hwnd, SW_SHOW);                   // gui.py:358 deiconify
        rec_center_window(hwnd);                     // gui.py:359
        SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);  // gui.py:360 lift
        SetForegroundWindow(hwnd);                   // gui.py:361 focus_force
    }
}

// ===========================================================================
// Hit testing
// ===========================================================================
static int row_from_point(const Layout& L, int x, int y) {
    if (x < L.listLeft || x >= L.listRight) return -1;
    if (y < L.listTop || y >= L.listBottom) return -1;
    int idx = (y - L.listTop + g_r.scrollOffset) / L.rowH;
    if (idx < 0 || idx >= (int)g_r.rows.size()) return -1;
    return idx;
}

static bool in_scrollbar(const Layout& L, int x, int y) {
    return x >= L.sbLeft && x < L.sbRight && y >= L.sbTop && y < L.sbBottom;
}

static bool in_title_bar(const Layout& L, int x, int y) {
    return x >= L.border && x < L.winW - L.border && y >= L.titleTop && y < L.accentTop;
}

// _scroll_to_fraction (gui.py:193-203): fraction of the scrollbar height
// maps straight to the yview fraction of the content.
static void scroll_to_fraction(const Layout& L, int yInScrollbar) {
    int sbH = L.sbBottom - L.sbTop;
    if (sbH <= 0) return;
    double fraction = (double)yInScrollbar / (double)sbH;
    if (fraction < 0.0) fraction = 0.0;
    if (fraction > 1.0) fraction = 1.0;
    int ch = content_height(L);
    int off = (int)lround(fraction * ch);
    int maxOff = max_scroll_offset(L);
    if (off > maxOff) off = maxOff;
    if (off < 0) off = 0;
    if (off != g_r.scrollOffset) {
        g_r.scrollOffset = off;
        InvalidateRect(g_r.hwnd, nullptr, FALSE);
    }
}

// _on_mousewheel (gui.py:175-178): one notch scrolls 3 "units"; the Tk canvas
// default unit is 1/10 of the viewport (~3 rows of 42px here).
static void scroll_wheel(const Layout& L, int delta) {
    g_r.wheelAccum += delta;
    while (g_r.wheelAccum >= WHEEL_DELTA || g_r.wheelAccum <= -WHEEL_DELTA) {
        int notches = (g_r.wheelAccum >= 0) ? 1 : -1;
        g_r.wheelAccum -= notches * WHEEL_DELTA;
        int off = g_r.scrollOffset - notches * 3 * L.rowH;   // delta > 0 -> up (gui.py:176)
        int maxOff = max_scroll_offset(L);
        if (off > maxOff) off = maxOff;
        if (off < 0) off = 0;
        if (off != g_r.scrollOffset) {
            g_r.scrollOffset = off;
            InvalidateRect(g_r.hwnd, nullptr, FALSE);
        }
    }
}

static void update_hover(const Layout& L, int x, int y) {
    int row = row_from_point(L, x, y);                   // gui.py:127-133
    bool sb = in_scrollbar(L, x, y);                     // gui.py:205-211
    if (row != g_r.hoverRow || sb != g_r.scrollbarHover) {
        g_r.hoverRow = row;
        g_r.scrollbarHover = sb;
        InvalidateRect(g_r.hwnd, nullptr, FALSE);
    }
}

static void ensure_mouse_tracked(HWND hwnd) {
    if (g_r.trackingMouse) return;
    TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
    if (TrackMouseEvent(&tme)) g_r.trackingMouse = true;
}

// ===========================================================================
// WndProc
// ===========================================================================
LRESULT CALLBACK rec_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT: {
        // double-buffered paint (task quality bar: no flicker)
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        int w = rc.right - rc.left, h = rc.bottom - rc.top;
        HDC mem = CreateCompatibleDC(hdc);
        HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
        HBITMAP oldBmp = (HBITMAP)SelectObject(mem, bmp);
        paint_all(mem);
        BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
        SelectObject(mem, oldBmp);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;                                        // everything covered in WM_PAINT

    case WM_MOUSEMOVE: {
        Layout L = calc_layout();
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        ensure_mouse_tracked(hwnd);
        if (g_r.titleDrag) {
            // _do_move (gui.py:375-378)
            POINT pt;
            GetCursorPos(&pt);
            int nx = g_r.titleDragWinPos.x + (pt.x - g_r.titleDragStart.x);
            int ny = g_r.titleDragWinPos.y + (pt.y - g_r.titleDragStart.y);
            SetWindowPos(hwnd, nullptr, nx, ny, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        } else if (g_r.scrollbarDrag) {
            // _on_scrollbar_drag (gui.py:190-191)
            scroll_to_fraction(L, y - L.sbTop);
        } else {
            update_hover(L, x, y);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        g_r.trackingMouse = false;
        if (g_r.hoverRow != -1 || g_r.scrollbarHover) {
            g_r.hoverRow = -1;                           // gui.py:130-133
            g_r.scrollbarHover = false;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;

    case WM_LBUTTONDOWN: {
        Layout L = calc_layout();
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        if (in_title_bar(L, x, y)) {
            // _start_move (gui.py:371-374)
            g_r.titleDrag = true;
            GetCursorPos(&g_r.titleDragStart);
            RECT wr;
            GetWindowRect(hwnd, &wr);
            g_r.titleDragWinPos = { wr.left, wr.top };
            SetCapture(hwnd);
            return 0;
        }
        if (in_scrollbar(L, x, y)) {
            // _on_scrollbar_click (gui.py:187-188)
            g_r.scrollbarDrag = true;
            SetCapture(hwnd);
            scroll_to_fraction(L, y - L.sbTop);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        // plain click on a row: no-op, exactly like the Python (only
        // double-click and right-click are bound, gui.py:91-96)
        return 0;
    }
    case WM_LBUTTONUP: {
        if (g_r.titleDrag || g_r.scrollbarDrag) {
            g_r.titleDrag = false;
            g_r.scrollbarDrag = false;
            if (GetCapture() == hwnd) ReleaseCapture();
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONDBLCLK: {
        // _on_dbl_click (gui.py:135-137) -> open_file_with_default_app
        Layout L = calc_layout();
        int idx = row_from_point(L, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (idx >= 0 && idx < (int)g_r.rows.size()) {
            rec_open_file(g_r.rows[idx].path);           // gui.py:325
        }
        return 0;
    }
    case WM_CONTEXTMENU: {
        // Task-ordered context menu ("Abrir ubicacion") triggered by right
        // click; the Python opens the location directly (gui.py:139-141).
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        if (x == -1 && y == -1) return 0;                // keyboard-invoked: no row
        POINT pt = { x, y };
        ScreenToClient(hwnd, &pt);
        Layout L = calc_layout();
        int idx = row_from_point(L, pt.x, pt.y);
        if (idx < 0) return 0;
        std::wstring path = g_r.rows[idx].path;
        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING, 1, L"Abrir ubicaci\x00F3n");
        g_r.menuOpen = true;
        SetForegroundWindow(hwnd);                       // required for correct dismissal
        int cmd = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY,
                                 x, y, 0, hwnd, nullptr);
        PostMessageW(hwnd, WM_NULL, 0, 0);
        g_r.menuOpen = false;
        DestroyMenu(menu);
        if (cmd == 1) rec_open_file_location(path);      // gui.py:326 -> logic.py:285-301
        return 0;
    }
    case WM_MOUSEWHEEL: {
        Layout L = calc_layout();
        scroll_wheel(L, GET_WHEEL_DELTA_WPARAM(wp));
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) { recientes::hide_window(); }   // task-ordered Esc hide
        return 0;
    case WM_ACTIVATE:
        // Task-ordered hide on focus loss. Skipped while a context menu or a
        // drag is in progress (they steal activation transiently).
        if (LOWORD(wp) == WA_INACTIVE && g_r.visible && !g_r.menuOpen &&
            !g_r.titleDrag && !g_r.scrollbarDrag) {
            recientes::hide_window();
        }
        return 0;

    case WM_TIMER:
        if ((UINT_PTR)wp == RM_TIMER_REFRESH) {
            // _refresh_file_list (gui.py:329-336): rescan + repopulate;
            // fires every refresh_interval_seconds even while hidden
            // (withdraw does not stop after(), 435-439).
            rec_kick_scan();
        }
        return 0;

    case WM_HOTKEY:
        // Tanda D: atajo de DOS teclas configurado en RECIENTES.txt
        // (hotkey_modifiers / hotkey_virtual_key). Ejecuta EXACTAMENTE la
        // misma acción que el hold del botón central
        // (hold_check_thread_proc, RecientesModule.cpp): RMWM_TOGGLE en la
        // ventana, que cae en rec_do_toggle (gui.py:341-361). RegisterHotKey
        // se hizo en este mismo hilo (rec_apply_hotkey), así que el mensaje
        // llega aquí con hwnd == ventana del módulo.
        if ((int)wp == RM_HOTKEY_ID) {
            PostMessageW(hwnd, RMWM_TOGGLE, 0, 0);
        }
        return 0;

    case RMWM_SCAN_DONE: {
        auto* v = (std::vector<std::wstring>*)lp;
        if (v) {
            g_r.paths = std::move(*v);
            delete v;
            rec_populate_rows();                         // gui.py:331 populate
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        g_r.scanBusy = false;
        return 0;
    }
    case RMWM_TOGGLE:
        rec_do_toggle(hwnd);                             // gui.py:341-361
        return 0;
    case RMWM_RELOAD:
        // reload_config(): re-apply the timer interval and re-render
        // (show_location / max_files_display / hold_duration are read fresh
        // by the timer/scan/paint/listener paths). Tanda D: also drop the
        // old hotkey and re-register the configured one (this handler runs
        // on the window's thread, the RegisterHotKey affinity requirement).
        rec_apply_refresh_timer(hwnd);
        rec_apply_hotkey(hwnd);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case RMWM_SHOW:
        recientes::show_window();
        return 0;
    case RMWM_HIDE:
        recientes::hide_window();
        return 0;
    case RMWM_STOP:
        // Unico camino de destruccion (ademas de WM_DESTROY): viene de
        // recientes::stop(), que ya ha desregistrado el listener.
        DestroyWindow(hwnd);                         // stop(): unconditional destroy
        return 0;

    case WM_DPICHANGED: {
        // best-effort DPI: rebuild fonts and follow the suggested rect
        g_r.dpi = HIWORD(wp);
        rec_build_fonts();
        RECT* r = (RECT*)lp;
        SetWindowPos(hwnd, nullptr, r->left, r->top,
                     r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_CLOSE:
        // Igual que el toggle: en la app unificada cerrar la ventana la oculta
        // y deja el listener vivo; el siguiente hold central la vuelve a
        // mostrar. DestroyWindow/RMWM_STOP solo los usa recientes::stop().
        recientes::hide_window();
        return 0;

    case WM_DESTROY:
        // El listener NO se desregistra aqui: recientes::stop() lo desregistra
        // antes de destruir; ocultar/toggle no pasa por este caso.
        // Tanda D: el atajo de DOS teclas SI se desregistra aqui, en el hilo
        // dueño de la ventana (afinidad del RegisterHotKey). Cubre tanto el
        // stop() en el mismo hilo (que ya desregistró y esta llamada es un
        // no-op fallido) como el stop() cross-thread vía RMWM_STOP, que no
        // puede desregistrar por afinidad.
        UnregisterHotKey(hwnd, RM_HOTKEY_ID);
        KillTimer(hwnd, RM_TIMER_REFRESH);
        g_r.timerIntervalMs = 0;
        rec_destroy_fonts();
        for (auto& p : g_r.brushCache) if (p.second) DeleteObject(p.second);
        g_r.brushCache.clear();
        g_r.hwnd = nullptr;
        g_r.visible = false;
        g_r.rows.clear();
        g_r.paths.clear();
        if (g_r.shimOwnsPump) PostQuitMessage(0);        // standalone shim mode exits
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void rec_set_shim_owns_pump(bool v) { g_r.shimOwnsPump = v; }

} // namespace recientes_impl
