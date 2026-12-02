// Portado de venta/shelltest/olinguan.cpp (Nov 6). Cambios:
//  - Motor de gestos EN PROCESO de Unified.exe (sin DllMain, sin
//    WatcherThread, sin eventos Global\OLINGUANWake_/OLINGUANRunning_, sin
//    puerta HostIsExplorer(); el host siempre es Unified.exe).
//  - venta::start() adquiere el mutex de instancia Local\OLINGUANInstance2
//    (ERROR_ALREADY_EXISTS => devuelve false: una copia DLL aun inyectada en
//    explorer.exe conserva los gestos) y lanza el hilo de aplicacion que
//    ejecuta la misma secuencia de init del AppThread original: ventana
//    oculta, StartWorker(), gancho WH_MOUSE_LL con modulo del propio exe
//    (GetModuleHandleW(nullptr)), LoadCfg() e inicializacion de captura.
//  - Icono de bandeja DESACTIVADO detras de VENTA_STANDALONE_TRAY (0): la
//    aplicacion unificada posee el unico icono; el codigo del tray permanece
//    en el archivo para poder construir la variante autonoma con =1.
//  - Costura de brillo: el manejo de WORKER_MSG_BRIGHTNESS llama a
//    venta::brightness_adjust_steps() (Brightness.cpp). [Historico Nov 6:
//    todo el codigo WMI/DXVA/AdjustBrightness se movio VERBATIM desde
//    olinguan.cpp; desde el pase Nov 27 Brightness.cpp es la cadena
//    DDC/WMI/gamma + OSD, ver mas abajo.]
//  - Filtro de eventos inyectados REVISADO: no se ignoran todos los
//    LLMHF_INJECTED (X-Mouse Button Control convive). Solo se ignoran los
//    eventos propios marcados con la cookie kVentaInjectedCookie en
//    dwExtraInfo; los inyectados externos (XMBC) pasan por la logica normal
//    de gestos y TAMBIEN alimentan el listener del boton central.
//  - Pase Nov 27, regla de inyectados configurable: la clave OPCIONAL
//    [Settings] AllowInjectedWheel (GetPrivateProfileIntW en LoadCfg,
//    default 1) controla el filtro. Con 1 vale lo anterior (solo se ignoran
//    los propios, los externos XMBC pasan); con 0 se vuelven a ignorar TODOS
//    los inyectados. Son los DOS UNICOS puntos funcionales tocados en este
//    archivo: (1) LoadCfg lee la clave en el global g_allowInjectedWheel;
//    (2) el calculo de `own` en MouseProc pasa a ser
//    injected && (dwExtraInfo == kVentaInjectedCookie || !g_allowInjectedWheel).
//    Todos los usos posteriores (boton central, rueda de brillo/volumen,
//    X-buttons, moves) pasan por esa UNICA variable `own`; no existe otro
//    sitio que filtre por LLMHF_INJECTED.
//  - Pase Nov 27, backend de brillo: Brightness.cpp ya NO es el puerto
//    VERBATIM de olinguan.cpp; es la cadena DDC-CI (todos los monitores,
//    relectura del valor real en cada gesto) -> WMI (todas las instancias,
//    veredicto sin-soporte cacheado tras el primer fallo) -> atenuacion por
//    gamma (rampa 15%..100%, guardado/restauracion exacta) con OSD
//    "Brillo N%" / "Brillo no disponible" en hilo dedicado. La API
//    venta::brightness_adjust_steps/brightness_reconfigure/brightness_shutdown
//    (Brightness.h) no cambia.
//  - Toda inyeccion propia (rueda de scroll lateral, teclas de volumen por
//    fallback, navegacion atras/adelante) usa SendInput con la cookie.
//  - API publica venta:: (GestureEngine.h): start/stop/reload_settings/
//    append_tray_menu/handle_menu_command/show_settings/settings_file_path/
//    captura_config_file_path/set_middle_button_listener. Ids de menu >= 40000
//    para no colisionar con ids de stage.
//  - captura.cpp copiado como Captura.cpp (integracion via captura.h).
//  - Pase Dic 2026 (auditoria del daemon): MouseProc NO puede bloquear (un
//    callback WH_MOUSE_LL de mas de 300 ms se retira en silencio): la
//    deteccion de barra de titulo usa IsTitleBarPointFast (solo GetWindowRect/
//    PtInRect, sin SendMessage a ventanas ajenas) y la opacidad/topmost de
//    ventanas ajenas se ejecuta en el worker (WORKER_MSG_TITLE_WHEEL /
//    WORKER_MSG_PIN). WM_POWERBROADCAST/WM_WTSSESSION_CHANGE/WM_DISPLAYCHANGE
//    limpian los botones pegados y el timer de scroll.
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <vector>
#include <string>
#include <cstdlib>
#include <cwchar>
#include <objbase.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <wtsapi32.h>

#include "captura.h"
#include "Brightness.h"
#include "GestureEngine.h"

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "wtsapi32.lib")

// 0 = Unified.exe posee el icono de bandeja (motor en proceso); 1 = variante
// autonoma (DLL/exe propio) que crea su icono de bandeja como el original.
#ifndef VENTA_STANDALONE_TRAY
#define VENTA_STANDALONE_TRAY 0
#endif

#define TRAY_MSG      (WM_APP + 1)
#define UNLOAD_MSG    (WM_APP + 2)
// Ids >= 40000 para no colisionar con los ids de stage (kStepperPlusBase etc.)
#define IDM_RESTORE   40001
#define IDM_EXIT      40002
#define IDM_SETTINGS  40003
#define IDM_CAPTURA_TOGGLE 40004

#define IDC_CHK_PIN         1001
#define IDC_CHK_WHEEL       1002
#define IDC_CHK_BRIGHT      1003
#define IDC_CHK_VOLUME      1004
#define IDC_CHK_SIDE_SCROLL 1005
#define IDC_CHK_SIDE_NAV    1006
#define IDC_BTN_ACEPTAR     1007

#define IDC_CHK_CAPTURA_ACTIVA   2001
#define IDC_CHK_NOTIF_CAPTURA    2004
#define IDC_CHK_NOTIF_GRABACION  2005
#define IDC_CHK_TIMER            2006
#define IDC_CMB_TIMER_POS        2007
#define IDC_CMB_FPS              2008
#define IDC_CMB_CALIDAD          2009
#define IDC_CHK_AUDIO            2010
#define IDC_BTN_CARPETA_CAPTURAS 2011
#define IDC_BTN_CARPETA_GRABACIONES 2012
#define IDC_BTN_ATAJO_CAPTURA    2013
#define IDC_BTN_ATAJO_GRABACION  2014
#define IDC_LBL_CAPTURAS_PATH    2016
#define IDC_LBL_GRABACIONES_PATH 2017
#define IDC_LBL_ATAJO_CAPTURA    2018
#define IDC_LBL_ATAJO_GRABACION  2019
#define IDC_LBL_TIMER_POS        2020
#define IDC_LBL_FPS              2021
#define IDC_LBL_CALIDAD          2022
#define IDC_LBL_CARPETA_CAPTURAS 2023
#define IDC_LBL_CARPETA_GRABACIONES 2024
#define IDC_TOGGLE_SIN_LIMITE    2025
#define IDC_EDIT_TAMANO_MB       2026
#define IDC_LBL_MB               2027

#define IDT_SCROLL 1

#define SCROLL_FIRST_DELAY_MS 500
#define SCROLL_REPEAT_MS      40

#define INST_MUTEX    L"Local\\OLINGUANInstance2"

static HANDLE g_instMutex = NULL;
static volatile LONG g_appThreadRunning = 0;

static bool SetTopmostState(HWND h, bool on) {
    return SetWindowPos(h, on ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE) != 0;
}

static void ApplyWindowState(HWND h, LONG_PTR ex, bool hasAlpha,
                             BYTE alpha, DWORD flags, COLORREF key) {
    SetLastError(0);
    LONG_PTR old = SetWindowLongPtrW(h, GWL_EXSTYLE, ex);
    BOOL ok = (old != 0) || (GetLastError() == 0);
    if (ok && (ex & WS_EX_LAYERED) && hasAlpha)
        SetLayeredWindowAttributes(h, key, alpha, flags);
    // si falla (ventana elevada), simplemente se omite en silencio
}

static HINSTANCE g_hInst = NULL;
static HWND g_hwndMain = NULL;
static HHOOK g_hook = NULL;
static HWND g_pinned = NULL;
static NOTIFYICONDATAW g_nid = {};
static HANDLE g_hAppThread = NULL;
static DWORD g_appThreadId = 0;
static HANDLE g_stateMutex = NULL;

// Cookie de inyeccion propia: todo evento que el motor inyecta via SendInput
// marca dwExtraInfo con este valor; MouseProc ignora unicamente los eventos
// LLMHF_INJECTED que llevan esta cookie (evita bucles con el scroll lateral).
// Los inyectados externos (p.ej. X-Mouse Button Control) NO llevan la cookie y
// pasan por la logica normal de gestos.
static const ULONG_PTR kVentaInjectedCookie = 0x56454E54494E4A53ULL; // "VENTINJS"

// Listener del boton central fisico/externo (venta::set_middle_button_listener).
static venta::MiddleButtonListener g_middleListener = NULL;
static void* g_middleListenerUser = NULL;

// Sincronizacion del arranque: start() espera el resultado de la
// inicializacion del hilo de aplicacion.
static HANDLE g_initReadyEvent = NULL;
static volatile LONG g_initResult = 0;

struct WinState {
    HWND hwnd;
    LONG_PTR origExStyle;
    bool hadLayered;
    bool gotAttrs;
    BYTE origAlpha;
    DWORD origFlags;
    COLORREF origKey;
    int transp;
    int accum;
};

static std::vector<WinState> g_states;

static void StateLock() {
    if (g_stateMutex) WaitForSingleObject(g_stateMutex, INFINITE);
}

static void StateUnlock() {
    if (g_stateMutex) ReleaseMutex(g_stateMutex);
}

static WinState* FindState(HWND h) {
    for (auto& s : g_states) if (s.hwnd == h) return &s;
    return NULL;
}

static WinState* GetOrCreateState(HWND h) {
    WinState* s = FindState(h);
    if (s) return s;
    WinState n = {};
    n.hwnd = h;
    n.origExStyle = GetWindowLongPtrW(h, GWL_EXSTYLE);
    n.hadLayered = (n.origExStyle & WS_EX_LAYERED) != 0;
    n.gotAttrs = false;
    n.origAlpha = 255;
    n.origFlags = LWA_ALPHA;
    n.transp = 0;
    n.accum = 0;
    if (n.hadLayered) {
        COLORREF key = 0;
        DWORD flags = 0;
        BYTE alpha = 255;
        if (GetLayeredWindowAttributes(h, &key, &alpha, &flags)) {
            n.origKey = key;
            n.origAlpha = alpha;
            n.origFlags = flags;
            n.gotAttrs = true;
        }
    }
    g_states.push_back(n);
    return &g_states.back();
}

