// CUDA (importar la memoria del juego) + NVENC HEVC de latencia ultrabaja.
// Todo con dlopen y las cabeceras de third_party: no depende del FFmpeg de la distro.
#pragma once
#include "dynlink_cuda.h"
#include "nvEncodeAPI.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <dlfcn.h>
#include <string>
#include <type_traits>
#include <vector>

#ifndef CUDA_EXTERNAL_MEMORY_DEDICATED
#define CUDA_EXTERNAL_MEMORY_DEDICATED 0x1
#endif

struct EncCfg {
    int w = 0, h = 0, fps = 60, kbps = 80000;
    std::string preset = "p4";
    bool twoPass = true, aq = true;
};

#ifdef I3_FAKE_ENC   // SÓLO PRUEBAS sin GPU NVIDIA: vídeo sintético con un codificador por software
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
}
extern "C" {
#include <libswscale/swscale.h>
}
#include <sys/mman.h>
#include <sys/stat.h>
struct Cuda {
    bool ensure(bool, const uint8_t*) { return true; }
};
static Cuda g_cuda;
struct Import {   // con lavapipe (Vulkan por software) la memoria exportada es un memfd: se puede leer
    uint8_t* map = nullptr;
    size_t len = 0, off = 0;
    bool import(int fd, uint64_t, uint64_t bytes, bool) {
        struct stat st{};
        fstat(fd, &st);
        if ((uint64_t)st.st_size >= bytes) {
            void* p = mmap(nullptr, (size_t)st.st_size, PROT_READ, MAP_SHARED, fd, 0);
            if (p != MAP_FAILED) { map = (uint8_t*)p; len = (size_t)st.st_size; off = atoi(getenv("I3_FAKE_OFF") ? getenv("I3_FAKE_OFF") : "0"); }
        }
        close(fd);
        return true;
    }
    void release() { if (map) munmap(map, len); map = nullptr; }
};
class Encoder {
public:
    bool open(const EncCfg& c) {
        const AVCodec* k = avcodec_find_encoder_by_name("libx265");
        ctx_ = avcodec_alloc_context3(k);
        ctx_->width = c.w; ctx_->height = c.h; ctx_->pix_fmt = AV_PIX_FMT_YUV420P;
        ctx_->time_base = {1, c.fps}; ctx_->framerate = {c.fps, 1};
        ctx_->bit_rate = (int64_t)c.kbps * 1000; ctx_->gop_size = 100000; ctx_->max_b_frames = 0;
        ctx_->colorspace = AVCOL_SPC_BT470BG;
        av_opt_set(ctx_->priv_data, "preset", "ultrafast", 0);
        av_opt_set(ctx_->priv_data, "tune", "zerolatency", 0);
        av_opt_set(ctx_->priv_data, "forced-idr", "1", 0);
        av_opt_set(ctx_->priv_data, "x265-params", "repeat-headers=1:log-level=error", 0);
        sws_ = sws_getContext(c.w, c.h, AV_PIX_FMT_BGRA, c.w, c.h, AV_PIX_FMT_YUV420P, SWS_POINT, nullptr, nullptr, nullptr);
        f_ = av_frame_alloc();
        f_->format = AV_PIX_FMT_YUV420P; f_->width = c.w; f_->height = c.h;
        av_frame_get_buffer(f_, 0);
        return avcodec_open2(ctx_, k, nullptr) >= 0;
    }
    bool reconfigure(int) { return true; }
    bool upload(const Import& i, size_t pitch) {
        av_frame_make_writable(f_);
        if (i.map) {
            const uint8_t* src[1] = {i.map + i.off};
            const int st[1] = {(int)pitch};
            sws_scale(sws_, src, st, 0, f_->height, f_->data, f_->linesize);
        } else {
            for (int y = 0; y < f_->height; y++) memset(f_->data[0] + y * f_->linesize[0], 16 + (int)((y / 2 + n_ * 2) % 220), (size_t)f_->width);
        }
        return true;
    }
    bool encode(bool idr, std::vector<uint8_t>& out, bool& key) {
        f_->pts = n_++;
        f_->pict_type = idr ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
        avcodec_send_frame(ctx_, f_);
        AVPacket* p = av_packet_alloc();
        out.clear();
        if (avcodec_receive_packet(ctx_, p) >= 0) { out.assign(p->data, p->data + p->size); key = p->flags & AV_PKT_FLAG_KEY; }
        av_packet_free(&p);
        return true;
    }
    void close() { avcodec_free_context(&ctx_); av_frame_free(&f_); sws_freeContext(sws_); sws_ = nullptr; }
private:
    AVCodecContext* ctx_ = nullptr;
    AVFrame* f_ = nullptr;
    SwsContext* sws_ = nullptr;
    int64_t n_ = 0;
};
#else

