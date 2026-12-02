#ifndef VENTA_CAPTURA_MODULE_H
#define VENTA_CAPTURA_MODULE_H

// Copia adaptada de venta/shelltest/captura.h para src/gestures (motor en
// proceso de Unified.exe). Cambio: se agrega CapturaModuloRutaConfig() para
// exponer la ruta de CapturaAltC.cfg (definida en la copia de Captura.cpp).

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <string>

// Modulo interno de captura de pantalla y grabacion de video.
// Se activa y desactiva desde el menu del icono de la bandeja de OLINGUAN.

// Estado y opciones actuales del modulo, para el cuadro de ajustes.
struct CapturaAjustes {
    bool activo = false;
    bool grabando = false;
    bool notificarCaptura = true;
    bool notificarGrabacion = true;
    bool mostrarTemporizador = true;
    int posicionTemporizador = 0;
    DWORD fps = 30;
    int calidad = 2;
    bool grabarAudio = true;
    DWORD tamanoMaximoMb = 0;
    std::wstring carpetaCapturas;
    std::wstring carpetaGrabaciones;
    std::wstring atajoCaptura;
    std::wstring atajoGrabacion;
};

void CapturaModuloObtenerAjustes(CapturaAjustes& ajustes);

void CapturaModuloEstablecerNotificarCaptura(bool activo);
void CapturaModuloEstablecerNotificarGrabacion(bool activo);
void CapturaModuloEstablecerMostrarTemporizador(bool mostrar);
void CapturaModuloEstablecerPosicionTemporizador(int posicion);
void CapturaModuloEstablecerFps(DWORD fps);
void CapturaModuloEstablecerCalidad(int calidad);
void CapturaModuloEstablecerGrabarAudio(bool activo);
void CapturaModuloEstablecerTamanoMaximo(DWORD megabytes);

void CapturaModuloCapturar();
void CapturaModuloAlternarGrabacion();
void CapturaModuloElegirCarpetaCapturas(HWND propietario);
void CapturaModuloElegirCarpetaGrabaciones(HWND propietario);
void CapturaModuloCambiarAtajoCaptura(HWND propietario);
void CapturaModuloCambiarAtajoGrabacion(HWND propietario);
void CapturaModuloConfigurarTamanoMaximo(HWND propietario);

// Inicia el modulo en el hilo llamante (debe tener un bucle de mensajes).
// Devuelve false solo si no se pudo iniciar (ventana, GDI+ o configuracion).
// Si el atajo de captura esta ocupado por otro programa, el modulo arranca en
// modo degradado: avisa, sigue activo y la grabacion conserva su propio atajo.
bool CapturaModuloIniciar(HINSTANCE instancia);

// Detiene el modulo: finaliza una grabacion en curso, quita los atajos y
// destruye sus ventanas. Se puede volver a iniciar despues.
void CapturaModuloDetener();

bool CapturaModuloActivo();

// Recarga los ajustes desde CapturaAltC.cfg sin reiniciar el modulo. Si el
// modulo esta activo, da de baja los atajos registrados y los vuelve a
// registrar con los valores leidos (incluido el de grabacion). Devuelve false
// si no se pudo leer el fichero o si no se pudo registrar el atajo de captura.
bool CapturaModuloRecargarAjustes();

// Agrega al menu indicado las opciones del modulo (solo si esta activo).
void CapturaModuloAgregarMenu(HMENU menu);

// Envia al modulo un comando elegido en el menu.
void CapturaModuloComando(UINT comando);

// Anadido en la copia (Unified): ruta del archivo de configuracion del modulo.
std::wstring CapturaModuloRutaConfig();

// Puente con OLINGUAN: muestra una notificacion usando su icono de bandeja.
void OLINGUANNotificar(const wchar_t* titulo, const wchar_t* mensaje, DWORD flags);