static void RestoreOne(WinState& s) {
    if (!IsWindow(s.hwnd)) return;
    if (s.hadLayered) {
        LONG_PTR ex = GetWindowLongPtrW(s.hwnd, GWL_EXSTYLE) | WS_EX_LAYERED;
        if (s.gotAttrs)
            ApplyWindowState(s.hwnd, ex, true, s.origAlpha, s.origFlags, s.origKey);
        else
            ApplyWindowState(s.hwnd, ex, false, 0, 0, 0);
    } else {
        ApplyWindowState(s.hwnd, s.origExStyle & ~WS_EX_LAYERED, false, 0, 0, 0);
    }
    s.transp = 0;
}

static void ApplyTransparency(WinState& s) {
    if (!IsWindow(s.hwnd)) return;
    if (s.transp <= 0) {
        RestoreOne(s);
        return;
    }
    LONG_PTR ex = GetWindowLongPtrW(s.hwnd, GWL_EXSTYLE) | WS_EX_LAYERED;
    BYTE alpha = (BYTE)(255 * (100 - s.transp) / 100);
    ApplyWindowState(s.hwnd, ex, true, alpha, LWA_ALPHA, 0);
}

static void HandleWheel(HWND h, int delta) {
    StateLock();
    WinState* s = GetOrCreateState(h);
    s->accum += delta;
    const int STEP = WHEEL_DELTA * 2;
    while (s->accum >= STEP) {
        s->transp -= 5;
        s->accum -= STEP;
    }
    while (s->accum <= -STEP) {
        s->transp += 5;
        s->accum += STEP;
    }
    if (s->transp > 90) s->transp = 90;
    if (s->transp < 0)  s->transp = 0;
    ApplyTransparency(*s);
    StateUnlock();
}

static void EnsureTaskbarOnTop() {
    HWND tb = FindWindowW(L"Shell_TrayWnd", NULL);
    if (tb) SetWindowPos(tb, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    HWND sec = NULL;
    while ((sec = FindWindowExW(NULL, sec, L"Shell_SecondaryTrayWnd", NULL)) != NULL) {
        SetWindowPos(sec, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
}

static void ToggleTopmost(HWND h) {
    StateLock();
    if (g_pinned == h) {
        SetTopmostState(h, false);
        g_pinned = NULL;
        StateUnlock();
        return;
    }
    if (g_pinned && IsWindow(g_pinned))
        SetTopmostState(g_pinned, false);
    if (SetTopmostState(h, true)) {
        // Mantener barra de tareas accesible (no bloquear botones) - como StartAllBack
        EnsureTaskbarOnTop();
    }
    g_pinned = h;
    StateUnlock();
}

#define WORKER_MSG_BRIGHTNESS (WM_APP + 21)
#define WORKER_MSG_VOLUME     (WM_APP + 22)
// Trabajo sobre ventanas de OTROS procesos (opacidad de barra de titulo y
// topmost): lo ejecuta SIEMPRE el worker, nunca MouseProc. El hook de bajo
// nivel solo encola (presupuesto de 300 ms, ver IsTitleBarPointFast).
#define WORKER_MSG_TITLE_WHEEL (WM_APP + 23)
#define WORKER_MSG_PIN         (WM_APP + 24)
// El backend de brillo vive en Brightness.cpp (cadena DDC-CI -> WMI -> gamma
// con OSD en hilo dedicado, pase Nov 27); el WorkerProc despacha por la
// costura venta::brightness_adjust_steps().

static IAudioEndpointVolume* g_epVol = NULL;
static DWORD g_workerTid = 0;
static HANDLE g_workerTh = NULL;

static bool EnsureVolume() {
    if (g_epVol) return true;
    IMMDeviceEnumerator* de = NULL;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), NULL, CLSCTX_INPROC_SERVER,
                                  __uuidof(IMMDeviceEnumerator), (void**)&de);
    if (FAILED(hr) || !de) return false;
    IMMDevice* dev = NULL;
    if (SUCCEEDED(de->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) && dev) {
        dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, NULL, (void**)&g_epVol);
        dev->Release();
    }
    de->Release();
    return g_epVol != NULL;
}

static void AdjustVolume(int steps) {
    if (!steps) return;
    if (EnsureVolume()) {
        int n = steps > 0 ? steps : -steps;
        HRESULT hr = S_OK;
        for (int i = 0; i < n; i++) {
            hr = (steps > 0) ? g_epVol->VolumeStepUp(NULL) : g_epVol->VolumeStepDown(NULL);
            if (FAILED(hr)) break;
        }
        if (SUCCEEDED(hr))
            return;
        // fuerza re-creación próxima vez
        if (g_epVol) { g_epVol->Release(); g_epVol = NULL; }
    }
    // Fallback universal: simula teclas multimedia (funciona aunque endpoint falle, p.ej. dispositivo BT)
    // Enviado via SendInput con la cookie de inyeccion propia (keybd_event no
    // permite dwExtraInfo y quedaria sin marcar).
    int n = steps > 0 ? steps : -steps;
    WORD vk = (steps > 0) ? VK_VOLUME_UP : VK_VOLUME_DOWN;
    for (int i = 0; i < n; i++) {
        INPUT in[2] = {};
        in[0].type = INPUT_KEYBOARD;
        in[0].ki.wVk = vk;
        in[0].ki.dwExtraInfo = kVentaInjectedCookie;
        in[1].type = INPUT_KEYBOARD;
        in[1].ki.wVk = vk;
        in[1].ki.dwFlags = KEYEVENTF_KEYUP;
        in[1].ki.dwExtraInfo = kVentaInjectedCookie;
        SendInput(2, in, sizeof(INPUT));
    }
}

static DWORD WINAPI WorkerProc(LPVOID) {
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bool comOk = SUCCEEDED(hr);
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (msg.message == WORKER_MSG_BRIGHTNESS)
            venta::brightness_adjust_steps((int)(INT_PTR)msg.wParam);
        else if (msg.message == WORKER_MSG_VOLUME)
            AdjustVolume((int)(INT_PTR)msg.wParam);
        else if (msg.message == WORKER_MSG_TITLE_WHEEL) {
            // Opacidad de ventana ajena: aqui si se puede tocar (no es el hook).
            HWND target = (HWND)(INT_PTR)msg.wParam;
            if (target && IsWindow(target))
                HandleWheel(target, (int)(INT_PTR)msg.lParam);
        } else if (msg.message == WORKER_MSG_PIN) {
            HWND target = (HWND)(INT_PTR)msg.wParam;
            if (target && IsWindow(target))
                ToggleTopmost(target);
        }
    }
    if (g_epVol) { g_epVol->Release(); g_epVol = NULL; }
    venta::brightness_shutdown();
    if (comOk) CoUninitialize();
    return 0;
}

static void StartWorker() {
    if (g_workerTh) return;
    g_workerTh = CreateThread(NULL, 0, WorkerProc, NULL, 0, &g_workerTid);
}

static void StopWorker() {
    if (!g_workerTh) return;
    DWORD tid = g_workerTid;
    PostThreadMessageW(tid, WM_QUIT, 0, 0);
    if (tid && GetCurrentThreadId() != tid)
        WaitForSingleObject(g_workerTh, 2000);
    CloseHandle(g_workerTh);
    g_workerTh = NULL;
    g_workerTid = 0;
}

static HWND RootFromPoint(POINT pt) {
    HWND h = WindowFromPoint(pt);
    if (!h) return NULL;
    return GetAncestor(h, GA_ROOT);
}

static bool NcHitCaption(HWND h, POINT pt) {
    DWORD_PTR res = 0;
    if (SendMessageTimeoutW(h, WM_NCHITTEST, 0,
                            (LPARAM)MAKELPARAM((SHORT)pt.x, (SHORT)pt.y),
                            SMTO_ABORTIFHUNG, 150, &res)) {
        return (LONG_PTR)res == HTCAPTION;
    }
    return false;
}

typedef HANDLE(WINAPI* GetWindowDpiAwarenessContextFn)(HWND);
typedef int(WINAPI* GetAwarenessFromDpiAwarenessContextFn)(HANDLE);
typedef UINT(WINAPI* GetDpiForWindowFn)(HWND);

static bool IsTitleBarPoint(HWND root, POINT pt) {
    if (!root) return false;
    if (NcHitCaption(root, pt)) return true;
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    if (u32) {
        GetWindowDpiAwarenessContextFn gwac =
            (GetWindowDpiAwarenessContextFn)GetProcAddress(u32, "GetWindowDpiAwarenessContext");
        GetAwarenessFromDpiAwarenessContextFn gafdc =
            (GetAwarenessFromDpiAwarenessContextFn)GetProcAddress(u32, "GetAwarenessFromDpiAwarenessContext");
        GetDpiForWindowFn gdfw =
            (GetDpiForWindowFn)GetProcAddress(u32, "GetDpiForWindow");
        if (gwac && gafdc && gdfw) {
            HANDLE ctx = gwac(root);
            if (ctx && gafdc(ctx) == 0) {
                UINT winDpi = gdfw(root);
                if (winDpi && winDpi != 96) {
                    POINT sp = pt;
                    sp.x = MulDiv(sp.x, 96, (int)winDpi);
                    sp.y = MulDiv(sp.y, 96, (int)winDpi);
                    if (NcHitCaption(root, sp)) return true;
                }
            }
        }
    }
    RECT wr;
    if (GetWindowRect(root, &wr) && PtInRect(&wr, pt)) {
        int h = GetSystemMetrics(SM_CYCAPTION) + GetSystemMetrics(SM_CYFRAME);
        int h2 = GetSystemMetrics(SM_CYCAPTION) + GetSystemMetrics(SM_CYFIXEDFRAME);
        if (h2 > h) h = h2;
        // Windows 11 y apps UWP tienen barra más alta / custom; ampliar margen a 60px para pin fiable
        if (h < 60) h = 60;
        if (pt.y >= wr.top && pt.y < wr.top + h) return true;
        // Fallback adicional: si la ventana tiene WS_CAPTION, considerar los 50px superiores como barra
        LONG style = GetWindowLongW(root, GWL_STYLE);
        if ((style & WS_CAPTION) == WS_CAPTION) {
            if (pt.y >= wr.top && pt.y < wr.top + 50) return true;
        }
    }
    // Último intento: TitleBarInfo (para ventanas con barra custom)
    TITLEBARINFO ti = { sizeof(TITLEBARINFO) };
    if (GetWindowRect(root, &wr) && GetTitleBarInfo(root, &ti)) {
        RECT tr = ti.rcTitleBar;
        RECT trScreen = tr;
        OffsetRect(&trScreen, wr.left, wr.top); // por si rcTitleBar viene relativo a la ventana
        if (tr.right > tr.left && (PtInRect(&tr, pt) || PtInRect(&trScreen, pt))) return true;
        if (PtInRect(&wr, pt) && (pt.y - wr.top) < 45) {
            LONG ex = GetWindowLongW(root, GWL_EXSTYLE);
            if (!(ex & WS_EX_TOOLWINDOW)) return true;
        }
    }
    return false;
}

