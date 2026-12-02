# Brillo universal

El gesto **botón medio + rueda** ajusta el brillo de la pantalla. Detrás hay una
cadena de tres mecanismos porque no existe una API única que funcione en todos
los equipos.

## La cadena

```text
1. DDC/CI  ──► monitores externos (y algunos paneles internos)
2. WMI     ──► panel de portátil (WmiMonitorBrightnessMethods)
3. Gamma   ──► atenuación por software cuando no hay hardware
```

En cada gesto:

1. Se enumeran los monitores activos y se prueba **DDC/CI** en cada uno.
2. Si DDC no cubre todos los monitores, se prueba **WMI** (el panel interno de
   un portátil suele responder aquí).
3. Solo si **ninguna** pata de hardware responde se aplica la **rampa gamma**.
4. Se muestra un OSD con el porcentaje (o «Brillo no disponible»).

El paso es del **5 %** y el valor se recorta a **0–100**. En DDC se traduce al
rango bruto real del monitor (`min`–`max`), no se asume 0–100.

## Qué esperar en cada equipo

| Equipo | Mecanismo | Estado |
|---|---|---|
| Portátil con panel interno | WMI (o DDC si el panel lo expone) | ✅ Funciona |
| Monitor externo con DDC/CI | DDC/CI | ✅ Funciona |
| Portátil + monitor externo | WMI + DDC a la vez | ✅ Ambos cambian |
| Monitor sin DDC/CI | Gamma de software | ✅ Atenúa (no es brillo real) |
| Varios monitores, uno sin DDC | DDC en los capaces + gamma en el resto | ✅ Mixto |
| HDR activo | DDC/WMI | ✅; gamma puede no tener efecto |
| Sesión RDP | — | ⚠️ El monitor local no se controla |
| Sin permisos de administrador | DDC y gamma | ✅ No requieren elevación |

## DDC/CI

- Usa `dxva2.dll` (`GetMonitorBrightness` / `SetMonitorBrightness`).
- El monitor debe tener **DDC/CI activado** en su menú OSD. Algunos lo traen
  desactivado de fábrica.
- Los adaptadores HDMI/DisplayPort baratos o los KVM pueden no pasar DDC.
- Los cambios se aplican a **todos** los monitores DDC capaces, sincronizados
  al mismo porcentaje.
- Si un monitor se apaga, se desconecta o cambia la resolución, los handles se
  invalidan y se reenumeran en el siguiente gesto.

## WMI

- Namespace `ROOT\WMI`, clases `WmiMonitorBrightness` y
  `WmiMonitorBrightnessMethods`.
- Es el camino habitual del **panel interno** de un portátil.
- Algunos drivers OEM no implementan el método y devuelven
  `0x8004100C`; en ese caso se reintenta pasado un tiempo, no se condena para
  siempre.
- No requiere administrador, pero el servicio WMI debe estar sano.

## Gamma de software

- Solo se usa cuando no hay ninguna pata de hardware disponible.
- Escala la rampa con un mínimo del **15 %** para no dejar la pantalla negra.
- Guarda la rampa original de cada monitor y la restaura al volver al 100 % y
  al cerrar el programa.
- **No funciona en HDR**: Windows ignora la rampa gamma en modo Advanced Color.
  Si el monitor está en HDR y no hay DDC/WMI, el OSD avisa de que el brillo no
  está disponible en lugar de mentir.
- No cambia el brillo real del panel: es una atenuación de la imagen.

## Re-detección

- Al conectar/desconectar un monitor (`WM_DISPLAYCHANGE`) se invalidan los
  handles y los veredictos.
- Un veredicto «no soportado» se reintenta cada pocos segundos (DDC) o cada
  10 segundos (WMI), así que encender un monitor después del arranque no exige
  reiniciar.
- **Configuración → Aplicar** también fuerza una redetección completa.

## Si el brillo no cambia

1. Comprueba que el gesto está activo en **Configuración → Gestos**.
2. En el menú del monitor, activa **DDC/CI**.
3. Prueba un cable/adaptador directo (sin KVM ni hub).
4. Si es un portátil, actualiza los drivers del chipset/gráficos.
5. En HDR, usa DDC/WMI o desactiva HDR temporalmente.
6. En RDP, el brillo del monitor local no está disponible por diseño.
7. Reinicia Unified después de cambiar de monitor si usas una versión antigua.

## Depuración

El módulo no escribe logs. Para verificar el estado:

- El OSD muestra el porcentaje tras cada gesto.
- `Get-CimInstance -Namespace root/wmi -ClassName WmiMonitorBrightness` en
  PowerShell dice si WMI expone el panel.
- Si el OSD dice «Brillo no disponible», ninguna de las tres patas respondió.
