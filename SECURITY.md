# Seguridad

## Cómo reportar una vulnerabilidad

No abras un issue público. Envía un mensaje privado a través del perfil de
GitHub del autor ([@moltenisoy](https://github.com/moltenisoy)) indicando:

- Versión de Unified y de Windows.
- Descripción del problema y su impacto.
- Pasos para reproducirlo (si es posible, una prueba de concepto mínima).
- Si afecta a la confidencialidad, integridad o disponibilidad.

Intentaremos responder en unos días y coordinar la divulgación.

## Modelo de seguridad

Unified es una aplicación de escritorio local:

- Se ejecuta con los privilegios del usuario que la inicia (`asInvoker`); no
  pide elevación ni instala servicios.
- No abre conexiones de red ni envía telemetría.
- Instala hooks de ratón y teclado de bajo nivel para implementar los gestos y
  Alt+Tab. Los hooks solo observan la entrada del usuario y no capturan
  contenido de otras aplicaciones.
- El canal IPC (`WM_COPYDATA`) acepta comandos únicamente del **mismo
  ejecutable** (se comprueba la ruta del proceso emisor) y los comandos son
  acciones de interfaz, no operaciones privilegiadas.
- Los archivos de configuración se escriben de forma atómica en `%APPDATA%` y
  en la carpeta del ejecutable.

## Alcance

Quedan fuera del alcance los fallos que requieran que un atacante ya tenga
ejecución de código con los mismos privilegios del usuario, o que dependan de
controladores/software de terceros.

## Buenas prácticas para usuarios

- Descarga Unified solo desde [Releases](https://github.com/moltenisoy/unified/releases).
- No ejecutes el binario desde carpetas compartidas o de red.
- Mantén Windows actualizado.