// Variante NO bloqueante para MouseProc (el hook). PRESUPUESTO DEL HOOK: un
// callback WH_MOUSE_LL que tarde mas de LowLevelHooksTimeout (300 ms por
// defecto) se retira EN SILENCIO y los gestos mueren hasta el reintento de
// 60 s. Por eso aqui solo hay consultas locales (GetWindowRect/PtInRect/
// GetWindowLong) y NUNCA SendMessage/SendMessageTimeout a ventanas ajenas,
// ni SetWindowPos: el hook solo encola en el worker. IsTitleBarPoint (con
// WM_NCHITTEST y TitleBarInfo) queda para usos FUERA del hook.
static bool IsTitleBarPointFast(HWND root, POINT pt) {
    if (!root) return false;
    RECT wr;
    if (!GetWindowRect(root, &wr) || !PtInRect(&wr, pt)) return false;

    // Ventana maximizada: Windows la estira mas alla del monitor el borde de
    // redimension (SM_CYFRAME + SM_CXPADDEDBORDER), asi que la barra VISIBLE
    // empieza en wr.top + ese borde y no en wr.top.
    int top = wr.top;
    if (IsZoomed(root)) {
        top += GetSystemMetrics(SM_CYFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
    }
    int band = GetSystemMetrics(SM_CYCAPTION) + GetSystemMetrics(SM_CYFRAME);
    const int band2 = GetSystemMetrics(SM_CYCAPTION) + GetSystemMetrics(SM_CYFIXEDFRAME);
    if (band2 > band) band = band2;
    // Windows 11 y apps UWP tienen barra mas alta / custom; mismo margen
    // generoso de 60 px que la version bloqueante.
    if (band < 60) band = 60;
    if (pt.y < top || pt.y >= top + band) return false;

    LONG style = GetWindowLongW(root, GWL_STYLE);
    if ((style & WS_CAPTION) == WS_CAPTION) return true;
    // Sin WS_CAPTION (barra custom): aceptar la franja superior, salvo
    // tool windows (overlays/OSD) que no deben capturar la rueda.
    LONG ex = GetWindowLongW(root, GWL_EXSTYLE);
    return (ex & WS_EX_TOOLWINDOW) == 0;
}

static void RevertAll() {
    StateLock();
    for (auto& s : g_states) RestoreOne(s);
    g_states.clear();
    if (g_pinned && IsWindow(g_pinned))
        SetTopmostState(g_pinned, false);
    g_pinned = NULL;
    StateUnlock();
}

static volatile LONG g_leftDown = 0;
static volatile LONG g_middleDown = 0;
static volatile LONG g_middleAteWheel = 0;
static POINT g_mDownPt = {0, 0};
static int   g_mDragRemY = 0;
static volatile LONG g_mDragActive = 0;

#define DRAG_PIXELS_PER_STEP  22

static int WheelNotches(short delta) {
    int n = delta / WHEEL_DELTA;
    if (n == 0 && delta != 0) n = delta > 0 ? 1 : -1;
    return n;
}

// Encola trabajo al worker. Sin reintentos ni Sleep: MouseProc corre en el
// hook de bajo nivel y NO puede bloquearse (si el worker aun no tiene cola,
// el evento se descarta; la cola existe desde el arranque del motor).
static void PostWorker(UINT msg, int steps) {
    if (!g_workerTid || !steps) return;
    PostThreadMessageW(g_workerTid, msg, (WPARAM)(INT_PTR)steps, 0);
}

static void PostWorkerMsg(UINT msg, WPARAM wp, LPARAM lp) {
    if (!g_workerTid) return;
    PostThreadMessageW(g_workerTid, msg, wp, lp);
}

// ===== Configuracion: cada funcion activable/desactivable por separado (por defecto todas ON) =====
struct Settings {
    bool pinTopmost;
    bool wheelOpacity;
    bool brightnessGesture;
    bool volumeGesture;
    bool sideScroll;
    bool sideNav;
};

static Settings g_cfg = { true, true, true, true, true, true };
// [Settings] AllowInjectedWheel (OPCIONAL, default 1; edit de LoadCfg, punto
// funcional 1/2 de este archivo): 1 = solo se ignoran los eventos inyectados
// PROPIOS (cookie kVentaInjectedCookie) y los externos (XMBC) pasan por la
// logica de gestos; 0 = se ignoran TODOS los inyectados (comportamiento
// estricto previo a convivir con X-Mouse Button Control). Lo consume
// unicamente el calculo de `own` en MouseProc.
static bool g_allowInjectedWheel = true;
static HWND     g_settingsHwnd = NULL;

static const wchar_t* GetCfgPath() {
    static wchar_t path[MAX_PATH] = {};
    if (!path[0]) {
        wchar_t app[MAX_PATH] = {};
        if (SHGetFolderPathW(NULL, CSIDL_APPDATA, NULL, SHGFP_TYPE_CURRENT, app) == S_OK) {
            wsprintfW(path, L"%s\\OLINGUAN.ini", app);
            // Migra la configuracion de la version anterior una sola vez.
            if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) {
                wchar_t oldPath[MAX_PATH] = {};
                wsprintfW(oldPath, L"%s\\VentaShell.ini", app);
                if (GetFileAttributesW(oldPath) != INVALID_FILE_ATTRIBUTES) {
                    CopyFileW(oldPath, path, FALSE);
                }
            }
        } else {
            lstrcpyW(path, L"OLINGUAN.ini");
        }
    }
    return path;
}

static void SaveCfg() {
    const wchar_t* p = GetCfgPath();
    WritePrivateProfileStringW(L"Settings", L"PinTopmost",        g_cfg.pinTopmost        ? L"1" : L"0", p);
    WritePrivateProfileStringW(L"Settings", L"WheelOpacity",      g_cfg.wheelOpacity      ? L"1" : L"0", p);
    WritePrivateProfileStringW(L"Settings", L"BrightnessGesture", g_cfg.brightnessGesture ? L"1" : L"0", p);
    WritePrivateProfileStringW(L"Settings", L"VolumeGesture",     g_cfg.volumeGesture     ? L"1" : L"0", p);
    WritePrivateProfileStringW(L"Settings", L"SideScroll",        g_cfg.sideScroll        ? L"1" : L"0", p);
    WritePrivateProfileStringW(L"Settings", L"SideNav",           g_cfg.sideNav           ? L"1" : L"0", p);
}

static void LoadCfg() {
    const wchar_t* p = GetCfgPath();
    g_cfg.pinTopmost        = GetPrivateProfileIntW(L"Settings", L"PinTopmost",        1, p) != 0;
    g_cfg.wheelOpacity      = GetPrivateProfileIntW(L"Settings", L"WheelOpacity",      1, p) != 0;
    g_cfg.brightnessGesture = GetPrivateProfileIntW(L"Settings", L"BrightnessGesture", 1, p) != 0;
    g_cfg.volumeGesture     = GetPrivateProfileIntW(L"Settings", L"VolumeGesture",     1, p) != 0;
    g_cfg.sideScroll        = GetPrivateProfileIntW(L"Settings", L"SideScroll",        1, p) != 0;
    g_cfg.sideNav           = GetPrivateProfileIntW(L"Settings", L"SideNav",           1, p) != 0;
    // Punto funcional 1/2 del pase Nov 27 (clave opcional, default 1).
    g_allowInjectedWheel = GetPrivateProfileIntW(L"Settings", L"AllowInjectedWheel", 1, p) != 0;
}

// ===== Botones laterales: scroll con repeticion sostenida (como flecha de teclado) =====
static bool   g_scrollActive   = false;
static int    g_scrollBtn      = 0;
static DWORD  g_scrollStart    = 0;
static bool   g_scrollRepeated = false;
static bool   g_swallowX       = false;

static void InjectWheel(short delta) {
    // Inyeccion propia marcada con la cookie: mouse_event no permite
    // dwExtraInfo, por eso se usa SendInput (regla anti-bucle).
    INPUT in = {};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = MOUSEEVENTF_WHEEL;
    in.mi.mouseData = (DWORD)(int)delta;
    in.mi.dwExtraInfo = kVentaInjectedCookie;
    SendInput(1, &in, sizeof(INPUT));
}

static void StopScrollRepeat() {
    if (g_scrollActive) {
        g_scrollActive = false;
        KillTimer(g_hwndMain, IDT_SCROLL);
    }
}

static void StartScrollRepeat(int btn) {
    StopScrollRepeat();
    if (btn == XBUTTON1) InjectWheel(WHEEL_DELTA);
    else if (btn == XBUTTON2) InjectWheel(-WHEEL_DELTA);
    else return;
    g_scrollActive = true;
    g_scrollBtn = btn;
    g_scrollStart = GetTickCount();
    g_scrollRepeated = false;
    SetTimer(g_hwndMain, IDT_SCROLL, SCROLL_REPEAT_MS, NULL);
}

static void ScrollRepeatTick() {
    if (!g_scrollActive) return;
    if (!g_scrollRepeated && GetTickCount() - g_scrollStart < SCROLL_FIRST_DELAY_MS) return;
    g_scrollRepeated = true;
    InjectWheel(g_scrollBtn == XBUTTON1 ? WHEEL_DELTA : -WHEEL_DELTA);
}

static void SendBrowserNav(int btn) {
    // Funcion nativa de Windows de los botones laterales: atras / adelante
    // (inyeccion propia marcada con la cookie).
    WORD vk = (btn == XBUTTON1) ? VK_BROWSER_BACK : VK_BROWSER_FORWARD;
    INPUT in = {};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    in.ki.dwExtraInfo = kVentaInjectedCookie;
    SendInput(1, &in, sizeof(INPUT));
    in.ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(1, &in, sizeof(INPUT));
}

// ===== Ventana grafica de ajustes =====
static bool ToggleGet(HWND w, int id);
static void ToggleSet(HWND w, int id, bool on);

static void ApplyCfgFromUi() {
    g_cfg.pinTopmost        = ToggleGet(g_settingsHwnd, IDC_CHK_PIN);
    g_cfg.wheelOpacity      = ToggleGet(g_settingsHwnd, IDC_CHK_WHEEL);
    g_cfg.brightnessGesture = ToggleGet(g_settingsHwnd, IDC_CHK_BRIGHT);
    g_cfg.volumeGesture     = ToggleGet(g_settingsHwnd, IDC_CHK_VOLUME);
    g_cfg.sideScroll        = ToggleGet(g_settingsHwnd, IDC_CHK_SIDE_SCROLL);
    g_cfg.sideNav           = ToggleGet(g_settingsHwnd, IDC_CHK_SIDE_NAV);
    SaveCfg();
}

static UINT SettingsDpi() {
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    if (u32) {
        typedef UINT(WINAPI* GetDpiForSystemFn)();
        GetDpiForSystemFn fn = (GetDpiForSystemFn)GetProcAddress(u32, "GetDpiForSystem");
        if (fn) return fn();
    }
    HDC dc = GetDC(NULL);
    UINT dpi = 96;
    if (dc) {
        dpi = (UINT)GetDeviceCaps(dc, LOGPIXELSY);
        ReleaseDC(NULL, dc);
    }
    return dpi ? dpi : 96;
}

static UINT  g_settingsDpi = 96;
static HFONT g_settingsFont = NULL;
static bool  g_settingsFontOwned = false;
static HWND  g_settingsCapturaCtrls[48];
static int   g_settingsCapturaCount = 0;
static bool  g_settingsCapturaVisible = false;
static bool  g_settingsExpanded = false;
static bool  g_settingsUpdating = false;
static int   g_settingsBaseHeight = 0;
static int   g_settingsExpandedHeight = 0;

