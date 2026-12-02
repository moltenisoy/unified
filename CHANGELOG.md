# Changelog

Todas las versiones relevantes de **Unified**. El formato sigue
[Keep a Changelog](https://keepachangelog.com/es-ES/1.1.0/) y el proyecto usa
[Versionado Semántico](https://semver.org/lang/es/).

## [1.0.0] — 2026-12-02

Primera edición lista para producción y distribución.

### Añadido

- **Carrusel de miniaturas en vivo** con captura WGC, Direct3D 11, Direct2D y
  DirectComposition; modo clásico anclado al borde y vista inmersiva 3D.
- **Selector Alt+Tab propio** (opcional) con navegación circular y tecla
  Windows en la vista inmersiva.
- **Zonas de activación** por proximidad al borde, con profundidad y retardo
  configurables.
- **Motor de gestos del ratón**: fijar ventana, opacidad, volumen, brillo,
  scroll horizontal y navegación lateral, con WGC y *hooks* de bajo nivel.
- **Gestor de brillo universal**: DDC/CI por monitor, WMI para paneles de
  portátil y rampa gamma como último recurso, con OSD.
- **Captura y grabación**: JPG con `Alt+C`, MP4 H.264 con audio del sistema
  con `Alt+R`, cronómetro flotante y límite de tamaño.
- **Archivos recientes** con ventana propia, categorías, búsqueda por tipo y
  acceso a la ubicación del archivo.
- **Configurador unificado** con cinco secciones y dos estilos visuales:
  *Vice* (atardecer neón) y *Windows 11* (claro/oscuro).
- **Arranque con Windows** mediante `HKCU\...\Run`, sin servicios.
- Documentación completa, CI de compilación y presets de CMake.

### Corregido

- El anillo de foco de los botones `[−]` / `[+]` dibujaba una figura con picos
  alrededor del glifo y quedaba pegado tras el clic. Ahora el foco no se
  dibuja sobre los steppers y los círculos pequeños rasterizan limpios.
- El arranque con Windows apuntaba a `StageDaemon.exe` (inexistente en el
  producto unificado). Ahora usa la ruta real de `Unified.exe` y migra la
  entrada antigua.
- El configurador abría una mezcla de estilos (barra lateral Vice + controles
  Win11) porque `ui_style_` no se sincronizaba antes de detectar la paleta.
- La navegación con Tab no entraba en los controles de las páginas.
- Los valores numéricos con coma (`0,82`) se guardaban silenciosamente como el
  mínimo; ahora se normalizan y se valida la entrada.
- El brillo cacheaba un veredicto «no soportado» para siempre y no descubría
  monitores conectados después del arranque.
- La grabación podía quedar corrupta al cerrar sesión o apagar el equipo.
- El proceso no activaba *DPI awareness*, por lo que la interfaz y la captura
  podían verse escaladas o borrosas en pantallas al 125–200 %.
- Varias cadenas visibles decían «Stage»; ahora el producto se llama
  **Unified** en toda la interfaz.

### Notas

- Requiere Windows 10 1809 o posterior (Windows Graphics Capture) y Windows
  11 recomendado.
- En equipos con HDR activo el brillo por gamma puede no tener efecto; usa
  DDC/CI o WMI.
- En sesiones RDP el control de brillo del monitor local no está disponible.

[1.0.0]: https://github.com/moltenisoy/unified/releases/tag/v1.0.0
