#pragma once

// Identificadores de recursos compartidos por el daemon y el configurador.
// El icono se define una sola vez en resources/app.rc (IDI_APP_ICON 101).
#ifndef IDI_APP_ICON
#define IDI_APP_ICON 101
#endif

// Alias historico que usa la ventana de miniaturas. Apunta al mismo icono.
#ifndef IDI_STAGEAPP
#define IDI_STAGEAPP IDI_APP_ICON
#endif