static int S(int value) {
    return MulDiv(value, (int)g_settingsDpi, 96);
}

// ===== Interruptor compacto (cuadradito azul a la derecha / gris a la izquierda) =====
#define TOGGLE_CLASS  L"OLINGUANToggle"
#define TGL_GETCHECK  (WM_APP + 30)
#define TGL_SETCHECK  (WM_APP + 31)

struct ToggleState {
    bool checked = false;
    HFONT font = NULL;
};

static void ToggleFlip(HWND h) {
    ToggleState* st = reinterpret_cast<ToggleState*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    if (!st) return;
    st->checked = !st->checked;
    InvalidateRect(h, NULL, FALSE);
    SendMessageW(GetParent(h), WM_COMMAND,
                 MAKEWPARAM(GetDlgCtrlID(h), BN_CLICKED), (LPARAM)h);
}

static LRESULT CALLBACK ToggleProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    ToggleState* st = reinterpret_cast<ToggleState*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    switch (msg) {
    case WM_CREATE:
        st = new ToggleState();
        SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
        return 0;
    case WM_SETFONT:
        if (st) {
            st->font = (HFONT)wp;
            InvalidateRect(h, NULL, FALSE);
        }
        return 0;
    case WM_GETFONT:
        return st ? (LRESULT)st->font : 0;
    case TGL_GETCHECK:
    case BM_GETCHECK:
        return (st && st->checked) ? BST_CHECKED : BST_UNCHECKED;
    case TGL_SETCHECK:
    case BM_SETCHECK:
        if (st) {
            const bool checked = (wp == BST_CHECKED);
            if (st->checked != checked) {
                st->checked = checked;
                InvalidateRect(h, NULL, FALSE);
            }
        }
        return 0;
    case BM_CLICK:
        SetFocus(h);
        ToggleFlip(h);
        return 0;
    case WM_LBUTTONDOWN:
        SetFocus(h);
        ToggleFlip(h);
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_SPACE || wp == VK_RETURN) {
            ToggleFlip(h);
            return 0;
        }
        break;
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
    case WM_ENABLE:
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        if (rc.right <= 0 || rc.bottom <= 0) {
            EndPaint(h, &ps);
            return 0;
        }

        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
        HGDIOBJ oldBmp = SelectObject(mem, bmp);
        HBRUSH bg = CreateSolidBrush(GetSysColor(COLOR_BTNFACE));
        FillRect(mem, &rc, bg);
        DeleteObject(bg);

        const bool enabled = IsWindowEnabled(h) != FALSE;
        const bool on = st && st->checked;
        const int trackW = 38;
        const int trackH = 18;
        const int tx = rc.right - trackW - 2;
        const int ty = (rc.bottom - trackH) / 2;

        HBRUSH trackBrush = CreateSolidBrush(
            !enabled ? RGB(238, 238, 238) : (on ? RGB(214, 233, 248) : RGB(235, 235, 235)));
        HPEN trackPen = CreatePen(PS_SOLID, 1,
            !enabled ? RGB(205, 205, 205) : (on ? RGB(0, 120, 212) : RGB(180, 180, 180)));
        HGDIOBJ oldBrush = SelectObject(mem, trackBrush);
        HGDIOBJ oldPen = SelectObject(mem, trackPen);
        RoundRect(mem, tx, ty + 1, tx + trackW, ty + trackH - 1, 8, 8);
        SelectObject(mem, oldBrush);
        SelectObject(mem, oldPen);
        DeleteObject(trackBrush);
        DeleteObject(trackPen);

        const int knobW = 14;
        const int knobH = 14;
        const int kx = on ? (tx + trackW - knobW - 2) : (tx + 2);
        const int ky = ty + (trackH - knobH) / 2;
        HBRUSH knobBrush = CreateSolidBrush(
            !enabled ? RGB(185, 185, 185) : (on ? RGB(0, 120, 212) : RGB(145, 145, 145)));
        HPEN knobPen = CreatePen(PS_SOLID, 1,
            !enabled ? RGB(160, 160, 160) : (on ? RGB(0, 90, 158) : RGB(115, 115, 115)));
        oldBrush = SelectObject(mem, knobBrush);
        oldPen = SelectObject(mem, knobPen);
        RoundRect(mem, kx, ky, kx + knobW, ky + knobH, 3, 3);
        SelectObject(mem, oldBrush);
        SelectObject(mem, oldPen);
        DeleteObject(knobBrush);
        DeleteObject(knobPen);

        wchar_t text[512] = {};
        GetWindowTextW(h, text, ARRAYSIZE(text));
        SetBkMode(mem, TRANSPARENT);
        SetTextColor(mem, enabled ? GetSysColor(COLOR_BTNTEXT) : GetSysColor(COLOR_GRAYTEXT));
        HFONT font = (st && st->font) ? st->font : (HFONT)GetStockObject(DEFAULT_GUI_FONT);
        HGDIOBJ oldFont = SelectObject(mem, font);
        RECT textRect = { 0, 0, rc.right - trackW - 8, rc.bottom };
        DrawTextW(mem, text, -1, &textRect,
                  DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
        SelectObject(mem, oldFont);

        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, oldBmp);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_NCDESTROY:
        delete st;
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        break;
    default:
        break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static void RegisterToggleClass() {
    static bool registered = false;
    if (registered) return;
    WNDCLASSEXW wc = { sizeof(wc) };
    wc.lpfnWndProc = ToggleProc;
    wc.hInstance = g_hInst;
    wc.hCursor = LoadCursorW(NULL, IDC_HAND);
    wc.lpszClassName = TOGGLE_CLASS;
    registered = RegisterClassExW(&wc) != 0;
}

static bool ToggleGet(HWND w, int id) {
    return SendDlgItemMessageW(w, id, TGL_GETCHECK, 0, 0) == BST_CHECKED;
}

static void ToggleSet(HWND w, int id, bool on) {
    SendDlgItemMessageW(w, id, TGL_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0);
}

static HWND CreateSettingsControl(HWND parent, LPCWSTR cls, LPCWSTR text,
                                  DWORD style, int x, int y, int w, int h,
                                  int id, bool capturaPanel) {
    const DWORD finalStyle = WS_CHILD | (capturaPanel ? 0 : WS_VISIBLE) | style;
    HWND c = CreateWindowExW(0, cls, text, finalStyle,
                             S(x), S(y), S(w), S(h), parent,
                             (HMENU)(INT_PTR)id, g_hInst, NULL);
    if (!c) return NULL;
    if (g_settingsFont) SendMessageW(c, WM_SETFONT, (WPARAM)g_settingsFont, TRUE);
    if (capturaPanel && g_settingsCapturaCount < (int)ARRAYSIZE(g_settingsCapturaCtrls)) {
        g_settingsCapturaCtrls[g_settingsCapturaCount++] = c;
    }
    return c;
}

static HWND CreateToggle(HWND parent, int id, LPCWSTR text,
                         int x, int y, int w, int h, bool capturaPanel) {
    return CreateSettingsControl(parent, TOGGLE_CLASS, text, WS_TABSTOP,
                                 x, y, w, h, id, capturaPanel);
}

static HWND CreateSettingsEdit(HWND parent, int id, LPCWSTR text,
                               int x, int y, int w, int h, bool capturaPanel) {
    const DWORD style = WS_CHILD | (capturaPanel ? 0 : WS_VISIBLE) |
                        WS_TABSTOP | ES_AUTOHSCROLL | ES_NUMBER;
    HWND c = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", text, style,
                             S(x), S(y), S(w), S(h), parent,
                             (HMENU)(INT_PTR)id, g_hInst, NULL);
    if (!c) return NULL;
    if (g_settingsFont) SendMessageW(c, WM_SETFONT, (WPARAM)g_settingsFont, TRUE);
    if (capturaPanel && g_settingsCapturaCount < (int)ARRAYSIZE(g_settingsCapturaCtrls)) {
        g_settingsCapturaCtrls[g_settingsCapturaCount++] = c;
    }
    return c;
}

