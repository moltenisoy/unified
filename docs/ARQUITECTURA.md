# Arquitectura

Unified es un único ejecutable Win32 que reúne cinco subsistemas que antes
vivían separados. Esta página explica cómo encajan y por qué está diseñado así.

## Modos de ejecución

```text
Unified.exe                → daemon (bandeja + carrusel + gestos + captura + recientes)
Unified.exe --config       → configurador (diálogo de ajustes)
Unified.exe --settings     → alias del anterior
Unified.exe --recientes    → ventana de recientes en modo aislado (depuración)
```

El daemon adquiere un mutex de instancia (`Local\StageThumbnails.Mutex`). Si ya
hay uno vivo, el segundo proceso no arranca: los comandos se envían por IPC.

## Procesos, hilos y hooks

| Hilo | Responsabilidad | Bloquea |
|---|---|---|
| **UI del daemon** | Bandeja, ventanas de miniaturas, carrusel, zonas de activación, Alt+Tab | `WH_KEYBOARD_LL` (Alt+Tab) y un `WH_MOUSE_LL` de la bandeja |
| **Motor de gestos** | Ventana oculta `OLINGUANHiddenWnd`, `WH_MOUSE_LL`, cola de trabajo | `WH_MOUSE_LL` |
| **Worker de gestos** | Aplica opacidad, brillo, volumen y navegación | — |
| **Recientes** | Ventana, escaneo de archivos, refresco periódico | — |
| **OSD de brillo** | Ventana layered con su propio *message pump* | — |
| **Grabación** | Captura WGC → Media Foundation | — |

Regla de oro: **un hook de bajo nivel nunca puede tardar más de 300 ms**. Si
lo hace, Windows lo retira en silencio y el gesto deja de existir. Por eso el
callback solo clasifica el evento y encola; el trabajo pesado ocurre en el
worker.

## Miniaturas en vivo

```text
HWND de la ventana
   └─ Windows Graphics Capture (WgcCaptureSession)
        └─ textura D3D11 compartida
             └─ FrameMailbox (productor/consumidor sin locks)
                  └─ Direct2D (ThumbnailRenderer)
                       └─ DirectComposition (ThumbnailWindow)
```

- `GraphicsDevice` crea el dispositivo D3D11 con *fallback* a WARP.
- Cada ventana capturada tiene su propia sesión WGC y su *mailbox* de frames.
- El renderizador dibuja marco, sombra, nombre, RAM y botón de cierre según la
  configuración; el cristal/neón es puro Direct2D.
- `AutoModeController` decide qué ventanas entran (enumeración, filtros,
  orden, zoom) y anima el carrusel.
- La vista inmersiva (`ImmersiveCarousel`) usa el mismo material pero lo
  compone en perspectiva, con fondo procedural (atardecer, sol, estrellas) o
  una imagen del usuario.

## Gestos del ratón

El motor (`src/gestures/GestureEngine.cpp`) instala un `WH_MOUSE_LL` con el
módulo del propio ejecutable. Clasifica:

| Evento | Destino |
|---|---|
| Botón medio abajo/arriba | Listener de recientes + estado del gesto |
| Rueda con botón medio | Brillo (`Brightness.cpp`) |
| Rueda con botón izquierdo | Volumen |
| Rueda sobre barra de título | Opacidad de la ventana |
| Botones laterales | Scroll horizontal / navegación |

Los eventos inyectados por el propio motor llevan una *cookie* en
`dwExtraInfo` (`VENTINJS`) para no realimentarse. Los eventos de software
externo (X-Mouse, trackpads) se aceptan si `AllowInjectedWheel` está activo.

## Brillo universal

Cadena por gesto, documentada en detalle en [BRILLO.md](BRILLO.md):

1. **DDC/CI** (`dxva2`) para cada monitor físico que expone brillo.
2. **WMI** (`ROOT\WMI`, `WmiMonitorBrightnessMethods`) para paneles de portátil.
3. **Gamma de software** (`SetDeviceGammaRamp`) solo si no hay ninguna pata de
   hardware; se guarda la rampa original y se restaura al 100 % y al salir.

Los veredictos «no soportado» tienen *cooldown* y se invalidan al cambiar la
configuración de pantalla, para que conectar un monitor nuevo funcione sin
reiniciar.

## Captura y grabación

- `Alt+C`: captura el monitor bajo la ventana activa (o el primario), con
  GDI/GDI+ y calidad JPG 100.
- `Alt+R`: inicia una sesión WGC + Media Foundation (H.264, AAC) con audio del
  sistema por WASAPI. El cronómetro es una ventana layered que se excluye de la
  captura.
- Los archivos se escriben en un temporal y se renombran solo si el cierre es
  correcto; al cerrar sesión se finaliza la grabación antes de salir.

## Archivos recientes

`RecientesModule` mantiene una ventana propia con:

- Escaneo de carpetas conocidas (Escritorio, Descargas, Documentos, Imágenes,
  Vídeos, Música) y filtros de extensión por categoría.
- Orden por fecha de modificación/uso, límite configurable y refresco
  periódico.
- Apertura del archivo, «Abrir ubicación» y búsqueda.
- Apertura por gesto: el motor de gestos avisa al listener del botón central.

## Ajustes e IPC

El configurador es un proceso aparte (`--config`) que:

1. Carga `config.ini` + los tres archivos nativos.
2. Al guardar, escribe cada archivo de forma atómica (temporal + `MoveFileEx`).
3. Envía `WM_COPYDATA` al daemon (`StageThumbnailsHiddenWnd`) con
   `ApplyConfig`, `ApplyVentaSettings`, `ApplyRecientesSettings` o comandos de
   acción (captura, recientes, restaurar ventanas).
4. El daemon recarga en caliente: `cfg_.load()`, `venta::reload_settings()` y
   el refresco de recientes.

El canal IPC es local. El receptor comprueba que el emisor sea **el mismo
ejecutable** (comparando la ruta del proceso) y rechaza payloads con firma o
tamaño incorrectos; aun así, es una superficie local de baja criticidad y los
comandos son acciones de interfaz, no operaciones privilegiadas.

## Archivos de datos

| Ruta | Dueño |
|---|---|
| `%APPDATA%\Stage\config.ini` | Daemon + configurador |
| `%APPDATA%\OLINGUAN.ini` | Motor de gestos |
| `%APPDATA%\CapturaAltC\CapturaAltC.cfg` | Módulo de captura |
| `<carpeta del EXE>\RECIENTES.txt` | Módulo de recientes |

## Decisiones de diseño

- **Un solo proceso**: menos latencia, menos IPC, un único icono de bandeja.
- **Sin logs**: los errores se muestran al usuario o van a
  `OutputDebugStringW`; no se escriben archivos de log.
- **Sin red**: la aplicación no abre sockets ni envía telemetría.
- **Sin administrador**: todo funciona con privilegios de usuario; DDC/CI y
  gamma no requieren elevación.
- **Portable**: no hay instalador ni servicio; se puede mover la carpeta.
