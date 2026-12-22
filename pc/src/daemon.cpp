// iphone3dstreamd - recibe los pares estéreo del juego (capa stereo3d, versión iphone3d), los codifica
// en HEVC 3840x1080 con NVENC y los manda por Wi-Fi a la app del iPhone, que los saca por USB-C a las
// gafas. Audio aparte, en PCM. Derivado de kodistreamd (proyecto kodigamestreaming).
//
// Hilos:
//   principal  socket UNIX de la capa, conexiones de red, ACK/PING del iPhone
//   vídeo      copia CUDA -> NVENC -> TCP. Como mucho espera un fotograma: no se acumula retraso
//   audio      uno por conexión de audio (bloques de 5 ms)
//   mando      uno por conexión de mando: iPhone -> uinput
// Control de latencia: el iPhone confirma cada fotograma mostrado. Si hay demasiados en
// camino, el siguiente se descarta ANTES de codificar, así no se rompen referencias, y rate.h baja la tasa.
//
// Es independiente de gamestreamd (grabación y directo): otra conexión de la capa, otro codificador.

#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <csignal>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <vector>

static std::mutex g_errMx;
static std::string g_lastMsg;
static void LOG(const char* f, ...) {
    char b[1024];
    va_list v;
    va_start(v, f);
    vsnprintf(b, sizeof b, f, v);
    va_end(v);
    fprintf(stderr, "[iphone3dstreamd] %s\n", b);
    std::lock_guard<std::mutex> l(g_errMx);
    g_lastMsg = b;
}
static std::string lastMsg() { std::lock_guard<std::mutex> l(g_errMx); return g_lastMsg; }

#include "config.h"
#include "encoder.h"
#include "gamepad.h"
#include "gamestream_protocol.h"   // el de gamecapture: la capa habla igual con los dos servidores
#include "netproto.h"
#include "pulse_capture.h"
#include "rate.h"

#define CAPTURE_SOCKET "iphone3d-capture-v1"   // el de gamestreamd es GS_SOCKET_NAME
#define GS_REMOTE_KEY  100                     // sólo lo entiende la capa de capa/iphone3d.patch: {type, I3Key, ms}
static const uint32_t kEyeW = 1920, kEyeH = 1080;   // cada ojo; la imagen entera es 3840x1080

static std::atomic<bool> g_quit{false};
static const uint32_t kMaxInflight = 10;   // codificados y aún no mostrados (166 ms a 60 fps; incluye la reserva del iPhone)

static uint64_t nowNs() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

struct Config {
    int port = I3_PORT, bitrate = 0;
    std::string preset = "p4", audio = "auto", allow;
    bool twoPass = true, aq = true, adaptive = true, gamepad = true;
};
static Config loadCfg() {
    Config c;
    auto m = gs::loadConfig(gs::configPath());
    auto num = [&](const char* k, int& v) { if (m.count(k) && atoi(m[k].c_str()) >= 0) v = atoi(m[k].c_str()); };
    auto yes = [&](const char* k, bool& v) { if (m.count(k)) v = m[k] == "yes" || m[k] == "si" || m[k] == "sí" || m[k] == "1" || m[k] == "true"; };
    num("port", c.port);
    num("bitrate", c.bitrate);
    if (m.count("preset")) c.preset = m["preset"];
    if (m.count("audio")) c.audio = m["audio"];
    if (m.count("allow")) c.allow = m["allow"];
    yes("two_pass", c.twoPass);
    yes("aq", c.aq);
    yes("adaptive", c.adaptive);
    yes("gamepad", c.gamepad);
    return c;
}
// Sólo la red de casa (y este equipo); otras IP hay que ponerlas en "allow"
static bool allowed(const sockaddr_in& a, const Config& c) {
    const uint32_t ip = ntohl(a.sin_addr.s_addr);
    if ((ip >> 24) == 127 || (ip >> 24) == 10 || (ip >> 20) == 0xAC1 || (ip >> 16) == 0xC0A8 || (ip >> 16) == 0xA9FE) return true;
    char s[32];
    inet_ntop(AF_INET, &a.sin_addr, s, sizeof s);
    return (", " + c.allow + ",").find(std::string(s) + ",") != std::string::npos ||
           (" " + c.allow + " ").find(" " + std::string(s) + " ") != std::string::npos;
}