static void PositionSettingsClose(HWND w) {
    RECT rc;
    GetClientRect(w, &rc);
    HWND close = GetDlgItem(w, IDC_BTN_ACEPTAR);
    if (close) {
        SetWindowPos(close, NULL, rc.right - S(140), rc.bottom - S(40),
                     S(110), S(28), SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

static void SetSettingsExpanded(bool expanded) {
    if (!g_settingsHwnd) return;
    if (g_settingsExpanded == expanded) {
        PositionSettingsClose(g_settingsHwnd);
        return;
    }
    g_settingsExpanded = expanded;

    RECT wr;
    GetWindowRect(g_settingsHwnd, &wr);
    RECT rc = { 0, 0, S(800), expanded ? g_settingsExpandedHeight : g_settingsBaseHeight };
    AdjustWindowRectEx(&rc, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, FALSE,
                       WS_EX_DLGMODALFRAME);
    const int ww = rc.right - rc.left;
    const int wh = rc.bottom - rc.top;
    int x = wr.left;
    int y = wr.top;
    HMONITOR mon = MonitorFromWindow(g_settingsHwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = { sizeof(mi) };
    if (GetMonitorInfoW(mon, &mi)) {
        if (y + wh > mi.rcWork.bottom) y = mi.rcWork.bottom - wh;
        if (y < mi.rcWork.top) y = mi.rcWork.top;
    }
    SetWindowPos(g_settingsHwnd, NULL, x, y, ww, wh, SWP_NOZORDER | SWP_NOACTIVATE);
    PositionSettingsClose(g_settingsHwnd);
}

static void ShowCapturaControls(bool show) {
    if (g_settingsCapturaVisible == show) return;
    g_settingsCapturaVisible = show;
    for (int i = 0; i < g_settingsCapturaCount; ++i) {
        ShowWindow(g_settingsCapturaCtrls[i], show ? SW_SHOW : SW_HIDE);
    }
}

static void SetComboSelection(HWND w, int id, int index) {
    SendDlgItemMessageW(w, id, CB_SETCURSEL, (WPARAM)index, 0);
}

// Refresca el estado del modulo de captura dentro del cuadro de ajustes.
static void RefreshCapturaUi() {
    if (!g_settingsHwnd || g_settingsUpdating) return;
    g_settingsUpdating = true;

    CapturaAjustes a;
    CapturaModuloObtenerAjustes(a);

    ToggleSet(g_settingsHwnd, IDC_CHK_CAPTURA_ACTIVA, a.activo);
    ToggleSet(g_settingsHwnd, IDC_CHK_NOTIF_CAPTURA, a.notificarCaptura);
    ToggleSet(g_settingsHwnd, IDC_CHK_NOTIF_GRABACION, a.notificarGrabacion);
    ToggleSet(g_settingsHwnd, IDC_CHK_TIMER, a.mostrarTemporizador);
    ToggleSet(g_settingsHwnd, IDC_CHK_AUDIO, a.grabarAudio);

    const bool sinLimite = (a.tamanoMaximoMb == 0);
    ToggleSet(g_settingsHwnd, IDC_TOGGLE_SIN_LIMITE, sinLimite);

    SetComboSelection(g_settingsHwnd, IDC_CMB_TIMER_POS, a.posicionTemporizador);
    SetComboSelection(g_settingsHwnd, IDC_CMB_FPS, a.fps == 60 ? 1 : 0);
    SetComboSelection(g_settingsHwnd, IDC_CMB_CALIDAD, a.calidad);

    SetDlgItemTextW(g_settingsHwnd, IDC_LBL_CAPTURAS_PATH, a.carpetaCapturas.c_str());
    SetDlgItemTextW(g_settingsHwnd, IDC_LBL_GRABACIONES_PATH, a.carpetaGrabaciones.c_str());

    const std::wstring atajoCaptura = L"Atajo de captura: " + a.atajoCaptura;
    const std::wstring atajoGrabacion = L"Atajo de grabación: " + a.atajoGrabacion;
    SetDlgItemTextW(g_settingsHwnd, IDC_LBL_ATAJO_CAPTURA, atajoCaptura.c_str());
    SetDlgItemTextW(g_settingsHwnd, IDC_LBL_ATAJO_GRABACION, atajoGrabacion.c_str());

    HWND editTamano = GetDlgItem(g_settingsHwnd, IDC_EDIT_TAMANO_MB);

    const BOOL grabando = a.grabando ? TRUE : FALSE;
    EnableWindow(GetDlgItem(g_settingsHwnd, IDC_CMB_FPS), !grabando);
    EnableWindow(GetDlgItem(g_settingsHwnd, IDC_CMB_CALIDAD), !grabando);
    EnableWindow(GetDlgItem(g_settingsHwnd, IDC_CHK_AUDIO), !grabando);
    EnableWindow(GetDlgItem(g_settingsHwnd, IDC_BTN_CARPETA_GRABACIONES), !grabando);
    EnableWindow(GetDlgItem(g_settingsHwnd, IDC_BTN_ATAJO_GRABACION), !grabando);
    EnableWindow(GetDlgItem(g_settingsHwnd, IDC_TOGGLE_SIN_LIMITE), !grabando);
    EnableWindow(editTamano, !grabando && !sinLimite);
    EnableWindow(GetDlgItem(g_settingsHwnd, IDC_LBL_MB), !grabando && !sinLimite);

    EnableWindow(GetDlgItem(g_settingsHwnd, IDC_CMB_TIMER_POS), a.mostrarTemporizador);
    EnableWindow(GetDlgItem(g_settingsHwnd, IDC_LBL_TIMER_POS), a.mostrarTemporizador);

    ShowCapturaControls(a.activo);
    SetSettingsExpanded(a.activo);

    g_settingsUpdating = false;
}

static void ActualizarEditTamano(HWND h) {
    CapturaAjustes a;
    CapturaModuloObtenerAjustes(a);
    const bool sinLimite = (a.tamanoMaximoMb == 0);
    const BOOL grabando = a.grabando ? TRUE : FALSE;
    ToggleSet(h, IDC_TOGGLE_SIN_LIMITE, sinLimite);
    HWND edit = GetDlgItem(h, IDC_EDIT_TAMANO_MB);
    if (edit) {
        SetWindowTextW(edit,
                       sinLimite ? L"0" : std::to_wstring(a.tamanoMaximoMb).c_str());
        EnableWindow(edit, !sinLimite && !grabando);
    }
    EnableWindow(GetDlgItem(h, IDC_LBL_MB), !sinLimite && !grabando);
}

static void ApplyTamanoDesdeEdit(HWND h) {
    wchar_t buffer[32] = {};
    GetDlgItemTextW(h, IDC_EDIT_TAMANO_MB, buffer, ARRAYSIZE(buffer));
    wchar_t* end = nullptr;
    const unsigned long value = wcstoul(buffer, &end, 10);
    if (buffer[0] != L'\0' && end != nullptr && *end == L'\0' && value > 0) {
        CapturaModuloEstablecerTamanoMaximo((DWORD)value);
    }
}

static LRESULT CALLBACK SettingsProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_COMMAND: {
        const int id = LOWORD(wp);
        const int code = HIWORD(wp);
        if (id == IDC_BTN_ACEPTAR) {
            if (code == BN_CLICKED) {
                ApplyTamanoDesdeEdit(h);
                DestroyWindow(h);
            }
            return 0;
        }
        if (id >= IDC_CHK_PIN && id <= IDC_CHK_SIDE_NAV) {
            if (code == BN_CLICKED) ApplyCfgFromUi();
            return 0;
        }
        if (id == IDC_CHK_CAPTURA_ACTIVA) {
            if (code == BN_CLICKED) {
                const bool want = ToggleGet(h, id);
                if (want && !CapturaModuloActivo()) {
                    if (!CapturaModuloIniciar(g_hInst)) {
                        ToggleSet(h, id, false);
                    }
                } else if (!want && CapturaModuloActivo()) {
                    CapturaModuloDetener();
                }
                RefreshCapturaUi();
                ActualizarEditTamano(h);
            }
            return 0;
        }
        bool refrescar = (code == BN_CLICKED || code == CBN_SELCHANGE);
        switch (id) {
        case IDC_CHK_NOTIF_CAPTURA:
            if (code == BN_CLICKED)
                CapturaModuloEstablecerNotificarCaptura(ToggleGet(h, id));
            break;
        case IDC_CHK_NOTIF_GRABACION:
            if (code == BN_CLICKED)
                CapturaModuloEstablecerNotificarGrabacion(ToggleGet(h, id));
            break;
        case IDC_CHK_TIMER:
            if (code == BN_CLICKED)
                CapturaModuloEstablecerMostrarTemporizador(ToggleGet(h, id));
            break;
        case IDC_CHK_AUDIO:
            if (code == BN_CLICKED)
                CapturaModuloEstablecerGrabarAudio(ToggleGet(h, id));
            break;
        case IDC_TOGGLE_SIN_LIMITE: {
            if (code == BN_CLICKED) {
                const bool sinLimite = ToggleGet(h, id);
                if (sinLimite) {
                    CapturaModuloEstablecerTamanoMaximo(0);
                } else {
                    CapturaAjustes a;
                    CapturaModuloObtenerAjustes(a);
                    if (a.tamanoMaximoMb == 0) {
                        CapturaModuloEstablecerTamanoMaximo(100);
                    }
                }
                RefreshCapturaUi();
                ActualizarEditTamano(h);
                if (!sinLimite) {
                    HWND edit = GetDlgItem(h, IDC_EDIT_TAMANO_MB);
                    if (edit) {
                        SetFocus(edit);
                        SendMessageW(edit, EM_SETSEL, 0, -1);
                    }
                }
            }
            return 0;
        }
        case IDC_CMB_TIMER_POS:
            if (code == CBN_SELCHANGE)
                CapturaModuloEstablecerPosicionTemporizador(
                    (int)SendDlgItemMessageW(h, id, CB_GETCURSEL, 0, 0));
            break;
        case IDC_CMB_FPS:
            if (code == CBN_SELCHANGE)
                CapturaModuloEstablecerFps(
                    SendDlgItemMessageW(h, id, CB_GETCURSEL, 0, 0) == 1 ? 60 : 30);
            break;
        case IDC_CMB_CALIDAD:
            if (code == CBN_SELCHANGE)
                CapturaModuloEstablecerCalidad(
                    (int)SendDlgItemMessageW(h, id, CB_GETCURSEL, 0, 0));
            break;
        case IDC_BTN_CARPETA_CAPTURAS:
            if (code == BN_CLICKED) CapturaModuloElegirCarpetaCapturas(h);
            break;
        case IDC_BTN_CARPETA_GRABACIONES:
            if (code == BN_CLICKED) CapturaModuloElegirCarpetaGrabaciones(h);
            break;
        case IDC_BTN_ATAJO_CAPTURA:
            if (code == BN_CLICKED) CapturaModuloCambiarAtajoCaptura(h);
            break;
        case IDC_BTN_ATAJO_GRABACION:
            if (code == BN_CLICKED) CapturaModuloCambiarAtajoGrabacion(h);
            break;
        default:
            refrescar = false;
            break;
        }
        if (refrescar) RefreshCapturaUi();
        return 0;
    }

    case WM_TIMER:
        if (wp == 1) {
            const bool desplegado =
                SendDlgItemMessageW(h, IDC_CMB_TIMER_POS, CB_GETDROPPEDSTATE, 0, 0) ||
                SendDlgItemMessageW(h, IDC_CMB_FPS, CB_GETDROPPEDSTATE, 0, 0) ||
                SendDlgItemMessageW(h, IDC_CMB_CALIDAD, CB_GETDROPPEDSTATE, 0, 0);
            if (!desplegado) RefreshCapturaUi();
            return 0;
        }
        break;

    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) {
            DestroyWindow(h);
            return 0;
        }
        break;
    case WM_CLOSE:
        ApplyTamanoDesdeEdit(h);
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        KillTimer(h, 1);
        if (g_settingsFontOwned && g_settingsFont) DeleteObject(g_settingsFont);
        g_settingsFont = NULL;
        g_settingsFontOwned = false;
        g_settingsHwnd = NULL;
        g_settingsCapturaCount = 0;
        g_settingsCapturaVisible = false;
        g_settingsExpanded = false;
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static void OpenSettings() {
    if (g_settingsHwnd && IsWindow(g_settingsHwnd)) {
        ShowWindow(g_settingsHwnd, SW_SHOW);
        SetForegroundWindow(g_settingsHwnd);
        RefreshCapturaUi();
        return;
    }

    RegisterToggleClass();

    g_settingsDpi = SettingsDpi();
    g_settingsBaseHeight = S(300);
    g_settingsExpandedHeight = S(670);
    g_settingsCapturaCount = 0;
    g_settingsCapturaVisible = false;
    g_settingsExpanded = false;

    NONCLIENTMETRICSW ncm = { sizeof(ncm) };
    g_settingsFont = NULL;
    g_settingsFontOwned = false;
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0)) {
        ncm.lfMessageFont.lfHeight = -MulDiv(10, (int)g_settingsDpi, 96);
        g_settingsFont = CreateFontIndirectW(&ncm.lfMessageFont);
        g_settingsFontOwned = g_settingsFont != NULL;
    }
    if (!g_settingsFont) {
        g_settingsFont = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    }

    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    const DWORD exStyle = WS_EX_DLGMODALFRAME;
    RECT rc = { 0, 0, S(800), g_settingsBaseHeight };
    AdjustWindowRectEx(&rc, style, FALSE, exStyle);
    HWND w = CreateWindowExW(exStyle, L"OLINGUANSettingsWnd", L"OLINGUAN - Ajustes",
                             style | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT,
                             rc.right - rc.left, rc.bottom - rc.top,
                             g_hwndMain, NULL, g_hInst, NULL);
    if (!w) {
        if (g_settingsFontOwned && g_settingsFont) DeleteObject(g_settingsFont);
        g_settingsFont = NULL;
        g_settingsFontOwned = false;
        return;
    }
    g_settingsHwnd = w;

    CreateToggle(w, IDC_CHK_PIN,
                 L"Fijar ventana: clic botón central en el título",
                 16, 10, 768, 24, false);
    CreateToggle(w, IDC_CHK_WHEEL,
                 L"Opacidad: rueda del mouse en el título",
                 16, 40, 768, 24, false);
    CreateToggle(w, IDC_CHK_BRIGHT,
                 L"Brillo: botón central + rueda o arrastre vertical",
                 16, 70, 768, 24, false);
    CreateToggle(w, IDC_CHK_VOLUME,
                 L"Volumen: clic izquierdo + rueda",
                 16, 100, 768, 24, false);
    CreateToggle(w, IDC_CHK_SIDE_SCROLL,
                 L"Botones laterales = scroll arriba/abajo (mantener = continuo)",
                 16, 130, 768, 24, false);
    CreateToggle(w, IDC_CHK_SIDE_NAV,
                 L"Clic izquierdo + botón lateral = atrás/adelante nativo",
                 16, 160, 768, 24, false);

    CreateSettingsControl(w, L"STATIC", L"", SS_ETCHEDHORZ, 16, 192, 768, 1, 0, false);
    CreateToggle(w, IDC_CHK_CAPTURA_ACTIVA,
                 L"Módulo de captura de pantalla y grabación (Alt+C / Alt+R)",
                 16, 200, 768, 24, false);

    // Opciones del modulo: una por fila y todos los interruptores alineados
    // en la misma columna derecha que los demas.
    CreateToggle(w, IDC_CHK_NOTIF_CAPTURA,
                 L"Notificar capturas",
                 16, 234, 768, 24, true);
    CreateToggle(w, IDC_CHK_NOTIF_GRABACION,
                 L"Notificar grabaciones",
                 16, 264, 768, 24, true);
    CreateToggle(w, IDC_CHK_AUDIO,
                 L"Grabar audio del sistema",
                 16, 294, 768, 24, true);
    CreateToggle(w, IDC_CHK_TIMER,
                 L"Mostrar temporizador",
                 16, 324, 768, 24, true);

    CreateSettingsControl(w, L"STATIC", L"Posición del temporizador:",
                          SS_LEFT, 16, 357, 200, 18, IDC_LBL_TIMER_POS, true);
    CreateSettingsControl(w, L"COMBOBOX", L"",
                          CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
                          224, 352, 320, 200, IDC_CMB_TIMER_POS, true);

    CreateSettingsControl(w, L"STATIC", L"FPS:",
                          SS_LEFT, 16, 387, 200, 18, IDC_LBL_FPS, true);
    CreateSettingsControl(w, L"COMBOBOX", L"",
                          CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
                          224, 382, 320, 200, IDC_CMB_FPS, true);

    CreateSettingsControl(w, L"STATIC", L"Calidad:",
                          SS_LEFT, 16, 417, 200, 18, IDC_LBL_CALIDAD, true);
    CreateSettingsControl(w, L"COMBOBOX", L"",
                          CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
                          224, 412, 320, 200, IDC_CMB_CALIDAD, true);

    CreateToggle(w, IDC_TOGGLE_SIN_LIMITE,
                 L"Sin límite de tamaño",
                 16, 444, 768, 24, true);
    CreateSettingsControl(w, L"STATIC", L"Tamaño máximo (MB):",
                          SS_LEFT, 16, 477, 200, 18, IDC_LBL_MB, true);
    CreateSettingsEdit(w, IDC_EDIT_TAMANO_MB, L"0",
                       224, 474, 120, 24, true);

    CreateSettingsControl(w, L"STATIC", L"Carpeta de capturas:",
                          SS_LEFT, 16, 507, 150, 18, IDC_LBL_CARPETA_CAPTURAS, true);
    CreateSettingsControl(w, L"STATIC", L"",
                          SS_LEFT | SS_PATHELLIPSIS, 172, 505, 470, 20, IDC_LBL_CAPTURAS_PATH, true);
    CreateSettingsControl(w, L"BUTTON", L"Cambiar...",
                          BS_PUSHBUTTON, 660, 501, 110, 26, IDC_BTN_CARPETA_CAPTURAS, true);

    CreateSettingsControl(w, L"STATIC", L"Carpeta de grabaciones:",
                          SS_LEFT, 16, 537, 150, 18, IDC_LBL_CARPETA_GRABACIONES, true);
    CreateSettingsControl(w, L"STATIC", L"",
                          SS_LEFT | SS_PATHELLIPSIS, 172, 535, 470, 20, IDC_LBL_GRABACIONES_PATH, true);
    CreateSettingsControl(w, L"BUTTON", L"Cambiar...",
                          BS_PUSHBUTTON, 660, 531, 110, 26, IDC_BTN_CARPETA_GRABACIONES, true);

    CreateSettingsControl(w, L"STATIC", L"Atajo de captura:",
                          SS_LEFT, 16, 567, 630, 18, IDC_LBL_ATAJO_CAPTURA, true);
    CreateSettingsControl(w, L"BUTTON", L"Cambiar...",
                          BS_PUSHBUTTON, 660, 561, 110, 26, IDC_BTN_ATAJO_CAPTURA, true);

    CreateSettingsControl(w, L"STATIC", L"Atajo de grabación:",
                          SS_LEFT, 16, 597, 630, 18, IDC_LBL_ATAJO_GRABACION, true);
    CreateSettingsControl(w, L"BUTTON", L"Cambiar...",
                          BS_PUSHBUTTON, 660, 591, 110, 26, IDC_BTN_ATAJO_GRABACION, true);

    CreateSettingsControl(w, L"BUTTON", L"Aceptar",
                          BS_DEFPUSHBUTTON, 660, 630, 110, 28, IDC_BTN_ACEPTAR, false);
    PositionSettingsClose(w);

    ToggleSet(w, IDC_CHK_PIN, g_cfg.pinTopmost);
    ToggleSet(w, IDC_CHK_WHEEL, g_cfg.wheelOpacity);
    ToggleSet(w, IDC_CHK_BRIGHT, g_cfg.brightnessGesture);
    ToggleSet(w, IDC_CHK_VOLUME, g_cfg.volumeGesture);
    ToggleSet(w, IDC_CHK_SIDE_SCROLL, g_cfg.sideScroll);
    ToggleSet(w, IDC_CHK_SIDE_NAV, g_cfg.sideNav);

    SendDlgItemMessageW(w, IDC_CMB_TIMER_POS, CB_ADDSTRING, 0, (LPARAM)L"Arriba a la izquierda");
    SendDlgItemMessageW(w, IDC_CMB_TIMER_POS, CB_ADDSTRING, 0, (LPARAM)L"Arriba a la derecha");
    SendDlgItemMessageW(w, IDC_CMB_TIMER_POS, CB_ADDSTRING, 0, (LPARAM)L"Abajo a la izquierda");
    SendDlgItemMessageW(w, IDC_CMB_TIMER_POS, CB_ADDSTRING, 0, (LPARAM)L"Abajo a la derecha");
    SendDlgItemMessageW(w, IDC_CMB_FPS, CB_ADDSTRING, 0, (LPARAM)L"30");
    SendDlgItemMessageW(w, IDC_CMB_FPS, CB_ADDSTRING, 0, (LPARAM)L"60");
    SendDlgItemMessageW(w, IDC_CMB_CALIDAD, CB_ADDSTRING, 0, (LPARAM)L"Baja");
    SendDlgItemMessageW(w, IDC_CMB_CALIDAD, CB_ADDSTRING, 0, (LPARAM)L"Media");
    SendDlgItemMessageW(w, IDC_CMB_CALIDAD, CB_ADDSTRING, 0, (LPARAM)L"Nativa de la pantalla");

    RefreshCapturaUi();
    ActualizarEditTamano(w);
    SetTimer(w, 1, 700, NULL);

    RECT wr;
    GetWindowRect(w, &wr);
    const int ww = wr.right - wr.left;
    const int wh = wr.bottom - wr.top;
    RECT work;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int x = work.left + (work.right - work.left - ww) / 2;
    int y = work.top + (work.bottom - work.top - wh) / 2;
    if (y < work.top) y = work.top;
    SetWindowPos(w, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    ShowWindow(w, SW_SHOW);
}

static LRESULT CALLBACK MouseProc(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION) {
        MSLLHOOKSTRUCT* m = (MSLLHOOKSTRUCT*)lp;
        // Eventos inyectados REVISED: solo se ignoran los PROPIOS (marca de la
        // cookie kVentaInjectedCookie). Los inyectados externos (p.ej. X-Mouse
        // Button Control) pasan por la logica normal de gestos y tambien
        // alimentan el listener del boton central.
        // Punto funcional 2/2 del pase Nov 27: con [Settings] AllowInjectedWheel=0
        // (g_allowInjectedWheel=false) `own` es cierto para TODO inyectado y se
        // ignoran todos, como antes de convivir con XMBC.
        bool injected = (m->flags & LLMHF_INJECTED) != 0;
        bool own = injected && (m->dwExtraInfo == kVentaInjectedCookie || !g_allowInjectedWheel);
        if (wp == WM_LBUTTONDOWN) {
            InterlockedExchange(&g_leftDown, 1);
        } else if (wp == WM_LBUTTONUP) {
            InterlockedExchange(&g_leftDown, 0);
        } else if (wp == WM_MBUTTONDOWN) {
            if (own) return CallNextHookEx(g_hook, code, wp, lp);
            InterlockedExchange(&g_middleDown, 1);
            InterlockedExchange(&g_middleAteWheel, 0);
            g_mDownPt = m->pt;
            g_mDragRemY = 0;
            InterlockedExchange(&g_mDragActive, 0);
            // no fijar topmost aún; se decide en MBUTTONUP si no hubo gesto de brillo
            if (g_middleListener) g_middleListener(true, g_middleListenerUser);
        } else if (wp == WM_MBUTTONUP) {
            bool ate = InterlockedExchange(&g_middleAteWheel, 0) != 0;
            bool drag = InterlockedExchange(&g_mDragActive, 0) != 0;
            InterlockedExchange(&g_middleDown, 0);
            g_mDragRemY = 0;
            if (own) return CallNextHookEx(g_hook, code, wp, lp);
            if (g_middleListener) g_middleListener(false, g_middleListenerUser);
            if (!(ate || drag) && g_cfg.pinTopmost) {
                HWND rootDbg = RootFromPoint(m->pt);
                if (rootDbg && rootDbg != g_hwndMain && IsTitleBarPointFast(rootDbg, m->pt))
                    // ToggleTopmost hace SetWindowPos + EnsureTaskbarOnTop
                    // sobre ventanas ajenas: solo en el worker (nunca aqui).
                    PostWorkerMsg(WORKER_MSG_PIN, (WPARAM)rootDbg, 0);
            }
        } else if (wp == WM_MOUSEMOVE) {
            if (g_cfg.brightnessGesture && !own &&
                InterlockedCompareExchange(&g_middleDown, 0, 0)) {
                int dy = (int)m->pt.y - (int)g_mDownPt.y;
                g_mDragRemY += dy;
                g_mDownPt = m->pt;
                int steps = 0;
                while (g_mDragRemY >= DRAG_PIXELS_PER_STEP) {
                    steps -= 1; // mover abajo => bajar brillo
                    g_mDragRemY -= DRAG_PIXELS_PER_STEP;
                }
                while (g_mDragRemY <= -DRAG_PIXELS_PER_STEP) {
                    steps += 1; // mover arriba => subir brillo
                    g_mDragRemY += DRAG_PIXELS_PER_STEP;
                }
                if (steps) {
                    PostWorker(WORKER_MSG_BRIGHTNESS, steps);
                    InterlockedExchange(&g_middleAteWheel, 1);
                    InterlockedExchange(&g_mDragActive, 1);
                    return 1;
                }
            }
        } else if (wp == WM_MOUSEWHEEL) {
            if (own) return CallNextHookEx(g_hook, code, wp, lp);
            short delta = (short)HIWORD(m->mouseData);
            // medio presionado + rueda = brillo
            if (g_cfg.brightnessGesture && InterlockedCompareExchange(&g_middleDown, 0, 0)) {
                int n = WheelNotches(delta);
                if (n) PostWorker(WORKER_MSG_BRIGHTNESS, n);
                InterlockedExchange(&g_middleAteWheel, 1);
                InterlockedExchange(&g_mDragActive, 1);
                return 1;
            }
            // izquierdo presionado + rueda = volumen
            if (g_cfg.volumeGesture && InterlockedCompareExchange(&g_leftDown, 0, 0)) {
                int n = WheelNotches(delta);
                if (n) PostWorker(WORKER_MSG_VOLUME, n);
                return 1;
            }
            // rueda en la barra de título = opacidad
            if (g_cfg.wheelOpacity) {
                HWND root = RootFromPoint(m->pt);
                if (root && root != g_hwndMain && IsTitleBarPointFast(root, m->pt)) {
                    // HandleWheel toca WS_EX_LAYERED/alpha de una ventana
                    // ajena: se ejecuta en el worker, no en el hook.
                    PostWorkerMsg(WORKER_MSG_TITLE_WHEEL, (WPARAM)root, (LPARAM)delta);
                    return 1;
                }
            }
        } else if ((wp == WM_XBUTTONDOWN || wp == WM_XBUTTONUP) && !own) {
            UINT btn = (UINT)HIWORD(m->mouseData); // XBUTTON1 / XBUTTON2
            if (btn != XBUTTON1 && btn != XBUTTON2)
                return CallNextHookEx(g_hook, code, wp, lp);
            if (wp == WM_XBUTTONDOWN) {
                if (!g_cfg.sideScroll && !g_cfg.sideNav)
                    return CallNextHookEx(g_hook, code, wp, lp);
                bool leftHeld = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
                if (leftHeld) {
                    if (g_cfg.sideNav) {
                        // clic izquierdo sostenido + botón lateral = atrás/adelante nativo
                        SendBrowserNav((int)btn);
                        g_swallowX = true;
                        return 1;
                    }
                    return CallNextHookEx(g_hook, code, wp, lp);
                }
                if (g_cfg.sideScroll) {
                    // botón lateral = scroll arriba/abajo con repetición sostenida
                    StartScrollRepeat((int)btn);
                    g_swallowX = true;
                    return 1;
                }
                return CallNextHookEx(g_hook, code, wp, lp);
            } else { // WM_XBUTTONUP
                StopScrollRepeat();
                if (g_swallowX) {
                    g_swallowX = false;
                    return 1;
                }
            }
        }
    }
    return CallNextHookEx(g_hook, code, wp, lp);
}

static HICON MakeIcon() {
    HDC screen = GetDC(NULL);
    HDC mem = CreateCompatibleDC(screen);
    HBITMAP color = CreateCompatibleBitmap(screen, 16, 16);
    HBITMAP oldc = (HBITMAP)SelectObject(mem, color);
    RECT rc = {0, 0, 16, 16};
    HBRUSH blue = CreateSolidBrush(RGB(20, 90, 170));
    FillRect(mem, &rc, blue);
    DeleteObject(blue);
    RECT tbar = {0, 0, 16, 5};
    HBRUSH yellow = CreateSolidBrush(RGB(255, 200, 60));
    FillRect(mem, &tbar, yellow);
    DeleteObject(yellow);
    HPEN pen = CreatePen(PS_SOLID, 1, RGB(235, 235, 235));
    HPEN oldpen = (HPEN)SelectObject(mem, pen);
    MoveToEx(mem, 3, 9, NULL);  LineTo(mem, 13, 9);
    MoveToEx(mem, 3, 12, NULL); LineTo(mem, 13, 12);
    SelectObject(mem, oldpen);
    DeleteObject(pen);
    SelectObject(mem, oldc);
    DeleteDC(mem);
    ReleaseDC(NULL, screen);
    HBITMAP mask = CreateBitmap(16, 16, 1, 1, NULL);
    HDC md = CreateCompatibleDC(NULL);
    HBITMAP oldm = (HBITMAP)SelectObject(md, mask);
    PatBlt(md, 0, 0, 16, 16, BLACKNESS);
    SelectObject(md, oldm);
    DeleteDC(md);
    ICONINFO ii = {};
    ii.fIcon = TRUE;
    ii.hbmMask = mask;
    ii.hbmColor = color;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(mask);
    DeleteObject(color);
    return icon;
}

void OLINGUANNotificar(const wchar_t* title, const wchar_t* message, DWORD flags) {
    if (!g_nid.hWnd) return;
    NOTIFYICONDATAW n = g_nid;
    n.uFlags = NIF_INFO;
    n.dwInfoFlags = flags;
    n.uTimeout = 3000;
    lstrcpynW(n.szInfoTitle, title ? title : L"", ARRAYSIZE(n.szInfoTitle));
    lstrcpynW(n.szInfo, message ? message : L"", ARRAYSIZE(n.szInfo));
    Shell_NotifyIconW(NIM_MODIFY, &n);
}

static void StopAppThread() {
    if (g_hAppThread) {
        PostThreadMessageW(g_appThreadId, WM_QUIT, 0, 0);
        if (GetCurrentThreadId() != g_appThreadId)
            WaitForSingleObject(g_hAppThread, 3000);
    }
}

static void Shutdown() {
    CapturaModuloDetener();
    StopScrollRepeat();
    if (g_settingsHwnd && IsWindow(g_settingsHwnd))
        DestroyWindow(g_settingsHwnd);
    RevertAll();
    if (g_hook) {
        UnhookWindowsHookEx(g_hook);
        g_hook = NULL;
    }
#if VENTA_STANDALONE_TRAY
    Shell_NotifyIconW(NIM_DELETE, &g_nid);
#endif
    StopWorker();
    StopAppThread();
}

static void HandleTrayCommand(int cmd) {
    if (cmd == IDM_RESTORE) {
        RevertAll();
    } else if (cmd == IDM_SETTINGS) {
        OpenSettings();
    } else if (cmd == IDM_CAPTURA_TOGGLE) {
        if (CapturaModuloActivo()) {
            CapturaModuloDetener();
        } else {
            CapturaModuloIniciar(g_hInst);
        }
    } else if (cmd >= 1001 && cmd <= 1100) {
        CapturaModuloComando((UINT)cmd);
#if VENTA_STANDALONE_TRAY
    } else if (cmd == IDM_EXIT) {
        // Solo en la variante autonoma; en Unified la salida la posee la app.
        Shutdown();
#endif
    }
}

// Submenu "Captura y grabacion" (compartido por el tray autonomo y por
// venta::append_tray_menu). Ids >= 40000 para no colisionar con stage.
static void AppendCapturaSubmenu(HMENU menu) {
    HMENU capMenu = CreatePopupMenu();
    if (!capMenu) return;
    AppendMenuW(capMenu,
                MF_STRING | (CapturaModuloActivo() ? MF_CHECKED : 0),
                IDM_CAPTURA_TOGGLE,
                L"Activar captura y grabación de pantalla (Alt+C / Alt+R)");
    if (CapturaModuloActivo()) {
        AppendMenuW(capMenu, MF_SEPARATOR, 0, NULL);
        CapturaModuloAgregarMenu(capMenu);
    }
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)capMenu, L"Captura y grabación");
}

