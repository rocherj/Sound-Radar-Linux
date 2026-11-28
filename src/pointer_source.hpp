// ---------------------------------------------------------------------------
// Sound-Radar-Linux - pointer_source.hpp
//
// Relative mouse motion, read in the background without interfering with the
// game: the overlay is click-through and never owns the pointer, so the usual
// GDK / X11 button and motion events are useless here.
//
// Two independent backends, both probed at startup:
//
//   * XInput2 raw motion (X11 / XWayland). Raw events are delivered to every
//     client that selected XI_RawMotion on the root window, regardless of
//     focus, grabs or pointer warps. This is what keeps working while a game
//     holds a pointer grab and hides the cursor - the Minecraft / Proton case.
//
//   * evdev (/dev/input/event*). Required for Wayland native games, where
//     XWayland never sees the motion at all. Needs read access to the event
//     device: either the user is in the "input" group, or a udev rule grants
//     an uaccess ACL (see udev/99-sound-radar-input.rules and setup.sh).
//
// Both are read-only, event driven and non blocking: nothing is grabbed, no
// device is opened for writing, the game keeps full control of the pointer.
// ---------------------------------------------------------------------------
#pragma once

#include <string>
#include <vector>

namespace sonar {

enum class PointerBackend { Auto, Evdev, X11 };

struct PointerOptions {
    bool enabled = true;
    // Mouse right turns the radar left, like the world seen by a player who
    // turns their head right. Set to flip the direction if it feels inverted.
    bool invert = false;
    // Multiplier applied to the built-in mouse -> camera rotation mapping.
    // 1.0 is calibrated for a ~1900 dpi mouse with a Wayland compositor.
    float sensitivity = 1.0f;
    // Forced backend (handy to diagnose); Auto = evdev first, then XInput2.
    PointerBackend backend = PointerBackend::Auto;
};

class PointerMotionSource {
public:
    PointerMotionSource() = default;
    ~PointerMotionSource();

    PointerMotionSource(const PointerMotionSource&) = delete;
    PointerMotionSource& operator=(const PointerMotionSource&) = delete;

    // Opens the available backends. Returns true when at least one works;
    // "log" receives one human readable line per backend attempted.
    bool start(const PointerOptions& options, std::string* log);
    void stop();

    // Drains the pending events and writes the horizontal / vertical motion
    // (device units, i.e. REL_X / REL_Y counts) accumulated since the previous
    // call. Returns false when nothing moved.
    bool pollMotion(float* dx, float* dy);

    bool running() const { return x11Active_ || !evdevFds_.empty(); }
    std::string backendName() const;

private:
    void pollX11();
    void pollEvdev();
    bool startX11(std::string* log);
    void startEvdev(std::string* log);

    PointerOptions options_{};
    bool x11Active_ = false;
    void* display_ = nullptr; // Display*, kept opaque so no X11 header leaks here
    int xiOpcode_ = 0;
    std::vector<int> evdevFds_;
    double pendingPixelsX_ = 0.0;
    double pendingPixelsY_ = 0.0;

    // XInput2 raw motion is the precise source; the absolute pointer position
    // is only used when no raw motion reached us for a while (XWayland builds
    // that never emit raw events).
    long long lastRawMotionMs_ = -1000000;
    bool haveAbsolute_ = false;
    int lastPointerX_ = 0;
    int lastPointerY_ = 0;
};

} // namespace sonar
