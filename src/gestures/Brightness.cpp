// Brightness.cpp - backend de brillo del motor de gestos (UNIFICADO).
//
// REESCRITO (Nov 27): sustituye el puerto VERBATIM de olinguan.cpp por una
// cadena robusta con feedback OSD. Contexto de maquina que motivo el cambio:
//  - WMI (ROOT\WMI, WmiMonitorBrightness/Methods): SIN SOPORTE en este equipo
//    (HRESULT 0x8004100C WBEM_E_NOT_SUPPORTED). La pata WMI se conserva por
//    portabilidad, pero el veredicto "no soportado" se cachea tras el primer
//    fallo (sin churn de COM por gesto).
//  - DDC-CI (dxva2, Get/SetMonitorBrightness): FUNCIONA (min=0, cur=95,
//    max=100, MC_CAPS_BRIGHTNESS). Es la pata preferida.
//  - SetDeviceGammaRamp (gdi32): FUNCIONA (verificado aplicar + restore).
//
// Cadena por gesto (brightness_adjust_steps):
//  1) DDC-CI (preferida): EnumDisplayMonitors -> GetNumberOfPhysicalMonitors
//     /GetPhysicalMonitorsFromHMONITOR; se cachean HMONITOR + handle fisico de
//     CADA monitor con capacidad real (GetMonitorBrightness con mx>mn). Se
//     RELEE el valor actual en cada gesto (respeta cambios externos: no hay
//     cache de porcentaje), nuevo = clamp(pct + steps*BRIGHT_STEP, 0..100) y se
//     aplica a TODOS los monitores capaces (multi-monitor queda sincronizado
//     al mismo porcentaje; fallo por monitor se tolera). Si la lectura o la
//     escritura falla (handle obsoleto, p.ej. cambio de display) se reenumeran
//     los handles UNA vez por gesto y se reintenta. Si tras la reenumeracion
//     no queda ningun monitor capaz, veredicto DDC_NO cacheado.
//  2) WMI: si ningun monitor DDC es capaz, se leen TODAS las instancias de
//     WmiMonitorBrightness (CurrentBrightness) y se ejecuta WmiSetBrightness
//     (Timeout=500) en CADA instancia de WmiMonitorBrightnessMethods (no solo
//     la primera). Fallo de conexion/consulta/enumeracion (p.ej. 0x8004100C)
//     => veredicto WMI_NO cacheado en un estatico.
//  3) Gamma software: brillo virtual 0..100 (g_gammaValue, arranca en 100 =
//     identidad; NO se lee nada del hardware). escala = 0.15 + 0.85*valor/100
//     (100 -> 1.0, 0 -> 15%); rampa[i] = round(i/255 * 65535 * escala) por
//     canal, aplicada por monitor con CreateDCW(L"DISPLAY", <device de
//     ENUM_CURRENT_SETTINGS>) + SetDeviceGammaRamp. EQUIPOS MIXTOS: la gamma
//     se aplica SOLO a los monitores cuyo HMONITOR no esta cubierto por DDC
//     (asi el externo DDC y el panel interno sin DDC bajan con el mismo
//     gesto). Si WMI ha respondido (g_wmiVerdict == WMI_OK) no se toca la
//     gamma: el panel interno ya baja por hardware y una segunda atenuacion
//     por software lo dejaria mas oscuro (doble atenuacion). HDR: si un
//     monitor tiene Advanced Color/HDR activo (QueryDisplayConfig +
//     DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO) la rampa gamma no
//     tiene efecto en el, asi que se excluye; si no queda ningun monitor
//     atenuable, el gesto informa "Brillo no disponible" (sin porcentaje
//     falso). En la PRIMERA escritura sobre cada monitor se guarda su rampa
//     vigente (GetDeviceGammaRamp) para restaurarla EXACTA; al volver a 100
//     se restaura y la pata queda inactiva. Si una pata de hardware aparece
//     despues (re-deteccion tras reconfigure o monitor nuevo), la gamma se
//     restaura a identidad ANTES de aplicar el hardware. Valida por sesion
//     (un cambio de resolucion/perfil la resetea: se re-verifican los DC por
//     gesto y se reenumeran si fallan). Un fallo de restauracion NO apaga la
//     pata (g_gammaActive sigue): se reintenta en el gesto siguiente con DCs
//     reenumerados.
//  4) Si TODO falla: OSD "Brillo no disponible" y return false.
//
// OSD: ventana WS_POPUP topmost layered (~180x56, abajo-centro del monitor
// bajo el cursor segun GetCursorPos + MonitorFromPoint(MONITOR_DEFAULTTONEAREST);
// respaldo: el primario), dibujada en un DIB 32 bpp ARGB pre-multiplicado y
// aplicada con UpdateLayeredWindow; fondo redondeado oscuro (alpha 200) con
// texto blanco Segoe UI 19 px; "Brillo N%" o "Brillo no disponible"; se
// oculta sola tras 900 ms sin ajustes (SetTimer reiniciado en cada update).
// HILO DEDICADO: el hilo worker del motor (GestureEngine.cpp WorkerProc)
// bombea con GetMessageW pero solo atiende sus mensajes de trabajo, asi que
// una ventana creada alli nunca recibiria sus WM_TIMER/mensajes propios. Por
// eso el OSD vive en un hilo dedicado con su propio pump (arranque diferido
// en el primer gesto; paro en brightness_shutdown con un evento de "hilo
// listo", sin sondeo); el worker entrega el valor con PostMessage.
//
// API publica sin cambios: brightness_adjust_steps / brightness_reconfigure /
// brightness_shutdown (Brightness.h intacta).
//
// Notas (hallazgos, fuera del alcance de este pase):
//  - venta::reload_settings() (GestureEngine.cpp) hoy solo llama LoadCfg() y
//    NO invoca brightness_reconfigure(); los veredictos solo se re-detectan
//    via brightness_reconfigure() o al reiniciar el motor.
//  - En DDC el paso se calcula en porcentaje sobre el rango real del monitor
//    (delta crudo = round((mx-mn)*steps*BRIGHT_STEP/100)): coincide con la
//    formula literal clamp(current + steps*BRIGHT_STEP, mn..mx) cuando el
//    rango es 0..100 (caso de este equipo) y generaliza para otros rangos.
//
// Sin logs y sin persistencia (reglas del proyecto): el brillo NO se guarda;
// cada gesto relee el valor real del hardware.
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
#include <objbase.h>
#include <wbemidl.h>
#include <physicalmonitorenumerationapi.h>
#include <highlevelmonitorconfigurationapi.h>
#include <vector>
#include <string>
#include <utility>
#include <cstring>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "wbemuuid.lib")
#pragma comment(lib, "dxva2.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

