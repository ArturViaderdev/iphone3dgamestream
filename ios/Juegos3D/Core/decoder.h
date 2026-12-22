// Descodificador HEVC. En el iPhone, VideoToolbox (vt_decoder.cpp); en las pruebas de Linux, libavcodec.
#pragma once
#include <functional>
#include <memory>
#include <stddef.h>
#include <stdint.h>

class Decoder {
public:
    // Imagen retenida (+1): quien la recibe la suelta con releaseImage. Llega en el orden de envío,
    // quizá desde otro hilo. image = nullptr: ese fotograma no se ha podido descodificar.
    using Output = std::function<void(void* image, uint32_t frame, uint64_t ts)>;
    static std::unique_ptr<Decoder> create(Output out);
    static void releaseImage(void* image);

    virtual ~Decoder() = default;
    virtual bool hardware() const { return false; }
    // Un fotograma completo en Annex B. false: hace falta un fotograma clave
    virtual bool decode(const uint8_t* data, size_t size, bool key, uint32_t frame, uint64_t ts) = 0;
};
