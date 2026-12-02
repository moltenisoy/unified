<p align="center">
  <img src="docs/assets/banner.png" alt="Unified — Tu escritorio, en modo Vice" width="100%">
</p>

<p align="center">
  <img alt="Windows 10/11" src="https://img.shields.io/badge/Windows-10%20%7C%2011-0F6CBD?style=flat-square&logo=windows11&logoColor=white">
  <img alt="C++17" src="https://img.shields.io/badge/C%2B%2B-17-00599C?style=flat-square&logo=cplusplus&logoColor=white">
  <img alt="Win32 nativo" src="https://img.shields.io/badge/Win32-nativo-FF2D78?style=flat-square">
  <img alt="Licencia MIT" src="https://img.shields.io/badge/licencia-MIT-FF8A3D?style=flat-square">
  <img alt="Build" src="https://github.com/moltenisoy/unified/actions/workflows/build.yml/badge.svg">
</p>

<h1 align="center">Unified</h1>

<p align="center">
  <b>Tu escritorio, en modo Vice.</b><br>
  Miniaturas en vivo, Alt+Tab inmersivo, gestos de ratón, brillo universal, captura y archivos recientes.<br>
  Un solo ejecutable. Sin instalador. Sin telemetría.
</p>

---

## La idea

Windows tiene piezas excelentes dispersas: un Alt+Tab que se quedó en 2006, miniaturas que no existen, un control de brillo que solo funciona en algunos portátiles y gestos que cada fabricante implementa a su manera.

**Unified** las reúne en una sola aplicación nativa, ligera y portable: un daemon en la bandeja que hace el trabajo y un configurador visual que lo pone todo a tu gusto. No hay servicios, ni drivers, ni cuentas, ni conexión a internet.

> Pensado para quien quiere el escritorio *a su manera*: rápido, silencioso y bonito.

## Lo que hace

| | Función | Qué obtienes |
|---|---|---|
| 🪟 | **Miniaturas en vivo** | Carrusel clásico anclado al borde o **vista inmersiva 3D** con tarjetas en perspectiva, reflejo y fondo de atardecer procedural. |
| ⌨️ | **Alt+Tab propio** | Sustituye el selector de Windows por el carrusel (opcional). Mantén Alt y avanza con Tab; suelta para activar. |
| 🖱️ | **Gestos del ratón** | Fija ventanas, cambia su opacidad, el volumen, el brillo o navega con los botones laterales. Sin software del fabricante. |
| ☀️ | **Brillo universal** | Cadena DDC/CI → WMI → gamma de software. Funciona en portátiles, monitores externos y equipos sin control de brillo por hardware. |
| 📸 | **Captura y grabación** | `Alt+C` guarda un JPG del monitor; `Alt+R` graba MP4 con audio del sistema. Cronómetro flotante y carpeta configurable. |
| 🕘 | **Archivos recientes** | Mantén el botón central del ratón y aparece una ventana con tus archivos recientes, agrupados por tipo y con acceso a su ubicación. |
| 🎨 | **Dos almas visuales** | **Vice**: noche violeta, neón magenta y atardecer. **Windows 11**: claro u oscuro, integrado con el sistema. |
| ⚙️ | **Ajustes unificados** | Un único diálogo con cinco secciones: Multitarea, Programas ignorados, Gestos, Captura y Archivos recientes. |
| 🔒 | **Local y portable** | Sin instalador, sin registro de servicios, sin telemetría. Todo se guarda en `%APPDATA%` y junto al ejecutable. |

## Gestos (valores por defecto)

| Gesto | Acción |
|---|---|
| **Botón medio sobre la barra de título** | Fija / suelta la ventana (siempre visible). |
| **Rueda sobre la barra de título** | Ajusta la opacidad de la ventana. |
| **Botón medio + rueda** | Ajusta el brillo (OSD con el porcentaje). |
| **Botón izquierdo + rueda** | Ajusta el volumen del sistema. |
| **Botones laterales del ratón** | Scroll horizontal o navegación atrás/adelante. |
| **Mantener botón medio** | Abre **Archivos recientes**. |
| **Alt+C / Alt+R** | Captura JPG / inicia o detiene la grabación. |
| **Alt+Shift+T / Alt+Shift+S** | Activa o desactiva el carrusel / abre los ajustes. |

Todos los gestos y atajos se pueden desactivar desde **Configuración → Gestos** y **Configuración → Captura y grabación**.

## Empezar en 30 segundos