namespace venta {

#define BRIGHT_STEP 5

static LONG ClampPct(LONG v) {
    if (v > 100) return 100;
    if (v < 0)   return 0;
    return v;
}

// Inicializa COM por si la costura se llama desde un hilo sin COM (hoy solo
// el worker, que ya la inicializa STA: S_FALSE => sin uninit propio).
struct ComScope {
    bool release;
    ComScope() : release(false) {
        HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        // Solo S_OK significa que ESTA llamada adquirio el apartamento.
        // S_FALSE (o RPC_E_CHANGED_MODE) indican que ya habia un apartamento
        // inicializado por otro codigo del mismo hilo: desinicializarlo aqui
        // desbalancearia su contador y dejaria COM cerrado antes de tiempo.
        release = (hr == S_OK);
    }
    ~ComScope() { if (release) CoUninitialize(); }
};

// ======================================================================
// Estado de las tres patas. Un SRWLOCK protege veredictos y caches:
// brightness_adjust_steps corre SOLO en el hilo worker;
// brightness_reconfigure puede llegar de otro hilo (reload_settings) y
// brightness_shutdown del cierre del worker. El OSD usa su propio lock y
// nunca toma g_stateLock (evita cualquier encadenamiento).
// ======================================================================
static SRWLOCK g_stateLock = SRWLOCK_INIT;

// ================================ WMI =================================
enum WmiVerdict { WMI_UNKNOWN = 0, WMI_OK = 1, WMI_NO = 2 };
static WmiVerdict     g_wmiVerdict = WMI_UNKNOWN;
static IWbemLocator*  g_wbemLoc    = NULL;
static IWbemServices* g_wbemSvc    = NULL;
// Un veredicto "no soportado" NO puede ser definitivo: en un portatil el
// servicio WMI puede tardar en arrancar y en un equipo de escritorio puede
// conectarse despues un monitor distinto. Se reintenta como maximo una vez
// cada 10 s (coste bajo) para que el brillo aparezca solo, sin reiniciar.
static DWORD          g_wmiRetryAt = 0;
static const DWORD    kWmiRetryMs  = 10000;

static bool EnsureWmi() {
    if (g_wbemSvc) return true;
    HRESULT hr = CoCreateInstance(CLSID_WbemLocator, NULL, CLSCTX_INPROC_SERVER,
                                  IID_IWbemLocator, (void**)&g_wbemLoc);
    if (FAILED(hr) || !g_wbemLoc) return false;
    BSTR ns = SysAllocString(L"ROOT\\WMI");
    BSTR lang = SysAllocString(L"WQL");
    hr = g_wbemLoc->ConnectServer(ns, NULL, NULL, lang, 0, NULL, NULL, &g_wbemSvc);
    SysFreeString(lang);
    SysFreeString(ns);
    if (FAILED(hr) || !g_wbemSvc) {
        g_wbemLoc->Release();
        g_wbemLoc = NULL;
        return false;
    }
    hr = CoSetProxyBlanket(g_wbemSvc, RPC_C_AUTHN_WINNT, RPC_C_AUTHN_NONE, NULL,
                           RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE,
                           NULL, EOAC_NONE);
    if (FAILED(hr)) {
        g_wbemSvc->Release(); g_wbemSvc = NULL;
        g_wbemLoc->Release(); g_wbemLoc = NULL;
        return false;
    }
    return true;
}

static void ReleaseWmiLocked() {
    if (g_wbemSvc) { g_wbemSvc->Release(); g_wbemSvc = NULL; }
    if (g_wbemLoc) { g_wbemLoc->Release(); g_wbemLoc = NULL; }
}

static bool WmiPropUlong(IWbemClassObject* o, LPCWSTR name, LONG* out) {
    VARIANT v;
    VariantInit(&v);
    if (FAILED(o->Get(name, 0, &v, NULL, NULL))) return false;
    bool ok = false;
    if (SUCCEEDED(VariantChangeType(&v, &v, 0, VT_UI4))) {
        *out = (LONG)v.ulVal;
        ok = true;
    } else if (v.vt == VT_UI1) {
        *out = (LONG)v.bVal;
        ok = true;
    }
    VariantClear(&v);
    return ok && *out >= 0;
}

static bool WmiPropStr(IWbemClassObject* o, LPCWSTR name, std::wstring* out) {
    VARIANT v;
    VariantInit(&v);
    if (FAILED(o->Get(name, 0, &v, NULL, NULL))) return false;
    bool ok = (v.vt == VT_BSTR && v.bstrVal != NULL);
    if (ok) out->assign(v.bstrVal, SysStringLen(v.bstrVal));
    VariantClear(&v);
    return ok;
}

// Lee (InstanceName, CurrentBrightness) de TODAS las instancias de
// WmiMonitorBrightness. Devuelve false solo si la consulta fue rechazada
// (sin soporte WMI de brillo; p.ej. 0x8004100C) => veredicto NO.
static bool WmiReadCurrents(std::vector<std::pair<std::wstring, LONG> >* out) {
    IEnumWbemClassObject* en = NULL;
    BSTR q = SysAllocString(L"SELECT InstanceName, CurrentBrightness FROM WmiMonitorBrightness");
    BSTR w = SysAllocString(L"WQL");
    HRESULT hr = g_wbemSvc->ExecQuery(w, q,
                    WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, NULL, &en);
    SysFreeString(q);
    SysFreeString(w);
    if (FAILED(hr) || !en) return false;
    for (;;) {
        IWbemClassObject* o = NULL;
        ULONG n = 0;
        if (en->Next(WBEM_INFINITE, 1, &o, &n) != S_OK) break;
        std::wstring iname;
        LONG val = -1;
        if (WmiPropStr(o, L"InstanceName", &iname) && WmiPropUlong(o, L"CurrentBrightness", &val))
            out->push_back(std::make_pair(iname, val));
        o->Release();
    }
    en->Release();
    return true;
}

// ================================ DDC =================================
struct DdcMon {
    HMONITOR hm;     // monitor logico de procedencia
    HANDLE   phys;   // handle fisico DDC (se mantiene abierto en la cache)
    DWORD    mn;
    DWORD    mx;
};
enum DdcVerdict { DDC_UNKNOWN = 0, DDC_OK = 1, DDC_NO = 2 };
static DdcVerdict          g_ddcVerdict = DDC_UNKNOWN;
static bool                g_ddcStale   = false;  // un set fallo: reenumerar en el proximo gesto
static std::vector<DdcMon> g_ddc;
// Igual que WMI: si al arrancar no habia ningun monitor DDC capaz (portatil
// sin panel DDC, monitor apagado, dock desconectado) no se puede condenar la
// pata para siempre. Se reenumera cada 3 s mientras el veredicto sea NO, de
// modo que al enchufar/encender un monitor el gesto empieza a funcionar solo.
static DWORD             g_ddcRetryAt = 0;
static const DWORD       kDdcRetryMs  = 3000;

static void DdcReleaseLocked() {
    for (size_t i = 0; i < g_ddc.size(); ++i)
        DestroyPhysicalMonitor(g_ddc[i].phys);
    g_ddc.clear();
}

struct DdcEnumCtx { std::vector<DdcMon>* out; };

// Solo quedan cacheados (con el handle abierto) los monitores realmente
// capaces; los que no soportan brillo se cierran de inmediato.
static BOOL CALLBACK DdcEnumCb(HMONITOR hm, HDC, LPRECT, LPARAM lp) {
    DdcEnumCtx* ctx = (DdcEnumCtx*)lp;
    DWORD cnt = 0;
    if (!GetNumberOfPhysicalMonitorsFromHMONITOR(hm, &cnt) || cnt == 0) return TRUE;
    std::vector<PHYSICAL_MONITOR> pm(cnt);
    memset(&pm[0], 0, sizeof(PHYSICAL_MONITOR) * cnt);
    if (!GetPhysicalMonitorsFromHMONITOR(hm, cnt, &pm[0])) return TRUE;
    for (DWORD i = 0; i < cnt; ++i) {
        DWORD mn = 0, cu = 0, mx = 0;
        if (GetMonitorBrightness(pm[i].hPhysicalMonitor, &mn, &cu, &mx) && mx > mn) {
            DdcMon m;
            m.hm = hm;
            m.phys = pm[i].hPhysicalMonitor;
            m.mn = mn;
            m.mx = mx;
            ctx->out->push_back(m);
        } else {
            DestroyPhysicalMonitor(pm[i].hPhysicalMonitor);
        }
    }
    return TRUE;
}

static bool DdcEnumerateLocked() {
    DdcReleaseLocked();
    DdcEnumCtx ctx = { &g_ddc };
    EnumDisplayMonitors(NULL, NULL, DdcEnumCb, (LPARAM)&ctx);
    return !g_ddc.empty();
}

// Cuantos monitores activos hay en el sistema (incluye los que no exponen
// DDC, p. ej. el panel interno de un portatil). Sirve para decidir si DDC
// cubre toda la pantalla o si hay que sumar tambien la pata WMI.
static int ActiveMonitorCountLocked() {
    const int monitors = GetSystemMetrics(SM_CMONITORS);
    return monitors > 0 ? monitors : 1;
}

static bool DdcCoversAllLocked() {
    return !g_ddc.empty() &&
           static_cast<int>(g_ddc.size()) >= ActiveMonitorCountLocked();
}

static bool DdcAttemptLocked(int steps, LONG* newPctOut) {
    const DWORD now = GetTickCount();
    if (g_ddcVerdict == DDC_NO) {
        if (now < g_ddcRetryAt) return false;
        g_ddcVerdict = DDC_UNKNOWN;   // reintento permitido (hot-plug)
    }
    if (g_ddcStale) { DdcReleaseLocked(); g_ddcStale = false; }

    bool okAny = false;
    LONG newPct = -1;
    for (int attempt = 0; attempt < 2 && !okAny; ++attempt) {
        if (g_ddc.empty() && !DdcEnumerateLocked()) {
            g_ddcVerdict = DDC_NO;    // cero monitores capaces: reintento con cooldown
            g_ddcRetryAt = GetTickCount() + kDdcRetryMs;
            return false;
        }
        // Base: primer monitor capaz LEGIBLE (relectura fresca por gesto).
        int  baseIdx = -1;
        DWORD cu = 0;
        for (size_t i = 0; i < g_ddc.size(); ++i) {
            DWORD mn = 0, cur = 0, mx = 0;
            if (GetMonitorBrightness(g_ddc[i].phys, &mn, &cur, &mx) && mx > mn) {
                g_ddc[i].mn = mn;
                g_ddc[i].mx = mx;
                cu = cur;
                baseIdx = (int)i;
                break;
            }
        }
        if (baseIdx < 0) {
            // Handles obsoletos (p.ej. cambio de display): reenumerar UNA vez.
            if (attempt == 0) { DdcReleaseLocked(); continue; }
            g_ddcVerdict = DDC_NO;
            g_ddcRetryAt = GetTickCount() + kDdcRetryMs;
            return false;
        }
        const DWORD mn = g_ddc[baseIdx].mn;
        const DWORD mx = g_ddc[baseIdx].mx;
        LONG basePct = (LONG)(((ULONGLONG)(cu - mn) * 100 + (mx - mn) / 2) / (mx - mn));
        LONG np = ClampPct(basePct + (LONG)steps * BRIGHT_STEP);

        // Aplicar a TODOS los capaces (mismo porcentaje => sincronizados);
        // cada monitor usa su propio rango bruto. Fallo por monitor tolerado.
        bool any = false;
        for (size_t i = 0; i < g_ddc.size(); ++i) {
            const DWORD lo = g_ddc[i].mn;
            const DWORD hi = g_ddc[i].mx;
            DWORD raw = lo + (DWORD)(((ULONGLONG)(hi - lo) * (ULONGLONG)np + 50) / 100);
            if (raw > hi) raw = hi;
            if (SetMonitorBrightness(g_ddc[i].phys, raw)) any = true;
            else g_ddcStale = true;   // el proximo gesto reenumerara
        }
        if (any) { okAny = true; newPct = np; }
        else if (attempt == 0) { DdcReleaseLocked(); continue; }
    }
    if (okAny) g_ddcVerdict = DDC_OK;
    if (okAny && newPctOut) *newPctOut = newPct;
    return okAny;
}

// ================================ WMI (intento por gesto) ==============
static bool WmiAttemptLocked(int steps, LONG* newPctOut) {
    const DWORD now = GetTickCount();
    if (g_wmiVerdict == WMI_NO) {
        if (now < g_wmiRetryAt) return false;
        g_wmiVerdict = WMI_UNKNOWN;   // reintento permitido
        ReleaseWmiLocked();
    }
    if (!EnsureWmi()) {
        g_wmiVerdict = WMI_NO;    // conectar fallo: reintento con cooldown
        g_wmiRetryAt = GetTickCount() + kWmiRetryMs;
        return false;
    }
    std::vector<std::pair<std::wstring, LONG> > currents;
    if (!WmiReadCurrents(&currents) || currents.empty()) {
        g_wmiVerdict = WMI_NO;    // consulta rechazada (p.ej. 0x8004100C) o sin instancias
        g_wmiRetryAt = GetTickCount() + kWmiRetryMs;
        return false;
    }

    bool usable = true;
    bool okAny = false;
    LONG np = -1;
    int  seen = 0;

    BSTR cls = SysAllocString(L"WmiMonitorBrightnessMethods");
    IWbemClassObject* co = NULL;
    IWbemClassObject* inDef = NULL;
    IEnumWbemClassObject* en = NULL;
    HRESULT hr = g_wbemSvc->CreateInstanceEnum(cls,
                     WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, NULL, &en);
    if (SUCCEEDED(hr) && en)
        hr = g_wbemSvc->GetObject(cls, 0, NULL, &co, NULL);
    BSTR meth = NULL;
    if (SUCCEEDED(hr) && co) {
        meth = SysAllocString(L"WmiSetBrightness");
        hr = co->GetMethod(meth, 0, &inDef, NULL);
    }
    if (SUCCEEDED(hr) && en && co && inDef) {
        for (;;) {
            IWbemClassObject* inst = NULL;
            ULONG got = 0;
            if (en->Next(WBEM_INFINITE, 1, &inst, &got) != S_OK) break;
            ++seen;
            std::wstring path, iname;
            if (WmiPropStr(inst, L"__PATH", &path) &&
                WmiPropStr(inst, L"InstanceName", &iname)) {
                LONG cur = -1;
                for (size_t i = 0; i < currents.size(); ++i) {
                    if (_wcsicmp(currents[i].first.c_str(), iname.c_str()) == 0) {
                        cur = currents[i].second;
                        break;
                    }
                }
                if (cur < 0 && currents.size() == 1) cur = currents[0].second;
                if (cur >= 0) {
                    LONG v = ClampPct(cur + (LONG)steps * BRIGHT_STEP);
                    IWbemClassObject* inInst = NULL;
                    if (SUCCEEDED(inDef->SpawnInstance(0, &inInst)) && inInst) {
                        VARIANT a;
                        VariantInit(&a);
                        a.vt = VT_I4;
                        a.lVal = 500;
                        inInst->Put(L"Timeout", 0, &a, 0);
                        a.lVal = v;
                        inInst->Put(L"Brightness", 0, &a, 0);
                        VariantClear(&a);
                        BSTR pth = SysAllocString(path.c_str());
                        HRESULT r = g_wbemSvc->ExecMethod(pth, meth, 0, NULL, inInst, NULL, NULL);
                        SysFreeString(pth);
                        if (SUCCEEDED(r)) { okAny = true; np = v; }
                        inInst->Release();
                    }
                }
            }
            inst->Release();
        }
    } else {
        usable = false;           // clases/metodo ausentes: sin soporte real
    }
    if (meth) SysFreeString(meth);
    if (inDef) inDef->Release();
    if (co) co->Release();
    if (en) en->Release();
    SysFreeString(cls);

    if (!usable || seen == 0) {
        g_wmiVerdict = WMI_NO;
        g_wmiRetryAt = GetTickCount() + kWmiRetryMs;
        return false;
    }
    if (okAny) g_wmiVerdict = WMI_OK;   // "ha respondido": bloquea la gamma
    if (okAny && newPctOut) *newPctOut = np;
    return okAny;
}

// ============================ GAMMA (fallback software) ================
// Monitores cubiertos por la gamma. `hm` permite excluir los que ya gobierna
// DDC (equipos mixtos); HDR se consulta al aplicar (Advanced Color activo
// hace que SetDeviceGammaRamp no tenga efecto visible en ese monitor).
struct GammaMon {
    HDC      dc;
    HMONITOR hm;
    WORD     saved[3][256];   // rampa vigente antes de la primera atenuacion
    bool     savedValid;
    bool     applied;         // lleva NUESTRA rampa (hay que restaurarla)
};
static std::vector<GammaMon> g_gammaMons;
static bool g_gammaStale  = false;   // un Set fallo: reenumerar en el proximo gesto
static bool g_gammaActive = false;   // atenuacion vigente (o pendiente de restaurar)
static int  g_gammaValue  = 100;     // brillo virtual (100 = identidad)

static void GammaFillIdentity(WORD r[3][256]) {
    for (int i = 0; i < 256; ++i) {
        const WORD v = (WORD)(i * 257);   // i/255 * 65535
        r[0][i] = v;
        r[1][i] = v;
        r[2][i] = v;
    }
}

static void GammaFillRamp(WORD r[3][256], int value) {
    const double scale = 0.15 + 0.85 * ((double)value / 100.0);
    for (int i = 0; i < 256; ++i) {
        DWORD v = (DWORD)((double)i / 255.0 * 65535.0 * scale + 0.5);
        if (v > 65535) v = 65535;
        r[0][i] = (WORD)v;
        r[1][i] = (WORD)v;
        r[2][i] = (WORD)v;
    }
}

static bool GammaRampEquals(const WORD a[3][256], const WORD b[3][256]) {
    return memcmp(a, b, sizeof(WORD) * 3 * 256) == 0;
}

static void GammaReleaseLocked() {
    for (size_t i = 0; i < g_gammaMons.size(); ++i) {
        if (g_gammaMons[i].dc) DeleteDC(g_gammaMons[i].dc);
    }
    g_gammaMons.clear();
}

// Cobertura DDC por monitor logico (no por numero de monitores): el panel
// interno sin DDC y un externo DDC comparten gesto sin pisarse.
static bool GammaHmInDdcLocked(HMONITOR hm) {
    for (size_t i = 0; i < g_ddc.size(); ++i) {
        if (g_ddc[i].hm == hm) return true;
    }
    return false;
}

// HDR / Advanced Color del monitor: empareja la ruta activa de
// QueryDisplayConfig con este HMONITOR por el nombre GDI de origen
// ("\\.\DISPLAYn") y pregunta al TARGET por advancedColorEnabled. Ante
// cualquier fallo se asume NO HDR (comportamiento previo: intentar gamma).
static bool MonitorUsesAdvancedColor(HMONITOR hm) {
    if (!hm) return false;
    MONITORINFOEXW mi;
    memset(&mi, 0, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hm, (MONITORINFO*)&mi)) return false;

