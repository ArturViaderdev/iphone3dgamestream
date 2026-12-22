// Tasa de bits adaptable para la Wi-Fi: baja en cuanto la red se atasca y vuelve a subir poco a
// poco hasta la elegida. Un tick por segundo; no sabe nada de red ni de NVENC (se prueba suelto).
#pragma once
#include <algorithm>

struct RateCtl {
    int target = 60000, cur = 60000;
    double base = 0;        // retraso normal de esta red (fotograma enviado -> mostrado), ms
    int hold = 0, clean = 0;

    void reset(int kbps) { *this = RateCtl{}; target = cur = kbps; }

    // skipped: fotogramas descartados por ir la red atrasada; rtt: media del último segundo (n muestras)
    // Devuelve la tasa nueva, o 0 si no cambia.
    int tick(int skipped, double rtt, int n) {
        if (n > 0) base = base <= 0 ? rtt : std::min(base + 0.5, rtt);
        const bool bad = skipped >= 2 || (n > 0 && rtt > base + 30);
        if (hold > 0) hold--;
        if (bad) {
            clean = 0;
            const int low = std::min(target, std::max(10000, target / 5));
            const int next = std::max(low, cur * 3 / 4);
            if (hold > 0 || next == cur) return 0;
            hold = 2;       // deja que se note antes de volver a bajar
            return cur = next;
        }
        if (cur >= target || ++clean < 4) return 0;
        clean = 0;
        return cur = std::min(target, cur + std::max(1000, target / 12));
    }
};
