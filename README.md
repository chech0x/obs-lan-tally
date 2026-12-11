# OBS LAN Tally

![OBS LAN Tally: Program en rojo y Preview en verde](docs/images/tally-banner.png)

<img src="docs/images/tally-icon.png" alt="Icono de OBS LAN Tally" width="80">


Tally de solo lectura para operadores de cámaras. OBS entrega las escenas Program y Preview al plugin por su API nativa. El servidor Rust manda una captura inicial y cada cambio por WebSocket al teléfono, sin activar obs-websocket ni usar contraseñas de OBS. Program es rojo; Preview es verde. Si se pierde la conexión, la página quita las dos señales de color y muestra **Sin señal**. Al desactivar Modo estudio, Preview no conserva la última escena.

## Prueba en Windows

Esta prueba local usa Windows x64 y OBS Studio 33.1.0-beta1. Para las descargas, la instalación en macOS Intel, Apple Silicon o Ubuntu y los detalles de compatibilidad, consulta la [guía de compilación y releases](docs/releases.md).

1. Ten OBS Studio 33.1.0-beta1 x64, Rust con toolchain MSVC y Visual Studio Build Tools 2022 con C++ x64.
2. En PowerShell, desde este repositorio: `powershell -ExecutionPolicy RemoteSigned -File .\obs\build-windows.ps1`. La primera compilación puede descargar crates y los headers oficiales de OBS. En instalaciones no estándar, pasa `-ObsRoot 'C:\ruta\obs-studio'`.
3. Ejecuta `powershell -ExecutionPolicy RemoteSigned -File .\obs\try-portable.ps1`. Esta copia usa otra configuración y no modifica tu OBS habitual.
4. En el OBS portátil, abre **Herramientas → OBS Tally LAN → Iniciar Tally**. Activa **Modo estudio** en OBS si quieres mostrar Preview. Escanea el QR desde un teléfono en la misma Wi-Fi. Si .local no responde, pulsa Mostrar QR por IP.
5. Haz una transición y comprueba que cambie Program; cambia Preview sin cortar al aire; desactiva Modo estudio; detén el Tally y verifica que el teléfono marque **Sin señal**.

El servidor permanece en ejecución si escondes el panel. Para detenerlo, abre el panel y pulsa **Detener Tally**, o cierra la instancia de OBS. Cada inicio genera una nueva clave. Comparte solo el QR de la sesión y solo en una red local de confianza. No abras o redirijas el puerto TCP 8773 a internet. El servicio usa HTTP/WS sin cifrado y solo escucha en la IPv4 seleccionada. Si Windows Firewall pregunta, permite únicamente redes privadas. En redes con aislamiento de clientes, el teléfono no podrá acceder al computador.

## Pruebas

`cargo test --locked` prueba eventos por WebSocket real, estado inicial, cierre, segundo proceso bloqueado por puerto, suscripción tras reconexión, validación de clave y origen, rechazo de mensajes de control y ocultación de Preview sin Modo estudio.

Referencias: [OBS Frontend API](https://docs.obsproject.com/reference-frontend-api), [RFC 6762: mDNS](https://www.rfc-editor.org/rfc/rfc6762).

## Miniaturas de escena

Cuando cambia Program o Preview, el teléfono primero actualiza el nombre y la señal. OBS genera en paralelo una sola miniatura JPEG por rol cambiado, hasta 320 px en su lado largo. No es video: la miniatura representa el momento del cambio. Solo conserva la imagen vigente en memoria, descarta capturas atrasadas y borra las imágenes al perder señal o desactivar Studio para Preview. El enlace/QR da acceso a las miniaturas: compártelo solo con operadores autorizados.

El QR abre `.local` por defecto. Si tu red no resuelve mDNS, pulsa **Mostrar QR por IP** o **Copiar enlace IP**. El panel usa la misma paleta del panel de radio.

Prueba nativa de miniaturas con dos escenas sintéticas, instalada en el mismo directorio que OBS, sin tocar el perfil: `powershell -ExecutionPolicy RemoteSigned -File .\obs\check-thumbnails.ps1`. Requiere FFmpeg y Python en PATH. La prueba lógica de pantalla: `node tests/screen.mjs`.

Si 8773 está ocupado y el ocupante se identifica como otra instancia compatible de Tally de tu misma sesión de Windows, el panel ofrece **Sí** (detener solo ese servicio y reutilizar 8773), **No** (mantenerlo y usar otro puerto) y **Cancelar** (no cambiar nada). No se cierra OBS. Si el ocupante no se reconoce, incluida una versión antigua del Tally, solo permite otro puerto o cancelar. El control viaja por una tubería privada local; no existe un endpoint HTTP de apagado. El QR mDNS y el enlace IP muestran el puerto realmente utilizado.

Prueba del control local entre procesos de laboratorio: powershell -ExecutionPolicy RemoteSigned -File .\tests\check-ipc.ps1.

## Licencia y código fuente

El código de OBS LAN Tally se distribuye bajo la [GNU GPL versión 2 solamente](LICENSE), sin la opción de una versión posterior. Los componentes de terceros conservan sus licencias; consulta los [avisos de dependencias](THIRD-PARTY-NOTICES.md) y los [avisos de la biblioteca estándar de Rust](RUST-STDLIB-COPYRIGHT.html).

Cada beta con instaladores incluye un [archivo de código fuente correspondiente](docs/corresponding-source.md) del mismo commit, con las dependencias Cargo bloqueadas disponibles sin red, la biblioteca estándar de Rust y los scripts de compilación e instalación.
