# Solución de problemas

## La aplicación no arranca o desaparece sola

- Comprueba que ya no hay una instancia viva: abre el Administrador de tareas
  y busca `Unified.exe`.
- Si el icono de bandeja está oculto, ábrelo desde la flecha de la bandeja.
- Ejecuta `Unified.exe --config` para abrir solo el configurador; si abre, el
  problema está en el daemon.
- En Windows 10 anterior a 1809 la captura WGC no está disponible; actualiza.

## No aparece el icono en la bandeja

- Revisa **Configuración → Multitarea → Mostrar icono en la bandeja**.
- Windows puede ocultarlo: arrastra el icono a la barra visible.
- Si el daemon se cerró, vuelve a abrirlo.

## Los gestos del ratón no hacen nada

1. **Configuración → Gestos**: comprueba que el interruptor correspondiente
   está activo.
2. Si usas un ratón con software propio (Logitech, Razer, X-Mouse), su
   software puede interceptar la rueda. Prueba `AllowInjectedWheel=1` (por
   defecto) o desactiva los gestos del fabricante.
3. El hook de bajo nivel puede haber sido retirado por Windows si otro software
   lo bloqueó >300 ms. Reinicia Unified.
4. En pantallas táctiles o trackpads, el botón medio puede no existir.

## El brillo no cambia

Sigue la guía completa en [BRILLO.md](BRILLO.md). Resumen:

- Activa **DDC/CI** en el menú del monitor.
- Prueba un cable directo, sin KVM ni adaptadores.
- En HDR, usa DDC/WMI; la gamma no tiene efecto.
- En RDP no se controla el monitor local.
- El OSD debe mostrar un porcentaje; si dice «Brillo no disponible», ninguna
  pata respondió.

## La opacidad o el volumen se quedan «pegados»

- Mueve la rueda una vez en sentido contrario para reiniciar el gesto.
- Si el botón se soltó mientras el equipo estaba bloqueado, el estado puede
  quedar atascado; el motor lo reinicia al reanudar la sesión. Si persiste,
  reinicia Unified.

## El carrusel no muestra miniaturas

- La captura WGC necesita una GPU con Direct3D 11; Unified cae a WARP si no hay
  GPU, pero el rendimiento será bajo.
- Algunas ventanas protegidas (DRM, UWP con contenido protegido) no se pueden
  capturar: es una restricción del sistema.
- Comprueba que la ventana no está en la lista de **Programas ignorados**.
- Si la miniatura está vacía, configura una **imagen alternativa** en
  **Configuración → Multitarea → Imagen alternativa**.

## Alt+Tab no usa el carrusel

- Actívalo en **Configuración → Multitarea → Alt+Tab**.
- En modo inmersivo, mantener `Win` + `Tab` también funciona.
- Si otro programa captura Alt+Tab (algunos lanzadores), desactívalo.

## La grabación falla o el MP4 no se reproduce

- Las ediciones **Windows N** necesitan el *Media Feature Pack* (H.264/AAC).
- Comprueba la carpeta de grabaciones: debe existir y tener permisos.
- Si se alcanzó el límite de tamaño, la grabación se detiene sola.
- Al cerrar sesión, Unified finaliza el archivo; si el proceso se mata a la
  fuerza, el MP4 puede quedar sin índice.

## La captura sale borrosa o recortada

- Unified activa *Per-Monitor V2* al arrancar. Si usas una versión anterior,
  comprueba la escala de Windows.
- La captura usa la resolución nativa del monitor; en pantallas con escala
  mixta, el monitor seleccionado puede diferir.
- `Alt+C` captura el monitor de la ventana activa.

## Los ajustes no se guardan

- `RECIENTES.txt` debe estar en una carpeta con permisos de escritura; no
  ejecutes Unified desde `C:\Program Files`.
- `config.ini`, `OLINGUAN.ini` y `CapturaAltC.cfg` viven en `%APPDATA%`; revisa
  que no estén bloqueados por antivirus.
- Si el daemon no está vivo, el configurador guarda igualmente y lo aplica al
  siguiente arranque; muestra un aviso si no pudo notificar.

## El arranque con Windows no funciona

- Actívalo en **Configuración → Multitarea → Iniciar con Windows**.
- La entrada debe ser `Unified` en
  `HKCU\Software\Microsoft\Windows\CurrentVersion\Run` y apuntar a la ruta real
  de `Unified.exe`.
- Si moviste la carpeta, desactiva y vuelve a activar el interruptor.

## La interfaz se ve mezclada (barra Vice + controles claros)

Era un fallo de la 1.0.0 previa a la corrección: el estilo se detectaba antes
de cargar la preferencia. Actualiza a la última versión; el estilo elegido se
aplica completo al abrir.

## El diálogo se ve pequeño en un portátil

La ventana se adapta al área de trabajo reduciendo la escala de maquetación.
En 1366×768 el texto es más pequeño pero cabe entero. Si aun así no cabe,
aumenta la resolución o usa una escala de Windows del 100 %.

## Desinstalar

1. Cierra Unified desde la bandeja.
2. Desactiva **Iniciar con Windows** (o borra la entrada `Unified` del
   Registro).
3. Borra la carpeta del programa.
4. Opcional: borra `%APPDATA%\Stage`, `%APPDATA%\OLINGUAN.ini` y
   `%APPDATA%\CapturaAltC`.

No hay servicios, drivers ni claves de registro más allá de la entrada de
arranque.