struct Cuda {
    void* lib = nullptr;
    tcuInit* cuInit = nullptr;
    tcuDeviceGetCount* cuDeviceGetCount = nullptr;
    tcuDeviceGet* cuDeviceGet = nullptr;
    tcuDeviceGetUuid* cuDeviceGetUuid = nullptr;
    tcuDevicePrimaryCtxRetain* cuDevicePrimaryCtxRetain = nullptr;
    tcuDevicePrimaryCtxRelease* cuDevicePrimaryCtxRelease = nullptr;
    tcuCtxPushCurrent_v2* cuCtxPushCurrent = nullptr;
    tcuCtxPopCurrent_v2* cuCtxPopCurrent = nullptr;
    tcuMemAllocPitch_v2* cuMemAllocPitch = nullptr;
    tcuMemFree_v2* cuMemFree = nullptr;
    tcuMemcpy2D_v2* cuMemcpy2D = nullptr;
    tcuStreamSynchronize* cuStreamSynchronize = nullptr;
    tcuImportExternalMemory* cuImportExternalMemory = nullptr;
    tcuExternalMemoryGetMappedBuffer* cuExternalMemoryGetMappedBuffer = nullptr;
    tcuDestroyExternalMemory* cuDestroyExternalMemory = nullptr;
    tcuGetErrorName* cuGetErrorName = nullptr;
    CUcontext ctx = nullptr;
    CUdevice dev = 0;
    uint8_t uuid[16]{};

