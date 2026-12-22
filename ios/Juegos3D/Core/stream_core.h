// Núcleo de la app: red, descodificación y sonido. C++ por dentro, C por fuera (para Swift).
// La parte de red y sonido es portable y se prueba en Linux (ios/pruebas).
#pragma once
#include <stdint.h>
#include "netproto.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct I3Core I3Core;

enum { I3S_STOPPED = 0, I3S_CONNECTING, I3S_WAITING_GAME, I3S_STREAMING };

typedef struct {
    int state;            // I3S_*
    int width, height;    // imagen completa (los dos ojos)
    double fps;           // fotogramas mostrados por segundo
    double mbps;          // vídeo recibido
    double latency_ms;    // del juego (present) a mostrarlo aquí; 0 = aún no se sabe
    double audio_ms;      // sonido en espera
    int target_kbps;      // tasa que está usando el PC ahora
    int repeated;         // veces por segundo que no había fotograma nuevo
    int hitches_pc;       // tirones en 10 s porque al PC le faltó un fotograma
    int hitches_net;      // tirones en 10 s porque la Wi-Fi lo trajo tarde
    int hardware;         // 1 = descodifica el chip de vídeo del iPhone
} I3Stats;

I3Core *i3_create(void);
void i3_destroy(I3Core *c);

/// Empieza (y reintenta sola si se corta la Wi-Fi) hasta i3_stop. kbps = 0: la que diga el PC.
void i3_start(I3Core *c, const char *host, int port, int kbps);
void i3_stop(I3Core *c);
/// Motivo por el que ha parado o a qué espera
void i3_message(I3Core *c, char *buf, int len);
void i3_stats(I3Core *c, I3Stats *s);

/// 1 = todos los fotogramas en orden, con la reserva justa para esta Wi-Fi; 0 = siempre el más nuevo
void i3_set_smooth(I3Core *c, int on);
/// Una vez por refresco de pantalla: el fotograma que toca, un CVPixelBufferRef retenido (+1), o NULL si no hay uno nuevo
void *i3_next_frame(I3Core *c);
/// La app vuelve a primer plano: hace falta un fotograma clave
void i3_request_idr(I3Core *c);

/// Hilo de audio: rellena `frames` muestras estéreo intercaladas a 48 kHz (silencio si no hay)
void i3_read_audio(I3Core *c, float *out, int frames);

/// Estado completo del mando conectado al iPhone
void i3_send_pad(I3Core *c, const I3Pad *pad);
/// El iPhone ya no pone mando: el PC retira el virtual al momento (y sin i3_send_pad no se crea ninguno)
void i3_remove_pad(I3Core *c);
/// Ajuste del 3D en el juego (I3Key)
void i3_send_key(I3Core *c, int key, int hold_ms);

/// Busca servidores en la red local. Una línea por PC: "ip {json}". Devuelve cuántos. Bloquea `ms`.
int i3_discover(int port, int ms, char *buf, int len);
/// Orden de texto ("status", "gamestream start"...). Devuelve 1 y el JSON de respuesta, o 0.
int i3_request(const char *host, int port, const char *cmd, int timeout_ms, char *buf, int len);

#ifdef __cplusplus
}
#endif
