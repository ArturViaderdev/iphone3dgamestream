#!/bin/sh
# Prueba en Linux lo que no depende del iPhone (red, sonido, tasa adaptable).
#   ./probar.sh                     pruebas sueltas
#   ./probar.sh 127.0.0.1 20 a.ppm  hace de iPhone 20 s contra un iphone3dstreamd y guarda un fotograma
# Necesita: libavcodec-dev libavutil-dev libswscale-dev
# Servidor sin GPU NVIDIA: g++ -std=c++17 -DI3_FAKE_ENC -Ithird_party/nvenc src/daemon.cpp -o /tmp/servidor -lavcodec -lavutil -lswscale -ldl -pthread
set -e
cd "$(dirname "$0")"
O="${TMPDIR:-/tmp}/i3-cliente"
g++ -std=c++17 -g -O1 -fsanitize=address,undefined ./*.cpp ../Juegos3D/Core/stream_core.cpp -o "$O" -lavcodec -lavutil -lswscale -pthread
exec "$O" "$@"
