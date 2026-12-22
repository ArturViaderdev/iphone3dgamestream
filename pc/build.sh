#!/bin/sh
# Compila el servidor (iphone3dstreamd) y la capa 3D. Sólo necesita g++, git y patch.
# La capa es la de stereo3d con capa/iphone3d.patch encima: se parte siempre del código que tengas en
# esa carpeta, que NO se toca (se trabaja sobre una copia en build/).
# La primera vez lo descarga de GitHub, en la versión para la que está hecho el parche. Para usar otra copia:
#   STEREO3D_DIR=/ruta/stereo3d ./build.sh     (o escribe esa ruta en el archivo pc/.stereo3d-dir)
set -e
cd "$(dirname "$0")"
HERE="$PWD"
CXX=${CXX:-g++}
mkdir -p build
$CXX -std=c++17 -O2 -Wall -Ithird_party/nvenc src/daemon.cpp -o build/iphone3dstreamd.new -ldl -pthread
mv -f build/iphone3dstreamd.new build/iphone3dstreamd

REPO=https://github.com/ArturViaderdev/Stereo3DSBSLinux.git
COMMIT=f2ec9d7372be903937fde851f84fcc9b35aa3b48     # la versión de stereo3d que espera capa/iphone3d.patch
S="$STEREO3D_DIR"
[ -n "$S" ] || [ ! -f .stereo3d-dir ] || S="$(cat .stereo3d-dir)"
if [ -z "$S" ]; then
  S="$HERE/build/stereo3d-original"
  [ -d "$S/.git" ] || git clone -q "$REPO" "$S"
  git -C "$S" cat-file -e "$COMMIT" 2>/dev/null || git -C "$S" fetch -q origin
  git -C "$S" checkout -q "$COMMIT"
fi
[ -f "$S/src/stream.inc" ] || { echo "No encuentro stereo3d en $S (STEREO3D_DIR o pc/.stereo3d-dir)"; exit 1; }
echo "Capa 3D: a partir de $S"
W=build/stereo3d
mkdir -p "$W"
for d in src third_party tools profiles; do
  mkdir -p "$W/$d"
  cp -rf "$S/$d/." "$W/$d/"
done
cp -f "$S/build.sh" "$S/default.conf.example" "$W/"
if ! patch -s -N -r - -d "$W" -p1 < capa/iphone3d.patch; then
  echo "stereo3d ha cambiado en las mismas líneas que toca capa/iphone3d.patch: hay que rehacer el parche."
  exit 1
fi
(cd "$W" && CXX="$CXX" sh ./build.sh) > build/capa.log 2>&1 || { tail -30 build/capa.log; exit 1; }
grep '32-bit' build/capa.log || true
echo "OK -> build/iphone3dstreamd  $W/build/libstereo3d_layer*.so"