namespace venta {

// DPI awareness del proceso (Per-Monitor V2 con respaldo SetProcessDPIAware).
// Debe llamarse UNA sola vez y como PRIMERA accion de wWinMain: antes de
// crear ventanas, inicializar COM o InitCommonControls.
void enable_high_dpi_awareness();

// Id de la ventana usada por el cuadro secuencial para su RegisterHotKey de
// PRUEBA cuando el llamador es la pestaña Archivos recientes del
// configurador (los ids 1 y 2 son los registros definitivos de captura y
// grabación de este módulo sobre su propia ventana).
constexpr UINT kRecientesHotkeyTestId = 3;

// Tanda E · ids de PRUEBA para el MISMO cuadro secuencial de DOS teclas
// cuando el llamador es la pestaña "Captura y grabación" del configurador
// (4: atajo de captura, 5: atajo de grabación; los ids 1 y 2 siguen siendo
// los registros definitivos del módulo y 3 el de Archivos recientes).
constexpr UINT kCapturaHotkeyTestId = 4;
constexpr UINT kCapturaGrabHotkeyTestId = 5;

// Tanda E · items de menú que los botones de acción de la pestaña "Captura
// y grabación" reenvían por IPC (IpcCommand::CapturaToggleActive /
// GrabacionToggle) y TrayApp::on_ipc ejecuta con venta::handle_menu_command:
// los MISMOS caminos que los items retirados del menú de bandeja.
//   kCapturaToggleMenuId   = IDM_CAPTURA_TOGGLE 40004 (GestureEngine.cpp):
//       activar/desactivar el módulo (CapturaModuloIniciar/Detener).
//   kGrabacionToggleMenuId = IDM_REC_TOGGLE 1005 (Captura.cpp):
//       iniciar/detener la grabación (CapturaModuloComando ->
//       ToggleRecording, rango 1001-1100).
constexpr UINT kCapturaToggleMenuId = 40004;
constexpr UINT kGrabacionToggleMenuId = 1005;

// Tanda F · hogar del RevertAll del motor de gestos: el botón "Deshacer
// transparencia y fijado de ventanas" de la pestaña "Venta · Gestos" del
// configurador reenvía IpcCommand::VentaRevertAll y TrayApp::on_ipc ejecuta
// venta::handle_menu_command con este id — el MISMO camino del item de
// bandeja IDM_RESTORE (GestureEngine.cpp) retirado con el menú reducido de
// la Tanda E. RevertAll() se aplica directo (protegido por StateLock) en el
// hilo que recibe el IPC, el hilo principal de TrayApp.
constexpr UINT kVentaRevertAllMenuId = 40001;

// ---------------------------------------------------------------------------
// Núcleo compartido del cuadro secuencial de DOS teclas (plantilla IDD_HOTKEY
// de hotkey.rc): "Presioná la primera tecla: Ctrl, Alt o Shift." ->
// "Ahora presioná la segunda tecla.", con Esc/Cancelar, el RegisterHotKey de
// PRUEBA sobre 'parent' que detecta conflictos y la bomba de mensajes. Es el
// MISMO cuadro para el módulo captura (atajos de captura y grabación) y para
// la pestaña Archivos recientes del configurador; solo cambia el título.
//
// Devuelve true solo si el usuario completó una combinación válida; en ese
// caso deja el modificador y la tecla virtual en *out_modifiers /
// *out_virtual_key y la combinación de PRUEBA queda REGISTRADA sobre parent
// con el id hotkey_test_id (en el flujo de captura ese registro es el
// definitivo; cualquier otro llamador debe desregistrarlo con
// UnregisterHotKey(parent, hotkey_test_id) tras leer el combo). Devuelve
// false si se canceló (Esc/Cancelar) o si no se pudo abrir el cuadro; en
// ese último caso muestra él mismo el aviso y *dialog_shown (si no es
// nullptr) queda en false para que el llamador no informe de otra cosa.
// El bloqueo de reentrada es el mismo de captura: si ya hay un cuadro de
// atajos abierto devuelve false sin abrir otro.
// ---------------------------------------------------------------------------
bool capture_two_key_hotkey(HWND parent, UINT hotkey_test_id,
                            const wchar_t* dialog_title,
                            UINT& out_modifiers, UINT& out_virtual_key,
                            bool* dialog_shown = nullptr);

} // namespace venta

#endif // VENTA_CAPTURA_MODULE_H