// Tras suspender/bloquear la sesion o cambiar de display, los WM_*BUTTONUP
// pueden no llegar nunca al hook: g_leftDown/g_middleDown se quedarian a 1 y
// la rueda actuaria como brillo/volumen para siempre. Se limpia todo el
// estado de gestos y se para el temporizador de scroll lateral.
static void ResetGestureState() {
    InterlockedExchange(&g_leftDown, 0);
    InterlockedExchange(&g_middleDown, 0);
    InterlockedExchange(&g_middleAteWheel, 0);
    InterlockedExchange(&g_mDragActive, 0);
    g_mDragRemY = 0;
    g_swallowX = false;
    StopScrollRepeat();
}

static LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_TIMER:
        if (wp == IDT_SCROLL) ScrollRepeatTick();
        break;
#if VENTA_STANDALONE_TRAY
    case TRAY_MSG:
        // Tray autonomo (VENTA_STANDALONE_TRAY=1): icono y menu propios como
        // en la DLL original. En Unified (0) el icono lo posee la app.
        if (lp == WM_RBUTTONUP || lp == WM_LBUTTONUP || lp == WM_CONTEXTMENU) {
            POINT p;
            GetCursorPos(&p);
            SetForegroundWindow(h);
            HMENU menu = CreatePopupMenu();
            AppendMenuW(menu, MF_STRING, IDM_RESTORE, L"Restaurar todas las ventanas");
            AppendMenuW(menu, MF_STRING, IDM_SETTINGS, L"Ajustes...");
            AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
            AppendCapturaSubmenu(menu);
            AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
            AppendMenuW(menu, MF_STRING, IDM_EXIT, L"Salir");
            int cmd = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY,
                                     p.x, p.y, 0, h, NULL);
            DestroyMenu(menu);
            PostMessageW(h, WM_NULL, 0, 0);
            if (cmd != 0) HandleTrayCommand(cmd);
        }
        break;