    UINT32 pathCount = 0, modeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS)
        return false;
    if (pathCount == 0) return false;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount ? modeCount : 1);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, &paths[0],
                           &modeCount, &modes[0], NULL) != ERROR_SUCCESS)
        return false;
    paths.resize(pathCount);

    for (size_t i = 0; i < paths.size(); ++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME src;
        memset(&src, 0, sizeof(src));
        src.header.type      = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        src.header.size      = sizeof(src);
        src.header.adapterId = paths[i].sourceInfo.adapterId;
        src.header.id        = paths[i].sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&src.header) != ERROR_SUCCESS) continue;
        if (_wcsicmp(src.viewGdiDeviceName, mi.szDevice) != 0) continue;

        DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO ac;
        memset(&ac, 0, sizeof(ac));
        ac.header.type      = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO;
        ac.header.size      = sizeof(ac);
        ac.header.adapterId = paths[i].targetInfo.adapterId;
        ac.header.id        = paths[i].targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&ac.header) != ERROR_SUCCESS) return false;
        return ac.advancedColorEnabled != 0;
    }
    return false;
}

struct GammaEnumCtx { std::vector<GammaMon>* out; };

static BOOL CALLBACK GammaEnumCb(HMONITOR hm, HDC, LPRECT, LPARAM lp) {
    GammaEnumCtx* ctx = (GammaEnumCtx*)lp;
    MONITORINFOEXW mi;
    memset(&mi, 0, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hm, (MONITORINFO*)&mi)) return TRUE;
    DEVMODEW dm;
    memset(&dm, 0, sizeof(dm));
    dm.dmSize = sizeof(dm);
    // Confirmar que el dispositivo tiene modo activo y tomar el nombre desde
    // ENUM_CURRENT_SETTINGS (fallback: mi.szDevice, mismo dispositivo).
    if (!EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm)) return TRUE;
    HDC dc = CreateDCW(L"DISPLAY", mi.szDevice, NULL, NULL);
    if (!dc && dm.dmDeviceName[0])
        dc = CreateDCW(L"DISPLAY", dm.dmDeviceName, NULL, NULL);
    if (!dc) return TRUE;
    GammaMon m;
    memset(&m, 0, sizeof(m));
    m.dc = dc;
    m.hm = hm;
    ctx->out->push_back(m);
    return TRUE;
}