    bool load() {
        if (lib) return true;
        lib = dlopen("libcuda.so.1", RTLD_NOW);
        if (!lib) { LOG("no se pudo cargar libcuda.so.1 (¿driver NVIDIA?)"); return false; }
        bool ok = true;
        auto sym = [&](auto& fn, const char* name) {
            fn = (std::remove_reference_t<decltype(fn)>)dlsym(lib, name);
            if (!fn) { LOG("libcuda sin %s", name); ok = false; }
        };
        sym(cuInit, "cuInit");
        sym(cuDeviceGetCount, "cuDeviceGetCount");
        sym(cuDeviceGet, "cuDeviceGet");
        sym(cuDeviceGetUuid, "cuDeviceGetUuid");
        sym(cuDevicePrimaryCtxRetain, "cuDevicePrimaryCtxRetain");
        sym(cuDevicePrimaryCtxRelease, "cuDevicePrimaryCtxRelease");
        sym(cuCtxPushCurrent, "cuCtxPushCurrent_v2");
        sym(cuCtxPopCurrent, "cuCtxPopCurrent_v2");
        sym(cuMemAllocPitch, "cuMemAllocPitch_v2");
        sym(cuMemFree, "cuMemFree_v2");
        sym(cuMemcpy2D, "cuMemcpy2D_v2");
        sym(cuStreamSynchronize, "cuStreamSynchronize");
        sym(cuImportExternalMemory, "cuImportExternalMemory");
        sym(cuExternalMemoryGetMappedBuffer, "cuExternalMemoryGetMappedBuffer");
        sym(cuDestroyExternalMemory, "cuDestroyExternalMemory");
        sym(cuGetErrorName, "cuGetErrorName");
        if (!ok) { dlclose(lib); lib = nullptr; }
        return ok;
    }
    const char* err(CUresult r) {
        const char* n = nullptr;
        if (cuGetErrorName) cuGetErrorName(r, &n);
        return n ? n : "?";
    }
    // Contexto en la misma GPU en la que corre el juego. Se elige una sola vez.
    bool ensure(bool hasUuid, const uint8_t* want) {
        if (ctx && (!hasUuid || !memcmp(uuid, want, 16))) return true;
        if (ctx) { LOG("el juego usa otra GPU distinta de la inicial: reinicia iphone3dstreamd"); return false; }
        if (!load()) return false;
        CUresult r = cuInit(0);
        if (r != CUDA_SUCCESS) { LOG("cuInit: %s", err(r)); return false; }
        int n = 0, idx = hasUuid ? -1 : 0;
        cuDeviceGetCount(&n);
        for (int i = 0; hasUuid && i < n && idx < 0; i++) {
            CUdevice d;
            CUuuid u;
            cuDeviceGet(&d, i);
            if (cuDeviceGetUuid(&u, d) == CUDA_SUCCESS && !memcmp(u.bytes, want, 16)) idx = i;
        }
        if (idx < 0) { LOG("el juego no se ejecuta en una GPU NVIDIA visible por CUDA"); return false; }
        if (hasUuid) memcpy(uuid, want, 16);
        cuDeviceGet(&dev, idx);
        if ((r = cuDevicePrimaryCtxRetain(&ctx, dev)) != CUDA_SUCCESS) { LOG("contexto CUDA: %s", err(r)); ctx = nullptr; return false; }
        LOG("CUDA listo en GPU %d", idx);
        return true;
    }
    void push() { cuCtxPushCurrent(ctx); }
    void pop() { CUcontext d; cuCtxPopCurrent(&d); }
};
static Cuda g_cuda;

// Un buffer del juego visto desde CUDA
struct Import {
    CUexternalMemory ext = nullptr;
    CUdeviceptr ptr = 0;
    // true si CUDA se ha quedado el fd
    bool import(int fd, uint64_t alloc, uint64_t bytes, bool dedicated) {
        CUDA_EXTERNAL_MEMORY_HANDLE_DESC d{};
        d.type = CU_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD;
        d.handle.fd = fd;
        d.size = alloc;
        d.flags = dedicated ? CUDA_EXTERNAL_MEMORY_DEDICATED : 0;
        g_cuda.push();
        CUresult r = g_cuda.cuImportExternalMemory(&ext, &d);
        bool taken = r == CUDA_SUCCESS;
        if (taken) {
            CUDA_EXTERNAL_MEMORY_BUFFER_DESC b{};
            b.size = bytes;
            r = g_cuda.cuExternalMemoryGetMappedBuffer(&ptr, ext, &b);
        } else ext = nullptr;
        if (r != CUDA_SUCCESS) { LOG("importar la memoria del juego: %s", g_cuda.err(r)); ptr = 0; }
        g_cuda.pop();
        return taken;
    }
    void release() {
        if (!ext && !ptr) return;
        g_cuda.push();
        if (ptr) g_cuda.cuMemFree(ptr);
        if (ext) g_cuda.cuDestroyExternalMemory(ext);
        g_cuda.pop();
        ptr = 0; ext = nullptr;
    }
};

