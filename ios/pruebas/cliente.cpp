// SÓLO PRUEBAS: hace de iPhone en Linux. cliente HOST SEGUNDOS [imagen.ppm]
#include "../Juegos3D/Core/audio_ring.h"
#include "../Juegos3D/Core/decoder.h"
#include "../Juegos3D/Core/frame_pacer.h"
#include "../Juegos3D/Core/stream_core.h"
#include "../../pc/src/rate.h"
extern "C" {
#include <libavutil/frame.h>
#include <libswscale/swscale.h>
}
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unistd.h>
extern std::atomic<int> g_alive;

static void testRate() {
    RateCtl r;
    r.reset(60000);
    for (int i = 0; i < 20; i++) assert(r.tick(0, 40, 60) == 0);          // red buena: no toca nada
    assert(r.tick(5, 120, 40) == 45000);                                  // atasco: baja
    assert(r.tick(5, 120, 40) == 0);                                      // espera a ver el efecto
    int k = r.cur, up = 0;
    for (int i = 0; i < 60; i++) if (int n = r.tick(0, 40, 60)) { assert(n > k); k = n; up++; }
    assert(k == 60000 && up >= 3);                                        // vuelve arriba poco a poco
    for (int i = 0; i < 60; i++) r.tick(10, 200, 20);
    assert(r.cur == 12000);                                               // con un mínimo
    puts("rate.h: bien");
}
static void testRing() {
    AudioRing a;
    std::vector<int16_t> in(480 * 2);
    std::vector<float> out(256 * 2);
    double phase = 0, prev = 0, jump = 0, maxWait = 0;
    long given = 0, silent = 0, total = 0;
    // 60 s con el reloj del PC un 0,1 % más rápido y un corte de 200 ms en el segundo 20
    double pc = 0;
    for (long t = 0; t < 48000L * 60; t += 256) {
        pc += 256 * 1.001;
        const bool cut = t > 48000 * 20 && t < 48000 * 20 + 9600;
        while (!cut && given + 480 <= pc) {
            for (int i = 0; i < 480; i++, phase += 2 * M_PI * 440 / 48000) in[i * 2] = in[i * 2 + 1] = (int16_t)(sin(phase) * 16000);
            a.push(in.data(), 480);
            given += 480;
        }
        a.pull(out.data(), 256);
        if (t > 48000 * 2 && (t < 48000 * 20 || t > 48000 * 21)) {
            maxWait = std::max(maxWait, a.waitingMs());
            for (int i = 0; i < 256; i++) { jump = std::max(jump, fabs(out[i * 2] - prev)); prev = out[i * 2]; silent += out[i * 2] == 0; total++; }
        } else prev = out[255 * 2];
    }
    printf("audio_ring.h: salto máximo %.4f (tono limpio: 0.0282), en espera hasta %.0f ms, muestras mudas %ld de %ld\n", jump, maxWait, silent, total);
    assert(jump < 0.032 && maxWait < 100 && silent < total / 1000);
}

