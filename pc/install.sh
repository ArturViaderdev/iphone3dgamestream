#!/bin/sh
# Compila e instala en el PC, para tu usuario: el servidor, la capa 3D para el iPhone y el lanzador.
# No toca lo instalado de stereo3d, gamestream ni kodistream.
#   ./install.sh --deps   -> instala antes las dependencias (Debian/Ubuntu); no instala nada de NVIDIA
#   ./install.sh
set -e
cd "$(dirname "$0")"
[ "$(id -u)" = 0 ] && { echo "Ejecútalo como tu usuario, sin sudo (lo pedirá él)"; exit 1; }
if [ "$1" = "--deps" ]; then
    sudo apt-get install -y git g++ g++-multilib patch libpulse0 pulseaudio-utils
    command -v gamescope >/dev/null || sudo apt-get install -y gamescope ||
        echo "AVISO: tu distribución no trae gamescope: instálalo aparte (muchos juegos se quedan a 30 fps por ojo sin él)"
fi
sh ./build.sh

BIN="$HOME/.local/bin"
CFG="${XDG_CONFIG_HOME:-$HOME/.config}"
S=build/stereo3d            # la copia que ha preparado build.sh
L=build/stereo3d/build

capa() {   # $1 = carpeta de datos, $2 = carpeta de la biblioteca
    mkdir -p "$1/vulkan/implicit_layer.d" "$2"
    for b in "" 32; do
        [ -f "$L/libstereo3d_layer$b.so" ] || continue
        cp "$L/libstereo3d_layer$b.so" "$2/libiphone3d_layer$b.so.new"
        mv -f "$2/libiphone3d_layer$b.so.new" "$2/libiphone3d_layer$b.so"   # vale aunque haya un juego abierto
        sed "s#@LIB@#$2/libiphone3d_layer$b.so#; s#@NAME@#VK_LAYER_IPHONE3D_stereo${b:+_$b}#" capa/layer.json.in \
            > "$1/vulkan/implicit_layer.d/iphone3d$b.json"
        echo "  capa -> $1/vulkan/implicit_layer.d/iphone3d$b.json"
    done
}
capa "${XDG_DATA_HOME:-$HOME/.local/share}" "$HOME/.local/lib/iphone3d"
FP="$HOME/.var/app/com.valvesoftware.Steam"
[ -d "$FP" ] && capa "$FP/data" "$FP/data/iphone3d-lib"

mkdir -p "$BIN" "$CFG/iphone3d" "$CFG/stereo3d/defaults" "$CFG/systemd/user"
cp build/iphone3dstreamd "$BIN/iphone3dstreamd.new" && mv -f "$BIN/iphone3dstreamd.new" "$BIN/iphone3dstreamd"
cp scripts/iphone3d-run "$BIN/" && chmod +x "$BIN/iphone3d-run"
[ -f "$CFG/iphone3d/iphone3d.conf" ] || cp iphone3d.conf.example "$CFG/iphone3d/iphone3d.conf"
# Ajustes de stereo3d: se usan los tuyos; si nunca lo has instalado, los de serie
[ -f "$CFG/stereo3d/default.conf" ] || cp "$S/default.conf.example" "$CFG/stereo3d/default.conf"
for p in "$S"/profiles/*.conf; do
    [ -f "$p" ] && [ ! -f "$CFG/stereo3d/defaults/$(basename "$p")" ] && cp "$p" "$CFG/stereo3d/defaults/"
done

# Permiso para crear el mando virtual (el mando conectado al iPhone)
if [ ! -w /dev/uinput ]; then
    echo "Permiso para el mando virtual (/dev/uinput): hace falta sudo una vez"
    if echo 'KERNEL=="uinput", SUBSYSTEM=="misc", TAG+="uaccess", OPTIONS+="static_node=uinput"' |
            sudo tee /etc/udev/rules.d/60-iphone3d-uinput.rules >/dev/null &&
        echo uinput | sudo tee /etc/modules-load.d/iphone3d-uinput.conf >/dev/null; then
        sudo modprobe uinput || true
        sudo udevadm control --reload || true
        sudo udevadm trigger --name-match=uinput || true
        sleep 1
        [ -w /dev/uinput ] || echo "AVISO: cierra la sesión y vuelve a entrar para poder usar el mando del iPhone"
    else
        echo "AVISO: sin ese permiso no funcionará el mando conectado al iPhone (el resto sí)"
    fi
fi

sed "s#@BIN@#$BIN#" scripts/iphone3dstreamd.service.in > "$CFG/systemd/user/iphone3dstreamd.service"
systemctl --user daemon-reload
systemctl --user enable iphone3dstreamd.service
systemctl --user restart iphone3dstreamd.service
sleep 1
echo
"$BIN/iphone3dstreamd" status || { echo "iphone3dstreamd no ha arrancado:"; journalctl --user -u iphone3dstreamd -n 10 --no-pager; exit 1; }
if command -v ufw >/dev/null 2>&1 && sudo ufw status 2>/dev/null | grep -q "Status: active"; then
    echo "Tienes ufw activo. Abre el puerto para la red de casa:"
    echo "  sudo ufw allow from 192.168.1.0/24 to any port 48900"
fi
echo
echo "Listo. IP de este PC: $(hostname -I | awk '{print $1}')"
echo "Steam -> Opciones de lanzamiento:   $BIN/iphone3d-run %command%"
