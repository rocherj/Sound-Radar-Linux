// ---------------------------------------------------------------------------
// Sound-Radar-Linux - pointer_source.cpp
//
// See pointer_source.hpp for the rationale. Everything here is read-only and
// non blocking: no XGrabPointer, no EV grab, no device opened for writing.
// ---------------------------------------------------------------------------
#include "pointer_source.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

#ifndef SONAR_HAVE_X11
#define SONAR_HAVE_X11 0
#endif

#if SONAR_HAVE_X11
#include <X11/Xlib.h>
#include <X11/extensions/XInput2.h>
#endif

#if defined(__linux__)
#include <linux/input.h>
#define SONAR_HAVE_EVDEV 1
#else
#define SONAR_HAVE_EVDEV 0
#endif

namespace sonar {
namespace {

constexpr int kMaxEvdevDevices = 8;
// Absolute pointer fallback: ignore teleports (window switches, warps).
constexpr int kMaxAbsoluteStep = 400;
// How long the absolute position must stay raw-event free before it is used.
constexpr long long kRawMotionWindowMs = 1500;

long long nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

} // namespace

PointerMotionSource::~PointerMotionSource() { stop(); }

// ---------------------------------------------------------------------------
// XInput2 raw motion (X11 / XWayland)
// ---------------------------------------------------------------------------
bool PointerMotionSource::startX11(std::string* log) {
#if SONAR_HAVE_X11
    Display* display = XOpenDisplay(nullptr);
    if (display == nullptr) {
        if (log != nullptr) *log += "mouse: no X11 display (XWayland not running)\n";
        return false;
    }

    int opcode = 0;
    int eventBase = 0;
    int errorBase = 0;
    if (!XQueryExtension(display, "XInputExtension", &opcode, &eventBase, &errorBase)) {
        if (log != nullptr) *log += "mouse: XInput extension missing\n";
        XCloseDisplay(display);
        return false;
    }

    int major = 2;
    int minor = 0;
    if (XIQueryVersion(display, &major, &minor) != Success) {
        if (log != nullptr) *log += "mouse: XInput2 unavailable\n";
        XCloseDisplay(display);
        return false;
    }

    // XI_RawMotion on the root window: raw events are delivered whatever window
    // has the pointer focus, and they bypass grabs and warp-back-to-centre.
    unsigned char bits[XIMaskLen(XI_LASTEVENT)];
    std::memset(bits, 0, sizeof(bits));
    XISetMask(bits, XI_RawMotion);

    XIEventMask mask;
    mask.deviceid = XIAllDevices;
    mask.mask_len = sizeof(bits);
    mask.mask = bits;
    XISelectEvents(display, DefaultRootWindow(display), &mask, 1);
    XSync(display, False);

    display_ = display;
    xiOpcode_ = opcode;
    x11Active_ = true;

    if (log != nullptr) {
        *log += "mouse: XInput2 raw motion active (works while the game grabs the cursor)\n";
    }
    return true;
#else
    if (log != nullptr) *log += "mouse: built without X11 support\n";
    return false;
#endif
}

void PointerMotionSource::pollX11() {
#if SONAR_HAVE_X11
    Display* display = static_cast<Display*>(display_);
    if (display == nullptr) return;

    // Bound the drain so a stuck queue can never freeze the render loop.
    for (int guard = 0; guard < 512 && XPending(display) > 0; ++guard) {
        XEvent event;
        XNextEvent(display, &event);
        if (event.type != GenericEvent) continue;
        if (!XGetEventData(display, &event.xcookie)) continue;

        if (event.xcookie.extension == xiOpcode_ && event.xcookie.evtype == XI_RawMotion) {
            const auto* raw = static_cast<const XIRawEvent*>(event.xcookie.data);
            if (raw != nullptr) {
                // valuators.mask lists the axes carried by this event, in
                // order; raw_values holds one entry per set bit. Axis 0 is the
                // horizontal relative motion, axis 1 the vertical one.
                const int valueCount =
                    static_cast<int>(raw->valuators.mask_len) * 8;
                int index = 0;
                for (int axis = 0; axis < valueCount; ++axis) {
                    if (!XIMaskIsSet(raw->valuators.mask, axis)) continue;
                    const double value = raw->raw_values != nullptr ? raw->raw_values[index] : 0.0;
                    ++index;
                    if (axis == 0) {
                        pendingPixelsX_ += value;
                        if (value != 0.0) lastRawMotionMs_ = nowMs();
                    } else if (axis == 1) {
                        pendingPixelsY_ += value;
                    }
                }
            }
        }
        XFreeEventData(display, &event.xcookie);
    }

    // Fallback for XWayland builds that never emit raw motion: use the
    // absolute position. Less precise (a grabbed pointer is warped back to the
    // centre by the game), but it keeps the rotation alive instead of freezing
    // it. It is ignored as long as raw motion keeps arriving, so the two
    // sources can never be counted twice.
    Window rootReturn = 0;
    Window childReturn = 0;
    int rootX = 0;
    int rootY = 0;
    int windowX = 0;
    int windowY = 0;
    unsigned int state = 0;
    if (!XQueryPointer(display, DefaultRootWindow(display), &rootReturn, &childReturn, &rootX,
                       &rootY, &windowX, &windowY, &state)) {
        return;
    }
    const bool rawIsAlive = (nowMs() - lastRawMotionMs_) < kRawMotionWindowMs;
    if (haveAbsolute_ && !rawIsAlive) {
        const int dx = rootX - lastPointerX_;
        const int dy = rootY - lastPointerY_;
        if (dx != 0 && std::abs(dx) <= kMaxAbsoluteStep) {
            pendingPixelsX_ += static_cast<double>(dx);
        }
        if (dy != 0 && std::abs(dy) <= kMaxAbsoluteStep) {
            pendingPixelsY_ += static_cast<double>(dy);
        }
    }
    lastPointerX_ = rootX;
    lastPointerY_ = rootY;
    haveAbsolute_ = true;
#endif
}

// ---------------------------------------------------------------------------
// evdev fallback (/dev/input/event*), for Wayland native games
// ---------------------------------------------------------------------------
void PointerMotionSource::startEvdev(std::string* log) {
#if SONAR_HAVE_EVDEV
    int unreadable = 0;
    for (int index = 0; index < 64 && static_cast<int>(evdevFds_.size()) < kMaxEvdevDevices;
         ++index) {
        char path[64];
        std::snprintf(path, sizeof(path), "/dev/input/event%d", index);

        const int fd = ::open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) {
            ++unreadable;
            continue;
        }

        // Only devices able to report a relative horizontal axis (mice,
        // trackpads, trackballs) are kept: keyboards and gamepads are closed
        // immediately, they are never read.
        unsigned long relativeBits = 0;
        if (ioctl(fd, EVIOCGBIT(EV_REL, sizeof(relativeBits)), &relativeBits) < 0 ||
            (relativeBits & (1UL << REL_X)) == 0) {
            ::close(fd);
            continue;
        }

        evdevFds_.push_back(fd);
    }