static void GammaEnsureEnumeratedLocked() {
    if (!g_gammaMons.empty()) return;
    GammaEnumCtx ctx = { &g_gammaMons };
    EnumDisplayMonitors(NULL, NULL, GammaEnumCb, (LPARAM)&ctx);
}

// Reenumera con la atenuacion vigente: lo que se lee puede ser NUESTRA rampa
// y entonces no vale como "original" (se restauraria a identidad). Solo se
// guarda como original la que difiere de la ultima rampa aplicada.
static void GammaReenumerateActiveLocked() {
    GammaReleaseLocked();
    GammaEnsureEnumeratedLocked();
    WORD appliedRamp[3][256];
    GammaFillRamp(appliedRamp, g_gammaValue);
    for (size_t i = 0; i < g_gammaMons.size(); ++i) {
        GammaMon& m = g_gammaMons[i];
        m.applied = true;
        m.savedValid = false;
        WORD cur[3][256];
        if (m.dc && GetDeviceGammaRamp(m.dc, &cur[0][0]) &&
            !GammaRampEquals(cur, appliedRamp)) {
            memcpy(m.saved, cur, sizeof(m.saved));
            m.savedValid = true;
        }
    }
}

// Un monitor es objetivo de gamma si DDC no lo gobierna y no esta en HDR.
static bool GammaTargetEligible(GammaMon& m) {
    if (GammaHmInDdcLocked(m.hm)) return false;
    return !MonitorUsesAdvancedColor(m.hm);
}