class Encoder {
public:
    bool open(const EncCfg& c) {
        w_ = c.w; h_ = c.h;
        lib_ = dlopen("libnvidia-encode.so.1", RTLD_NOW);
        if (!lib_) { LOG("no se pudo cargar libnvidia-encode.so.1 (¿driver NVIDIA completo?)"); return false; }
        auto getMax = (NVENCSTATUS(NVENCAPI*)(uint32_t*))dlsym(lib_, "NvEncodeAPIGetMaxSupportedVersion");
        auto create = (NVENCSTATUS(NVENCAPI*)(NV_ENCODE_API_FUNCTION_LIST*))dlsym(lib_, "NvEncodeAPICreateInstance");
        uint32_t maxv = 0;
        if (!getMax || !create) { LOG("libnvidia-encode incompleta"); return false; }
        getMax(&maxv);
        if (maxv < ((NVENCAPI_MAJOR_VERSION << 4) | NVENCAPI_MINOR_VERSION)) { LOG("driver NVIDIA demasiado antiguo (hace falta >= 520)"); return false; }
        fl_ = {};
        fl_.version = NV_ENCODE_API_FUNCTION_LIST_VER;
        if (create(&fl_) != NV_ENC_SUCCESS) { LOG("NvEncodeAPICreateInstance falló"); return false; }
        g_cuda.push();
        bool ok = setup(c);
        g_cuda.pop();
        if (!ok) close();
        return ok;
    }

    // Copia el fotograma del juego a la superficie de NVENC y espera a que acabe
    // (décimas de ms): así el buffer vuelve al juego antes de codificar.
    bool upload(const Import& src, size_t srcPitch) {
        if (!src.ptr) return false;
        CUDA_MEMCPY2D cp{};
        cp.srcMemoryType = cp.dstMemoryType = CU_MEMORYTYPE_DEVICE;
        cp.srcDevice = src.ptr;
        cp.srcPitch = srcPitch;
        cp.dstDevice = buf_;
        cp.dstPitch = pitch_;
        cp.WidthInBytes = (size_t)w_ * 4;
        cp.Height = (size_t)h_;
        g_cuda.push();
        CUresult r = g_cuda.cuMemcpy2D(&cp);
        if (r == CUDA_SUCCESS) r = g_cuda.cuStreamSynchronize(nullptr);   // la copia VRAM->VRAM es asíncrona
        g_cuda.pop();
        if (r != CUDA_SUCCESS) LOG("copia CUDA: %s", g_cuda.err(r));
        return r == CUDA_SUCCESS;
    }

    bool encode(bool idr, std::vector<uint8_t>& out, bool& key) {
        g_cuda.push();
        bool ok = false;
        NV_ENC_MAP_INPUT_RESOURCE mr{};
        mr.version = NV_ENC_MAP_INPUT_RESOURCE_VER;
        mr.registeredResource = reg_;
        if (check(fl_.nvEncMapInputResource(enc_, &mr), "map")) {
            NV_ENC_PIC_PARAMS pp{};
            pp.version = NV_ENC_PIC_PARAMS_VER;
            pp.inputWidth = (uint32_t)w_;
            pp.inputHeight = (uint32_t)h_;
            pp.inputPitch = (uint32_t)pitch_;
            pp.inputBuffer = mr.mappedResource;
            pp.bufferFmt = mr.mappedBufferFmt;
            pp.outputBitstream = bs_;
            pp.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
            pp.inputTimeStamp = pp.frameIdx = frame_;
            if (idr || frame_ == 0) pp.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
            frame_++;
            if (check(fl_.nvEncEncodePicture(enc_, &pp), "codificar")) {
                NV_ENC_LOCK_BITSTREAM lb{};
                lb.version = NV_ENC_LOCK_BITSTREAM_VER;
                lb.outputBitstream = bs_;
                if (check(fl_.nvEncLockBitstream(enc_, &lb), "lock")) {
                    out.assign((uint8_t*)lb.bitstreamBufferPtr, (uint8_t*)lb.bitstreamBufferPtr + lb.bitstreamSizeInBytes);
                    key = lb.pictureType == NV_ENC_PIC_TYPE_IDR;
                    fl_.nvEncUnlockBitstream(enc_, bs_);
                    ok = true;
                }
            }
            fl_.nvEncUnmapInputResource(enc_, mr.mappedResource);
        }
        g_cuda.pop();
        return ok;
    }

