// Red de la app. Hilos: vídeo (recibe y descodifica), audio, mando y uno de mantenimiento (PING).
#include "stream_core.h"
#include "audio_ring.h"
#include "decoder.h"
#include "frame_pacer.h"

#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <ifaddrs.h>
#include <mutex>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0   // en iOS se usa SO_NOSIGPIPE
#endif

namespace {

uint64_t nowNs() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

void noSigPipe(int fd) {
#ifdef SO_NOSIGPIPE
    const int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#else
    (void)fd;
#endif
}

// Conexión TCP con límite de tiempo; -1 si no se puede
int dial(const std::string& host, int port, int ms) {
    addrinfo hints{}, *list = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &list) != 0 || !list) return -1;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { freeaddrinfo(list); return -1; }
    noSigPipe(fd);
    const int one = 1, tos = 0xB8;   // EF: prioridad de voz/vídeo en la Wi-Fi
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    setsockopt(fd, IPPROTO_IP, IP_TOS, &tos, sizeof tos);
    const int fl = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    int r = connect(fd, list->ai_addr, list->ai_addrlen);
    freeaddrinfo(list);
    if (r != 0 && errno == EINPROGRESS) {
        pollfd p{fd, POLLOUT, 0};
        int e = 0;
        socklen_t sl = sizeof e;
        r = poll(&p, 1, ms) == 1 && getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &sl) == 0 && e == 0 ? 0 : -1;
    }
    if (r != 0) { close(fd); return -1; }
    fcntl(fd, F_SETFL, fl);
    return fd;
}

bool sendAll(int fd, const void* data, size_t n) {
    const char* p = (const char*)data;
    while (n) {
        ssize_t r = send(fd, p, n, MSG_NOSIGNAL);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        p += r;
        n -= (size_t)r;
    }
    return true;
}
bool recvAll(int fd, void* data, size_t n) {
    char* p = (char*)data;
    while (n) {
        ssize_t r = recv(fd, p, n, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        p += r;
        n -= (size_t)r;
    }
    return true;
}

struct Frame { void* image; uint32_t frame; uint64_t ts; };

}  // namespace

struct I3Core {
    I3Core() {
        pacer_.drop = [this](Frame& f) { Decoder::releaseImage(f.image); stDropped_++; };
    }
    // ---- arrancar y parar --------------------------------------------------------
    void start(const std::string& host, int port, int kbps) {
        stop();
        host_ = host;
        port_ = port;
        kbps_ = kbps;
        run_ = true;
        setState(I3S_CONNECTING, "Conectando…");
        audio_.reset();
        haveOffset_ = false;
        threads_.emplace_back(&I3Core::videoLoop, this);
        threads_.emplace_back(&I3Core::audioLoop, this);
        threads_.emplace_back(&I3Core::padLoop, this);
        threads_.emplace_back(&I3Core::keepAlive, this);
    }
    void stop() {
        {
            std::lock_guard<std::mutex> l(sockMx_);
            run_ = false;
            for (int fd : {video_, sound_, pad_}) if (fd >= 0) shutdown(fd, SHUT_RDWR);
        }
        cv_.notify_all();
        for (auto& t : threads_) t.join();
        threads_.clear();
        clearFrames();
        state_ = I3S_STOPPED;
    }
    ~I3Core() { stop(); }

    // ---- pantalla ----------------------------------------------------------------
    void* nextFrame() {
        Frame f{};
        {
            std::lock_guard<std::mutex> l(frameMx_);
            if (!pacer_.next(f)) {
                stRepeat_++;
                return nullptr;
            }
        }
        ack(f.frame);
        stShown_++;
        if (haveOffset_) {
            const double ms = (double)((int64_t)nowNs() + offset_ - (int64_t)f.ts) / 1e6;
            if (ms > 0 && ms < 5000) { std::lock_guard<std::mutex> l(statMx_); latSum_ += ms; latN_++; }
        }
        return f.image;
    }
    void setSmooth(bool on) { std::lock_guard<std::mutex> l(frameMx_); pacer_.smooth = on; }