// Devuelve cada monitor tocado a su rampa guardada (exacta) o a identidad.
// Si algun SetDeviceGammaRamp falla NO se apaga g_gammaActive (la pantalla
// puede seguir atenuada): se marca g_gammaStale y el proximo gesto reenumera
// los DC y reintenta. Nunca se guarda como original una rampa ya aplicada.
static bool GammaRestoreLocked() {
    if (!g_gammaActive) {
        if (g_gammaStale) {
            g_gammaStale = false;
            GammaReleaseLocked();
        }
        g_gammaValue = 100;
        return true;
    }
    if (g_gammaStale) {
        // DC obsoleto (cambio de display): reenumerar ANTES de restaurar.
        g_gammaStale = false;
        GammaReenumerateActiveLocked();
    }

    WORD ident[3][256];
    GammaFillIdentity(ident);
    bool allOk = !g_gammaMons.empty();
    for (size_t i = 0; i < g_gammaMons.size(); ++i) {
        GammaMon& m = g_gammaMons[i];
        if (!m.applied) continue;
        if (!m.dc) { allOk = false; continue; }
        if (SetDeviceGammaRamp(m.dc, m.savedValid ? &m.saved[0][0] : &ident[0][0])) {
            m.applied = false;
            m.savedValid = false;
        } else {
            allOk = false;
            m.savedValid = false;   // lo vigente es nuestro: no es original
        }
    }
    if (!allOk) {
        g_gammaStale = true;   // reintento con DCs frescos en el proximo gesto
        return false;          // g_gammaActive SIGUE: puede quedar atenuacion
    }
    g_gammaActive = false;
    g_gammaValue  = 100;
    return true;
}

