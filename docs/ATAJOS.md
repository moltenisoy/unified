# Gestos y atajos

## Ratón

| Gesto | Acción | Se configura en |
|---|---|---|
| Botón medio sobre la barra de título | Fijar / soltar la ventana | Gestos → `PinTopmost` |
| Rueda sobre la barra de título | Opacidad de la ventana | Gestos → `WheelOpacity` |
| Botón medio + rueda | Brillo | Gestos → `BrightnessGesture` |
| Botón izquierdo + rueda | Volumen | Gestos → `VolumeGesture` |
| Botón lateral 1 | Scroll horizontal / atrás | Gestos → `SideScroll` / `SideNav` |
| Botón lateral 2 | Scroll horizontal / adelante | Gestos → `SideScroll` / `SideNav` |
| Mantener botón medio | Archivos recientes | Archivos recientes → `hold_duration` |

> Los gestos funcionan sobre la ventana bajo el cursor. No es necesario que
> Unified tenga el foco.

## Teclado

| Atajo | Acción | Dónde se cambia |
|---|---|---|
| `Alt+C` | Captura JPG del monitor | Captura y grabación |
| `Alt+R` | Iniciar / detener grabación MP4 | Captura y grabación |
| `Alt+Shift+T` | Activar / desactivar el carrusel | Multitarea → Atajos |
| `Alt+Shift+S` | Abrir la configuración | Multitarea → Atajos |
| `Alt+Tab` | Selector de ventanas (si está activado) | Multitarea → Alt+Tab |
| `Win` (mantener) + `Tab` | Avanzar en la vista inmersiva | Multitarea → Alt+Tab |

## Formato de los atajos globales

```text
Ctrl+Alt+Shift+Win+Tecla
```

- Orden libre de modificadores; la tecla va al final.
- Teclas válidas: letras, dígitos y `F1`–`F24`.
- Vacío = atajo desactivado.
- Evita `Ctrl+Alt+...` en teclados europeos: Windows lo trata como AltGr y
  puede bloquear caracteres.

## Conflictos

- Si otro programa ya tiene registrado un atajo, `RegisterHotKey` falla. La
  interfaz lo avisa y **no** guarda el cambio.
- El gesto de brillo y el de volumen comparten la rueda; se distinguen por el
  botón que esté pulsado.
- El botón central se usa para fijar ventanas y para abrir Archivos recientes:
  el gesto de recientes tiene prioridad cuando se mantiene pulsado.
- `AllowInjectedWheel=0` desactiva la rueda inyectada por software externo
  (útil si X-Mouse o un trackpad generan gestos fantasma).
