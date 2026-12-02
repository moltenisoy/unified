# Compilar

## Requisitos

| Herramienta | Versión |
|---|---|
| Windows | 10 (1809+) o 11, x64 |
| Visual Studio / Build Tools | 2022 con *Desarrollo para el escritorio con C++* |
| Windows SDK | 10.0.22000 o superior (probado con 10.0.26100) |
| CMake | 3.20 o superior |

No se necesita Qt, vcpkg, MSYS2 ni ninguna dependencia de terceros: todo el
código usa la API de Windows y las librerías del SDK.

## Compilación rápida

### Presets (recomendado)

```powershell
cmake --preset vs2022
cmake --build --preset vs2022-release --parallel
```

El ejecutable queda en `build\Release\Unified.exe` y una copia se coloca en la
raíz del repositorio.

### Manual

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
```

### Ninja (más rápido)

Desde una consola *Developer PowerShell for VS 2022*:

```powershell
cmake -S . -B build/ninja -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/ninja --parallel
```

## Qué genera

| Archivo | Descripción |
|---|---|
| `Unified.exe` | Producto completo: daemon + configurador + módulos. |
| `Unified.pdb` | Símbolos (solo en la carpeta de build). |

El `.rc` embebe el icono, el manifiesto (`comctl32` v6, `asInvoker`) y la
información de versión. El enlazador usa `/MANIFEST:NO` a propósito: el
manifiesto es un recurso propio y no debe duplicarse.

## Compilación en CI

Este repositorio se compila y verifica localmente con los comandos de arriba.
No se incluye un workflow de GitHub Actions: el proyecto no necesita secretos ni
servicios externos. Si haces un fork, puedes añadir el workflow que prefieras.

## Problemas frecuentes

### `InitCommonControlsEx` falla al abrir los ajustes

Falta el manifiesto o se ha compilado con otro `.rc`. Comprueba que
`resources/app.rc` está en las fuentes del target y que el enlace mantiene
`/MANIFEST:NO`.

### `windowsapp.lib` o `runtimeobject.lib` no encontrados

Instala el Windows SDK completo y la carga de trabajo de escritorio C++. Esas
librerías vienen con WinRT/C++.

### `error C2039: 'X' no es miembro de 'winrt'`

El SDK es demasiado antiguo. Actualiza el Windows SDK a 10.0.22000 o superior.

### El enlace falla con `LNK1104: no se puede abrir el archivo '...\Unified.exe'`

El ejecutable está en marcha. Ciérralo desde la bandeja (**Cerrar el
programa**) y vuelve a compilar.

### La interfaz se ve borrosa o diminuta

El ejecutable activa *Per-Monitor V2* al arrancar. Si usas una versión antigua,
comprueba `GetProcessDpiAwareness`; el manifiesto no declara DPI a propósito
para que la llamada en runtime funcione.

### Error al compilar rutas con espacios

No hay problema: CMake cita las rutas. Si usas `cl` a mano, entrecomilla las
rutas de los `-I`.

## Empaquetar una release

```powershell
cmake --preset vs2022
cmake --build --preset vs2022-release --parallel
Compress-Archive -Path Unified.exe, README.md, LICENSE, RECIENTES.txt `
                 -DestinationPath Unified-v1.0.0-win64.zip
```

Contenido mínimo del ZIP:

```text
Unified.exe
README.md
LICENSE
RECIENTES.txt   (opcional; se crea con valores por defecto)
```

No incluyas `Unified.pdb` ni la carpeta `build`.

### Firma de código (opcional)

```powershell
signtool sign /fd SHA256 /tr http://timestamp.digicert.com /td SHA256 `
  /a Unified.exe
```

Sin firma, SmartScreen puede mostrar un aviso la primera vez. El aviso es
inherente a cualquier ejecutable nuevo sin reputación; no afecta al
funcionamiento.

## Verificación manual antes de publicar

- [ ] `Unified.exe` arranca y muestra el icono de bandeja.
- [ ] `Configuración` abre, guarda y persiste tras reiniciar.
- [ ] El carrusel muestra miniaturas y responde a la rueda.
- [ ] `Alt+Tab` y la vista inmersiva funcionan.
- [ ] Brillo con `botón medio + rueda` en un monitor externo y en un portátil.
- [ ] `Alt+C` guarda un JPG; `Alt+R` graba y finaliza un MP4 reproducible.
- [ ] Mantener el botón medio abre Archivos recientes.
- [ ] El arranque con Windows queda registrado en
      `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`.