    // Cambia la tasa sin cortar el flujo ni pedir un fotograma clave
    bool reconfigure(int kbps) {
        if (!enc_ || !fl_.nvEncReconfigureEncoder) return false;
        setRate(kbps);
        NV_ENC_RECONFIGURE_PARAMS rp{};
        rp.version = NV_ENC_RECONFIGURE_PARAMS_VER;
        rp.reInitEncodeParams = init_;
        rp.reInitEncodeParams.encodeConfig = &conf_;
        g_cuda.push();
        const bool ok = check(fl_.nvEncReconfigureEncoder(enc_, &rp), "cambiar la tasa");
        g_cuda.pop();
        return ok;
    }

    void close() {
        if (enc_) {
            g_cuda.push();
            if (reg_) fl_.nvEncUnregisterResource(enc_, reg_);
            if (bs_) fl_.nvEncDestroyBitstreamBuffer(enc_, bs_);
            fl_.nvEncDestroyEncoder(enc_);
            if (buf_) g_cuda.cuMemFree(buf_);
            g_cuda.pop();
        }
        enc_ = nullptr; reg_ = nullptr; bs_ = nullptr; buf_ = 0; frame_ = 0;
    }

private:
    bool check(NVENCSTATUS st, const char* what) {
        if (st == NV_ENC_SUCCESS) return true;
        const char* msg = enc_ && fl_.nvEncGetLastErrorString ? fl_.nvEncGetLastErrorString(enc_) : "";
        LOG("NVENC %s: error %d %s", what, (int)st, msg ? msg : "");
        return false;
    }
    static GUID presetGuid(const std::string& p) {
        if (p == "p1") return NV_ENC_PRESET_P1_GUID;
        if (p == "p2") return NV_ENC_PRESET_P2_GUID;
        if (p == "p4") return NV_ENC_PRESET_P4_GUID;
        if (p == "p5") return NV_ENC_PRESET_P5_GUID;
        if (p == "p6") return NV_ENC_PRESET_P6_GUID;
        if (p == "p7") return NV_ENC_PRESET_P7_GUID;
        return NV_ENC_PRESET_P3_GUID;
    }
    // Margen de un fotograma y medio: ningún fotograma tarda mucho más que otro en llegar
    void setRate(int kbps) {
        const uint32_t bps = (uint32_t)kbps * 1000u;
        auto& rc = conf_.rcParams;
        rc.averageBitRate = rc.maxBitRate = bps;
        rc.vbvBufferSize = rc.vbvInitialDelay = (uint32_t)((uint64_t)bps * 3 / 2 / (uint32_t)fps_);
    }
    bool setup(const EncCfg& cfg) {
        NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS op{};
        op.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
        op.deviceType = NV_ENC_DEVICE_TYPE_CUDA;
        op.device = g_cuda.ctx;
        op.apiVersion = NVENCAPI_VERSION;
        if (!check(fl_.nvEncOpenEncodeSessionEx(&op, &enc_), "abrir sesión")) { enc_ = nullptr; return false; }

        const GUID codec = NV_ENC_CODEC_HEVC_GUID, preset = presetGuid(cfg.preset);
        NV_ENC_PRESET_CONFIG pc{};
        pc.version = NV_ENC_PRESET_CONFIG_VER;
        pc.presetCfg.version = NV_ENC_CONFIG_VER;
        if (!check(fl_.nvEncGetEncodePresetConfigEx(enc_, codec, preset, NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY, &pc), "preset")) return false;
        NV_ENC_CONFIG& c = conf_;
        c = pc.presetCfg;
        fps_ = cfg.fps;
        c.gopLength = NVENC_INFINITE_GOPLENGTH;   // sólo hay IDR al conectar o si el iPhone lo pide
        c.frameIntervalP = 1;                     // sin B-frames
        c.profileGUID = NV_ENC_HEVC_PROFILE_MAIN_GUID;
        auto& rc = c.rcParams;
        rc.rateControlMode = NV_ENC_PARAMS_RC_CBR;
        setRate(cfg.kbps);
        rc.zeroReorderDelay = 1;
        rc.enableLookahead = 0;
        rc.lowDelayKeyFrameScale = 1;
        rc.multiPass = cfg.twoPass ? NV_ENC_TWO_PASS_QUARTER_RESOLUTION : NV_ENC_MULTI_PASS_DISABLED;
        rc.enableAQ = cfg.aq;
        auto& hc = c.encodeCodecConfig.hevcConfig;
        hc.idrPeriod = NVENC_INFINITE_GOPLENGTH;
        hc.repeatSPSPPS = 1;
        hc.tier = NV_ENC_TIER_HEVC_HIGH;          // el nivel "main" se queda en 40 Mbps en 4K60
        auto& v = hc.hevcVUIParameters;           // NVENC convierte BGRA->YUV con matriz BT.601 limitada
        v.videoSignalTypePresentFlag = 1;
        v.videoFormat = NV_ENC_VUI_VIDEO_FORMAT_UNSPECIFIED;
        v.colourDescriptionPresentFlag = 1;
        v.colourPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709;
        v.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709;
        v.colourMatrix = NV_ENC_VUI_MATRIX_COEFFS_BT470BG;
        v.bitstreamRestrictionFlag = 1;           // le dice al decodificador que no espere reordenación

        NV_ENC_INITIALIZE_PARAMS& ip = init_;
        ip = {};
        ip.version = NV_ENC_INITIALIZE_PARAMS_VER;
        ip.encodeGUID = codec;
        ip.presetGUID = preset;
        ip.encodeWidth = ip.darWidth = ip.maxEncodeWidth = (uint32_t)w_;
        ip.encodeHeight = ip.darHeight = ip.maxEncodeHeight = (uint32_t)h_;
        ip.frameRateNum = (uint32_t)cfg.fps;
        ip.frameRateDen = 1;
        ip.enablePTD = 1;
        ip.encodeConfig = &c;
        ip.tuningInfo = NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;
        if (!check(fl_.nvEncInitializeEncoder(enc_, &ip), "inicializar")) return false;

        NV_ENC_CREATE_BITSTREAM_BUFFER cb{};
        cb.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
        if (!check(fl_.nvEncCreateBitstreamBuffer(enc_, &cb), "bitstream")) return false;
        bs_ = cb.bitstreamBuffer;
        CUresult r = g_cuda.cuMemAllocPitch(&buf_, &pitch_, (size_t)w_ * 4, (size_t)h_, 16);
        if (r != CUDA_SUCCESS) { LOG("cuMemAllocPitch: %s", g_cuda.err(r)); buf_ = 0; return false; }
        NV_ENC_REGISTER_RESOURCE rr{};
        rr.version = NV_ENC_REGISTER_RESOURCE_VER;
        rr.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_CUDADEVICEPTR;
        rr.width = (uint32_t)w_;
        rr.height = (uint32_t)h_;
        rr.pitch = (uint32_t)pitch_;
        rr.resourceToRegister = (void*)buf_;
        rr.bufferFormat = NV_ENC_BUFFER_FORMAT_ARGB;   // en memoria: B,G,R,A = lo que entrega la capa
        rr.bufferUsage = NV_ENC_INPUT_IMAGE;
        if (!check(fl_.nvEncRegisterResource(enc_, &rr), "registrar superficie")) return false;
        reg_ = rr.registeredResource;
        return true;
    }

    void* lib_ = nullptr;
    NV_ENCODE_API_FUNCTION_LIST fl_{};
    void* enc_ = nullptr;
    NV_ENC_OUTPUT_PTR bs_ = nullptr;
    NV_ENC_REGISTERED_PTR reg_ = nullptr;
    CUdeviceptr buf_ = 0;
    size_t pitch_ = 0;
    int w_ = 0, h_ = 0;
    uint32_t frame_ = 0;
    int fps_ = 60;
    NV_ENC_CONFIG conf_{};
    NV_ENC_INITIALIZE_PARAMS init_{};
};
#endif