#endif
    case UNLOAD_MSG:
        Shutdown();
        break;
    case WM_DISPLAYCHANGE:
        // Monitor conectado/desconectado o cambio de resolucion: los handles
        // fisicos DDC y los veredictos cacheados quedan obsoletos. Se
        // invalidan para que el proximo gesto de brillo redetecte TODO
        // (incluido el panel interno por WMI si aparece un externo DDC).
        ResetGestureState();
        venta::brightness_reconfigure();
        break;
    case WM_POWERBROADCAST:
        // Reanudacion tras suspension/hibernacion: los botones pudieron
        // soltarse con el equipo dormido y el UP no llego al hook.
        if (wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND)
            ResetGestureState();
        return TRUE;
    case WM_WTSSESSION_CHANGE:
        // Bloqueo/cierre/reanudacion de sesion (WTSRegisterSessionNotification
        // en AppThread): mismo problema que tras suspender.
        if (wp == WTS_SESSION_LOCK || wp == WTS_SESSION_UNLOCK ||
            wp == WTS_SESSION_LOGOFF)
            ResetGestureState();
        return TRUE;
    case WM_COMMAND:
        // Permite activar/desactivar y usar el modulo por mensaje, ademas del
        // menu de la bandeja (util para automatizacion). Los ids de venta
        // llegan aqui desde handle_menu_command/show_settings (posteados para
        // que la UI corra en el hilo del motor, como en la DLL original).
        {
            const int cmd = (int)LOWORD(wp);
            if (cmd == IDM_CAPTURA_TOGGLE ||
                cmd == IDM_SETTINGS ||
                cmd == IDM_RESTORE ||
                (cmd >= 1001 && cmd <= 1100)
#if VENTA_STANDALONE_TRAY
                || cmd == IDM_EXIT
#endif
            ) {
                HandleTrayCommand(cmd);
            }
        }
        break;
    case WM_DESTROY:
        break;
    default:
        return DefWindowProcW(h, msg, wp, lp);
    }
    return 0;
}

