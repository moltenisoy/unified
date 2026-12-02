// ============================================================================
// main.cpp - thin standalone shim for optional debugging of the recientes
// module. All real functionality lives in RecientesModule.cpp /
// RecientesGui.cpp (full Win32 port of the Python original).
//
// The exported symbol run_recientes is kept: unified_main.cpp references it
// today (`extern "C" int run_recientes(HINSTANCE)`), and unified main will
// switch to the recientes::start API later. In `--recientes` mode the whole
// process IS the recientes app, so this shim runs its own message pump and
// exits when the module window is destroyed.
//
// NOTE: the middle-button hold-to-toggle feed comes from venta's gesture
// engine (src/gestures/GestureEngine.h). When debugging this shim standalone,
// middle-button events only arrive if venta::start() is running (the unified
// daemon starts it); recientes itself only registers its listener.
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

#include <windows.h>
#include "RecientesModule.h"
#include "RecientesPrivate.h"

extern "C" int run_recientes(HINSTANCE hInst) {
    recientes_impl::rec_set_shim_owns_pump(true);   // WM_DESTROY posts WM_QUIT in standalone mode
    if (!recientes::start(hInst)) {
        return 1;
    }
    recientes::show_window();
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    recientes::stop();
    return 0;
}