    // ---- mando y teclas del 3D ------------------------------------------------------
    void sendPad(const I3Pad& p) {
        std::lock_guard<std::mutex> l(padMx_);
        padUsed_ = true;
        padState_ = p;
        padState_.magic = I3_MAGIC;
        if (padQ_.size() >= 64) padQ_.pop_front();   // sin conexión: no se acumulan pulsaciones viejas
        padQ_.push_back(padState_);
        cv_.notify_all();
    }
    void removePad() {
        std::lock_guard<std::mutex> l(padSendMx_);
        {
            std::lock_guard<std::mutex> l2(padMx_);
            padUsed_ = false;
            padQ_.clear();
            padState_ = I3Pad{I3_MAGIC, 0, 0, 0, 0, 0, 0, 0};
        }
        if (padOpen_) {
            const I3Pad bye{I3_MAGIC, I3_PAD_REMOVE, 0, 0, 0, 0, 0, 0};
            std::lock_guard<std::mutex> l2(sockMx_);
            if (pad_ >= 0) send(pad_, &bye, sizeof bye, MSG_NOSIGNAL | MSG_DONTWAIT);
            padOpen_ = false;
        }
        cv_.notify_all();
    }
    void control(uint16_t type, uint32_t frame = 0, uint64_t ts = 0) {
        const I3Hdr h{I3_MAGIC, type, 0, 0, frame, ts, 0};
        std::lock_guard<std::mutex> l(sockMx_);
        if (video_ < 0) return;
        // Son 32 bytes: si no caben es que la conexión está muerta y keepAlive la cerrará
        if (send(video_, &h, sizeof h, MSG_NOSIGNAL | MSG_DONTWAIT) != (ssize_t)sizeof h) shutdown(video_, SHUT_RDWR);
    }

    void message(char* b, int n) { std::lock_guard<std::mutex> l(statMx_); snprintf(b, (size_t)n, "%s", msg_.c_str()); }

    void stats(I3Stats* s) {
        std::lock_guard<std::mutex> l(statMx_);
        const uint64_t t = nowNs();
        const double secs = (double)(t - statT_) / 1e9;
        if (secs >= 0.9) {
            st_.fps = stShown_.exchange(0) / secs;
            st_.mbps = (double)stBytes_.exchange(0) * 8 / secs / 1e6;
            const int rep = stRepeat_.exchange(0), gaps = stGaps_.exchange(0), lost = stDropped_.exchange(0);
            st_.repeated = (int)(rep / secs + 0.5);
            // Tirones de los últimos 10 s, según de dónde vienen
            histPC_[hist_ % 10] = gaps;
            histNet_[hist_ % 10] = std::max(0, std::max(rep - gaps, lost));
            hist_++;
            st_.hitches_pc = st_.hitches_net = 0;
            for (int i = 0; i < 10; i++) { st_.hitches_pc += histPC_[i]; st_.hitches_net += histNet_[i]; }
            st_.latency_ms = latN_ ? latSum_ / latN_ : 0;
            latSum_ = 0;
            latN_ = 0;
            statT_ = t;
        }
        st_.state = state_;
        st_.width = w_;
        st_.height = h_;
        st_.audio_ms = audio_.waitingMs();
        st_.target_kbps = target_;
        st_.hardware = hardware_;
        *s = st_;
    }

    AudioRing audio_;

private:
    void setState(int s, const std::string& m) {
        std::lock_guard<std::mutex> l(statMx_);
        state_ = s;
        msg_ = m;
    }
    void ack(uint32_t f) { control(I3_ACK, f); }
    void clearFrames() {
        std::lock_guard<std::mutex> l(frameMx_);
        pacer_.clear();
    }
    bool pause(int ms) {   // false si hay que terminar
        std::unique_lock<std::mutex> l(padMx_);
        cv_.wait_for(l, std::chrono::milliseconds(ms), [&] { return !run_; });
        return run_;
    }
    // Guarda el socket para que stop() pueda cortarlo. false si ya se está parando
    bool publish(int& slot, int fd) {
        std::lock_guard<std::mutex> l(sockMx_);
        if (!run_) { close(fd); return false; }
        slot = fd;
        return true;
    }
    void unpublish(int& slot) {
        std::lock_guard<std::mutex> l(sockMx_);
        if (slot >= 0) close(slot);
        slot = -1;
    }

