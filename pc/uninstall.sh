#!/bin/sh
# Quita lo que instaló install.sh. Conserva tu configuración (~/.config/iphone3d) y todo lo de stereo3d.
systemctl --user disable --now iphone3dstreamd.service 2>/dev/null
rm -f "${XDG_CONFIG_HOME:-$HOME/.config}/systemd/user/iphone3dstreamd.service" "$HOME/.local/bin/iphone3dstreamd" "$HOME/.local/bin/iphone3d-run"
for d in "${XDG_DATA_HOME:-$HOME/.local/share}" "$HOME/.var/app/com.valvesoftware.Steam/data"; do
    rm -f "$d/vulkan/implicit_layer.d/iphone3d.json" "$d/vulkan/implicit_layer.d/iphone3d32.json"
done
rm -f "$HOME/.local/lib/iphone3d/"libiphone3d_layer*.so "$HOME/.var/app/com.valvesoftware.Steam/data/iphone3d-lib/"libiphone3d_layer*.so
if [ -f /etc/udev/rules.d/60-iphone3d-uinput.rules ]; then
    sudo rm -f /etc/udev/rules.d/60-iphone3d-uinput.rules /etc/modules-load.d/iphone3d-uinput.conf
fi
systemctl --user daemon-reload
echo "Desinstalado."
