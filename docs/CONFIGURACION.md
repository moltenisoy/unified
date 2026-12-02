# Configuración

Unified guarda los ajustes en cuatro archivos locales. La interfaz los lee al
abrirse y los reescribe de forma atómica al pulsar **Aplicar** o **Guardar**.

| Archivo | Ruta | Lo usa |
|---|---|---|
| `config.ini` | `%APPDATA%\Stage\config.ini` | Daemon y configurador |
| `OLINGUAN.ini` | `%APPDATA%\OLINGUAN.ini` | Motor de gestos |
| `CapturaAltC.cfg` | `%APPDATA%\CapturaAltC\CapturaAltC.cfg` | Captura y grabación |
| `RECIENTES.txt` | junto a `Unified.exe` | Archivos recientes |

> La carpeta `Stage` y el archivo `OLINGUAN.ini` conservan su nombre histórico
> para no perder los ajustes de versiones anteriores. Son nombres internos; el
> producto se llama **Unified**.

## `config.ini`

Formato INI clásico. Secciones y claves principales:

### `[general]`

| Clave | Valores | Descripción |
|---|---|---|
| `start_with_system` | `0` / `1` | Arranca con Windows (entrada `Unified` en `HKCU\...\Run`). |
| `show_tray_icon` | `0` / `1` | Muestra el icono en la bandeja. |
| `auto_mode_enabled` | `0` / `1` | Activa el carrusel/selector. |
| `hide_foreground_thumbnail` | `0` / `1` | Oculta la miniatura de la ventana en primer plano. |

### `[carousel]`

| Clave | Descripción |
|---|---|
| `layout` | `0` clásico, `1` inmersivo. |
| `edge` | `left`, `right`, `top`, `bottom`. |
| `smoothness` | Suavidad del desplazamiento (0–2). |
| `scroll_steps` | Pasos por muesca de rueda (120 × nivel). |
| `zoom_mode` | `0` sin zoom, `1` solo centro, `2` esférico. |
| `zoom_factor` | Factor de zoom (1.0–3.0). |
| `scroll_zone_depth_px` | Profundidad de la zona sensible al borde. |
| `scroll_animation` | `0` directa, `1` suave, `2` cinematográfica. |

### `[thumb]`

Tamaño (`size`), espaciado, margen, animación de entrada, marco, borde,
posiciones de nombre/cierre/RAM, imagen alternativa (`fallback_image_path`) y
`render_scale_percent` (100 = resolución nativa).

### `[immersive]`

Reflejo, borde, etiquetas flotantes, capas al detenerse, opacidad del fondo
(`0.0`–`1.0`), color `0xAARRGGBB` e imagen de fondo opcional.

### `[activation]`

| Clave | Descripción |
|---|---|
| `method` | `0` doble clic central, `1` zona de borde, `2` mantener central. |
| `hover_depth_px` | Profundidad de la zona. |
| `hover_delay_ms` | Retardo antes de mostrar. |
| `middle_hold_seconds` | Segundos de pulsación (método `2`). |

> El botón central también abre **Archivos recientes**. En el producto
> unificado, el gesto de recientes tiene prioridad para no disparar dos
> acciones a la vez.

### `[alttab]`

| Clave | Descripción |
|---|---|
| `enabled` | Usa el carrusel como selector de Alt+Tab. |
| `hold_alt_advance` | Mantener Alt y avanzar con cada Tab. |

### `[hotkeys]`

Combinaciones globales en texto: `Ctrl`, `Alt`, `Shift`, `Win` + tecla.
Ejemplos: `Alt+Shift+T`, `F9`, `Ctrl+Alt+Q`. Vacío = desactivado.

### `[ui]`

| Clave | Descripción |
|---|---|
| `style` | `0` Windows 11, `1` Vice. |
| `vice_intro` | Marca interna de migración del tema. |

### `[processes]`

`ignored=` lista separada por `;` de nombres de ejecutable (o procesos) que no
aparecen en el carrusel.

## `OLINGUAN.ini`

```ini
[Settings]
PinTopmost=1
WheelOpacity=1
BrightnessGesture=1
VolumeGesture=1
SideScroll=1
SideNav=1
AllowInjectedWheel=1
```

- `PinTopmost`: botón medio en la barra de título fija/suelta la ventana.
- `WheelOpacity`: rueda sobre la barra de título cambia la opacidad.
- `BrightnessGesture`: botón medio + rueda ajusta el brillo.
- `VolumeGesture`: botón izquierdo + rueda ajusta el volumen.
- `SideScroll`: botones laterales hacen scroll horizontal.
- `SideNav`: botones laterales navegan atrás/adelante.
- `AllowInjectedWheel`: acepta rueda inyectada por software externo
  (X-Mouse, trackpads). Ponlo a `0` si aparecen gestos fantasma.

## `CapturaAltC.cfg`

| Clave | Descripción |
|---|---|
| `MostrarNotificacion` | Aviso al capturar. |
| `HotkeyModifiers`, `HotkeyVirtualKey` | Atajo de captura (`1=Alt`, `2=Ctrl`, `4=Shift`, `8=Win`). |
| `NotificacionGrabacion` | Aviso al iniciar/detener la grabación. |
| `GrabHotkeyModifiers`, `GrabHotkeyVirtualKey` | Atajo de grabación. |
| `MostrarTimer`, `PosicionTimer` | Cronómetro y esquina (`0`–`3`). |
| `Fps` | `30` o `60`. |
| `Calidad` | `0` alta, `1` media, `2` nativa. |
| `TamanoMaximoMb` | `0` = sin límite; se detiene al superarlo. |
| `Audio` | Graba audio del sistema. |
| `CarpetaCapturas`, `CarpetaGrabaciones` | Vacío = Escritorio. |

Los valores se validan y se recortan al rango permitido al cargar y al guardar.

## `RECIENTES.txt`

Formato `clave=valor` con comentarios `#`. Claves:

| Clave | Descripción |
|---|---|
| `max_files_display` | Archivos visibles (1–500). |
| `run_in_background` | Mantener el escaneo en segundo plano. |
| `refresh_interval_seconds` | Refresco automático (10–86400). |
| `show_location` | Muestra la ruta del archivo. |
| `hold_duration` | Segundos de pulsación del botón central (0.25–2.0). |
| `hotkey_modifiers`, `hotkey_virtual_key` | Atajo opcional para abrir la ventana. |

El archivo debe estar en una carpeta con permisos de escritura. Unified está
pensado para ejecutarse de forma portable: descomprímelo en una carpeta como
`C:\Tools\Unified`, no en `C:\Program Files`.

## Formato de los atajos

```text
Modificador+Modificador+Tecla
```

- Modificadores válidos: `Ctrl`, `Alt`, `Shift`, `Win`.
- Tecla: letra, dígito o `F1`–`F24`.
- Evita `Ctrl+Alt+...` en teclados europeos: Windows lo interpreta como AltGr.

## Restablecer los valores

1. Cierra Unified desde la bandeja.
2. Renombra o borra los archivos de configuración.
3. Vuelve a abrir: se recrean con los valores por defecto.

La entrada de arranque se puede quitar desde **Configuración → Multitarea →
Iniciar con Windows** o borrando `Unified` de
`HKCU\Software\Microsoft\Windows\CurrentVersion\Run`.
