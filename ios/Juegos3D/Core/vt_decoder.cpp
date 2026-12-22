// Descodificador HEVC por hardware (VideoToolbox), en modo tiempo real.
#include "decoder.h"

#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <VideoToolbox/VideoToolbox.h>
#include <vector>

namespace {

struct Nal { const uint8_t* p; size_t n; int type() const { return (p[0] >> 1) & 0x3f; } };

// Separa las unidades de un fotograma Annex B (00 00 01 / 00 00 00 01)
void split(const uint8_t* d, size_t n, std::vector<Nal>& out) {
    out.clear();
    size_t start = 0, i = 0;
    bool in = false;
    auto add = [&](size_t end) {
        while (end > start && d[end - 1] == 0) end--;      // ceros del siguiente código de inicio
        if (in && end > start + 2) out.push_back({d + start, end - start});
    };
    while (i + 3 <= n) {
        if (d[i + 2] > 1) { i += 3; continue; }
        if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) { add(i); in = true; i += 3; start = i; continue; }
        i++;
    }
    add(n);
}

class VTDecoder final : public Decoder {
public:
    explicit VTDecoder(Output o) : out_(std::move(o)) {}
    ~VTDecoder() override {
        closeSession();
        if (fmt_) CFRelease(fmt_);
    }

    bool hardware() const override { return hardware_; }

    bool decode(const uint8_t* data, size_t size, bool key, uint32_t frame, uint64_t ts) override {
        split(data, size, nals_);
        std::vector<uint8_t> sets[3];                       // VPS, SPS, PPS
        size_t total = 0;
        for (const Nal& x : nals_) {
            const int t = x.type();
            if (t >= 32 && t <= 34) sets[t - 32].assign(x.p, x.p + x.n);
            else if (t < 32) total += x.n + 4;
        }
        if (!sets[0].empty() && !sets[1].empty() && !sets[2].empty() &&
            (!session_ || sets[0] != sets_[0] || sets[1] != sets_[1] || sets[2] != sets_[2])) {
            for (int i = 0; i < 3; i++) sets_[i] = sets[i];
            if (!open()) return false;
        }
        if (!session_ || !total || (fresh_ && !key)) return false;

        CMBlockBufferRef block = nullptr;
        if (CMBlockBufferCreateWithMemoryBlock(kCFAllocatorDefault, nullptr, total, kCFAllocatorDefault, nullptr, 0, total,
                                               kCMBlockBufferAssureMemoryNowFlag, &block) != noErr) return false;
        size_t at = 0;
        for (const Nal& x : nals_) {
            if (x.type() >= 32) continue;                   // AUD, SEI...: no hacen falta
            const uint8_t len[4] = {(uint8_t)(x.n >> 24), (uint8_t)(x.n >> 16), (uint8_t)(x.n >> 8), (uint8_t)x.n};
            CMBlockBufferReplaceDataBytes(len, block, at, 4);
            CMBlockBufferReplaceDataBytes(x.p, block, at + 4, x.n);
            at += 4 + x.n;
        }
        CMSampleBufferRef sample = nullptr;
        OSStatus st = CMSampleBufferCreateReady(kCFAllocatorDefault, block, fmt_, 1, 0, nullptr, 1, &total, &sample);
        CFRelease(block);
        if (st != noErr) return false;
        // El número y la hora del fotograma viajan en este bloque, que suelta el aviso de salida
        auto* tag = new Tag{frame, ts};
        const VTDecodeFrameFlags flags = kVTDecodeFrame_EnableAsynchronousDecompression | kVTDecodeFrame_1xRealTimePlayback;
        st = VTDecompressionSessionDecodeFrame(session_, sample, flags, tag, nullptr);
        CFRelease(sample);
        if (st != noErr) {
            // Con error no hay aviso de salida. Típico: iOS retira la sesión al ir a segundo plano (-12903)
            delete tag;
            closeSession();
            return false;
        }
        fresh_ = false;
        return true;
    }

private:
    struct Tag { uint32_t frame; uint64_t ts; };

    static void onOutput(void* self, void* src, OSStatus st, VTDecodeInfoFlags, CVImageBufferRef img, CMTime, CMTime) {
        auto* tag = (Tag*)src;
        if (st == noErr && img) CVPixelBufferRetain(img);
        else img = nullptr;
        ((VTDecoder*)self)->out_((void*)img, tag->frame, tag->ts);
        delete tag;
    }

    bool open() {
        closeSession();
        if (fmt_) CFRelease(fmt_);
        fmt_ = nullptr;
        const uint8_t* ptr[3] = {sets_[0].data(), sets_[1].data(), sets_[2].data()};
        const size_t len[3] = {sets_[0].size(), sets_[1].size(), sets_[2].size()};
        if (CMVideoFormatDescriptionCreateFromHEVCParameterSets(kCFAllocatorDefault, 3, ptr, len, 4, nullptr, &fmt_) != noErr) {
            fmt_ = nullptr;
            return false;
        }
        const int32_t nv12 = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
        CFNumberRef pix = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &nv12);
        CFDictionaryRef surf = CFDictionaryCreate(kCFAllocatorDefault, nullptr, nullptr, 0, &kCFTypeDictionaryKeyCallBacks,
                                                  &kCFTypeDictionaryValueCallBacks);
        const void* k[] = {kCVPixelBufferPixelFormatTypeKey, kCVPixelBufferIOSurfacePropertiesKey, kCVPixelBufferMetalCompatibilityKey};
        const void* v[] = {pix, surf, kCFBooleanTrue};
        CFDictionaryRef attrs = CFDictionaryCreate(kCFAllocatorDefault, k, v, 3, &kCFTypeDictionaryKeyCallBacks,
                                                   &kCFTypeDictionaryValueCallBacks);
        VTDecompressionOutputCallbackRecord cb{onOutput, this};
        const OSStatus st = VTDecompressionSessionCreate(kCFAllocatorDefault, fmt_, nullptr, attrs, &cb, &session_);
        CFRelease(attrs);
        CFRelease(surf);
        CFRelease(pix);
        if (st != noErr) { session_ = nullptr; return false; }
        VTSessionSetProperty(session_, kVTDecompressionPropertyKey_RealTime, kCFBooleanTrue);
        CFTypeRef hw = nullptr;    // (por su nombre: la constante no está en todos los SDK de iOS)
        if (VTSessionCopyProperty(session_, CFSTR("UsingHardwareAcceleratedVideoDecoder"), kCFAllocatorDefault, &hw) == noErr && hw) {
            hardware_ = hw == kCFBooleanTrue;
            CFRelease(hw);
        }
        fresh_ = true;
        return true;
    }

    void closeSession() {
        if (!session_) return;
        VTDecompressionSessionWaitForAsynchronousFrames(session_);
        VTDecompressionSessionInvalidate(session_);
        CFRelease(session_);
        session_ = nullptr;
    }

    Output out_;
    std::vector<Nal> nals_;
    std::vector<uint8_t> sets_[3];
    CMVideoFormatDescriptionRef fmt_ = nullptr;
    VTDecompressionSessionRef session_ = nullptr;
    bool hardware_ = false;
    bool fresh_ = true;        // sesión recién abierta: tiene que empezar por un fotograma clave
};

}  // namespace

std::unique_ptr<Decoder> Decoder::create(Output out) { return std::make_unique<VTDecoder>(std::move(out)); }
void Decoder::releaseImage(void* image) { CVPixelBufferRelease((CVPixelBufferRef)image); }
