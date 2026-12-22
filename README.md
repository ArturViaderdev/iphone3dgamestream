# Juegos 3D: tus juegos de PC en 3D real, en unas gafas AR, por Wi-Fi

**Español** · [English](#english)

Juega a los juegos de tu PC con Linux en **3D estereoscópico real** en unas gafas AR (Rokid Air) conectadas al iPhone por
USB-C. El PC dibuja, el iPhone recibe la imagen por Wi-Fi y la saca a las gafas a **3840x1080: 1920x1080 completos para
cada ojo, a 60 fps**.

No es una imagen 2D con relieve inventado: cada ojo es un renderizado completo del juego con su propia cámara, gracias a la
capa Vulkan [Stereo3DSBSLinux](https://github.com/ArturViaderdev/Stereo3DSBSLinux).

```
PC con Linux                                                          iPhone
juego ─> capa stereo3d ─┬─> 3840x1080 ─> NVENC HEVC ─────────> Wi-Fi ─> VideoToolbox ─> Metal ─> USB-C ─> gafas
 (gamescope, pantalla   │   sonido ──────────────────────────> Wi-Fi ─> gafas
  virtual)              │   mando virtual <─────────────────── Wi-Fi <─ mando Bluetooth (opcional)
                        └─> gamestreamer: grabación o directo a la vez, con su propia calidad
```

- Juegos de Windows con Proton (DirectX 9 a 12) y juegos nativos de Linux, siempre que usen Vulkan.
- Vídeo codificado y descodificado por hardware. La calidad se adapta a la Wi-Fi.
- Profundidad y convergencia ajustables desde el iPhone, y se guardan para cada juego.
- Mando conectado al PC o al iPhone, el que prefieras.

Probado con una RTX 3070 Ti, un iPhone, unas Rokid Air y **Forza Horizon 4** con Proton.

## Qué necesitas

| | |
|---|---|
| PC | Linux y una gráfica **NVIDIA** con su driver oficial (se usa NVENC). Mejor conectado por cable al router |
| iPhone | iOS 17 o posterior y USB-C con salida de vídeo (iPhone 15 en adelante; comprueba que el tuyo la tiene) |
| Gafas | Con modo 3D lado a lado de 3840x1080. Probado con Rokid Air; otras con ese modo deberían valer, pero no se han probado |
| Wi-Fi | 5 GHz o 6 GHz |

## 1. Instalar en el PC

En Debian, Ubuntu y derivadas:
```sh
git clone https://github.com/ArturViaderdev/iphone3dgamestream.git
cd iphone3dgamestream/pc
./install.sh --deps
```
Compila e instala para tu usuario el servidor, la capa 3D (descarga stereo3d solo) y el lanzador `iphone3d-run`. Pide `sudo`
para las dependencias y para poder crear el mando virtual. Al terminar enseña la IP del PC y la línea exacta para Steam.

En otras distribuciones, instala `git`, `g++` (también el de 32 bits), `patch`, `gamescope` y `pactl`, y ejecuta
`./install.sh` sin `--deps`. Para quitarlo todo: `./uninstall.sh`.

## 2. Instalar en el iPhone (sin Mac)

La app ya está compilada: **[`ios/Juegos3D-unsigned.ipa`](ios/Juegos3D-unsigned.ipa)**. No está en la App Store, así que hay que
firmarla con tu Apple ID. Lo hace por ti un programa como [iloader](https://github.com/nab138/iloader) o
[Impactor](https://github.com/claration/Impactor), los dos para Linux, Windows y macOS.

1. **Descarga la `.ipa`** (en GitHub, ábrela y pulsa *Download raw file*) e instala uno de esos programas. En Linux hace falta
   `usbmuxd`; en Windows, iTunes.
2. **Conecta el iPhone al ordenador por USB**, desbloquéalo y toca **Confiar**.
3. **Inicia sesión en el programa con tu Apple ID** y escribe el código de verificación. Si quieres más tranquilidad, usa una
   cuenta secundaria: son programas no oficiales.
4. **Elige la `.ipa`** (en iloader, *Import IPA*) e instálala.
5. **Activa el modo de desarrollador** en el iPhone: *Ajustes > Privacidad y seguridad > Modo de desarrollador*. Se reinicia y
   pide confirmarlo. La opción sólo aparece después de instalar la app.
6. **Confía en tu cuenta:** *Ajustes > General > VPN y gestión de dispositivos >* tu Apple ID *> Confiar*. Si no, al abrir la app
   sale «Desarrollador no fiable».
7. **Abre Juegos 3D** y acepta el permiso de **red local**. Sin él no puede encontrar el PC.

Con una cuenta gratuita de Apple la firma dura **7 días**: después hay que repetir el paso 4, sin borrar la app.

**Si el inicio de sesión da error 503 o -29004**, no es tu contraseña: Apple bloquea a ratos a estos programas. Actualiza el
programa a la última versión, en iloader pulsa *Reset Anisette State* en los ajustes, ciérralo, ábrelo y prueba una sola vez.
Si sigue fallando, cambia ahí el servidor Anisette o espera un rato.

## 3. Jugar

1. En Steam, *Propiedades > General > Opciones de lanzamiento* del juego:
   ```
   /home/TU_USUARIO/.local/bin/iphone3d-run %command%
   ```
   Abre solo una pantalla virtual de 3840x1080 a 120 Hz con gamescope: no añadas gamescope tú. Fuera de Steam:
   `~/.local/bin/iphone3d-run ./juego`.
2. En el juego: **1920x1080**, antialiasing **FXAA, SMAA o ninguno (nunca TAA, DLSS ni FSR)**, y sin desenfoque de movimiento, vsync
   ni límite de fps.
3. Conecta las gafas al iPhone, ponlas en modo 3D y abre **Juegos 3D**.
4. Toca tu PC. Da igual el orden: si no hay juego, espera y aparece solo al abrirlo.

En el monitor del PC verás las dos imágenes lado a lado; es normal. No dejes que se apague ni que se bloquee la sesión.

**Ajustar el 3D:** empieza con poca profundidad. Sube la convergencia hasta que el coche o el personaje quede cerca del plano de
la pantalla y después sube la profundidad sin forzar la vista. **Guardar** lo recuerda para ese juego.

**Mando:** cerca del PC sirve el que esté conectado a él. Si estás lejos, conéctalo al iPhone por Bluetooth y el PC lo verá como un
mando de Xbox 360 (sin vibración). Algunos juegos sólo buscan mandos al arrancar: elige cuál vas a usar antes de abrirlos.

**Bordes:** los juegos no dibujan lo que queda fuera de su cámara, y con mucha profundidad cada ojo mira un poco más allá. Esa
franja vacía se recorta sola. El botón **Bordes** lo quita y lo pone.

**Pantalla del iPhone:** no la bloquees, porque iOS cortaría las gafas. **Apagar móvil** la deja negra.

## Grabar o emitir a la vez

Con [gamestreamer](https://github.com/ArturViaderdev/gamestreamer) instalado, pulsa **Empezar directo / grabación** en la app, o
Ctrl+Mayús+B en el PC. Es otra codificación, con la calidad y los destinos de su propia configuración, y no toca la imagen del
iPhone. El vídeo sale en 3D lado a lado.

Los dos vídeos comparten el chip NVENC. Si pierdes fotogramas al grabar, pon `preset = p2` en `~/.config/iphone3d/iphone3d.conf`.

## Menos latencia, menos tirones

La app enseña los fps, los Mb/s, la latencia y los tirones de los últimos 10 segundos, y dice si vienen del PC o de la Wi-Fi.

| Qué | Por qué |
|---|---|
| PC por cable | Si los dos van por Wi-Fi, cada fotograma ocupa el aire dos veces |
| iPhone en 5 o 6 GHz, cerca del router | La de 2,4 GHz no da para esto |
| AirDrop desactivado | iOS interrumpe la Wi-Fi a ratos para buscar otros aparatos |
| Movimiento fluido (activado) | Enseña todos los fotogramas en orden y espera sólo lo que pide tu Wi-Fi |
| Calidad | Automática son 60 Mb/s. Puedes subir hasta 150; si la Wi-Fi se atasca, baja sola y luego se recupera |

Tiempos en el PC: `journalctl --user -fu iphone3dstreamd`

## Límites

- Sólo NVIDIA. No funcionan los juegos OpenGL ni los que llevan antitrampas.
- No todos los juegos se ven bien en 3D: mira la
  [lista de compatibilidad de stereo3d](https://github.com/ArturViaderdev/Stereo3DSBSLinux/blob/main/COMPATIBILITY.md).
- Está pensado para la red de casa: sólo admite equipos de redes privadas y la imagen va sin cifrar. No abras el puerto en el router.
- `IPHONE3D_OCULTO=1` delante de la orden abre gamescope sin ventana en el PC (gamescope 3.14+, jugando con mando). Sin probar.

## Si algo falla

| Síntoma | Qué mirar |
|---|---|
| No aparece el PC | `~/.local/bin/iphone3dstreamd status`; permiso de red local en el iPhone; cortafuegos (48900 TCP y UDP); VPN; añadirlo por IP |
| «Esperando un juego» | `~/.config/stereo3d/logs/<Juego>.log` tiene que decir `iPhone stream: connected`. Si no existe, no se lanzó con `iphone3d-run` |
| Las gafas salen a 1920x1080 | No están en modo 3D |
| 30 fps | Falta gamescope, o el juego tiene vsync o un límite de fps |
| El juego no ve el mando del iPhone | Cierra la sesión del PC y vuelve a entrar tras instalar; conéctalo antes de abrir el juego |

## Código

- `pc/src/` servidor (C++): `daemon.cpp`, `encoder.h` (CUDA y NVENC), `rate.h` (tasa adaptable), `gamepad.h` (mando virtual)
- `pc/capa/iphone3d.patch` cambios sobre stereo3d. `pc/build.sh` descarga la versión para la que está hecho
- `ios/Juegos3D/Core/` red, sonido, ritmo de fotogramas y descodificador (C++) · el resto, la app (Swift y Metal)
- `netproto.h` está repetido en `pc/src/` y `ios/Juegos3D/Core/`: deben ser idénticos
- `ios/pruebas/probar.sh` prueba en Linux lo que no depende del iPhone
- `ios/compilar_en_mac.sh` compila la app en un Mac con Xcode. Sólo hace falta si cambias el código

Rokid, Apple, NVIDIA y Forza son marcas de sus dueños. Este proyecto no tiene relación con ellos.

---

<a id="english"></a>

# Juegos 3D: your PC games in real 3D, on AR glasses, over Wi-Fi

[Español](#juegos-3d-tus-juegos-de-pc-en-3d-real-en-unas-gafas-ar-por-wi-fi) · **English**

Play the games on your Linux PC in **real stereoscopic 3D** on AR glasses (Rokid Air) plugged into an iPhone over USB-C. The PC
renders, the iPhone receives the picture over Wi-Fi and sends it to the glasses at **3840x1080: a full 1920x1080 per eye at
60 fps**.

This is not a 2D image with made-up depth: each eye is a full render of the game with its own camera, thanks to the
[Stereo3DSBSLinux](https://github.com/ArturViaderdev/Stereo3DSBSLinux) Vulkan layer.

- Windows games on Proton (DirectX 9 to 12) and native Linux games, as long as they use Vulkan.
- Hardware encoding and decoding. Quality adapts to your Wi-Fi.
- Depth and convergence can be set from the iPhone and are saved per game.
- Use a gamepad connected to the PC or to the iPhone.

Tested with an RTX 3070 Ti, an iPhone, Rokid Air glasses and **Forza Horizon 4** on Proton. The app is in Spanish; button names
are given below as they appear.

## What you need

- **PC:** Linux and an **NVIDIA** card with the official driver (it uses NVENC). Preferably wired to the router.
- **iPhone:** iOS 17 or later and USB-C with video output (iPhone 15 onwards; check that yours has it).
- **Glasses:** a 3840x1080 side-by-side 3D mode. Tested with Rokid Air; others with that mode should work but are untested.
- **Wi-Fi:** 5 GHz or 6 GHz.

## 1. Install on the PC

On Debian, Ubuntu and derivatives:
```sh
git clone https://github.com/ArturViaderdev/iphone3dgamestream.git
cd iphone3dgamestream/pc
./install.sh --deps
```
It builds and installs, for your user, the server, the 3D layer (it downloads stereo3d by itself) and the `iphone3d-run` launcher.
It asks for `sudo` for the dependencies and for permission to create the virtual gamepad.

On other distributions install `git`, `g++` (32-bit too), `patch`, `gamescope` and `pactl`, then run `./install.sh` without
`--deps`. To remove everything: `./uninstall.sh`.

## 2. Install on the iPhone (no Mac needed)

The app is already built: **[`ios/Juegos3D-unsigned.ipa`](ios/Juegos3D-unsigned.ipa)**. It is not on the App Store, so it has to be
signed with your Apple ID. [iloader](https://github.com/nab138/iloader) or [Impactor](https://github.com/claration/Impactor) do it
for you, on Linux, Windows and macOS.

1. **Download the `.ipa`** (open it on GitHub and press *Download raw file*) and install one of those programs. Linux needs
   `usbmuxd`; Windows needs iTunes.
2. **Connect the iPhone by USB**, unlock it and tap **Trust**.
3. **Sign in with your Apple ID** in the program and enter the verification code. These are unofficial tools: use a secondary
   account if you prefer.
4. **Choose the `.ipa`** (*Import IPA* in iloader) and install it.
5. **Turn on Developer Mode** on the iPhone: *Settings > Privacy & Security > Developer Mode*. It restarts and asks you to confirm.
   The option only appears once the app is installed.
6. **Trust your account:** *Settings > General > VPN & Device Management >* your Apple ID *> Trust*.
7. **Open Juegos 3D** and allow **local network** access. Without it the app cannot find the PC.

With a free Apple account the signature lasts **7 days**; then repeat step 4 without deleting the app.

**If signing in fails with error 503 or -29004**, it is not your password: Apple blocks these tools from time to time. Update the
tool, use *Reset Anisette State* in iloader's settings, close it, open it and try once. If it still fails, change the Anisette
server there or wait a while.

## 3. Play

1. In Steam, *Properties > General > Launch options* of the game:
   ```
   /home/YOUR_USER/.local/bin/iphone3d-run %command%
   ```
   It opens a virtual 3840x1080 display at 120 Hz with gamescope: do not add gamescope yourself. Outside Steam:
   `~/.local/bin/iphone3d-run ./game`.
2. In the game: **1920x1080**, **FXAA, SMAA or no anti-aliasing (never TAA, DLSS or FSR)**, and no motion blur, vsync or fps limit.
3. Plug the glasses into the iPhone, switch them to 3D mode and open **Juegos 3D**.
4. Tap your PC. The order does not matter: the picture appears when the game starts.

The PC monitor shows both images side by side; that is expected. Do not let it turn off or lock.

**In the app:** *Profundidad* is depth, *Convergencia* is convergence, *Guardar* saves them for that game, *Bordes* crops the strips the
game leaves empty at the sides, *Mando* chooses the gamepad and *Apagar móvil* blacks out the phone screen. Do not lock the
iPhone: iOS would cut the glasses off.

## Record or stream at the same time

With [gamestreamer](https://github.com/ArturViaderdev/gamestreamer) installed, tap **Empezar directo / grabación** in the app or press
Ctrl+Shift+B on the PC. It is a separate encode with its own quality and destinations, in side-by-side 3D, and does not affect the
picture on the iPhone.

## Limits and troubleshooting

- NVIDIA only. No OpenGL games and no games with anti-cheat. See the
  [stereo3d compatibility list](https://github.com/ArturViaderdev/Stereo3DSBSLinux/blob/main/COMPATIBILITY.md).
- Made for your home network: it only accepts private addresses and the picture is not encrypted. Do not open the port on your router.
- **The PC does not show up:** run `~/.local/bin/iphone3dstreamd status`; check local network permission, the firewall (48900 TCP and
  UDP) and any VPN; or add it by IP.
- **30 fps:** gamescope is missing, or the game has vsync or an fps limit on.
- **Stutter:** the app counts hitches in the last 10 seconds and says whether they come from the PC or the Wi-Fi. Wire the PC, use
  5/6 GHz and turn AirDrop off.
- Server log: `journalctl --user -fu iphone3dstreamd`. Game log: `~/.config/stereo3d/logs/<Game>.log`.

Rokid, Apple, NVIDIA and Forza are trademarks of their owners. This project is not affiliated with them.
