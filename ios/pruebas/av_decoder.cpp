// SÓLO PRUEBAS en Linux: el mismo papel que vt_decoder.cpp, con libavcodec por software.
#include "../Juegos3D/Core/decoder.h"
extern "C" {
#include <libavcodec/avcodec.h>
}
#include <atomic>
#include <cstring>
#include <map>
std::atomic<int> g_alive{0};
class AVDecoder final : public Decoder {
public:
    explicit AVDecoder(Output o) : out_(std::move(o)) {
        ctx_ = avcodec_alloc_context3(avcodec_find_decoder(AV_CODEC_ID_HEVC));
        ctx_->flags |= AV_CODEC_FLAG_LOW_DELAY;
        ctx_->thread_count = 1;
        avcodec_open2(ctx_, nullptr, nullptr);
    }
    ~AVDecoder() override { avcodec_free_context(&ctx_); }
    bool decode(const uint8_t* d, size_t n, bool, uint32_t frame, uint64_t ts) override {
        AVPacket* p = av_packet_alloc();
        av_new_packet(p, (int)n);
        memcpy(p->data, d, n);
        p->pts = frame;
        ts_[frame] = ts;
        const bool ok = avcodec_send_packet(ctx_, p) >= 0;
        av_packet_free(&p);
        while (true) {
            AVFrame* f = av_frame_alloc();
            if (avcodec_receive_frame(ctx_, f) < 0) { av_frame_free(&f); break; }
            g_alive++;
            const uint32_t k = (uint32_t)f->pts;
            out_(f, k, ts_[k]);
            ts_.erase(k);
        }
        return ok;
    }
private:
    Output out_;
    AVCodecContext* ctx_;
    std::map<uint32_t, uint64_t> ts_;
};
std::unique_ptr<Decoder> Decoder::create(Output o) { return std::make_unique<AVDecoder>(std::move(o)); }
void Decoder::releaseImage(void* i) { AVFrame* f = (AVFrame*)i; av_frame_free(&f); g_alive--; }