    // ---- vídeo ---------------------------------------------------------------------
    void videoLoop() {
        while (run_) {
            bool final = false;
            int fd = dial(host_, port_, 3000);
            if (fd >= 0 && publish(video_, fd)) {
                const int rb = 2 << 20;
                setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rb, sizeof rb);
                std::string hello = "I3D1 video fps=60";
                if (kbps_ > 0) hello += " bitrate=" + std::to_string(kbps_);
                hello += "\n";
                lastRx_ = nowNs();
                if (sendAll(fd, hello.data(), hello.size())) { session_++; final = receive(fd); }
                session_++;
                unpublish(video_);
            }
            clearFrames();
            if (final || !run_) break;
            setState(I3S_CONNECTING, fd < 0 ? "No se encuentra el PC. Reintentando…" : "Se ha perdido la conexión. Reintentando…");
            if (!pause(1000)) break;
        }
        // Lo ha cortado el PC a propósito: se paran también los demás hilos
        if (run_) {
            std::lock_guard<std::mutex> l(sockMx_);
            run_ = false;
            for (int fd : {sound_, pad_}) if (fd >= 0) shutdown(fd, SHUT_RDWR);
            state_ = I3S_STOPPED;
        }
        cv_.notify_all();
    }
    // true si el PC ha dicho adiós (no hay que reintentar)
    bool receive(int fd) {
        auto dec = Decoder::create([this](void* img, uint32_t frame, uint64_t ts) { onDecoded(img, frame, ts); });
        std::vector<uint8_t> buf;
        bool needKey = true;
        uint64_t lastIdr = 0, lastTs = 0;
        I3Hdr h;
        while (run_ && recvAll(fd, &h, sizeof h)) {
            if (h.magic != I3_MAGIC || h.size > (32u << 20)) return false;
            buf.resize(h.size);
            if (h.size && !recvAll(fd, buf.data(), h.size)) return false;
            lastRx_ = nowNs();
            switch (h.type) {
            case I3_CONFIG: {
                I3Config c{};
                if (h.size < sizeof c) return false;
                memcpy(&c, buf.data(), sizeof c);
                if (c.version != I3_NET_VERSION) {
                    setState(I3S_STOPPED, "La app y el programa del PC son de versiones distintas");
                    return true;
                }
                w_ = (int)c.width;
                h_ = (int)c.height;
                needKey = true;
                lastTs = 0;
                setState(I3S_STREAMING, "");
                break;
            }
            case I3_VIDEO: {
                stBytes_ += h.size;
                if (lastTs && h.ts > lastTs + 25000000ull) stGaps_++;   // al PC le ha faltado un fotograma
                lastTs = h.ts;
                hardware_ = dec->hardware();
                const bool key = h.flags & 1;
                if (idrWanted_.exchange(false)) needKey = true;
                if ((needKey && !key) || !dec->decode(buf.data(), buf.size(), key, h.frame, h.ts)) {
                    needKey = true;
                    ack(h.frame);   // descartado: que el PC no lo espere
                    if (nowNs() - lastIdr > 300000000ull) { lastIdr = nowNs(); control(I3_IDR); }
                } else needKey = false;
                break;
            }
            case I3_IDLE:
                clearFrames();
                setState(I3S_WAITING_GAME, std::string(buf.begin(), buf.end()));
                break;
            case I3_BYE:
                setState(I3S_STOPPED, std::string(buf.begin(), buf.end()));
                return true;
            case I3_PONG: {
                const uint64_t t = nowNs(), rtt = t - h.ts;
                target_ = (int)h.frame;
                // El reloj del PC, medido con el PING más rápido de los últimos segundos
                if (!haveOffset_ || rtt <= bestRtt_ || t - offsetAt_ > 15000000000ull) {
                    bestRtt_ = rtt;
                    offsetAt_ = t;
                    offset_ = (int64_t)h.sent - (int64_t)(h.ts + rtt / 2);
                    haveOffset_ = true;
                }
                break;
            }
            default: break;
            }
        }
        return false;
    }
    void onDecoded(void* img, uint32_t frame, uint64_t ts) {
        if (!img) { idrWanted_ = true; ack(frame); return; }
        if (!run_ || state_ != I3S_STREAMING) { Decoder::releaseImage(img); ack(frame); return; }
        std::lock_guard<std::mutex> l(frameMx_);
        pacer_.push({img, frame, ts});
    }

    void keepAlive() {
        while (pause(500)) {
            control(I3_PING, 0, nowNs());
            std::lock_guard<std::mutex> l(sockMx_);
            if (video_ >= 0 && nowNs() - lastRx_ > 5000000000ull) shutdown(video_, SHUT_RDWR);
        }
    }

    // ---- audio -----------------------------------------------------------------------
    void audioLoop() {
        while (run_) {
            if (state_ != I3S_STREAMING && state_ != I3S_WAITING_GAME) { if (!pause(100)) break; continue; }
            int fd = dial(host_, port_, 3000);
            if (fd >= 0 && publish(sound_, fd)) {
                const int rb = 64 * 1024;
                setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rb, sizeof rb);
                const char hello[] = "I3D1 audio\n";
                const uint32_t ses = session_;
                I3Hdr h;
                std::vector<int16_t> s;
                if (sendAll(fd, hello, sizeof hello - 1))
                    while (run_ && ses == session_ && recvAll(fd, &h, sizeof h) && h.magic == I3_MAGIC && h.size <= 65536) {
                        s.resize(h.size / 2);
                        if (!recvAll(fd, s.data(), s.size() * 2)) break;
                        if (h.type == I3_AUDIO) audio_.push(s.data(), (int)(s.size() / 2));
                    }
                unpublish(sound_);
            }
            if (!pause(500)) break;
        }
    }

    // ---- mando -------------------------------------------------------------------------
    void padLoop() {
        while (run_) {
            {
                std::unique_lock<std::mutex> l(padMx_);
                cv_.wait(l, [&] { return !run_ || padUsed_; });
            }
            if (!run_) break;
            int fd = dial(host_, port_, 3000);
            if (fd >= 0 && publish(pad_, fd)) {
                const char hello[] = "I3D1 pad\n";
                bool ok;
                {   // con padSendMx_, removePad() llega antes del saludo (y no se saluda) o después
                    std::lock_guard<std::mutex> s(padSendMx_);
                    I3Pad now;
                    { std::lock_guard<std::mutex> l(padMx_); padQ_.clear(); now = padState_; ok = padUsed_; }
                    ok = ok && sendAll(fd, hello, sizeof hello - 1) && sendAll(fd, &now, sizeof now);
                    padOpen_ = ok;
                }
                while (ok && run_) {
                    std::deque<I3Pad> q;
                    {
                        std::unique_lock<std::mutex> l(padMx_);
                        cv_.wait_for(l, std::chrono::milliseconds(500), [&] { return !run_ || !padUsed_ || !padQ_.empty(); });
                        q.swap(padQ_);
                    }
                    {
                        std::lock_guard<std::mutex> s(padSendMx_);
                        ok = ok && padOpen_;
                        for (auto& p : q) ok = ok && sendAll(fd, &p, sizeof p);
                    }
                    char c;
                    const ssize_t n = recv(fd, &c, 1, MSG_DONTWAIT);   // ¿ha cerrado el PC?
                    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) ok = false;
                }
                { std::lock_guard<std::mutex> s(padSendMx_); padOpen_ = false; }
                unpublish(pad_);
            }
            if (!pause(1000)) break;
        }
    }

    std::string host_;
    int port_ = I3_PORT, kbps_ = 0;
    std::atomic<bool> run_{false};
    std::vector<std::thread> threads_;

    std::mutex sockMx_;
    int video_ = -1, sound_ = -1, pad_ = -1;
    std::atomic<uint32_t> session_{0};
    std::atomic<uint64_t> lastRx_{0};

    std::mutex frameMx_;
    FramePacer<Frame> pacer_;

    std::mutex padMx_;
    std::condition_variable cv_;
    std::deque<I3Pad> padQ_;
    I3Pad padState_{I3_MAGIC, 0, 0, 0, 0, 0, 0, 0};
    bool padUsed_ = false;       // hay un mando en el iPhone (padMx_)
    std::mutex padSendMx_;       // escrituras en pad_. Se coge antes que padMx_ y sockMx_
    bool padOpen_ = false;       // el PC ya ha creado el mando virtual (padSendMx_)

    std::atomic<bool> haveOffset_{false};
    std::atomic<int64_t> offset_{0};
    uint64_t bestRtt_ = 0, offsetAt_ = 0;

    std::mutex statMx_;
    std::string msg_;
    I3Stats st_{};
    uint64_t statT_ = nowNs();
    double latSum_ = 0;
    int latN_ = 0;
    std::atomic<int> state_{I3S_STOPPED}, w_{0}, h_{0}, target_{0}, stShown_{0}, stRepeat_{0}, stGaps_{0}, stDropped_{0};
    std::atomic<bool> hardware_{false};
    int histPC_[10] = {}, histNet_[10] = {}, hist_ = 0;
    std::atomic<uint64_t> stBytes_{0};

