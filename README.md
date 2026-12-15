<div align="center">

<br />

<img src="docs/assets/logo.png" width="96" height="96" alt="NexoDesk" />

# NexoDesk

**El escritorio remoto más rápido. Host nativo de 0.5 MB (macOS · Windows · Omarchy), latencia ultrabaja, fluidez total a 120 FPS sobre Tailscale y LAN.**

<br />

<img src="docs/assets/social-preview.jpg" width="900" alt="NexoDesk — Escritorio Remoto Ultrarrápido · 120 FPS P2P" />

<br /><br />

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/assets/hero-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="docs/assets/hero-light.svg" />
  <img src="docs/assets/hero-dark.svg" width="900" alt="NexoDesk: host nativo de menos de 0.5 MB para macOS, Windows y Omarchy transmitiendo HEVC por hardware a 120fps vía WebRTC P2P" />
</picture>

</div>

<br />

> Todo navegador moderno ya decodifica video HEVC por hardware sobre WebRTC. Tus dispositivos ya comparten un túnel cifrado WireGuard. Sin embargo, el software tradicional de escritorio remoto sigue exigiendo clientes Electron de más de 100 MB, cuentas en la nube y servidores relé de terceros.
>
> **NexoDesk es el host nativo de 0.5 MB que faltaba.** Instálalo en macOS, Windows u Omarchy (Arch Linux · Hyprland), abre el enlace o escanea el código QR desde cualquier computadora, iPad o teléfono, y controla tu pantalla al instante — hasta **120 FPS**, de punto a punto (P2P).

<br />

## Rendimiento en el Mundo Real

<div align="center">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/assets/bench-apps-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="docs/assets/bench-apps-light.svg" />
  <img src="docs/assets/bench-apps-dark.svg" width="900" alt="Benchmark NexoDesk (240 ms RTT)" />
</picture>
</div>

<br />

## Inicio Rápido

1. **Instala el host** en el equipo que deseas controlar:
   - **macOS (Apple Silicon, macOS 13.0+):** Compila o arrastra `NexoDesk.app` a `/Applications` y otorga permisos de **Grabación de pantalla** y **Accesibilidad**.
   - **Windows (10 / 11 x64):** Compila con `windows/build.ps1` o ejecuta el instalador de archivo único (`windows/README.md`).
   - **Omarchy (Arch Linux · Hyprland x86_64):** Instala el paquete `.pkg.tar.zst` y habilita el servicio de usuario con `systemctl --user enable --now nexodesk-host.service`.
2. **Habilita certificados HTTPS** en tu consola de Tailscale — o cambia NexoDesk al modo **LAN / VPN** para redes locales, Headscale, NetBird, ZeroTier o WireGuard propio.
3. **Conéctate** abriendo `https://<tu-equipo>.ts.net:7443` en cualquier navegador o escaneando el código QR en NexoDesk — **no requiere instalar ninguna app cliente**.

> **Firewalls y ACLs restrictivas:** La interfaz web utiliza `tcp:7443`, mientras que el flujo WebRTC multimedia utiliza UDP efímero P2P (`udp:*`). Permite ambos del cliente hacia el host para que ICE conecte de forma directa.

<br />

## Comparativa

| Característica | **NexoDesk** | TeamViewer / AnyDesk | RustDesk | Parsec | Moonlight + Sunshine |
| :--- | :---: | :---: | :---: | :---: | :---: |
| **Visor en navegador (sin instalar app)** | **Sí (cualquier navegador)** | Web (cuenta / nube) | Web (Pro) | No | No |
| **Tamaño del paquete host** | **~0.5 MB** | ~100–200 MB+ | ~20–40 MB | ~25–70 MB | ~40–100+ MB |
| **Sin nube del proveedor ni muros de pago** | **Sí** (AGPL-3.0, Tailscale / LAN) | No (de pago / avisos) | Self-host o relé | Cuenta / Warp | **Sí** (LAN / VPN) |
| **HEVC por hardware hasta 120 FPS** | **Sí** | No | Parcial | **Sí** | **Sí** |
| **Pantalla virtual + Ajustar a pantalla** | **Sí** (nativo / 1 clic) | Limitado / de pago | Manual | De pago | Manual |
| **Desbloqueo remoto (Bloqueo / UAC)** | **Sí** (servicio nativo) | **Sí** | **Sí** | Limitado | **Sí** |

<br />

## Arquitectura Interna

<div align="center">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/assets/arch-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="docs/assets/arch-light.svg" />
  <img src="docs/assets/arch-dark.svg" width="900" alt="Arquitectura P2P sin relés de NexoDesk" />
</picture>
<br /><br />
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/assets/stack-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="docs/assets/stack-light.svg" />
  <img src="docs/assets/stack-dark.svg" width="900" alt="Stack nativo sin frameworks de NexoDesk" />
</picture>
</div>

<br />

- **Motor WebRTC propio en C11 (`NexoRTC`)** — Reemplaza el pesado `libwebrtc` de Google por una pila ligera en C11 ([`tailrtc/`](tailrtc/README.md)) con soporte para HEVC/H.264 por hardware (`VideoToolbox`, NVENC, AMF, QuickSync, VA-API), audio Opus (`AudioToolbox` en macOS y `NexoOpus` en Windows/Linux), control de congestión TWCC/GCC y canales de datos SCTP.
- **Hosts nativos sin frameworks** — Escritos directamente sobre las APIs del sistema operativo: AppKit y `Network.framework` en macOS, Win32/Direct2D y Winsock2 en Windows, y Wayland Hub UI + PipeWire + Hyprland en C11 para Linux. Sin WebView, sin Electron, sin FFmpeg ni DLLs externas.
- **Interfaz Web Obsidiana & Neón (Español por defecto)** — Visor responsivo con estética oscura de alto contraste, selector de idioma en vivo (`Español`, `English`, `Português`, `Français`, `Deutsch`, `日本語`, `한국어`, `简体中文`, `繁體中文`), HUD de telemetría en tiempo real, controles táctiles avanzados y transferencia de archivos por arrastrar y soltar.

### Benchmark: `NexoRTC` vs. Google `libwebrtc`

<div align="center">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/assets/bench-tailrtc-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="docs/assets/bench-tailrtc-light.svg" />
  <img src="docs/assets/bench-tailrtc-dark.svg" width="900" alt="Benchmark NexoRTC vs Google libwebrtc" />
</picture>
</div>

<br />

## Compilación y Pruebas

```bash
# Pruebas unitarias de la interfaz web y lógica del visor (Node.js 22+)
node --test tests/*.test.mjs

# Minificación de producción para web/
python scripts/minify-web.py web/
```

Para compilar los hosts nativos:
- **Windows:** `powershell -ExecutionPolicy Bypass -File windows/build.ps1` (requiere CMake 3.24+ y Visual Studio / MSVC C++20).
- **macOS:** Consulta [`macos/`](macos/) (Swift + Xcode / SwiftPM).
- **Linux (Omarchy / Hyprland):** Consulta [`linux/`](linux/).

## Licencia

Distribuido bajo licencia **AGPL-3.0**. Consulta [LICENSE](LICENSE) y [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md).