// Hilo de aplicacion: misma secuencia de init del AppThread original
// (ventana oculta -> worker -> cfg -> gancho -> tray autonomo -> captura),
// sin el Sleep(100)/mutex/eventos de wake propios del ciclo DLL, y con el
// modulo del propio exe como parametro del gancho LL (patron de VentaPin.exe).
static DWORD WINAPI AppThread(LPVOID) {
    InterlockedExchange(&g_appThreadRunning, 1);
    // El modulo de captura usa COM en este hilo (dialogos del Explorador,
    // GDI+ y captura). El hilo de grabacion inicializa COM por su cuenta.
    HRESULT comHr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    WNDCLASSW wc = {};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = g_hInst;
    wc.lpszClassName = L"OLINGUANHiddenWnd";
    RegisterClassW(&wc);
    WNDCLASSW wsc = {};
    wsc.lpfnWndProc = SettingsProc;
    wsc.hInstance = g_hInst;
    wsc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wsc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wsc.lpszClassName = L"OLINGUANSettingsWnd";
    RegisterClassW(&wsc);
    g_hwndMain = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName,
                                 L"OLINGUAN", WS_OVERLAPPEDWINDOW, 0, 0, 0, 0,
                                 NULL, NULL, g_hInst, NULL);
    if (!g_hwndMain) {
        InterlockedExchange(&g_appThreadRunning, 0);
        if (SUCCEEDED(comHr)) CoUninitialize();
        if (g_instMutex) { CloseHandle(g_instMutex); g_instMutex = NULL; }
        InterlockedExchange(&g_initResult, -1);
        if (g_initReadyEvent) SetEvent(g_initReadyEvent);
        return 0;
    }
    SetWindowLongPtrW(g_hwndMain, GWLP_USERDATA, (LONG_PTR)0x56454E54);
    StartWorker();
    LoadCfg();
    // Gancho LL de nivel bajo: acepta el modulo del propio exe.
    g_hook = SetWindowsHookExW(WH_MOUSE_LL, MouseProc, GetModuleHandleW(nullptr), 0);
    if (!g_hook) {
        StopWorker();
        DestroyWindow(g_hwndMain);
        g_hwndMain = NULL;
        InterlockedExchange(&g_appThreadRunning, 0);
        if (SUCCEEDED(comHr)) CoUninitialize();
        if (g_instMutex) { CloseHandle(g_instMutex); g_instMutex = NULL; }
        InterlockedExchange(&g_initResult, -1);
        if (g_initReadyEvent) SetEvent(g_initReadyEvent);
        return 0;
    }
    InterlockedExchange(&g_initResult, 1);
    if (g_initReadyEvent) SetEvent(g_initReadyEvent);
    // WM_WTSSESSION_CHANGE (bloqueo/reanudacion de sesion) para limpiar
    // estados de boton pegados tras volver del bloqueo.
    WTSRegisterSessionNotification(g_hwndMain, NOTIFY_FOR_THIS_SESSION);
#if VENTA_STANDALONE_TRAY
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = g_hwndMain;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE;
    g_nid.uCallbackMessage = TRAY_MSG;
    g_nid.hIcon = MakeIcon();
    g_nid.szTip[0] = 0;
    // Reintento de bandeja (explorer puede tardar en estar listo)
    for (int tries=0; tries<8; tries++) {
        if (Shell_NotifyIconW(NIM_ADD, &g_nid)) break;
        Sleep(500);
    }
#endif
    // Modulo de captura: se inicia tras existir la ventana, en ESTE hilo con
    // bucle de mensajes (afinidad identica a la DLL: registra Alt+C/Alt+R con
    // RegisterHotKey sobre su ventana y recibe WM_HOTKEY en el bucle de abajo;
    // los dialogos modales de captura corren su propia bomba en este hilo).
    CapturaModuloIniciar(g_hInst);
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    // Baja de WM_WTSSESSION_CHANGE antes de destruir la ventana.
    WTSUnRegisterSessionNotification(g_hwndMain);
    DestroyWindow(g_hwndMain);
    g_hwndMain = NULL;
    if (g_hook) {
        UnhookWindowsHookEx(g_hook);
        g_hook = NULL;
    }
#if VENTA_STANDALONE_TRAY
    Shell_NotifyIconW(NIM_DELETE, &g_nid);
    if (g_nid.hIcon) {
        DestroyIcon(g_nid.hIcon);
        g_nid.hIcon = NULL;
    }
#endif
    // Cierre consistente del modulo de captura (no-op si Shutdown ya lo hizo).
    CapturaModuloDetener();
    StopWorker();
    InterlockedExchange(&g_appThreadRunning, 0);
    if (SUCCEEDED(comHr)) CoUninitialize();
    if (g_instMutex) {
        CloseHandle(g_instMutex);
        g_instMutex = NULL;
    }
    if (g_initReadyEvent) {
        CloseHandle(g_initReadyEvent);
        g_initReadyEvent = NULL;
    }
    return 0;
}

// ===== API publica venta:: (GestureEngine.h) =====

namespace venta {

// Arranca el motor en el proceso de Unified.exe. Adquiere el mutex de
// instancia Local\OLINGUANInstance2 exactamente como el AppThread original:
// si ya existe (ERROR_ALREADY_EXISTS, p.ej. una copia DLL aun inyectada en
// explorer.exe sigue poseyendolo), devuelve false y NO inicia nada.
bool start(HINSTANCE hInst) {
    if (g_appThreadRunning) return true;  // ya activo en este proceso
    if (g_hAppThread) return false;       // arranque anterior aun en cierre
    g_hInst = hInst ? hInst : GetModuleHandleW(nullptr);
    if (!g_stateMutex) g_stateMutex = CreateMutexW(NULL, FALSE, NULL);
    HANDLE mtx = CreateMutexW(NULL, TRUE, INST_MUTEX);
    if (!mtx) return false;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mtx);
        return false;
    }
    g_instMutex = mtx;
    InterlockedExchange(&g_initResult, 0);
    g_initReadyEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    HANDLE th = NULL;
    if (g_initReadyEvent)
        th = CreateThread(NULL, 0, AppThread, NULL, 0, &g_appThreadId);
    if (!th) {
        if (g_initReadyEvent) { CloseHandle(g_initReadyEvent); g_initReadyEvent = NULL; }
        if (g_instMutex) { CloseHandle(g_instMutex); g_instMutex = NULL; }
        g_appThreadId = 0;
        return false;
    }
    g_hAppThread = th;
    DWORD wr = g_initReadyEvent
        ? WaitForSingleObject(g_initReadyEvent, 15000) : WAIT_TIMEOUT;
    bool ok = (wr == WAIT_OBJECT_0) &&
              (InterlockedCompareExchange(&g_initResult, 0, 0) == 1);
    if (!ok) stop();
    return ok;
}

// Desinstala gancho, detiene worker, cierra ventana/mutex y deja el modulo de
// captura consistente. El cierre completo (Shutdown original) se ejecuta en el
// hilo del motor via UNLOAD_MSG, igual que en la DLL.
void stop() {
    HANDLE th = g_hAppThread;
    if (!th && !g_appThreadRunning) return;
    if (g_appThreadRunning && g_hwndMain && g_appThreadId) {
        PostMessageW(g_hwndMain, UNLOAD_MSG, 0, 0);
        // Shutdown() termina pidiendo WM_QUIT a su propio hilo.
    } else if (g_appThreadId) {
        PostThreadMessageW(g_appThreadId, WM_QUIT, 0, 0);
    }
    if (th) {
        if (GetCurrentThreadId() != g_appThreadId)
            WaitForSingleObject(th, 15000);
        CloseHandle(th);
        g_hAppThread = NULL;
        g_appThreadId = 0;
    }
}

// Relee %APPDATA%\OLINGUAN.ini [Settings] (mismas claves y migracion de
// VentaShell.ini que la carga original). Los manejadores del gancho leen
// g_cfg en vivo en cada evento, asi que no hay cache adicional que refrescar;
// el cache de brillo no depende del .ini.
void reload_settings() {
    LoadCfg();
    brightness_reconfigure();
}

// Agrega al menu del tray unificado los items de venta (ids >= 40000) y el
// submenu "Captura y grabacion". Sin item "Salir": la app unificada posee la
// salida.
void append_tray_menu(HMENU menu) {
    if (!menu) return;
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, IDM_RESTORE, L"Restaurar todas las ventanas");
    AppendMenuW(menu, MF_STRING, IDM_SETTINGS, L"Ajustes...");
    AppendCapturaSubmenu(menu);
}

// Devuelve true si el id pertenece a venta/captura. IDM_RESTORE se aplica
// directo (protegido por g_stateMutex); IDM_SETTINGS / IDM_CAPTURA_TOGGLE se
// postean a la ventana del motor para que la UI corra en su hilo.
bool handle_menu_command(int id) {
    if (id >= 1001 && id <= 1100) {
        CapturaModuloComando((UINT)id);
        return true;
    }
    if (id == IDM_RESTORE) {
        RevertAll();
        return true;
    }
    if (id == IDM_SETTINGS) {
        show_settings();
        return true;
    }
    if (id == IDM_CAPTURA_TOGGLE) {
        if (g_hwndMain && g_appThreadRunning)
            PostMessageW(g_hwndMain, WM_COMMAND,
                         MAKEWPARAM(IDM_CAPTURA_TOGGLE, BN_CLICKED), 0);
        return true;
    }
    return false;
}

// Ventana de ajustes legacy de OLINGUAN (la original, no el dialogo unificado).
// Se postea a la ventana del motor para que se cree en su hilo.
void show_settings() {
    if (g_hwndMain && g_appThreadRunning)
        PostMessageW(g_hwndMain, WM_COMMAND,
                     MAKEWPARAM(IDM_SETTINGS, BN_CLICKED), 0);
}

// %APPDATA%\OLINGUAN.ini con el fallback del GetCfgPath original.
std::wstring settings_file_path() {
    return GetCfgPath();
}

// %APPDATA%\CapturaAltC\CapturaAltC.cfg (fuente: Captura.cpp).
std::wstring captura_config_file_path() {
    return CapturaModuloRutaConfig();
}

// Callback de pulsacion fisica/externa del boton central (sin eventos propios
// con cookie). El gancho lo invoca en WM_MBUTTONDOWN/WM_MBUTTONUP.
void set_middle_button_listener(MiddleButtonListener cb, void* user) {
    g_middleListener = cb;
    g_middleListenerUser = user;
}

} // namespace venta
