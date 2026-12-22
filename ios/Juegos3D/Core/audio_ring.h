// Cola de sonido de baja latencia. Mantiene unos 40 ms en espera: si se vacía por un bache de la Wi-Fi
// sube el margen y luego lo va bajando; la deriva entre el reloj del PC y el del iPhone se compensa
// reproduciendo hasta un 0,5 % más rápido o más lento (no se nota).
#pragma once
#include <algorithm>
#include <cmath>
#include <mutex>
#include <stdint.h>
#include <vector>

class AudioRing {
public:
    static constexpr int kRate = 48000, kMin = kRate * 40 / 1000, kMax = kRate * 140 / 1000, kCap = kRate / 2;

    void reset() {
        std::lock_guard<std::mutex> l(mx_);
        r_ = w_ = 0;
        frac_ = 0;
        target_ = kMin;
        playing_ = false;
    }

    void push(const int16_t* s, int frames) {
        std::lock_guard<std::mutex> l(mx_);
        for (int i = 0; i < frames; i++, w_++) {
            buf_[(w_ % kCap) * 2] = (float)s[i * 2] / 32768.f;
            buf_[(w_ % kCap) * 2 + 1] = (float)s[i * 2 + 1] / 32768.f;
        }
        // Tras un atasco llega todo de golpe: se salta lo viejo en vez de arrastrar el retraso
        if (fill() > target_ + kRate * 50 / 1000 || fill() > kCap - 4800) r_ = w_ - target_;
    }

    void pull(float* out, int frames) {
        std::lock_guard<std::mutex> l(mx_);
        if (!playing_ && fill() >= std::max(target_, frames + 2)) playing_ = true;
        const double err = (double)(fill() - target_) / target_;
        const double step = 1.0 + std::clamp(err * 0.01, -0.005, 0.005);
        for (int i = 0; i < frames; i++) {
            if (playing_ && fill() < 2) {          // se ha vaciado: más margen y a esperar
                playing_ = false;
                target_ = std::min(kMax, target_ + kRate * 20 / 1000);
                calm_ = 0;
            }
            if (!playing_) { out[i * 2] = out[i * 2 + 1] = 0; continue; }
            const float f = (float)frac_;
            const float *a = &buf_[(r_ % kCap) * 2], *b = &buf_[((r_ + 1) % kCap) * 2];
            out[i * 2] = a[0] + (b[0] - a[0]) * f;
            out[i * 2 + 1] = a[1] + (b[1] - a[1]) * f;
            frac_ += step;
            while (frac_ >= 1) { frac_ -= 1; r_++; }
        }
        if (playing_ && (calm_ += frames) > kRate * 20) {   // 20 s sin baches: se recorta el margen
            calm_ = 0;
            target_ = std::max(kMin, target_ - kRate * 5 / 1000);
        }
    }

    double waitingMs() {
        std::lock_guard<std::mutex> l(mx_);
        return fill() * 1000.0 / kRate;
    }

private:
    int fill() const { return (int)(w_ - r_); }
    std::mutex mx_;
    std::vector<float> buf_ = std::vector<float>((size_t)kCap * 2);
    uint64_t r_ = 0, w_ = 0;
    double frac_ = 0;
    int target_ = kMin, calm_ = 0;
    bool playing_ = false;
};
