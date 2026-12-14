# OBS LAN Tally

![OBS LAN Tally: Programa en rojo y Preview en verde](docs/images/tally-banner.png)

## ¿Para qué sirve un tally?

En una producción audiovisual, el **tally** avisa qué señal está al aire y cuál se prepara para la próxima transición. Por ejemplo, si el operador de la cámara 2 ve que su escena está en **Preview**, puede terminar de encuadrar antes del corte. Cuando pasa a **Programa**, sabe que esa escena ya está al aire.

**OBS LAN Tally** lleva esa señal de OBS al navegador de los celulares por la red local. Los operadores ven el nombre y una miniatura de cada escena, sin instalar una app, iniciar sesión ni poder controlar OBS. El plugin no requiere activar obs-websocket.

## 1. Instala el plugin

Ve a [GitHub Releases](https://github.com/chech0x/obs-lan-tally/releases), toma el paquete para tu sistema y comprueba su SHA-256 con el archivo que lo acompaña. **Cierra OBS antes de instalar**. Las versiones de la tabla son las probadas en CI, no requisitos universales.

| Sistema | Paquete | OBS probado |
|---|---|---|
| [Windows x64](#windows-x64) | ZIP | 33.1.0-beta1 x64 |
| [Mac Apple Silicon](#mac-apple-silicon) | PKG ARM64 | 33.1.0-beta1 ARM64 |
| [Mac Intel](#mac-intel) | PKG x86_64 | 33.1.0-beta1 x86_64 |
| [Ubuntu x64](#ubuntu-x64) | TAR.GZ | 30.0.2 en Ubuntu 24.04 |

### Windows x64

1. En el Explorador, pega `%ProgramData%\obs-studio\plugins` en la barra de direcciones. Si la carpeta `plugins` no existe, créala dentro de `obs-studio`.
2. Extrae ahí la carpeta `obs-tally-lan` del ZIP. El paquete ya trae la DLL en `bin\64bit`; no tienes que moverla.
3. Abre OBS y busca **Herramientas → OBS Tally LAN**. Si Windows pide acceso a la red, permite **solo redes privadas**.

### Mac Apple Silicon

En **menú Apple → Acerca de esta Mac**, debe aparecer **Chip Apple**. Abre el PKG **ARM64** e instala el plugin para tu usuario. Usa OBS ARM64 de forma nativa.

### Mac Intel

En **menú Apple → Acerca de esta Mac**, debe aparecer un **procesador Intel**. Abre el PKG **x86_64** e instala el plugin para tu usuario.

En ambos Mac, el paquete instala el plugin en `~/Library/Application Support/obs-studio/plugins/`. El binario tiene firma ad hoc y el instalador no está notarizado. Si macOS lo bloquea, verifica la procedencia y el SHA-256. Usa solo la excepción individual de **Configuración del Sistema → Privacidad y seguridad**, si aparece. No desactives Gatekeeper. Si OBS solicita acceso a la red local, permítelo para el Tally.

### Ubuntu x64

1. Extrae la carpeta `obs-lan-tally` del TAR.GZ en `~/.config/obs-studio/plugins/` (o en la ruta equivalente bajo `XDG_CONFIG_HOME`).
2. Abre OBS. El paquete se probó con OBS y Qt del sistema en Ubuntu 24.04. No se ha validado con Flatpak.

## 2. Configura el Tally en OBS

1. Abre **Herramientas → OBS Tally LAN** y pulsa **Iniciar Tally**.
2. Si quieres mostrar la próxima escena, activa **Modo estudio** en OBS. Sin ese modo, el celular indica que Preview está desactivado.
3. El panel muestra el QR y la dirección local. Puedes cerrar el panel sin apagar el servidor. Para apagarlo, usa **Detener Tally** o cierra OBS.

Si el puerto habitual **8773** está ocupado, sigue las alternativas del panel. En Windows y macOS, si reconoce otra instancia compatible de Tally del mismo usuario, puedes detener solo ese servicio para reutilizar el puerto o dejarlo activo y elegir otro puerto. No se cierra OBS ni se detienen procesos desconocidos. Comparte el QR que corresponda al puerto elegido.

En Windows y macOS, Tally conserva la clave de acceso y el nombre mDNS principal al detener o volver a iniciar OBS. **Renovar clave** invalida los enlaces anteriores y desconecta a sus visitantes sin apagar Tally. Comparte el QR nuevo solo con quienes deban ver las escenas. El primer inicio tras actualizar crea una identidad nueva: las versiones anteriores no guardaban la clave. Un cambio de IP o de puerto alternativo puede cambiar el enlace por IP.

## 3. Escanea el QR desde el celular

1. Conecta el computador y el celular a la **misma red local**. El computador puede estar por cable y el celular por Wi-Fi.
2. Escanea el QR del panel con la cámara del teléfono y abre el enlace en el navegador. El QR usa el dominio `.local` por defecto.
3. Si no abre por nombre, pulsa **Mostrar QR por IP** y vuelve a escanear. Si tampoco funciona, revisa el permiso de red/firewall y evita Wi-Fi de invitados que aísle los equipos entre sí.

El QR contiene la clave de la sesión y da acceso a los nombres y miniaturas. Compártelo solo con los operadores y en una red de confianza. El tráfico no está cifrado: **no expongas el puerto a internet**.

## 4. Monitorea desde el celular

- **PROGRAM, rojo:** escena al aire. Haz una transición en OBS y comprueba que el nombre cambie en el teléfono.
- **PREVIEW, verde:** siguiente escena en Modo estudio. Cambiarla no cambia lo que está al aire.
- **Miniaturas:** son fotos del momento del cambio, no video en vivo. El nombre y el color se actualizan primero.
- **Sin señal:** se apagan los colores y se retiran las miniaturas anteriores. Si Tally se recupera automáticamente mientras la misma sesión de OBS sigue abierta, el teléfono reconecta con **el mismo dominio, puerto y clave**. Si detienes Tally tú o cierras OBS, no se reinicia solo. En Windows y macOS, al volver a iniciarlo puedes seguir usando el enlace principal anterior si conservaste el mismo puerto y la misma clave.

<img src="docs/images/tally-mobile-connected.png" alt="Tally conectado: Cámara 1 al aire en rojo y Cámara 2 en Preview en verde" width="310">
<img src="docs/images/tally-mobile-offline.png" alt="Tally sin señal: las dos tarjetas sin color ni miniaturas" width="310">

*Capturas de la interfaz con escenas de demostración. No muestran una transmisión real.*

## Desarrollo, pruebas y licencia

- [Compilación, pruebas y publicación](docs/releases.md). Para el ensayo portátil de Windows, compila con `obs/build-windows.ps1` y ejecuta `obs/try-portable.ps1`; no usa tu perfil habitual de OBS.
- Pruebas de protocolo: `cargo test --locked`. Pruebas de pantalla: `node tests/screen.mjs`.
- [GNU GPL versión 2 solamente](LICENSE) · [Avisos de dependencias](THIRD-PARTY-NOTICES.md) · [Código fuente correspondiente](docs/corresponding-source.md).
