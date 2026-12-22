#!/usr/bin/env bash
# Compila Juegos3D en un Mac (o una VM con macOS) por SSH y trae la .ipa sin firmar.
#
# Requisitos en el Mac: Xcode instalado (y abierto una vez para aceptar la licencia),
# y "Inicio de sesión remoto" activado (Ajustes > General > Compartir).
#
# No hace falta para usar la app: Juegos3D-unsigned.ipa ya viene compilada en esta carpeta.
#
# Uso:  MAC_HOST=192.168.1.50 MAC_PORT=22 MAC_USER=usuario ./compilar_en_mac.sh   (pide la contraseña una vez)
# Con una VM de QEMU en red "user", arráncala con  -netdev user,id=net0,hostfwd=tcp::2222-:22  y no
# pongas MAC_HOST ni MAC_PORT: por defecto son 127.0.0.1 y 2222.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
[ -f "$HERE/.mac.local" ] && . "$HERE/.mac.local"      # tus valores (no se sube a git)
MAC_HOST="${MAC_HOST:-127.0.0.1}"
MAC_PORT="${MAC_PORT:-2222}"
MAC_USER="${MAC_USER:-$USER}"
REMOTE_DIR="~/iphone3dgamestream"

SOCK="/tmp/i3d-ssh-$$"
SSH=(ssh -p "$MAC_PORT" -o ControlMaster=auto -o ControlPath="$SOCK" -o ControlPersist=600
     -o StrictHostKeyChecking=accept-new "$MAC_USER@$MAC_HOST")
trap 'ssh -o ControlPath="$SOCK" -O exit "$MAC_USER@$MAC_HOST" 2>/dev/null || true' EXIT

echo "==> Conectando a $MAC_USER@$MAC_HOST:$MAC_PORT"
"${SSH[@]}" "echo conectado: \$(sw_vers -productName) \$(sw_vers -productVersion)"

echo "==> Copiando proyecto"
"${SSH[@]}" "rm -rf $REMOTE_DIR && mkdir -p $REMOTE_DIR"
tar -C "$HERE" --exclude='*.ipa' --exclude='build' --exclude='Payload' --exclude='Juegos3D.xcodeproj' \
    -czf - project.yml Juegos3D | "${SSH[@]}" "tar -C $REMOTE_DIR -xzf -"

echo "==> Compilando en el Mac"
set +e
"${SSH[@]}" "bash -l -s" <<REMOTE
set -euo pipefail
cd $REMOTE_DIR
xcodebuild -version

# XcodeGen: Homebrew si está, si no el binario oficial
if command -v xcodegen >/dev/null; then XG=xcodegen
elif command -v brew >/dev/null; then brew install xcodegen; XG=xcodegen
else
  if [ ! -x ~/xcodegen/bin/xcodegen ]; then
    curl -fsSL -o /tmp/xcodegen.zip https://github.com/yonaskolb/XcodeGen/releases/latest/download/xcodegen.zip
    rm -rf ~/xcodegen && unzip -q /tmp/xcodegen.zip -d ~ 
  fi
  XG=~/xcodegen/bin/xcodegen
fi
\$XG generate

# Xcode 26 trae el Metal Toolchain aparte: si falta, se descarga (solo la primera vez)
if grep -q "\.metal" project.yml 2>/dev/null || ls */*.metal >/dev/null 2>&1; then
  xcrun -f metal >/dev/null 2>&1 && xcrun metal -v >/dev/null 2>&1 || xcodebuild -downloadComponent MetalToolchain
fi

xcodebuild -project Juegos3D.xcodeproj -scheme Juegos3D -configuration Release \
  -sdk iphoneos -destination 'generic/platform=iOS' -derivedDataPath build \
  CODE_SIGNING_ALLOWED=NO CODE_SIGNING_REQUIRED=NO CODE_SIGN_IDENTITY="" \
  build 2>&1 | tee build.log | grep -E "error:|warning: .*Juegos3D|BUILD (SUCCEEDED|FAILED)" || true

grep -q "BUILD SUCCEEDED" build.log && test -x build/Build/Products/Release-iphoneos/Juegos3D.app/Juegos3D || { echo "FALLO: revisa build.log"; tail -40 build.log; exit 1; }
rm -rf Payload Juegos3D-unsigned.ipa
mkdir Payload && cp -R build/Build/Products/Release-iphoneos/Juegos3D.app Payload/
zip -qry Juegos3D-unsigned.ipa Payload
echo "IPA lista"
REMOTE
STATUS=$?
set -e

"${SSH[@]}" "cat $REMOTE_DIR/build.log" > "$HERE/build.log" 2>/dev/null || true
if [ $STATUS -ne 0 ]; then
  echo "==> La compilación ha fallado. El log está en $HERE/build.log"
  exit 1
fi
echo "==> Descargando IPA"
"${SSH[@]}" "cat $REMOTE_DIR/Juegos3D-unsigned.ipa" > "$HERE/Juegos3D-unsigned.ipa"
echo "==> Hecho: $HERE/Juegos3D-unsigned.ipa"
echo "    Fírmala e instálala con Impactor (o AltServer-Linux) usando tu Apple ID."