public:
    std::atomic<bool> idrWanted_{false};
};

extern "C" {

I3Core* i3_create(void) { return new I3Core(); }
void i3_destroy(I3Core* c) { delete c; }
void i3_start(I3Core* c, const char* host, int port, int kbps) { c->start(host, port, kbps); }
void i3_stop(I3Core* c) { c->stop(); }
void i3_message(I3Core* c, char* buf, int len) { c->message(buf, len); }
void i3_stats(I3Core* c, I3Stats* s) { c->stats(s); }
void i3_set_smooth(I3Core* c, int on) { c->setSmooth(on != 0); }
void* i3_next_frame(I3Core* c) { return c->nextFrame(); }
void i3_request_idr(I3Core* c) { c->idrWanted_ = true; }
void i3_read_audio(I3Core* c, float* out, int frames) { c->audio_.pull(out, frames); }
void i3_send_pad(I3Core* c, const I3Pad* pad) { c->sendPad(*pad); }
void i3_remove_pad(I3Core* c) { c->removePad(); }
void i3_send_key(I3Core* c, int key, int hold_ms) { c->control(I3_KEY, (uint32_t)key, (uint64_t)hold_ms); }

// iOS sólo deja usar difusión (broadcast) con un permiso especial de Apple, así que se pregunta
// a las direcciones de la red una por una: son 254 paquetes diminutos.
int i3_discover(int port, int ms, char* buf, int len) {
    if (len > 0) buf[0] = 0;
    const int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return 0;
    noSigPipe(s);
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
    std::vector<uint32_t> nets;
    ifaddrs* list = nullptr;
    getifaddrs(&list);
    for (ifaddrs* i = list; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !(i->ifa_flags & IFF_UP)) continue;
        if (i->ifa_flags & IFF_POINTOPOINT) continue;   // datos móviles, VPN
        const uint32_t ip = ntohl(((sockaddr_in*)(void*)i->ifa_addr)->sin_addr.s_addr);
        nets.push_back((i->ifa_flags & IFF_LOOPBACK) ? 0 : ip);
    }
    if (list) freeifaddrs(list);
    const char q[] = "I3D1 discover";
    auto ask = [&](uint32_t ip) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)port);
        a.sin_addr.s_addr = htonl(ip);
        sendto(s, q, sizeof q - 1, 0, (sockaddr*)&a, sizeof a);
    };
    std::string out;
    int found = 0;
    std::vector<uint32_t> seen;
    auto listen = [&](int wait) {
        pollfd p{s, POLLIN, 0};
        while (poll(&p, 1, wait) > 0) {
            char b[1024];
            sockaddr_in a{};
            socklen_t sl = sizeof a;
            const ssize_t n = recvfrom(s, b, sizeof b, 0, (sockaddr*)&a, &sl);
            if (n <= 0) break;
            bool dup = false;
            for (uint32_t x : seen) dup |= x == a.sin_addr.s_addr;
            if (dup) continue;
            seen.push_back(a.sin_addr.s_addr);
            std::string l(b, (size_t)n);
            while (!l.empty() && l.back() == '\n') l.pop_back();
            char ip[32];
            inet_ntop(AF_INET, &a.sin_addr, ip, sizeof ip);
            out += std::string(ip) + " " + l + "\n";
            found++;
        }
    };
    const uint64_t end = nowNs() + (uint64_t)ms * 1000000ull;
    for (int round = 0; round < 2; round++) {   // dos vueltas: la primera a veces sólo despierta la tabla ARP
        for (uint32_t ip : nets) {
            if (!ip) { ask(INADDR_LOOPBACK); continue; }
            for (uint32_t k = 1; k < 255; k++) {
                if (((ip & 0xffffff00u) | k) != ip) ask((ip & 0xffffff00u) | k);
                if (k % 32 == 0) listen(2);
            }
        }
        listen(ms / 4);
    }
    while (nowNs() < end) listen(50);
    close(s);
    snprintf(buf, (size_t)len, "%s", out.c_str());
    return found;
}

int i3_request(const char* host, int port, const char* cmd, int timeout_ms, char* buf, int len) {
    if (len > 0) buf[0] = 0;
    const int fd = dial(host, port, std::min(timeout_ms, 3000));
    if (fd < 0) return 0;
    const std::string l = std::string("I3D1 ") + cmd + "\n";
    std::string out;
    const uint64_t end = nowNs() + (uint64_t)timeout_ms * 1000000ull;
    if (sendAll(fd, l.data(), l.size()))
        while (out.find('\n') == std::string::npos && nowNs() < end) {
            pollfd p{fd, POLLIN, 0};
            if (poll(&p, 1, 200) <= 0) continue;
            char b[1024];
            const ssize_t n = recv(fd, b, sizeof b, 0);
            if (n <= 0) break;
            out.append(b, (size_t)n);
        }
    close(fd);
    const size_t e = out.find('\n');
    if (e == std::string::npos) return 0;
    snprintf(buf, (size_t)len, "%s", out.substr(0, e).c_str());
    return 1;
}

}  // extern "C"
