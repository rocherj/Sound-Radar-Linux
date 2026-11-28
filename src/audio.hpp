// ---------------------------------------------------------------------------
// Sound-Radar-Linux - audio.hpp
//
// PipeWire capture of the 7.1 "Virtual Sink" monitor + real time analysis.
//
// Threading model
//   * PipeWire runs its own loop (pw_thread_loop). The process callback runs in
//     the real time data thread: no allocation, no lock, no I/O there.
//   * The GTK/ImGui thread only calls latestFrame(), which does an atomic
//     acquire load and copies a small POD struct. It never blocks.
// ---------------------------------------------------------------------------
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

#include <pipewire/pipewire.h>

#include "mapping.hpp"

namespace sonar {

struct AudioOptions {
    // node.name of the virtual sink we want to listen to (its monitor ports).
    std::string targetNode = "SoundRadar";
    int rate = 48000;
    int channels = kChannels; // 8 = 7.1
    // Capture the *output* of a sink (monitor) instead of a microphone.
    bool captureSinkMonitor = true;
};

// ---------------------------------------------------------------------------
// Sink loopback
//
// The virtual sink is silent by design: everything routed into it disappears
// from the speakers. To keep the game audible while it is analysed, we plug a
// loopback "<sinkNode>.monitor -> default sink" with module-loopback.
// ---------------------------------------------------------------------------
// Returns the module id we created (> 0), 0 when nothing was created (pactl
// missing, error) or -1 when a matching loopback was already loaded (in that
// case the caller must NOT unload it). `log` receives a human readable reason.
int ensureMonitorLoopback(const std::string& sinkNode, std::string* log);

// Unloads the module created by ensureMonitorLoopback() (no-op when id <= 0).
void removeLoopback(int moduleId);

class AudioCapture {
public:
    AudioCapture() = default;
    ~AudioCapture();

    AudioCapture(const AudioCapture&) = delete;
    AudioCapture& operator=(const AudioCapture&) = delete;

    // Connects the pw_stream. Returns false on immediate failure; asynchronous
    // failures (sink not found, ...) are reported through lastError().
    bool start(const AudioOptions& opts);

    // Disconnects and joins the PipeWire thread. Safe to call twice.
    void stop();

    // Most recent analysed frame (UI thread, lock free).
    RadarFrame latestFrame() const;

    bool running() const { return running_.load(std::memory_order_acquire); }

    // Last fatal PipeWire error, empty if none.
    std::string lastError() const;

    // Format actually negotiated with the server (0 until the first param event).
    int negotiatedChannels() const { return channels_.load(std::memory_order_relaxed); }
    int negotiatedRate() const { return rate_.load(std::memory_order_relaxed); }

    // Total number of audio buffers processed (diagnostics).
    std::uint64_t buffersProcessed() const { return buffersProcessed_.load(std::memory_order_relaxed); }

private:
    // ---- PipeWire callbacks (C linkage compatible free standing shims) ----
    static void onProcess(void* data);
    static void onStateChanged(void* data, pw_stream_state oldState, pw_stream_state state,
                               const char* error);
    static void onParamChanged(void* data, std::uint32_t id, const spa_pod* param);

    pw_stream* createStream();
    void consume(pw_buffer* buffer);
    void publish(const RadarFrame& frame);
    void setError(const std::string& message);

    // ---- PipeWire objects ----
    pw_thread_loop* loop_ = nullptr;
    pw_context* context_ = nullptr;
    pw_core* core_ = nullptr;
    pw_stream* stream_ = nullptr;
    spa_hook streamListener_{};

    AudioOptions opts_{};

    // Written by the PipeWire loop thread, read by the RT thread and the UI.
    std::atomic<int> channels_{0};
    std::atomic<int> rate_{0};
    std::atomic<int> format_{0};
    std::atomic<bool> running_{false};
    bool threadStarted_ = false; // only the UI thread touches this
    std::atomic<std::uint64_t> buffersProcessed_{0};

    // Negotiated sample layout, values stored in format_.
    enum SampleFormat : int {
        kFormatF32Interleaved = 1,
        kFormatF32Planar = 2,
        kFormatS16Interleaved = 3,
        kFormatS16Planar = 4,
    };

    // ---- Analysis state (touched only by the RT thread) ----
    LevelSmoother smoother_{};
    // Direction kept when the field is too diffuse to give one.
    glm::vec2 lastDirection_{0.0f, -1.0f};
    // Height estimate (no Z channel in 7.1): smoothed value and clock.
    float elevation_ = 0.0f;
    double timeSeconds_ = 0.0;

    // ---- Lock free frame hand-off: N slots, writer rotates, reader copies ----
    struct Snapshot {
        RadarFrame frame{};
    };
    static constexpr int kSnapshotSlots = 3;
    mutable Snapshot snapshots_[kSnapshotSlots]{};
    std::atomic<int> published_{-1};
    int writeSlot_ = 0;

    mutable std::mutex errorMutex_;
    std::string error_;
};

} // namespace sonar
