# Compilación, pruebas y releases de OBS LAN Tally

CI usa runners hospedados y produce cuatro paquetes independientes por versión:

| Sistema probado en CI | Compilación | Paquete |
|---|---|---|
| Windows x64, OBS Studio 33.1.0-beta1 | Windows Server 2022 | ZIP |
| Apple Silicon, OBS Studio 33.1.0-beta1 ARM64 | macOS 26 ARM64 | PKG por usuario |
| Intel, OBS Studio 33.1.0-beta1 x86_64 | macOS 15 Intel | PKG por usuario |
| Ubuntu 24.04 x64, OBS 30.0.2 de Ubuntu | Ubuntu 24.04 x64, Qt 6 de Ubuntu | TAR.GZ por usuario |

Estos son entornos de referencia, no una afirmación de compatibilidad con todos los empaquetados o versiones de OBS. Los teléfonos son clientes web y no instalan el plugin.

## Probar un build

En GitHub abre **Actions → OBS LAN Tally CI and Releases** y la ejecución de tu rama o PR. Tras pasar las pruebas, cada plataforma ofrece un artefacto con su instalador y SHA-256. El archivo exterior de GitHub Actions contiene esos dos archivos. En un release publicado los instaladores ya se descargan directamente, sin ese envoltorio. El [código fuente correspondiente](corresponding-source.md), con dependencias Cargo vendoreadas, es un quinto archivo independiente con su propio SHA-256. Descarga solo el de tu arquitectura y verifica su SHA-256 antes de instalar.

- **Windows:** cierra OBS. Extrae la carpeta `obs-tally-lan` del ZIP dentro de `%ProgramData%\obs-studio\plugins`. Abre OBS y revisa **Herramientas → OBS Tally LAN**.
- **macOS:** cierra OBS y ejecuta el PKG para tu usuario. Elige el PKG Intel o Apple Silicon según el procesador. El módulo tiene firma ad hoc; el instalador no está notarizado. Si macOS lo bloquea, verifica la procedencia y el SHA y usa la excepción individual de **Privacidad y seguridad** si aparece. No desactives Gatekeeper globalmente. Abre OBS y revisa **Herramientas → OBS Tally LAN**.
- **Ubuntu:** cierra el OBS de Ubuntu y extrae la carpeta `obs-lan-tally` dentro de `~/.config/obs-studio/plugins` (o la ruta equivalente de tu `XDG_CONFIG_HOME`). Usa el OBS y Qt compatibles con la referencia de Ubuntu arriba; no se ha validado el Flatpak. Abre **Herramientas → OBS Tally LAN**.

Las pruebas automatizadas incluyen Rust, la pantalla web, verificación nativa y de arquitectura por sistema, y comprobación del conjunto completo de archivos. Haz una validación real antes de usar el Tally en vivo: abre el panel con OBS de escritorio, inicia y detén el servidor, escanea el QR con un teléfono en la misma red, alterna Program/Preview y Modo estudio y comprueba que las miniaturas y el estado respondan. CI no valida el Wi-Fi del recinto, el firewall real, los permisos de macOS ni el equipo del evento.

## Publicar una versión

1. Valida el último build en la rama principal del repositorio. En **Run workflow** se puede ensayar con una versión `vX.Y.Z` o, por ejemplo, `vX.Y.Z-rc.1`. Los builds manuales y de ramas/PR no publican releases.
2. Cuando se apruebe publicar, crea un tag SemVer `vX.Y.Z` (o un prerelease `vX.Y.Z-rc.1`) que apunte a un commit de la rama principal, y sube ese tag. El workflow no crea ni mueve tags.
3. La publicación requiere que los cuatro builds y sus verificaciones pasen. Se crean notas automáticas y un release **borrador**. Solo tras verificar los cuatro instaladores, el código fuente correspondiente y sus cinco checksums cargados con los hashes de GitHub, el workflow lo hace visible. Si la carga falla, queda borrador; revísalo antes de volver a ejecutar y no lo publiques a mano si faltan archivos.

Referencias: [OBS plugin template](https://github.com/obsproject/obs-plugintemplate) y [runners hospedados de GitHub](https://docs.github.com/en/actions/reference/runners/github-hosted-runners).