static bool GammaApplyLocked(int value, LONG* newPctOut) {
    if (g_gammaStale) {
        const bool wasActive = g_gammaActive;
        g_gammaStale = false;
        if (wasActive) GammaReenumerateActiveLocked();
        else           { GammaReleaseLocked(); GammaEnsureEnumeratedLocked(); }
    }
    GammaEnsureEnumeratedLocked();
    if (g_gammaMons.empty()) return false;

    // Objetivos: monitores sin DDC y sin HDR. Los que dejan de ser objetivo
    // (aparecio DDC para ellos o se activo HDR) se restauran de inmediato.
    WORD ident[3][256];
    GammaFillIdentity(ident);
    std::vector<size_t> targets;
    targets.reserve(g_gammaMons.size());
    for (size_t i = 0; i < g_gammaMons.size(); ++i) {
        GammaMon& m = g_gammaMons[i];
        if (!GammaTargetEligible(m)) {
            if (m.applied) {
                if (m.dc && SetDeviceGammaRamp(m.dc,
                        m.savedValid ? &m.saved[0][0] : &ident[0][0])) {
                    m.applied = false;
                    m.savedValid = false;
                } else {
                    g_gammaStale = true;   // reintento en el proximo gesto
                }
            }
            continue;
        }
        targets.push_back(i);
        if (!m.applied) {
            // Primera escritura sobre ESTE monitor: guardar su rampa EXACTA.
            m.savedValid =
                (m.dc && GetDeviceGammaRamp(m.dc, &m.saved[0][0])) != FALSE;
        }
    }
    if (targets.empty()) {
        // Ningun monitor atenuable (DDC cubre todo o todos estan en HDR):
        // retirar cualquier gamma residual y no fingir un porcentaje.
        GammaRestoreLocked();
        return false;
    }

    WORD ramp[3][256];
    GammaFillRamp(ramp, value);
    bool any = false;
    for (size_t t = 0; t < targets.size(); ++t) {
        GammaMon& m = g_gammaMons[targets[t]];
        if (m.dc && SetDeviceGammaRamp(m.dc, ramp)) {
            any = true;
            m.applied = true;
        } else {
            g_gammaStale = true;   // DC obsoleto: reenumerar en el proximo gesto
        }
    }
    if (any) {
        g_gammaActive = true;
        g_gammaValue = value;
        if (newPctOut) *newPctOut = value;
    }
    return any;
}

static bool GammaAttemptLocked(int steps, LONG* newPctOut) {
    // Con WMI respondiendo no se toca la gamma (doble atenuacion del panel
    // interno). Si habia gamma activa de una deteccion anterior, se retira.
    if (g_wmiVerdict == WMI_OK) {
        if (g_gammaActive) GammaRestoreLocked();
        return false;
    }
    const int v = (int)ClampPct((LONG)g_gammaValue + (LONG)steps * BRIGHT_STEP);
    if (v >= 100) {
        // De vuelta a 100: rampa guardada/identidad y pata inactiva.
        GammaRestoreLocked();
        if (newPctOut) *newPctOut = 100;
        return true;
    }
    return GammaApplyLocked(v, newPctOut);
}

// ================================ OSD ==================================
// Ventana/texture: DIB 32 bpp ARGB pre-multiplicado + UpdateLayeredWindow.
// Hilo dedicado (ver cabecera: el pump del worker descarta mensajes).
#define OSD_WM_UPDATE  (WM_APP + 1)
#define OSD_TIMER_ID   1
#define OSD_HIDE_MS    900
#define OSD_W_MIN      180
#define OSD_H          56
#define OSD_MARGIN_B   48
#define OSD_BG_ALPHA   200

static const wchar_t OSD_CLASSNAME[] = L"VentaBrightnessOsd";

// Algunos SDK no lo declaran en winuser.h (valor documentado por Microsoft).
#ifndef WS_EX_NOAPPWINDOW
#define WS_EX_NOAPPWINDOW 0x00040000L
#endif

static SRWLOCK g_osdLock       = SRWLOCK_INIT;
static HANDLE  g_osdThread     = NULL;
static DWORD   g_osdTid        = 0;
static HANDLE  g_osdReadyEvent = NULL;    // manual-reset: ventana creada (o fallo)
static volatile LONG g_osdStopped = 0;   // shutdown: no rearrancar
static HWND    g_osdHwnd       = NULL;
static HFONT   g_osdFont       = NULL;

