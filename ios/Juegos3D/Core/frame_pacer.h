// Decide qué fotograma toca en cada refresco de las gafas.
//
// Mostrar siempre el más nuevo da la menor latencia, pero salta: si la Wi-Fi trae uno tarde y dos juntos,
// se repite uno y se pierde otro, y al girar se nota. Aquí se muestran todos y en orden. La reserva se
// ajusta sola: cuando falta un fotograma se repite el anterior y desde ahí hay uno más en espera; si pasa
// un rato sin hacer falta, se quita. Así sólo se añade la latencia que pide cada Wi-Fi.
#pragma once
#include <algorithm>
#include <deque>
#include <functional>
#include <stddef.h>
#include <stdint.h>

template <class F>
class FramePacer {
public:
    static constexpr int kRefresh = 60;
    static constexpr size_t kBurst = 5;        // más de éstos en espera: ha habido un corte, se salta a lo nuevo

    std::function<void(F&)> drop;              // un fotograma que no se va a mostrar
    bool smooth = true;                        // false: siempre el más nuevo

    void clear() {
        for (F& f : q_) drop(f);
        q_.clear();
        started_ = false;
        window_ = kWindow;
        restart();
    }
    void push(F f) {
        if (q_.size() >= 8) { drop(q_.front()); q_.pop_front(); }   // nadie los pide (segundo plano)
        q_.push_back(f);
        started_ = true;
    }
    // Una vez por refresco. false: no hay ninguno nuevo, se repite el anterior
    bool next(F& out) {
        sinceTrim_++;
        size_t keep = smooth ? (q_.size() > kBurst ? 2 : q_.size()) : 1;
        while (q_.size() > keep) { drop(q_.front()); q_.pop_front(); }
        if (q_.empty()) {
            // ¿Ha faltado justo después de recortar la reserva? Pues hacía falta: tarda más en volver a probar
            if (started_ && sinceTrim_ < window_ * 2) window_ = std::min(window_ * 2, kWindow * 16);
            restart();
            return false;
        }
        out = q_.front();
        q_.pop_front();
        low_ = std::min(low_, q_.size());
        if (smooth && ++seen_ >= window_) {
            if (low_ > 0) {                    // ha sobrado siempre al menos uno
                drop(out);
                out = q_.front();
                q_.pop_front();
                sinceTrim_ = 0;
            }
            restart();
        }
        return true;
    }
    size_t waiting() const { return q_.size(); }

private:
    static constexpr int kWindow = kRefresh * 6;
    void restart() { seen_ = 0; low_ = 99; }
    std::deque<F> q_;
    bool started_ = false;
    int window_ = kWindow, seen_ = 0, sinceTrim_ = 1 << 20;
    size_t low_ = 99;
};