static bool sendAll(int fd, iovec* v, int n) {
    while (n > 0) {
        msghdr mh{};
        mh.msg_iov = v;
        mh.msg_iovlen = (size_t)n;
        ssize_t r = sendmsg(fd, &mh, MSG_NOSIGNAL);
        if (r < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        while (n > 0 && (size_t)r >= v->iov_len) { r -= (ssize_t)v->iov_len; v++; n--; }
        if (n > 0) { v->iov_base = (char*)v->iov_base + r; v->iov_len -= (size_t)r; }
    }
    return true;
}
static bool sendMsg(int fd, I3Type type, const void* data = nullptr, size_t size = 0, uint32_t frame = 0,
                    uint64_t ts = 0, uint16_t flags = 0) {
    I3Hdr h{I3_MAGIC, (uint16_t)type, flags, (uint32_t)size, frame, ts, nowNs()};
    iovec v[2] = {{&h, sizeof h}, {const_cast<void*>(data), size}};
    return sendAll(fd, v, size ? 2 : 1);
}

struct Game {                // un proceso con la capa cargada y con ventana Vulkan
    int fd = -1;
    std::string exe;
    int pid = 0;
    uint64_t seq = 0;
};
struct Conn {                // conexión TCP que aún no ha mandado su línea de saludo
    int fd = -1;
    sockaddr_in addr{};
    std::string line;
    uint64_t since = 0;
};

class Daemon {
public:
    int run() {
        cfg_ = loadCfg();
        unix_ = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        sockaddr_un a{};
        a.sun_family = AF_UNIX;
        const size_t n = strlen(CAPTURE_SOCKET);
        memcpy(a.sun_path + 1, CAPTURE_SOCKET, n);
        if (bind(unix_, (sockaddr*)&a, (socklen_t)(offsetof(sockaddr_un, sun_path) + 1 + n)) != 0 || listen(unix_, 16) != 0) {
            LOG("ya hay otro iphone3dstreamd en marcha (%s)", strerror(errno));
            return 1;
        }
        sockaddr_in s{};
        s.sin_family = AF_INET;
        s.sin_port = htons((uint16_t)cfg_.port);
        const int one = 1;
        tcp_ = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        setsockopt(tcp_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        udp_ = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (bind(tcp_, (sockaddr*)&s, sizeof s) != 0 || listen(tcp_, 8) != 0 || bind(udp_, (sockaddr*)&s, sizeof s) != 0) {
            LOG("no se puede abrir el puerto %d: %s", cfg_.port, strerror(errno));
            return 1;
        }
        LOG("escuchando en el puerto %d. Config: %s", cfg_.port, gs::configPath().c_str());
        videoThr_ = std::thread(&Daemon::videoLoop, this);

        uint64_t lastStats = nowNs();
        while (!g_quit) {
            std::vector<pollfd> p{{unix_, POLLIN, 0}, {tcp_, POLLIN, 0}, {udp_, POLLIN, 0}};
            if (tv_ >= 0) p.push_back({tv_, POLLIN, 0});
            for (auto& g : games_) p.push_back({g->fd, POLLIN, 0});
            for (auto& c : conns_) p.push_back({c.fd, POLLIN, 0});
            int r = poll(p.data(), p.size(), 250);
            if (r < 0 && errno != EINTR) break;
            if (tvDead_.exchange(false)) dropTv("se ha perdido la conexión");
            if (tv_ >= 0 && nowNs() - lastRx_ > 5000000000ull) dropTv("el iPhone no responde");
            for (size_t i = 0; r > 0 && i < p.size(); i++) {
                if (!p[i].revents) continue;
                const int fd = p[i].fd;
                if (fd == unix_) acceptGame();
                else if (fd == tcp_) acceptTcp();
                else if (fd == udp_) onUdp();
                else if (fd == tv_) { if (!readTv()) dropTv("la app ha cerrado la conexión"); }
                else if (Game* g = findGame(fd)) { if (!readGame(g)) dropGame(g); }
                else readConn(fd);
            }
            for (size_t i = 0; i < conns_.size();)   // saludos que no llegan
                if (nowNs() - conns_[i].since > 3000000000ull) { close(conns_[i].fd); conns_.erase(conns_.begin() + (long)i); } else i++;
            if (nowNs() - lastRate_ > 1000000000ull) { lastRate_ = nowNs(); rateTick(); }
            if (nowNs() - lastStats > 10000000000ull) { lastStats = nowNs(); logStats(); }
        }
        if (tv_ >= 0) { sendTv(I3_BYE, "El PC ha cerrado el servidor"); dropTv("saliendo"); }
        { std::lock_guard<std::mutex> l(mx_); quit_ = true; }
        cv_.notify_all();
        videoThr_.join();
        audioGen_++;
        while (audioThreads_ > 0 || padThreads_ > 0) usleep(10000);
        { std::lock_guard<std::mutex> l(padMx_); pad_.close(); }
        while (!games_.empty()) dropGame(games_.back().get());
        return 0;
    }

private:
    // ---- juegos (capa Vulkan) -----------------------------------------------
    Game* findGame(int fd) {
        for (auto& g : games_) if (g->fd == fd) return g.get();
        return nullptr;
    }
    void acceptGame() {
        int fd = accept4(unix_, nullptr, nullptr, SOCK_CLOEXEC);
        if (fd < 0) return;
        auto g = std::make_unique<Game>();
        g->fd = fd;
        g->seq = ++seq_;
        games_.push_back(std::move(g));
    }
    // Se pide imagen a todos los juegos conectados y se queda con el último que la manda: los
    // lanzadores y procesos auxiliares se conectan, pero no presentan fotogramas.
    void start(Game* g) {
        GsStart s{};
        s.type = GS_START;
        s.version = GS_PROTO_VERSION;
        s.fps = tvFps_;
        s.nstreams = 1;
        s.width[0] = kEyeW;
        s.height[0] = kEyeH;
        s.sbs_full_mask = 1;   // lado a lado completo: cada ojo a 1920x1080, sin comprimir
        send(g->fd, &s, sizeof s, MSG_NOSIGNAL | MSG_DONTWAIT);
    }
    void startAll() {
        if (!active_) {
            sendTv(I3_IDLE, "Esperando un juego");
            tvEpoch_++;          // el siguiente juego empieza un flujo nuevo (I3_CONFIG + IDR)
            cv_.notify_all();
        }
        for (auto& g : games_) if (g->pid) start(g.get());
    }
    static void stop(Game* g) {
        GsSimple s{GS_STOP};
        send(g->fd, &s, sizeof s, MSG_NOSIGNAL | MSG_DONTWAIT);
    }
    Game* newest() {
        Game* b = nullptr;
        for (auto& g : games_) if (g->pid && (!b || g->seq > b->seq)) b = g.get();
        return b;
    }
    void dropGame(Game* g) {
        if (g->pid) LOG("juego cerrado: %s (%d)", g->exe.c_str(), g->pid);
        const bool was = g == active_;
        if (was) { releaseImports(); active_ = nullptr; }
        close(g->fd);
        for (auto it = games_.begin(); it != games_.end(); ++it) if (it->get() == g) { games_.erase(it); break; }
        if (was && tv_ >= 0) startAll();
    }
    bool readGame(Game* g) {
        char buf[GS_MAX_MSG];
        alignas(cmsghdr) char cb[CMSG_SPACE(sizeof(int) * GS_MAX_SLOTS * GS_MAX_STREAMS)];
        iovec iov{buf, sizeof buf};
        msghdr mh{};
        mh.msg_iov = &iov;
        mh.msg_iovlen = 1;
        mh.msg_control = cb;
        mh.msg_controllen = sizeof cb;
        ssize_t n = recvmsg(g->fd, &mh, MSG_CMSG_CLOEXEC);
        if (n <= 0) return false;
        std::vector<int> fds;
        for (cmsghdr* c = CMSG_FIRSTHDR(&mh); c; c = CMSG_NXTHDR(&mh, c))
            if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
                int* q = (int*)CMSG_DATA(c);
                fds.assign(q, q + (c->cmsg_len - CMSG_LEN(0)) / sizeof(int));
            }
        uint32_t type = 0;
        if (n >= 4) memcpy(&type, buf, 4);
        auto as = [&](auto& s) { if ((size_t)n < sizeof s) return false; memcpy(&s, buf, sizeof s); return true; };
        if (GsHello h; type == GS_HELLO && as(h)) {
            h.exe[sizeof h.exe - 1] = 0;
            g->pid = h.pid;
            g->exe = h.exe;
            LOG("juego conectado: %s (pid %d)", h.exe, h.pid);
            if (tv_ >= 0) start(g);
        } else if (GsTextures t; type == GS_TEXTURES && as(t)) {
            onTextures(g, t, fds);
        } else if (GsFrame f; type == GS_FRAME && as(f)) {
            std::lock_guard<std::mutex> l(mx_);
            if (g != active_ || f.generation != gen_ || f.slot >= nslots_) release(g->fd, f.generation, f.slot);
            else {
                // Se guardan dos: si codificar uno se alarga (el chip también graba o emite), no se pierde el siguiente
                if (pending_.size() >= 2) { release(srcFd_, gen_, pending_.front().slot); pending_.pop_front(); skipped_++; }
                pending_.push_back({f.slot, f.ts_ns});
                cv_.notify_all();
            }
        }
        for (int fd : fds) if (fd >= 0) close(fd);
        return true;
    }
    static void release(int fd, uint32_t gen, uint32_t slot) {
        GsRelease r{GS_RELEASE, gen, slot};
        send(fd, &r, sizeof r, MSG_NOSIGNAL | MSG_DONTWAIT);
    }
    void releaseImports() {
        std::lock_guard<std::mutex> l(mx_);
        for (auto& i : imp_) i.release();
        nslots_ = 0;
        pending_.clear();
        srcFd_ = -1;
    }
    void onTextures(Game* g, const GsTextures& t, std::vector<int>& fds) {
        if (tv_ < 0) { stop(g); return; }
        if (active_ && active_ != g) {
            if (g->seq < active_->seq) { stop(g); return; }   // ya se ve uno más nuevo
            stop(active_);
        }
        releaseImports();
        if (active_ != g) LOG("capturando %s", g->exe.c_str());
        active_ = g;
        if (t.version != GS_PROTO_VERSION || t.nstreams != 1 || !t.nslots || t.nslots > GS_MAX_SLOTS || fds.size() != t.nslots) {
            fail("La capa 3D es de otra versión: vuelve a ejecutar install.sh en el PC");
            return;
        }
        if (!g_cuda.ensure(t.has_uuid, t.device_uuid)) { fail("CUDA: " + lastMsg()); return; }
        std::string why;
        {
            std::lock_guard<std::mutex> l(mx_);
            for (uint32_t i = 0; i < t.nslots; i++) {
                if (imp_[i].import(fds[i], t.alloc_size[0], (uint64_t)t.pitch[0] * t.height[0], t.dedicated)) fds[i] = -1;   // ahora es de CUDA
                else why = "No se pudo importar la memoria del juego: " + lastMsg();
            }
            gen_ = t.generation;
            nslots_ = t.nslots;
            srcW_ = (int)t.width[0];
            srcH_ = (int)t.height[0];
            srcPitch_ = t.pitch[0];
            srcFd_ = g->fd;
        }
        if (!why.empty()) { releaseImports(); fail(why); return; }
        LOG("captura a %ux%u (cada ojo %ux%u)", t.width[0], t.height[0], t.width[0] / 2, t.height[0]);
    }

    // ---- el iPhone (tv_) ----------------------------------------------------
    void sendTv(I3Type t, const std::string& s) {
        std::lock_guard<std::mutex> l(tvMx_);
        if (tv_ >= 0) sendMsg(tv_, t, s.data(), s.size());
    }
    void fail(const std::string& why) {
        LOG("%s", why.c_str());
        { std::lock_guard<std::mutex> l(g_errMx); error_ = why; }
        sendTv(I3_BYE, why);
        dropTv("error");
    }
    void dropTv(const char* why) {
        if (tv_ < 0) return;
        LOG("iPhone desconectado (%s)", why);
        logStats();
        shutdown(tv_, SHUT_RDWR);   // desbloquea al hilo de vídeo si estaba enviando
        {
            std::lock_guard<std::mutex> l(tvMx_);
            close(tv_);
            tv_ = -1;
            tvEpoch_++;
        }
        tvDead_ = false;
        audioGen_++;
        for (auto& g : games_) if (g->pid) stop(g.get());
        active_ = nullptr;
        releaseImports();
        cv_.notify_all();
    }
    bool readTv() {
        I3Hdr h;
        ssize_t n = recv(tv_, &h, sizeof h, MSG_WAITALL);
        if (n != (ssize_t)sizeof h || h.magic != I3_MAGIC || h.size) return false;
        lastRx_ = nowNs();
        if (h.type == I3_ACK) onAck(h.frame);
        else if (h.type == I3_IDR) { wantIdr_ = true; LOG("el iPhone pide un fotograma clave"); }
        else if (h.type == I3_KEY) {
            const uint32_t k[3] = {GS_REMOTE_KEY, h.frame, (uint32_t)std::min<uint64_t>(h.ts, 1000)};
            if (active_) send(active_->fd, k, sizeof k, MSG_NOSIGNAL | MSG_DONTWAIT);
        } else if (h.type == I3_PING) {
            // si el hilo de vídeo está enviando, no se le espera: ya habrá otro PING
            std::unique_lock<std::mutex> l(tvMx_, std::try_to_lock);
            if (l && !sendMsg(tv_, I3_PONG, nullptr, 0, (uint32_t)kbps_, h.ts)) return false;
        }
        return true;
    }

    // Retraso de cada fotograma desde que se envía hasta que el iPhone lo muestra: mide la Wi-Fi
    void onAck(uint32_t f) {
        if ((int32_t)(f - acked_) <= 0 || f - acked_ > 64 || (int32_t)(sent_ - f) < 0) return;
        acked_ = f;
        rttSum_ += (double)(nowNs() - sentAt_[f % 64]) / 1e6;
        rttN_++;
    }
    void rateTick() {
        const int n = rttN_, sk = (int)netSkipped_.exchange(0);
        const double rtt = n ? rttSum_ / n : 0;
        rttSum_ = 0;
        rttN_ = 0;
        if (tv_ < 0 || !active_) return;
        if (n) lastRtt_ = rtt;
        std::lock_guard<std::mutex> l(mx_);
        if (!cfg_.adaptive) return;
        if (int k = rate_.tick(sk, rtt, n)) {
            LOG("Wi-Fi: %d descartados, %.0f ms (normal %.0f): tasa a %d Mb/s", sk, rtt, rate_.base, k / 1000);
            kbps_ = k;
        }
    }

    static int opt(const std::string& l, const char* k, int d) {
        size_t p = l.find(std::string(" ") + k + "=");
        return p == std::string::npos ? d : atoi(l.c_str() + p + strlen(k) + 2);
    }
    void acceptTcp() {
        Conn c;
        socklen_t sl = sizeof c.addr;
        c.fd = accept4(tcp_, (sockaddr*)&c.addr, &sl, SOCK_CLOEXEC);
        if (c.fd < 0) return;
        if (!allowed(c.addr, cfg_)) { LOG("conexión rechazada de %s (añádela a \"allow\")", inet_ntoa(c.addr.sin_addr)); close(c.fd); return; }
        c.since = nowNs();
        conns_.push_back(c);
    }
    void readConn(int fd) {
        size_t i = 0;
        while (i < conns_.size() && conns_[i].fd != fd) i++;
        if (i == conns_.size()) return;
        Conn& c = conns_[i];
        char ch;
        ssize_t n;
        while ((n = recv(fd, &ch, 1, MSG_DONTWAIT)) == 1 && ch != '\n' && c.line.size() < 200) c.line += ch;
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
        const std::string l = c.line;
        const sockaddr_in addr = c.addr;
        conns_.erase(conns_.begin() + (long)i);
        if (n != 1 || l.compare(0, 5, "I3D1 ") != 0) { close(fd); return; }
        const std::string cmd = l.substr(5, l.find(' ', 5) - 5);
        if (cmd == "video") { newTv(fd, l, addr); return; }
        if (cmd == "audio") {
            tune(fd, 64 * 1024);
            audioThreads_++;
            std::thread(&Daemon::audioLoop, this, fd, audioGen_.load()).detach();
            return;
        }
        if (cmd == "pad") {
            tune(fd, 0);
            const timeval t{0, 500000};
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof t);
            padThreads_++;
            std::thread(&Daemon::padLoop, this, fd, ++padGen_).detach();
            return;
        }
        if (cmd == "gamestream") {   // puede tardar unos segundos (abre los destinos): en su hilo
            const std::string what = l.size() > 16 ? l.substr(16) : "status";
            std::thread([fd, what] {
                const std::string j = gamestream(what) + "\n";
                send(fd, j.data(), j.size(), MSG_NOSIGNAL);
                close(fd);
            }).detach();
            return;
        }
        if (cmd == "stop" && tv_ >= 0) { sendTv(I3_BYE, "Detenido desde el PC"); dropTv("detenido"); }
        if (cmd == "quit" && (ntohl(addr.sin_addr.s_addr) >> 24) == 127) g_quit = true;
        const std::string j = json() + "\n";
        send(fd, j.data(), j.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
        close(fd);
    }
    static void tune(int fd, int snd) {
        const int one = 1, tos = 0xB8;   // EF
        const timeval tv{2, 0};
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        setsockopt(fd, IPPROTO_IP, IP_TOS, &tos, sizeof tos);
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        if (snd) setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &snd, sizeof snd);
    }
    void newTv(int fd, const std::string& l, const sockaddr_in& a) {
        if (tv_ >= 0) { sendTv(I3_BYE, "Se ha conectado otro iPhone"); dropTv("sustituido"); }
        { std::lock_guard<std::mutex> l2(mx_); cfg_ = loadCfg(); }   // los cambios del archivo valen desde la siguiente conexión
        tune(fd, 0);
        const timeval rt{2, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &rt, sizeof rt);
        {
            std::lock_guard<std::mutex> l2(g_errMx);
            error_.clear();
        }
        {
            std::lock_guard<std::mutex> l2(mx_);
            tvFps_ = (uint32_t)std::clamp(opt(l, "fps", 60), 24, 60);
            const int k = opt(l, "bitrate", 0);
            kbps_ = std::clamp(k > 0 ? k : cfg_.bitrate > 0 ? cfg_.bitrate : 60000, 5000, 300000);
            rate_.reset(kbps_);
            acked_ = sent_ = 0;
            skipped_ = netSkipped_ = 0;
        }
        {
            std::lock_guard<std::mutex> l2(tvMx_);
            tv_ = fd;
            tvEpoch_++;
        }
        lastRx_ = nowNs();
        LOG("iPhone conectado: %s, hasta %d Mb/s", inet_ntoa(a.sin_addr), kbps_ / 1000);
        startAll();
    }

    // ---- estado -------------------------------------------------------------
    static std::string esc(const std::string& s) {
        std::string r;
        for (char c : s) {
            if (c == '"' || c == '\\') r += '\\';
            r += (unsigned char)c < 32 ? ' ' : c;
        }
        return r;
    }
    std::string json() {
        char host[128] = "PC";
        gethostname(host, sizeof host - 1);
        Game* g = active_ ? active_ : newest();
        std::string e;
        { std::lock_guard<std::mutex> l(g_errMx); e = error_; }
        return "{\"app\":\"iphone3d\",\"version\":" + std::to_string(I3_NET_VERSION) + ",\"name\":\"" + esc(host) +
               "\",\"port\":" + std::to_string(cfg_.port) + ",\"game\":\"" + esc(g ? g->exe : "") +
               "\",\"gamepad\":" + (cfg_.gamepad && access("/dev/uinput", W_OK) == 0 ? "true" : "false") + ",\"streaming\":" + (tv_ >= 0 && active_ ? "true" : "false") + ",\"error\":\"" + esc(e) + "\"}";
    }
    // Una orden a gamestreamd (proyecto gamecapture), como hace "gamestreamd start|stop|status"
    static std::string gamestream(const std::string& what) {
        auto res = [](bool ok, bool live, const std::string& t) {
            return std::string("{\"ok\":") + (ok ? "true" : "false") + ",\"live\":" + (live ? "true" : "false") + ",\"text\":\"" + esc(t) + "\"}";
        };
        int s = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
        sockaddr_un a{};
        a.sun_family = AF_UNIX;
        const size_t n = strlen(GS_SOCKET_NAME);
        memcpy(a.sun_path + 1, GS_SOCKET_NAME, n);
        if (connect(s, (sockaddr*)&a, (socklen_t)(offsetof(sockaddr_un, sun_path) + 1 + n)) != 0) {
            close(s);
            return res(false, false, "gamestreamd no está en marcha en el PC");
        }
        GsHello h{};
        h.type = GS_HELLO;
        h.version = GS_PROTO_VERSION;
        h.pid = getpid();
        h.role = GS_ROLE_CTL;
        strcpy(h.exe, "iphone3d");
        send(s, &h, sizeof h, MSG_NOSIGNAL);
        auto ask = [&](uint32_t cmd, std::string& t) {
            GsCtl c{GS_CTL, cmd};
            send(s, &c, sizeof c, MSG_NOSIGNAL);
            pollfd p{s, POLLIN, 0};
            GsCtlReply r{};
            if (poll(&p, 1, 12000) <= 0 || recv(s, &r, sizeof r, 0) <= 0) { t = "gamestreamd no contesta"; return false; }
            r.text[sizeof r.text - 1] = 0;
            t = r.text;
            return true;
        };
        std::string t, st;
        bool ok = true;
        if (what == "start" || what == "stop") {
            ok = ask(what == "start" ? GS_CTL_START : GS_CTL_STOP, t);
            if (ok && what == "start") {
                ok = t.compare(0, 13, "no se pudo in") != 0;
                LOG("gamestream: %s", t.c_str());
            }
        }
        const bool got = ask(GS_CTL_STATUS, st);
        close(s);
        return res(ok && got, st.find("EN DIRECTO") != std::string::npos, t.empty() ? st : t);
    }
    void onUdp() {
        char b[64];
        sockaddr_in a{};
        socklen_t sl = sizeof a;
        ssize_t n = recvfrom(udp_, b, sizeof b, 0, (sockaddr*)&a, &sl);
        if (n < 13 || memcmp(b, "I3D1 discover", 13) || !allowed(a, cfg_)) return;
        const std::string j = json() + "\n";
        sendto(udp_, j.data(), j.size(), 0, (sockaddr*)&a, sl);
    }
    void logStats() {
        const uint32_t n = stN_.exchange(0);
        const uint64_t enc = stEnc_.exchange(0), snd = stSend_.exchange(0), by = stBytes_.exchange(0), t = nowNs();
        const uint32_t sk = skipped_.exchange(0);
        const double secs = (double)(t - stT0_) / 1e9;
        stT0_ = t;
        if (n && secs > 0.1) LOG("%.1f fps, %.1f Mb/s, codificar %.1f ms, enviar %.1f ms, hasta mostrarlo %.0f ms, descartados %u", n / secs, (double)by * 8 / secs / 1e6,
                   (double)enc / n / 1e6, (double)snd / n / 1e6, lastRtt_, sk);
    }

    // ---- hilo de vídeo --------------------------------------------------------
    void videoLoop() {
        Encoder enc;
        bool open = false;
        uint32_t epoch = 0;
        int w = 0, h = 0, kbps = 0;
        std::vector<uint8_t> out;
        while (true) {
            uint64_t ts = 0;
            const uint64_t t0 = [&] {
                std::unique_lock<std::mutex> l(mx_);
                cv_.wait(l, [&] { return quit_ || !pending_.empty() || (open && tvEpoch_ != epoch); });
                return nowNs();
            }();
            if (quit_) break;
            if (open && tvEpoch_ != epoch) { enc.close(); open = false; }   // otra conexión, u otro ritmo/tasa
            EncCfg ec;
            {
                std::unique_lock<std::mutex> l(mx_);
                if (pending_.empty()) continue;
                const Pending cur = pending_.front();
                const uint32_t slot = cur.slot;
                pending_.pop_front();
                auto done = [&] { release(srcFd_, gen_, slot); };
                if (tv_ < 0) { done(); continue; }
                if (sent_ - acked_ >= kMaxInflight) { done(); skipped_++; netSkipped_++; continue; }   // la Wi-Fi va atrasada
                if (!open || srcW_ != w || srcH_ != h) {
                    if (open) enc.close();
                    open = false;
                    epoch = tvEpoch_;
                    ec.w = w = srcW_;
                    ec.h = h = srcH_;
                    ec.fps = (int)tvFps_;
                    ec.kbps = kbps = kbps_;
                    ec.preset = cfg_.preset;
                    ec.twoPass = cfg_.twoPass;
                    ec.aq = cfg_.aq;
                    if (!enc.open(ec)) {
                        done();
                        l.unlock();
                        const std::string why = "NVENC: " + lastMsg();
                        { std::lock_guard<std::mutex> l2(g_errMx); error_ = why; }
                        sendTv(I3_BYE, why);
                        tvDead_ = true;
                        usleep(300000);
                        continue;
                    }
                    open = true;
                    wantIdr_ = true;
                    LOG("codificando HEVC %dx%d a %d fps, %d Mb/s (%s)", w, h, ec.fps, ec.kbps / 1000, ec.preset.c_str());
                    I3Config kc{I3_NET_VERSION, (uint32_t)w, (uint32_t)h, (uint32_t)ec.fps};
                    std::lock_guard<std::mutex> l2(tvMx_);
                    if (tv_ >= 0 && !sendMsg(tv_, I3_CONFIG, &kc, sizeof kc)) tvDead_ = true;
                }
                if (kbps_ != kbps) {
                    kbps = kbps_;
                    enc.reconfigure(kbps);
                }
                ts = cur.ts;
                const bool ok = enc.upload(imp_[slot], srcPitch_);
                done();   // el juego recupera su buffer antes de codificar
                if (!ok) continue;
            }
            bool key = false;
            const bool idr = wantIdr_.exchange(false);
            if (!enc.encode(idr, out, key)) { enc.close(); open = false; continue; }
            if (out.empty()) continue;
            const uint64_t t1 = nowNs();
            {
                std::lock_guard<std::mutex> l(tvMx_);
                if (tv_ < 0 || tvEpoch_ != epoch) continue;
                const uint32_t f = sent_ + 1;
                sentAt_[f % 64] = nowNs();
                sent_ = f;
                if (!sendMsg(tv_, I3_VIDEO, out.data(), out.size(), f, ts, key)) { tvDead_ = true; continue; }
            }
            const uint64_t t2 = nowNs();
            stN_++;
            stEnc_ += t1 - t0;
            stSend_ += t2 - t1;
            stBytes_ += out.size();
        }
        if (open) enc.close();
    }

    // ---- hilo de audio --------------------------------------------------------
    void audioLoop(int fd, uint32_t gen) {
        const int kFrames = 240;   // 5 ms
        PulseCapture pc;
        std::string err;
        std::string dev;
        { std::lock_guard<std::mutex> l(mx_); dev = cfg_.audio; }
        if (dev == "none" || !pc.open(dev, err)) {
            if (dev != "none") LOG("sin audio: %s", err.c_str());
            for (int i = 0; i < 50 && gen == audioGen_ && !g_quit; i++) usleep(100000);   // el iPhone vuelve a probar al cerrar
        } else {
            LOG("audio: %s", pc.device.c_str());
            std::vector<float> f(kFrames * 2);
            std::vector<int16_t> s(kFrames * 2);
            while (gen == audioGen_ && !g_quit && pc.read(f.data(), kFrames)) {
                for (size_t i = 0; i < s.size(); i++) s[i] = (int16_t)std::lrintf(std::clamp(f[i], -1.f, 1.f) * 32767.f);
                if (!sendMsg(fd, I3_AUDIO, s.data(), s.size() * 2, 0, nowNs() - pc.latencyUs() * 1000)) break;
            }
        }
        close(fd);
        audioThreads_--;
    }

    // ---- hilo del mando ---------------------------------------------------------
    void padLoop(int fd, uint32_t gen) {
        bool on;
        { std::lock_guard<std::mutex> l(mx_); on = cfg_.gamepad; }
        if (on) {
            std::lock_guard<std::mutex> l(padMx_);
            on = pad_.open();
        }
        I3Pad p;
        size_t got = 0;
        bool removed = false;
        // Sin mando virtual se sigue leyendo (y tirando) lo que llega: si no, el iPhone reconectaría sin parar
        while (!g_quit && gen == padGen_) {
            ssize_t n = recv(fd, (char*)&p + got, sizeof p - got, 0);
            if (n < 0 && (errno == EAGAIN || errno == EINTR)) continue;
            if (n <= 0) break;
            if ((got += (size_t)n) < sizeof p) continue;
            got = 0;
            if (p.magic != I3_MAGIC) break;
            if (p.buttons & I3_PAD_REMOVE) { removed = true; break; }
            std::lock_guard<std::mutex> l(padMx_);
            if (on && gen == padGen_) pad_.set(p);
        }
        close(fd);
        {
            std::lock_guard<std::mutex> l(padMx_);
            if (gen == padGen_) pad_.release();
        }
        // Si se ha cortado la Wi-Fi, el mando sigue enchufado un rato y el juego no nota nada. Si el iPhone
        // lo ha soltado a propósito, se quita ya: el mando de verdad puede estar conectándose al PC
        for (int i = 0; on && !removed && i < 600 && gen == padGen_ && !g_quit; i++) usleep(100000);
        {
            std::lock_guard<std::mutex> l(padMx_);
            if (gen == padGen_) pad_.close();
        }
        padThreads_--;
    }

    Config cfg_;
    int unix_ = -1, tcp_ = -1, udp_ = -1;
    std::vector<std::unique_ptr<Game>> games_;
    std::vector<Conn> conns_;
    Game* active_ = nullptr;
    uint64_t seq_ = 0;
    std::string error_;   // (g_errMx)

    std::mutex tvMx_;             // escrituras en tv_
    std::atomic<int> tv_{-1};
    std::atomic<uint32_t> tvEpoch_{0};
    std::atomic<bool> tvDead_{false}, wantIdr_{false};
    std::atomic<uint32_t> tvFps_{60}, sent_{0}, acked_{0}, skipped_{0}, netSkipped_{0};
    std::atomic<int> kbps_{60000};             // la tasa de ahora (rate.h la mueve entre un mínimo y la elegida)
    std::atomic<uint64_t> sentAt_[64] = {};
    RateCtl rate_;                             // (mx_)
    double rttSum_ = 0, lastRtt_ = 0;
    int rttN_ = 0;
    uint64_t lastRate_ = 0;
    uint64_t lastRx_ = 0;          // último mensaje del iPhone (manda un PING cada medio segundo)

    std::mutex mx_;               // origen de vídeo: imports, pending. Orden: mx_ antes que tvMx_
    std::condition_variable cv_;
    Import imp_[GS_MAX_SLOTS];
    uint32_t gen_ = 0, nslots_ = 0, srcPitch_ = 0;
    int srcW_ = 0, srcH_ = 0, srcFd_ = -1;
    struct Pending { uint32_t slot; uint64_t ts; };
    std::deque<Pending> pending_;             // listos para codificar, el más viejo primero (máximo 2)
    std::atomic<bool> quit_{false};
    std::thread videoThr_;

    std::atomic<uint32_t> audioGen_{0};
    std::atomic<int> audioThreads_{0}, padThreads_{0};
    std::atomic<uint32_t> padGen_{0};
    std::mutex padMx_;
    VirtualPad pad_;                           // (padMx_)
    std::atomic<uint32_t> stN_{0};
    std::atomic<uint64_t> stEnc_{0}, stSend_{0}, stBytes_{0};
    uint64_t stT0_ = nowNs();
};

static int ctl(const std::string& cmd) {
    const int port = loadCfg().port;
    int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(s, (sockaddr*)&a, sizeof a) != 0) { fprintf(stderr, "iphone3dstreamd no está en marcha\n"); return 1; }
    const std::string l = "I3D1 " + cmd + "\n";
    if (send(s, l.data(), l.size(), MSG_NOSIGNAL) < 0) return 1;
    char b[2048];
    ssize_t n;
    while ((n = recv(s, b, sizeof b, 0)) > 0) fwrite(b, 1, (size_t)n, stdout);
    return 0;
}

int main(int argc, char** argv) {
    const std::string a = argc > 1 ? argv[1] : "";
    if (a == "status" || a == "stop" || a == "quit") return ctl(a);
    if (!a.empty()) {
        puts("uso: iphone3dstreamd            servidor (normalmente lo arranca systemd)\n"
             "     iphone3dstreamd status     estado\n"
             "     iphone3dstreamd stop       corta la emisión al iPhone\n"
             "     iphone3dstreamd quit       cierra el servidor");
        return a == "--help" || a == "-h" ? 0 : 1;
    }
    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa{};
    sa.sa_handler = [](int) { g_quit = true; };
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);
    static Daemon d;
    return d.run();
}