static HFONT OsdEnsureFont() {
    if (g_osdFont) return g_osdFont;
    HFONT f = CreateFontW(-19, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                          DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                          ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    if (!f) f = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    g_osdFont = f;
    return f;
}

// Dibuja el globo redondeado + texto, posiciona (abajo-centro del monitor
// bajo el cursor, 48 px sobre el borde del area de trabajo) y muestra sin
// activar.
static void OsdDrawAndShow(HWND h, int value) {
    wchar_t text[64];
    if (value >= 0) wsprintfW(text, L"Brillo %d%%", value);
    else            lstrcpyW(text, L"Brillo no disponible");

    HDC ref = CreateCompatibleDC(NULL);
    if (!ref) return;
    HGDIOBJ oldRefFont = SelectObject(ref, OsdEnsureFont());
    RECT tr = { 0, 0, 0, 0 };
    DrawTextW(ref, text, -1, &tr, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(ref, oldRefFont);
    DeleteDC(ref);

    int w = (tr.right - tr.left) + 36;
    if (w < OSD_W_MIN) w = OSD_W_MIN;
    const int hgt = OSD_H;

    BITMAPINFO bi;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth       = w;
    bi.bmiHeader.biHeight      = -hgt;   // top-down
    bi.bmiHeader.biPlanes      = 1;
    bi.bmiHeader.biBitCount    = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = NULL;
    HBITMAP bmp = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!bmp || !bits) {
        if (bmp) DeleteObject(bmp);
        return;
    }
    HDC mem = CreateCompatibleDC(NULL);
    if (!mem) { DeleteObject(bmp); return; }
    HGDIOBJ oldBmp = SelectObject(mem, bmp);
    memset(bits, 0, (size_t)w * (size_t)hgt * 4);   // todo transparente (A=0)

    // Fondo: rectangulo redondeado; los pixeles fuera de la curva quedan con
    // A=0 (transparentes reales en la capa).
    HBRUSH brush = CreateSolidBrush(RGB(30, 30, 32));
    HPEN   pen   = CreatePen(PS_SOLID, 1, RGB(30, 30, 32));
    HGDIOBJ oldBrush = SelectObject(mem, brush);
    HGDIOBJ oldPen   = SelectObject(mem, pen);
    RoundRect(mem, 0, 0, w, hgt, 16, 16);
    SelectObject(mem, oldBrush);
    SelectObject(mem, oldPen);
    DeleteObject(brush);
    DeleteObject(pen);

    SetBkMode(mem, TRANSPARENT);
    SetTextColor(mem, RGB(255, 255, 255));
    SelectObject(mem, OsdEnsureFont());
    RECT tr2 = { 0, 0, w, hgt };
    DrawTextW(mem, text, -1, &tr2, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    // Alpha uniforme del globo (~200) + pre-multiplicado (formato AC_SRC_ALPHA).
    BYTE* px = (BYTE*)bits;
    for (int i = 0; i < w * hgt; ++i, px += 4) {
        if (px[0] | px[1] | px[2]) {
            px[0] = (BYTE)(px[0] * OSD_BG_ALPHA / 255);
            px[1] = (BYTE)(px[1] * OSD_BG_ALPHA / 255);
            px[2] = (BYTE)(px[2] * OSD_BG_ALPHA / 255);
            px[3] = (BYTE)OSD_BG_ALPHA;
        }
    }

    // Posicion: centro-inferior del monitor bajo el CURSOR (no siempre el
    // primario). Respaldo: primario si falla GetCursorPos/GetMonitorInfo.
    POINT cur = { 0, 0 };
    HMONITOR hm = NULL;
    if (GetCursorPos(&cur))
        hm = MonitorFromPoint(cur, MONITOR_DEFAULTTONEAREST);
    if (!hm) {
        POINT org = { 0, 0 };
        hm = MonitorFromPoint(org, MONITOR_DEFAULTTOPRIMARY);
    }
    MONITORINFO mi;
    memset(&mi, 0, sizeof(mi));
    mi.cbSize = sizeof(mi);
    int x = 0, y = 0;
    if (GetMonitorInfoW(hm, &mi)) {
        x = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - w) / 2;
        y = mi.rcWork.bottom - OSD_MARGIN_B - hgt;
    } else {
        x = 10;
        y = 600;
    }

    HDC scr = GetDC(NULL);
    SIZE sz  = { w, hgt };
    POINT src = { 0, 0 };
    POINT dst = { x, y };
    BLENDFUNCTION bf;
    bf.BlendOp             = AC_SRC_OVER;
    bf.BlendFlags          = 0;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat         = AC_SRC_ALPHA;
    UpdateLayeredWindow(h, scr, &dst, &sz, mem, &src, 0, &bf, ULW_ALPHA);
    ReleaseDC(NULL, scr);

    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    ShowWindow(h, SW_SHOWNOACTIVATE);
}

static LRESULT CALLBACK OsdProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case OSD_WM_UPDATE:
        OsdDrawAndShow(h, (int)(INT_PTR)wp);
        SetTimer(h, OSD_TIMER_ID, OSD_HIDE_MS, NULL);   // reinicia el contador
        return 0;
    case WM_TIMER:
        if (wp == OSD_TIMER_ID) {
            KillTimer(h, OSD_TIMER_ID);
            ShowWindow(h, SW_HIDE);
        }
        return 0;
    case WM_DESTROY:
        KillTimer(h, OSD_TIMER_ID);
        break;
    default:
        break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static DWORD WINAPI OsdThreadProc(LPVOID) {
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = OsdProc;
    wc.hInstance     = GetModuleHandleW(nullptr);
    wc.lpszClassName = OSD_CLASSNAME;
    RegisterClassExW(&wc);   // si ya existe (clase por proceso), no importa
    // Crear la cola de mensajes ANTES de senalizar "hilo listo": asi el
    // PostThreadMessage(WM_QUIT) de OsdShutdown no puede fallar por cola
    // inexistente y no hace falta sondear con Sleep.
    MSG msg;
    PeekMessageW(&msg, NULL, WM_USER, WM_USER, PM_NOREMOVE);
    HWND h = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT |
        WS_EX_NOACTIVATE | WS_EX_NOAPPWINDOW,
        OSD_CLASSNAME, L"Venta brillo", WS_POPUP,
        0, 0, OSD_W_MIN, OSD_H, NULL, NULL, wc.hInstance, NULL);
    AcquireSRWLockExclusive(&g_osdLock);
    g_osdHwnd = h;
    ReleaseSRWLockExclusive(&g_osdLock);
    if (g_osdReadyEvent) SetEvent(g_osdReadyEvent);
    if (!h) return 0;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    DestroyWindow(h);
    AcquireSRWLockExclusive(&g_osdLock);
    g_osdHwnd = NULL;
    ReleaseSRWLockExclusive(&g_osdLock);
    return 0;
}

// Arranque diferido: el primer gesto lanza el hilo y espera (acotado) la
// creacion de la ventana; los siguientes solo PostMessage.
static bool OsdEnsure() {
    if (InterlockedCompareExchange(&g_osdStopped, 0, 0) != 0) return false;
    AcquireSRWLockExclusive(&g_osdLock);
    const bool have = (g_osdThread != NULL);
    if (!g_osdReadyEvent) g_osdReadyEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    ReleaseSRWLockExclusive(&g_osdLock);
    if (!have) {
        DWORD tid = 0;
        HANDLE th = CreateThread(NULL, 0, OsdThreadProc, NULL, 0, &tid);
        if (!th) return false;
        AcquireSRWLockExclusive(&g_osdLock);
        if (!g_osdThread) {
            g_osdThread = th;
            g_osdTid = tid;
        }
        const bool won = (g_osdThread == th);
        ReleaseSRWLockExclusive(&g_osdLock);
        if (!won) CloseHandle(th);   // carrera hipotetica perdida
    }
    if (g_osdReadyEvent) WaitForSingleObject(g_osdReadyEvent, 1000);
    AcquireSRWLockExclusive(&g_osdLock);
    HWND h = g_osdHwnd;
    ReleaseSRWLockExclusive(&g_osdLock);
    return h != NULL;
}

