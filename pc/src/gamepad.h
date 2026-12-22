// Mando virtual (uinput) para el que esté conectado al iPhone: un mando de Xbox 360 por USB,
// el que reconocen todos los juegos, SDL, Steam y Wine/Proton.
#pragma once
#include "netproto.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <linux/uinput.h>
#include <sys/ioctl.h>
#include <unistd.h>

class VirtualPad {
public:
    ~VirtualPad() { close(); }
    bool isOpen() const { return fd_ >= 0; }

    bool open() {
        if (fd_ >= 0) return true;
        fd_ = ::open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd_ < 0) {
            LOG("sin mando virtual: /dev/uinput: %s (vuelve a ejecutar install.sh y cierra la sesión)", strerror(errno));
            return false;
        }
        ioctl(fd_, UI_SET_EVBIT, EV_KEY);
        for (const auto& b : kButtons) ioctl(fd_, UI_SET_KEYBIT, b.code);
        ioctl(fd_, UI_SET_EVBIT, EV_ABS);
        bool ok = true;
        for (int a : {ABS_X, ABS_Y, ABS_RX, ABS_RY}) ok &= axis(a, -32768, 32767, 16, 128);
        for (int a : {ABS_Z, ABS_RZ}) ok &= axis(a, 0, 255, 0, 0);
        for (int a : {ABS_HAT0X, ABS_HAT0Y}) ok &= axis(a, -1, 1, 0, 0);
        uinput_setup s{};
        s.id.bustype = BUS_USB;
        s.id.vendor = 0x045e;
        s.id.product = 0x028e;
        s.id.version = 0x0110;
        strcpy(s.name, "Microsoft X-Box 360 pad");
        if (!ok || ioctl(fd_, UI_DEV_SETUP, &s) < 0 || ioctl(fd_, UI_DEV_CREATE) < 0) {
            LOG("no se pudo crear el mando virtual: %s", strerror(errno));
            ::close(fd_);
            fd_ = -1;
            return false;
        }
        last_ = {};
        LOG("mando virtual creado (Xbox 360)");
        return true;
    }

    void set(const I3Pad& p) {
        if (fd_ < 0) return;
        for (const auto& b : kButtons)
            if ((p.buttons ^ last_.buttons) & b.mask) emit(EV_KEY, b.code, (p.buttons & b.mask) != 0);
        auto hat = [](const I3Pad& q, int neg, int pos) { return !!(q.buttons & pos) - !!(q.buttons & neg); };
        abs(ABS_HAT0X, hat(p, I3_PAD_LEFT, I3_PAD_RIGHT), hat(last_, I3_PAD_LEFT, I3_PAD_RIGHT));
        abs(ABS_HAT0Y, hat(p, I3_PAD_UP, I3_PAD_DOWN), hat(last_, I3_PAD_UP, I3_PAD_DOWN));   // arriba = -1
        abs(ABS_Z, p.lt, last_.lt);
        abs(ABS_RZ, p.rt, last_.rt);
        abs(ABS_X, p.lx, last_.lx);
        abs(ABS_Y, ~p.ly, ~last_.ly);      // en Linux, abajo es positivo; ~v = -v-1 no se desborda
        abs(ABS_RX, p.rx, last_.rx);
        abs(ABS_RY, ~p.ry, ~last_.ry);
        emit(EV_SYN, SYN_REPORT, 0);
        last_ = p;
    }
    void release() { set(I3Pad{}); }       // todo suelto: si se corta la red, el personaje no sigue andando

    void close() {
        if (fd_ < 0) return;
        ioctl(fd_, UI_DEV_DESTROY);
        ::close(fd_);
        fd_ = -1;
        LOG("mando virtual retirado");
    }

private:
    struct B { int mask, code; };
    static constexpr B kButtons[] = {
        {I3_PAD_A, BTN_A}, {I3_PAD_B, BTN_B}, {I3_PAD_X, BTN_X}, {I3_PAD_Y, BTN_Y},
        {I3_PAD_LB, BTN_TL}, {I3_PAD_RB, BTN_TR}, {I3_PAD_BACK, BTN_SELECT}, {I3_PAD_START, BTN_START},
        {I3_PAD_GUIDE, BTN_MODE}, {I3_PAD_L3, BTN_THUMBL}, {I3_PAD_R3, BTN_THUMBR}};

    bool axis(int code, int lo, int hi, int fuzz, int flat) {
        uinput_abs_setup a{};
        a.code = (uint16_t)code;
        a.absinfo.minimum = lo;
        a.absinfo.maximum = hi;
        a.absinfo.fuzz = fuzz;
        a.absinfo.flat = flat;
        return ioctl(fd_, UI_SET_ABSBIT, code) >= 0 && ioctl(fd_, UI_ABS_SETUP, &a) >= 0;
    }
    void abs(int code, int v, int before) { if (v != before) emit(EV_ABS, code, v); }
    void emit(int type, int code, int v) {
        input_event e{};
        e.type = (uint16_t)type;
        e.code = (uint16_t)code;
        e.value = v;
        if (write(fd_, &e, sizeof e) < 0) {}
    }
    int fd_ = -1;
    I3Pad last_{};
};