    if (!evdevFds_.empty()) {
        if (log != nullptr) {
            char line[128];
            std::snprintf(line, sizeof(line), "mouse: evdev active on %d device(s)\n",
                          static_cast<int>(evdevFds_.size()));
            *log += line;
        }
        return;
    }

    if (log != nullptr && unreadable > 0) {
        *log += "mouse: /dev/input not readable (add your user to the 'input' group or "
                "install udev/99-sound-radar-input.rules, then log out/in)\n";
    }
#else
    if (log != nullptr) *log += "mouse: evdev unavailable on this platform\n";
#endif
}

void PointerMotionSource::pollEvdev() {
#if SONAR_HAVE_EVDEV
    struct input_event events[64];
    for (const int fd : evdevFds_) {
        for (;;) {
            const ssize_t bytes = ::read(fd, events, sizeof(events));
            if (bytes <= 0) break; // EAGAIN: no more motion right now

            const ssize_t count = bytes / static_cast<ssize_t>(sizeof(struct input_event));
            for (ssize_t i = 0; i < count; ++i) {
                if (events[i].type != EV_REL) continue;
                if (events[i].code == REL_X) {
                    pendingPixelsX_ += static_cast<double>(events[i].value);
                } else if (events[i].code == REL_Y) {
                    pendingPixelsY_ += static_cast<double>(events[i].value);
                }
            }
            if (bytes < static_cast<ssize_t>(sizeof(events))) break;
        }
    }
#endif
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------
bool PointerMotionSource::start(const PointerOptions& options, std::string* log) {
    stop();
    options_ = options;

    if (!options_.enabled) {
        if (log != nullptr) *log += "mouse: rotation disabled (--no-mouse)\n";
        return false;
    }

    // evdev is the ground truth and works for XWayland *and* native Wayland
    // games, so it wins when the devices are readable. XInput2 is the
    // permission free fallback for X11 games.
    const bool wantEvdev = options_.backend != PointerBackend::X11;
    const bool wantX11 = options_.backend != PointerBackend::Evdev;
    if (wantEvdev) startEvdev(log);
    if (evdevFds_.empty() && wantX11) {
        startX11(log);
    } else if (evdevFds_.empty() && !wantX11 && log != nullptr) {
        *log += "mouse: no evdev device available (backend forced to evdev)\n";
    } else if (!evdevFds_.empty() && log != nullptr) {
        *log += "mouse: evdev preferred, XInput2 not used\n";
    }
    pendingPixelsX_ = 0.0;
    pendingPixelsY_ = 0.0;
    lastRawMotionMs_ = -1000000;
    haveAbsolute_ = false;

    if (!running()) {
        if (log != nullptr) {
            *log += "mouse: no motion source available, the radar stays fixed\n";
        }
        return false;
    }
    return true;
}

void PointerMotionSource::stop() {
#if SONAR_HAVE_X11
    if (display_ != nullptr) {
        XCloseDisplay(static_cast<Display*>(display_));
        display_ = nullptr;
    }
#endif
    for (const int fd : evdevFds_) ::close(fd);
    evdevFds_.clear();
    x11Active_ = false;
    xiOpcode_ = 0;
    pendingPixelsX_ = 0.0;
    pendingPixelsY_ = 0.0;
    lastRawMotionMs_ = -1000000;
    haveAbsolute_ = false;
}

bool PointerMotionSource::pollMotion(float* dx, float* dy) {
    if (dx != nullptr) *dx = 0.0f;
    if (dy != nullptr) *dy = 0.0f;
    if (!running()) return false;

    pollX11();
    pollEvdev();

    const double pixelsX = pendingPixelsX_;
    const double pixelsY = pendingPixelsY_;
    pendingPixelsX_ = 0.0;
    pendingPixelsY_ = 0.0;
    if (dx != nullptr) *dx = static_cast<float>(pixelsX);
    if (dy != nullptr) *dy = static_cast<float>(pixelsY);
    return pixelsX != 0.0 || pixelsY != 0.0;
}

std::string PointerMotionSource::backendName() const {
    std::string name;
    if (x11Active_) name = "XInput2";
    if (!evdevFds_.empty()) {
        if (!name.empty()) name += "+";
        name += "evdev";
    }
    if (name.empty()) name = "none";
    return name;
}

} // namespace sonar
