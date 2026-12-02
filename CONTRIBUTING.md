# Contribuir a Unified

Gracias por querer mejorar Unified. Es un proyecto pequeño y nativo: se agradece
especialmente el código claro, las reproducciones de fallos y las pruebas en
hardware distinto.

## Antes de abrir un issue

- Comprueba que usas la última versión de [Releases](https://github.com/moltenisoy/unified/releases).
- Indica **Windows** (10 u 11, build), **GPU**, número y tipo de monitores
  (portátil, externo DDC/CI, HDR), escala de DPI y si es una sesión RDP.
- Para fallos de gestos o brillo, di qué gesto, qué esperabas y qué ocurrió.
- No adjuntes capturas con datos personales sin censurarlos.

## Entorno de desarrollo

- Visual Studio 2022 (Build Tools vale) con *Desarrollo para el escritorio con C++*.
- Windows 10/11 SDK.
- CMake 3.20 o superior.

```powershell
cmake --preset vs2022
cmake --build --preset vs2022-release
```

El ejecutable se copia a la raíz del repositorio como `Unified.exe`.

## Estilo del código

- C++17, Win32 puro. Sin dependencias nuevas sin justificarlo en el PR.
- Comentarios en español, explicando **por qué**, no lo que ya dice el código.
- Sin `printf`/logs en producción: los diagnósticos van por `OutputDebugStringW`
  solo en rutas de error.
- Respeta el formato existente (4 espacios, llaves al estilo Allman en las
  funciones nuevas, nombres en `snake_case` para lo interno y `PascalCase` para
  los tipos).
- Nada de `Sleep` ni llamadas bloqueantes dentro de un hook de bajo nivel.
- Libera siempre handles GDI/COM y comprueba los `HRESULT` que puedan dejar
  estado inconsistente.

## Pull requests

1. Abre un issue o comenta el que vayas a resolver.
2. Crea una rama descriptiva (`fix/brillo-hdr`, `feat/atajo-captura`).
3. Compila en Release x64 **sin advertencias**.
4. Prueba el cambio en Windows 10 y 11 si es posible.
5. Describe el problema, la solución y cómo lo verificaste.

## Seguridad

Unified se ejecuta con los privilegios del usuario, instala hooks de ratón y
lee/escribe archivos de configuración. Si encuentras una vulnerabilidad, no
abras un issue público: escribe a través del perfil de GitHub del autor.