1. Descarga el último `Unified-v1.0.0-win64.zip` desde [**Releases**](https://github.com/moltenisoy/unified/releases).
2. Descomprímelo en una carpeta con permisos de escritura (por ejemplo `C:\Tools\Unified`).
3. Ejecuta **`Unified.exe`**. Aparecerá el icono en la bandeja del sistema.
4. Clic derecho en el icono → **Configuración...** y ajusta lo que quieras.

> **Consejo:** deja `RECIENTES.txt` junto al ejecutable; es la configuración del módulo de archivos recientes.

## Configuración

| Archivo | Contenido |
|---|---|
| `%APPDATA%\Stage\config.ini` | Ajustes del carrusel, miniaturas, vista inmersiva, atajos y estilo visual. |
| `%APPDATA%\OLINGUAN.ini` | Interruptores de los gestos del ratón. |
| `%APPDATA%\CapturaAltC\CapturaAltC.cfg` | Captura y grabación: atajos, FPS, calidad, audio, carpetas y límite de tamaño. |
| `RECIENTES.txt` (junto al EXE) | Archivos recientes: máximo, refresco, atajo y duración del hold. |

Puedes editar los archivos a mano; la interfaz los lee al abrir y los reescribe de forma atómica al guardar. Detalles en [**docs/CONFIGURACION.md**](docs/CONFIGURACION.md).

## Compilar desde el código

Requisitos: **Visual Studio 2022** (Build Tools basta) con la carga de trabajo *Desarrollo para el escritorio con C++*, Windows 10/11 SDK y **CMake 3.20+**.

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
```

El binario queda en `build\Release\Unified.exe`. También puedes usar los presets:

```powershell
cmake --preset vs2022
cmake --build --preset vs2022-release
```

Más detalle (Ninja, solución de problemas, firma) en [**docs/COMPILAR.md**](docs/COMPILAR.md).

## Cómo está hecho

- **C++17 y Win32 puro**: sin Qt, sin Electron, sin frameworks de UI.
- **Direct3D 11 + Direct2D + DirectComposition** para las miniaturas y la vista inmersiva.
- **Windows Graphics Capture** para capturar ventanas en vivo.
- **Media Foundation + WASAPI** para grabar vídeo H.264 y audio del sistema.
- **Un único proceso**: daemon, motor de gestos, captura, recientes y configurador comparten `Unified.exe`.

La arquitectura completa, el modelo de hilos y el flujo de mensajes están en [**docs/ARQUITECTURA.md**](docs/ARQUITECTURA.md).

<details>
<summary><b>Estructura del repositorio</b></summary>

```text
unified/
├── src/
│   ├── main.cpp            # punto de entrada (daemon / configuración)
│   ├── common/             # configuración, IPC, tema, utilidades Win32
│   ├── daemon/             # bandeja, miniaturas, Alt+Tab, zonas, hotkeys
│   ├── configurator/       # diálogo de ajustes owner-draw
│   ├── gestures/           # motor de gestos y brillo
│   ├── capture/            # captura de pantalla y grabación
│   └── recent/             # ventana de archivos recientes
├── resources/              # icono, manifiesto y versión
├── docs/                   # documentación
└── CMakeLists.txt
```

</details>

## Documentación

| Documento | Para qué |
|---|---|
| [Arquitectura](docs/ARQUITECTURA.md) | Módulos, hilos, hooks, IPC y renderizado. |
| [Compilar](docs/COMPILAR.md) | Toolchain, presets y problemas frecuentes. |
| [Configuración](docs/CONFIGURACION.md) | Todos los archivos y claves. |
| [Brillo](docs/BRILLO.md) | Cómo se elige DDC/CI, WMI o gamma y qué esperar en cada equipo. |
| [Solución de problemas](docs/SOLUCION-DE-PROBLEMAS.md) | Síntomas típicos y qué hacer. |

## Estado

La versión **1.0.0** es la primera edición lista para distribución. El proyecto
se compila sin advertencias con MSVC 2022 en x64 y se ha validado en Windows 11;
el objetivo de compatibilidad es Windows 10 1809 o posterior.

¿Encuentras un fallo o quieres proponer algo? Abre un [issue](https://github.com/moltenisoy/unified/issues). Las contribuciones son bienvenidas; lee [CONTRIBUTING.md](CONTRIBUTING.md).

## Licencia

[MIT](LICENSE) © 2026 [moltenisoy](https://github.com/moltenisoy).

---

<p align="center"><sub><b>Unified</b> — porque tu escritorio no debería tener que elegir entre productividad y estilo.</sub></p>