// Un juego a 60 fps por una Wi-Fi irregular: cuántos tirones se ven, y con cuánta espera
static void testPacer() {
    struct F { int n; double sent; };
    for (int bumps = 0; bumps < 2; bumps++)
        for (bool smooth : {false, true}) {
            srand(7);
            FramePacer<F> p;
            int dropped = 0, repeated = 0, shown = 0, last = -1;
            double wait = 0;
            p.drop = [&](F&) { dropped++; };
            p.smooth = smooth;
            const int kSecs = 120;
            std::vector<double> at;
            double prev = 0;
            for (int i = 0; i < 60 * kSecs; i++) {      // 3-11 ms de red; con "bumps", 45 ms cada segundo y medio
                double t = i / 60.0 + 0.003 + rand() % 800 / 1e5 + (bumps && i % 90 == 0 ? 0.045 : 0);
                prev = std::max(prev, t);                // TCP: en orden
                at.push_back(prev);
            }
            size_t k = 0;
            for (int v = 0; v < 60 * kSecs; v++) {
                const double now = v / 59.94 + 0.007;
                while (k < at.size() && at[k] <= now) { p.push({(int)k, k / 60.0}); k++; }
                F f{};
                if (!p.next(f)) { repeated += v > 600; continue; }
                assert(f.n > last);
                last = f.n;
                shown++;
                wait += now - f.sent;
                if (v == 600) dropped = 0;
            }
            printf("frame_pacer.h: %s, %s: %.1f tirones por minuto, %.0f ms\n", bumps ? "Wi-Fi con cortes" : "Wi-Fi normal",
                   smooth ? "fluido" : "el más nuevo", std::max(repeated, dropped) / (kSecs / 60.0 - 1 / 6.0), wait / shown * 1000);
            if (smooth) assert(std::max(repeated, dropped) < 30 && wait / shown < 0.07);
        }
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc < 3) { testRate(); testRing(); testPacer(); return 0; }
    static char b[8192];
    printf("buscar: %d\n%s", i3_discover(I3_PORT, 800, b, sizeof b), b);
    printf("status: %d %s\n", i3_request(argv[1], I3_PORT, "status", 2000, b, sizeof b), b);
    printf("gamestream: %d %s\n", i3_request(argv[1], I3_PORT, "gamestream status", 2000, b, sizeof b), b);
    I3Core* c = i3_create();
    i3_start(c, argv[1], I3_PORT, 40000);
    const int secs = atoi(argv[2]);
    float au[800 * 2];
    double peak = 0;
    int shown = 0;
    for (int i = 0; i < secs * 60; i++) {
        usleep(16600);
        i3_read_audio(c, au, 800);
        for (float x : au) peak = std::max(peak, (double)fabsf(x));
        if (AVFrame* f = (AVFrame*)i3_next_frame(c)) {
            if (++shown > 60 && argc > 3) {
                FILE* o = fopen(argv[3], "wb");
                std::vector<uint8_t> rgb((size_t)f->width * f->height * 3);
                SwsContext* s = sws_getContext(f->width, f->height, (AVPixelFormat)f->format, f->width, f->height, AV_PIX_FMT_RGB24, SWS_POINT, 0, 0, 0);
                uint8_t* d[1] = {rgb.data()};
                int st[1] = {f->width * 3};
                sws_scale(s, f->data, f->linesize, 0, f->height, d, st);
                fprintf(o, "P6\n%d %d\n255\n", f->width, f->height);
                fwrite(rgb.data(), 1, rgb.size(), o);
                fclose(o);
                sws_freeContext(s);
                argc = 3;
            }
            Decoder::releaseImage(f);
        }
        if (i % 20 == 5) {   // mando: A pulsada a ratos y palanca en círculo
            I3Pad p{0, (uint16_t)(i % 40 == 5 ? I3_PAD_A | I3_PAD_UP : 0), (uint8_t)i, 0, (int16_t)(i * 97), 20000, -32768, 32767};
            i3_send_pad(c, &p);
        }
        if (i % 120 == 100) i3_send_key(c, I3_KEY_SEP_UP, 150);
        if (i % 60 == 59) {
            I3Stats s;
            i3_stats(c, &s);
            char m[256];
            i3_message(c, m, sizeof m);
            printf("estado %d %dx%d %.1f fps %.1f Mb/s latencia %.0f ms audio %.0f ms (pico %.2f) tasa %d rep %d %s\n", s.state, s.width, s.height,
                   s.fps, s.mbps, s.latency_ms, s.audio_ms, peak, s.target_kbps, s.repeated, m);
            fflush(stdout);
        }
    }
    i3_stop(c);
    i3_destroy(c);
    printf("mostrados %d, imágenes sin soltar %d\n", shown, g_alive.load());
    return g_alive != 0;
}
