// iphone3d - protocolo de red entre el PC (iphone3dstreamd) y la app del iPhone.
// COPIA IDÉNTICA en pc/src/ y ios/Juegos3D/Core/: si cambias una, cambia la otra (y I3_NET_VERSION).
// Derivado del de kodistream, con otro puerto y otra marca: los dos servidores conviven.
//
// El cliente abre una conexión TCP y manda una línea de texto:
//   "I3D1 status\n"                       -> una línea JSON con el estado y se cierra
//   "I3D1 stop\n"                         -> corta la emisión al iPhone
//   "I3D1 gamestream status|start|stop\n" -> manda la orden a gamestreamd (directo / grabación); JSON y se cierra
//   "I3D1 video bitrate=60000 fps=60\n"   -> flujo binario (I3Hdr + datos)
//   "I3D1 audio\n"                        -> flujo binario con PCM S16LE 48 kHz estéreo
//   "I3D1 pad\n"                          -> el cliente manda I3Pad (16 bytes) cada vez que cambia el mando
// Descubrimiento: datagrama UDP "I3D1 discover" al mismo puerto -> la misma línea JSON que "status".
// Vídeo, audio y mando van en conexiones separadas para que ninguno espere a otro.
#pragma once
#include <stdint.h>

#define I3_PORT        48900
#define I3_NET_VERSION 1
#define I3_MAGIC       0x31443349u   // "I3D1"

enum I3Type {
    // PC -> iPhone
    I3_CONFIG = 1,   // I3Config: empieza un flujo nuevo; el siguiente vídeo es IDR
    I3_VIDEO,        // un fotograma HEVC completo (Annex B), los dos ojos lado a lado
    I3_IDLE,         // no hay juego: esperar (texto)
    I3_BYE,          // el PC corta (texto con el motivo)
    I3_PONG,         // ts = reloj del cliente (eco), sent = reloj del PC, frame = kb/s actuales
    I3_AUDIO,        // PCM S16LE 48 kHz estéreo
    // iPhone -> PC (siempre con size = 0)
    I3_ACK = 20,     // frame = último fotograma ya mostrado (o descartado)
    I3_IDR,          // pide un fotograma clave
    I3_PING,         // ts = reloj del cliente
    I3_KEY,          // ajuste del 3D: frame = I3Key, ts = ms que se mantiene pulsada
};
enum I3Key {
    I3_KEY_SEP_DOWN = 1, I3_KEY_SEP_UP, I3_KEY_CONV_DOWN, I3_KEY_CONV_UP, I3_KEY_HUD_NEAR, I3_KEY_HUD_FAR,
    I3_KEY_SWAP, I3_KEY_STEREO, I3_KEY_SAVE, I3_KEY_EDGES,
};

typedef struct {
    uint32_t magic;
    uint16_t type;
    uint16_t flags;     // I3_VIDEO: 1 = fotograma clave
    uint32_t size;      // bytes que siguen
    uint32_t frame;
    uint64_t ts;        // ns, reloj del PC en el present del juego (o en la captura del audio)
    uint64_t sent;      // ns, reloj del PC justo antes de enviarlo
} I3Hdr;
typedef struct { uint32_t version, width, height, fps; } I3Config;

// Estado completo del mando (como XInput: arriba y derecha positivos)
enum I3PadButtons {
    I3_PAD_UP = 1 << 0, I3_PAD_DOWN = 1 << 1, I3_PAD_LEFT = 1 << 2, I3_PAD_RIGHT = 1 << 3,
    I3_PAD_START = 1 << 4, I3_PAD_BACK = 1 << 5, I3_PAD_L3 = 1 << 6, I3_PAD_R3 = 1 << 7,
    I3_PAD_LB = 1 << 8, I3_PAD_RB = 1 << 9, I3_PAD_GUIDE = 1 << 10,
    I3_PAD_REMOVE = 1 << 11,   // no es un botón: el iPhone ya no pone mando, se retira al momento el virtual
    I3_PAD_A = 1 << 12, I3_PAD_B = 1 << 13, I3_PAD_X = 1 << 14, I3_PAD_Y = 1 << 15,
};
typedef struct {
    uint32_t magic;
    uint16_t buttons;
    uint8_t  lt, rt;
    int16_t  lx, ly, rx, ry;
} I3Pad;

#ifdef __cplusplus
static_assert(sizeof(I3Hdr) == 32 && sizeof(I3Pad) == 16, "netproto");
#endif