// Marshaling worker -> OSD: PostMessage con el nuevo valor (-1 = no disponible).
static void OsdShow(int value) {
    if (!OsdEnsure()) return;
    AcquireSRWLockExclusive(&g_osdLock);
    HWND h = g_osdHwnd;
    ReleaseSRWLockExclusive(&g_osdLock);
    if (h) PostMessageW(h, OSD_WM_UPDATE, (WPARAM)(INT_PTR)value, 0);
}

static void OsdShutdown() {
    AcquireSRWLockExclusive(&g_osdLock);
    HANDLE th = g_osdThread;
    DWORD  tid = g_osdTid;
    g_osdThread = NULL;
    g_osdTid = 0;
    // Bajo el lock: impide que un OsdEnsure concurrente rearranque el hilo
    // mientras se esta parando.
    InterlockedExchange(&g_osdStopped, 1);
    ReleaseSRWLockExclusive(&g_osdLock);
    if (th) {
        // Espera REAL a que el hilo senalice "listo" (cola de mensajes creada
        // con PeekMessage y ventana creada): sin sondeo ni Sleep, y sin el
        // riesgo de que PostThreadMessage falle por cola inexistente.
        if (g_osdReadyEvent) WaitForSingleObject(g_osdReadyEvent, 2000);
        PostThreadMessageW(tid, WM_QUIT, 0, 0);
        WaitForSingleObject(th, 2000);
        CloseHandle(th);
    }
    if (g_osdReadyEvent) { CloseHandle(g_osdReadyEvent); g_osdReadyEvent = NULL; }
    if (g_osdFont) { DeleteObject(g_osdFont); g_osdFont = NULL; }
}

// ==================== Costura publica (namespace venta) =================

bool brightness_adjust_steps(int steps) {
    if (!steps) return false;
    ComScope com;

    bool ok = false;
    LONG newPct = -1;

    AcquireSRWLockExclusive(&g_stateLock);
    // 1) DDC-CI (preferida; multi-monitor sincronizado, relectura por gesto).
    const bool ddcOk = DdcAttemptLocked(steps, &newPct);
    // 2) WMI: se suma a DDC cuando DDC no cubre TODOS los monitores activos.
    //    Caso tipico: portatil con panel interno (WMI) + monitor externo
    //    (DDC). Antes se cortocircuitaba al primer exito y el panel interno
    //    se quedaba sin cambiar; ahora ambos bajan/suben con el mismo gesto.
    bool wmiOk = false;
    if (!ddcOk || !DdcCoversAllLocked()) {
        LONG wmiPct = -1;
        wmiOk = WmiAttemptLocked(steps, &wmiPct);
        if (wmiOk && !ddcOk) newPct = wmiPct;
    }
    ok = ddcOk || wmiOk;
    if (wmiOk) {
        // Con WMI respondiendo la gamma no se usa (doble atenuacion del panel
        // interno); si quedo activa de una deteccion anterior, se retira.
        if (g_gammaActive) GammaRestoreLocked();
    } else {
        // 3) Gamma software: cubre SOLO los monitores que ninguna pata de
        //    hardware gobierna (comparacion por HMONITOR con g_ddc) y que no
        //    esten en HDR. En un equipo mixto (externo DDC + panel sin DDC)
        //    ambos bajan con el mismo gesto; si no queda ningun monitor
        //    atenuable, GammaAttempt no aplica y el OSD dira "no disponible"
        //    cuando no haya ningun otro camino.
        LONG gammaPct = -1;
        if (GammaAttemptLocked(steps, &gammaPct)) {
            ok = true;
            if (!ddcOk) newPct = gammaPct;   // DDC manda en el OSD si responde
        }
    }
    ReleaseSRWLockExclusive(&g_stateLock);

    // 4) Feedback: siempre hay OSD; -1 => "Brillo no disponible".
    OsdShow(ok ? (int)newPct : -1);
    return ok;
}

// Invalida veredictos y caches (WMI liberado, handles DDC cerrados, gamma
// restaurada a identidad y DCs liberados) para que el proximo gesto
// re-detecte TODO desde cero.
void brightness_reconfigure() {
    ComScope com;
    AcquireSRWLockExclusive(&g_stateLock);
    ReleaseWmiLocked();
    g_wmiVerdict = WMI_UNKNOWN;
    g_wmiRetryAt = 0;
    DdcReleaseLocked();
    g_ddcVerdict = DDC_UNKNOWN;
    g_ddcStale = false;
    g_ddcRetryAt = 0;
    // Restaurar antes de soltar los DC. Si un DC quedo obsoleto por el cambio
    // de display se reintenta una vez con la lista reenumerada; mientras
    // g_gammaActive siga (restauracion fallida), NO se liberan los monitores:
    // el proximo gesto lo reintenta con DCs frescos (g_gammaStale).
    if (!GammaRestoreLocked() && g_gammaActive)
        GammaRestoreLocked();
    if (!g_gammaActive) {
        GammaReleaseLocked();
        g_gammaStale = false;
    } else {
        g_gammaStale = true;
    }
    ReleaseSRWLockExclusive(&g_stateLock);
}

// Libera WMI, cierra handles fisicos DDC, restaura rampas gamma y destruye
// el OSD (ventana + hilo).
void brightness_shutdown() {
    OsdShutdown();          // fuera de g_stateLock: el hilo OSD no lo toma
    ComScope com;
    AcquireSRWLockExclusive(&g_stateLock);
    ReleaseWmiLocked();
    g_wmiVerdict = WMI_UNKNOWN;
    g_wmiRetryAt = 0;
    DdcReleaseLocked();
    g_ddcVerdict = DDC_UNKNOWN;
    g_ddcStale = false;
    g_ddcRetryAt = 0;
    // Ultimo intento de dejar la rampa original; si el DC esta obsoleto se
    // reenumera una vez antes de soltar todo.
    if (!GammaRestoreLocked() && g_gammaActive)
        GammaRestoreLocked();
    GammaReleaseLocked();
    g_gammaStale = false;
    ReleaseSRWLockExclusive(&g_stateLock);
}

} // namespace venta
