// ---------------------------------------------------------------------------
// Sound-Radar-Linux - audio.cpp
//
// Captures the monitor of an 8 channel (7.1) virtual sink through pw_stream,
// computes the RMS of each channel, converts it to a perceptual 0..1 level,
// smooths it (attack/release) and publishes a RadarFrame to the UI thread.
// ---------------------------------------------------------------------------
#include "audio.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <cstring>

#include <spa/debug/types.h>
#include <spa/param/audio/format-utils.h>
#include <spa/param/audio/raw.h>
#include <spa/utils/result.h>

namespace sonar {
namespace {

constexpr const char* kLogTag = "[sound-radar/audio]";

// Canonical 7.1 speaker positions, matching the channel order of config.hpp:
// FL FR FC LFE RL RR SL SR.
constexpr std::array<spa_audio_channel, kChannels> kSpaPositions = {
    SPA_AUDIO_CHANNEL_FL,  SPA_AUDIO_CHANNEL_FR, SPA_AUDIO_CHANNEL_FC,
    SPA_AUDIO_CHANNEL_LFE, SPA_AUDIO_CHANNEL_RL, SPA_AUDIO_CHANNEL_RR,
    SPA_AUDIO_CHANNEL_SL,  SPA_AUDIO_CHANNEL_SR};

inline std::uint32_t chunkBytes(const spa_data& data) {
    return (data.chunk != nullptr) ? data.chunk->size : data.maxsize;
}

inline std::uint32_t chunkOffset(const spa_data& data) {
    return (data.chunk != nullptr) ? data.chunk->offset : 0u;
}

} // namespace

// ---------------------------------------------------------------------------
// Lifetime
// ---------------------------------------------------------------------------
AudioCapture::~AudioCapture() { stop(); }

void AudioCapture::setError(const std::string& message) {
    std::lock_guard<std::mutex> lock(errorMutex_);
    error_ = message;
    std::fprintf(stderr, "%s %s\n", kLogTag, message.c_str());
}

std::string AudioCapture::lastError() const {
    std::lock_guard<std::mutex> lock(errorMutex_);
    return error_;
}

// ---------------------------------------------------------------------------
// Start / stop
// ---------------------------------------------------------------------------
bool AudioCapture::start(const AudioOptions& opts) {
    if (loop_ != nullptr) return true; // already running
    opts_ = opts;
    channels_.store(opts.channels, std::memory_order_relaxed);
    rate_.store(opts.rate, std::memory_order_relaxed);
    format_.store(static_cast<int>(kFormatF32Interleaved), std::memory_order_relaxed);

    pw_init(nullptr, nullptr);

    loop_ = pw_thread_loop_new("sound-radar-audio", nullptr);
    if (loop_ == nullptr) {
        setError("pw_thread_loop_new() failed");
        return false;
    }

    bool ok = false;
    pw_thread_loop_lock(loop_);
    do {
        context_ = pw_context_new(pw_thread_loop_get_loop(loop_), nullptr, 0);
        if (context_ == nullptr) {
            setError("pw_context_new() failed");
            break;
        }
        core_ = pw_context_connect(context_, nullptr, 0);
        if (core_ == nullptr) {
            setError("pw_context_connect() failed: is PipeWire running?");
            break;
        }
        stream_ = createStream();
        if (stream_ == nullptr) {
            setError("pw_stream_new() failed");
            break;
        }
        ok = true;
    } while (false);
    pw_thread_loop_unlock(loop_);

    if (!ok) {
        stop();
        return false;
    }

    if (pw_thread_loop_start(loop_) != 0) {
        setError("pw_thread_loop_start() failed");
        stop();
        return false;
    }
    threadStarted_ = true;

    std::printf("%s capturing '%s' as %d ch @ %d Hz (%s)\n", kLogTag,
                opts_.targetNode.c_str(), opts_.channels, opts_.rate,
                opts_.captureSinkMonitor ? "sink monitor" : "source");
    running_.store(true, std::memory_order_release);
    return true;
}

pw_stream* AudioCapture::createStream() {
    pw_properties* props = pw_properties_new(
        PW_KEY_APP_NAME, "Sound Radar",
        PW_KEY_NODE_NAME, "sound-radar-capture",
        PW_KEY_NODE_DESCRIPTION, "Sound Radar 7.1 capture",
        PW_KEY_MEDIA_TYPE, "Audio",
        PW_KEY_MEDIA_CATEGORY, "Capture",
        PW_KEY_MEDIA_ROLE, "Game",
        nullptr);
    if (props == nullptr) return nullptr;

    // Capture the *monitor* of a sink: that is how you get the audio that a
    // game is currently playing.
    pw_properties_set(props, PW_KEY_STREAM_CAPTURE_SINK, opts_.captureSinkMonitor ? "true" : "false");
    if (!opts_.targetNode.empty()) {
        // Node name of the virtual sink (see pipewire/99-sound-radar-sink.conf).
        pw_properties_set(props, PW_KEY_TARGET_OBJECT, opts_.targetNode.c_str());
    }

    // pw_stream_new() takes ownership of props.
    pw_stream* stream = pw_stream_new(core_, "sound-radar", props);
    if (stream == nullptr) return nullptr;

    // SPA hooks keep a *pointer* to the events structure (they do not copy it),
    // so it must outlive the stream: a function local static does the job while
    // still being able to reference the private callbacks.
    static const pw_stream_events events = [] {
        pw_stream_events e{};
        e.version = PW_VERSION_STREAM_EVENTS;
        e.state_changed = &AudioCapture::onStateChanged;
        e.param_changed = &AudioCapture::onParamChanged;
        e.process = &AudioCapture::onProcess;
        return e;
    }();
    pw_stream_add_listener(stream, &streamListener_, &events, this);

    // Ask for interleaved float32. PipeWire inserts converters if the sink runs
    // in another format, so this always succeeds.
    std::uint8_t podBuffer[1024];
    spa_pod_builder builder = SPA_POD_BUILDER_INIT(podBuffer, sizeof(podBuffer));

    spa_audio_info_raw info{};
    info.format = SPA_AUDIO_FORMAT_F32_LE;
    info.rate = static_cast<std::uint32_t>(opts_.rate > 0 ? opts_.rate : 48000);
    info.channels = static_cast<std::uint32_t>(opts_.channels > 0 ? opts_.channels : kChannels);
    if (info.channels == kChannels) {
        for (int i = 0; i < kChannels; ++i) info.position[i] = kSpaPositions[i];
    }

    const spa_pod* params[1];
    params[0] = spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat, &info);
    if (params[0] == nullptr) return nullptr;

    const auto flags = static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT |
                                                    PW_STREAM_FLAG_MAP_BUFFERS |
                                                    PW_STREAM_FLAG_RT_PROCESS);
    const int res = pw_stream_connect(stream, PW_DIRECTION_INPUT, PW_ID_ANY, flags, params, 1);
    if (res < 0) {
        std::fprintf(stderr, "%s pw_stream_connect() failed: %s\n", kLogTag, spa_strerror(res));
        pw_stream_destroy(stream);
        return nullptr;
    }
    return stream;
}

void AudioCapture::stop() {
    running_.store(false, std::memory_order_release);

    if (loop_ != nullptr) {
        if (threadStarted_) {
            // Joins the data thread: no callback can run after this point.
            pw_thread_loop_stop(loop_);
            threadStarted_ = false;
        }
        pw_thread_loop_lock(loop_);
        if (stream_ != nullptr) {
            spa_hook_remove(&streamListener_);
            pw_stream_destroy(stream_);
            stream_ = nullptr;
        }
        if (core_ != nullptr) {
            pw_core_disconnect(core_);
            core_ = nullptr;
        }
        if (context_ != nullptr) {
            pw_context_destroy(context_);
            context_ = nullptr;
        }
        pw_thread_loop_unlock(loop_);
        pw_thread_loop_destroy(loop_);
        loop_ = nullptr;
        pw_deinit();
    }
}

// ---------------------------------------------------------------------------
// Frame hand-off to the UI thread
// ---------------------------------------------------------------------------
void AudioCapture::publish(const RadarFrame& frame) {
    Snapshot& slot = snapshots_[writeSlot_];
    slot.frame = frame;
    // Release: the frame bytes must be visible before the index update.
    published_.store(writeSlot_, std::memory_order_release);
    writeSlot_ = (writeSlot_ + 1) % kSnapshotSlots;
}

RadarFrame AudioCapture::latestFrame() const {
    const int index = published_.load(std::memory_order_acquire);
    if (index < 0) return RadarFrame{};
    // Copy of a POD struct. With 3 slots a torn read would need the writer to
    // lap the reader twice inside a few nanoseconds: even if it happened the
    // only consequence would be one frame of visual noise.
    return snapshots_[index].frame;
}

// ---------------------------------------------------------------------------
// PipeWire callbacks
// ---------------------------------------------------------------------------
void AudioCapture::onStateChanged(void* data, pw_stream_state oldState, pw_stream_state state,
                                 const char* error) {
    auto* self = static_cast<AudioCapture*>(data);
    std::printf("%s state: %s -> %s%s%s\n", kLogTag, pw_stream_state_as_string(oldState),
                pw_stream_state_as_string(state), error != nullptr ? " error: " : "",
                error != nullptr ? error : "");

    if (state == PW_STREAM_STATE_ERROR) {
        self->setError(std::string("PipeWire stream error: ") + (error != nullptr ? error : "unknown"));
        self->running_.store(false, std::memory_order_release);
    }
}

void AudioCapture::onParamChanged(void* data, std::uint32_t id, const spa_pod* param) {
    auto* self = static_cast<AudioCapture*>(data);
    if (id != SPA_PARAM_Format || param == nullptr) return;

    spa_audio_info_raw info{};
    if (spa_format_audio_raw_parse(param, &info) < 0) {
        std::fprintf(stderr, "%s could not parse negotiated format\n", kLogTag);
        return;
    }

    // Note: SPA_AUDIO_FORMAT_F32 already is the native endian variant of
    // F32_LE/F32_BE, so only the native names are usable in a switch here.
    int format = static_cast<int>(kFormatF32Interleaved);
    switch (info.format) {
    case SPA_AUDIO_FORMAT_F32:
        format = static_cast<int>(kFormatF32Interleaved);
        break;
    case SPA_AUDIO_FORMAT_F32P:
        format = static_cast<int>(kFormatF32Planar);
        break;
    case SPA_AUDIO_FORMAT_S16:
        format = static_cast<int>(kFormatS16Interleaved);
        break;
    case SPA_AUDIO_FORMAT_S16P:
        format = static_cast<int>(kFormatS16Planar);
        break;
    default:
        std::fprintf(stderr, "%s unsupported format '%s', assuming F32 interleaved\n", kLogTag,
                     spa_debug_type_find_name(spa_type_audio_format, info.format));
        format = static_cast<int>(kFormatF32Interleaved);
        break;
    }

    self->format_.store(format, std::memory_order_relaxed);
    self->channels_.store(static_cast<int>(info.channels), std::memory_order_relaxed);
    self->rate_.store(static_cast<int>(info.rate), std::memory_order_relaxed);

    std::printf("%s negotiated: %u ch @ %u Hz, format '%s'\n", kLogTag, info.channels, info.rate,
                spa_debug_type_find_name(spa_type_audio_format, info.format));
    if (info.channels < kChannels) {
        std::fprintf(stderr,
                     "%s warning: only %u channels negotiated, expected %d. Check the virtual sink "
                     "configuration (audio.position must list 8 speakers).\n",
                     kLogTag, info.channels, kChannels);
    }
}

void AudioCapture::onProcess(void* data) {
    auto* self = static_cast<AudioCapture*>(data);
    if (self->stream_ == nullptr) return;

    // Drain everything that is queued: one process call can deliver several
    // buffers, and the graph must always get its buffers back.
    pw_buffer* buffer = nullptr;
    while ((buffer = pw_stream_dequeue_buffer(self->stream_)) != nullptr) {
        self->consume(buffer);
        pw_stream_queue_buffer(self->stream_, buffer);
    }
    self->buffersProcessed_.fetch_add(1, std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------
// Real time analysis. No allocation, no locking, no I/O in this function.
// ---------------------------------------------------------------------------
void AudioCapture::consume(pw_buffer* pwBuffer) {
    spa_buffer* buffer = pwBuffer->buffer;
    if (buffer == nullptr || buffer->n_datas == 0) return;

    const spa_data& first = buffer->datas[0];
    if (first.data == nullptr) return;

    const int channels = channels_.load(std::memory_order_relaxed);
    if (channels <= 0) return;
    const int rate = rate_.load(std::memory_order_relaxed);
    const int format = format_.load(std::memory_order_relaxed);

    // Sum of squares per sonar channel.
    std::array<float, kChannels> sumSquares{};
    sumSquares.fill(0.0f);
    std::uint32_t frames = 0;

    const int activeChannels = std::min(channels, static_cast<int>(kChannels));

    switch (format) {
    case kFormatF32Interleaved: {
        const auto* samples =
            reinterpret_cast<const float*>(static_cast<const std::uint8_t*>(first.data) + chunkOffset(first));
        const std::uint32_t nSamples = chunkBytes(first) / sizeof(float);
        frames = nSamples / static_cast<std::uint32_t>(channels);
        for (std::uint32_t f = 0; f < frames; ++f) {
            const std::uint32_t base = f * static_cast<std::uint32_t>(channels);
            for (int c = 0; c < activeChannels; ++c) {
                const float v = samples[base + static_cast<std::uint32_t>(c)];
                sumSquares[c] += v * v;
            }
        }
        break;
    }
    case kFormatF32Planar: {
        const int planes = std::min(activeChannels, static_cast<int>(buffer->n_datas));
        for (int c = 0; c < planes; ++c) {
            const spa_data& plane = buffer->datas[c];
            if (plane.data == nullptr) continue;
            const auto* samples = reinterpret_cast<const float*>(
                static_cast<const std::uint8_t*>(plane.data) + chunkOffset(plane));
            const std::uint32_t nSamples = chunkBytes(plane) / sizeof(float);
            frames = std::max(frames, nSamples);
            float sum = 0.0f;
            for (std::uint32_t i = 0; i < nSamples; ++i) {
                const float v = samples[i];
                sum += v * v;
            }
            sumSquares[c] += sum;
        }
        break;
    }
    case kFormatS16Interleaved: {
        const auto* samples =
            reinterpret_cast<const std::int16_t*>(static_cast<const std::uint8_t*>(first.data) + chunkOffset(first));
        const std::uint32_t nSamples = chunkBytes(first) / sizeof(std::int16_t);
        frames = nSamples / static_cast<std::uint32_t>(channels);
        constexpr float kScale = 1.0f / 32768.0f;
        for (std::uint32_t f = 0; f < frames; ++f) {
            const std::uint32_t base = f * static_cast<std::uint32_t>(channels);
            for (int c = 0; c < activeChannels; ++c) {
                const float v = static_cast<float>(samples[base + static_cast<std::uint32_t>(c)]) * kScale;
                sumSquares[c] += v * v;
            }
        }
        break;
    }
    case kFormatS16Planar: {
        const int planes = std::min(activeChannels, static_cast<int>(buffer->n_datas));
        constexpr float kScale = 1.0f / 32768.0f;
        for (int c = 0; c < planes; ++c) {
            const spa_data& plane = buffer->datas[c];
            if (plane.data == nullptr) continue;
            const auto* samples = reinterpret_cast<const std::int16_t*>(
                static_cast<const std::uint8_t*>(plane.data) + chunkOffset(plane));
            const std::uint32_t nSamples = chunkBytes(plane) / sizeof(std::int16_t);
            frames = std::max(frames, nSamples);
            float sum = 0.0f;
            for (std::uint32_t i = 0; i < nSamples; ++i) {
                const float v = static_cast<float>(samples[i]) * kScale;
                sum += v * v;
            }
            sumSquares[c] += sum;
        }
        break;
    }
    default:
        return;
    }

    if (frames == 0) return;

    const float inverseFrames = 1.0f / static_cast<float>(frames);
    std::array<float, kChannels> levels{};
    levels.fill(0.0f);
    for (int c = 0; c < kChannels; ++c) {
        const float rms = std::sqrt(std::max(sumSquares[c] * inverseFrames, 0.0f));
        levels[c] = rmsToLevel(rms);
    }

    const float dt = static_cast<float>(frames) / static_cast<float>(rate > 0 ? rate : 48000);
    smoother_.update(levels, dt);

    // ---- unique direction vector -------------------------------------------
    // Common-mode rejection: a diffuse bed (rain, wind, engine, stereo upmix)
    // lifts all eight channels together, while a sound that must be located
    // lifts a few of them. Subtracting the MEDIAN level therefore removes the
    // bed instantly, without any learning delay, and leaves only the
    // directional excess. The weighted vector sum of that excess gives one
    // precise direction instead of lighting every sensor.
    RadarFrame frame = smoother_.frame();

    std::array<float, kChannels> smoothedLevels{};
    for (int c = 0; c < kChannels; ++c) smoothedLevels[c] = clamp01(smoother_.value[c]);

    std::array<float, kChannels> sorted = smoothedLevels;
    std::sort(sorted.begin(), sorted.end());
    const float bed = 0.5f * (sorted[kChannels / 2 - 1] + sorted[kChannels / 2]);

    glm::vec2 sum(0.0f, 0.0f);
    float totalWeight = 0.0f;
    for (int c = 0; c < kChannels; ++c) {
        const float excess = smoothedLevels[c] - bed;
        if (excess <= 0.02f) continue; // nothing above the ambient bed
        const float weight = excess * excess;
        sum.x += kChannelDirs[c].x * weight;
        sum.y += kChannelDirs[c].y * weight;
        totalWeight += weight;
    }

    bool localized = false;
    if (totalWeight > 1e-5f) {
        const float magnitude = std::sqrt(sum.x * sum.x + sum.y * sum.y);
        const float concentration = magnitude / totalWeight; // 1 = one speaker
        if (magnitude > 1e-4f && concentration > 0.12f) {
            lastDirection_ = glm::vec2(sum.x / magnitude, sum.y / magnitude);
            frame.direction = lastDirection_;
            frame.spread = clamp01(1.0f - concentration);
            localized = true;
        }
    }

    if (localized) {
        if (frame.dominant < 0) frame.dominant = 0;
    } else {
        // Diffuse field (ambient, stereo upmix, silence): hold the last known
        // direction instead of lying with "front".
        frame.direction = lastDirection_;
        frame.dominant = -1;
        frame.spread = 1.0f;
    }

    // ---- height estimate (no Z channel in a 7.1 stream) --------------------
    // Option C of the spec. There is no height information in 8 channels, and
    // hooking the game's audio engine (OpenAL / CryEngine) would mean reading
    // another process' memory, which is both fragile and a ban magnet. So the
    // elevation is inferred and kept smooth:
    //   * LFE / sub bass pulls the sound down (impacts, engines, thunder),
    //   * a loud close sound also sits lower, a distant/quiet one higher,
    //   * a slow deterministic drift keeps the cloud alive so the whole volume
    //     of the sphere is used instead of a single static point.
    timeSeconds_ += dt;
    const float tSec = static_cast<float>(timeSeconds_);
    const float drift = 0.30f * std::sin(tSec * 0.45f) + 0.16f * std::sin(tSec * 1.31f + 1.7f);
    const float lfeLevel = clamp01(smoother_.value[3]);
    float targetElevation = 0.90f * drift * 2.2f + 0.35f * (lfeLevel - 0.5f) -
                            0.25f * (clamp01(frame.intensity) - 0.5f);
    targetElevation = std::min(1.0f, std::max(-1.0f, targetElevation));
    elevation_ += (targetElevation - elevation_) * (1.0f - std::exp(-dt / 0.5f));
    frame.elevation = std::min(1.0f, std::max(-1.0f, elevation_));

    publish(frame);
}

// ---------------------------------------------------------------------------
// Sink loopback (keeps the game audible while the radar analyses it)
// ---------------------------------------------------------------------------
namespace {

bool isSafeNodeName(const std::string& name) {
    if (name.empty() || name.size() > 128) return false;
    for (const char c : name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok) return false;
    }
    return true;
}

} // namespace

int ensureMonitorLoopback(const std::string& sinkNode, std::string* log) {
    if (!isSafeNodeName(sinkNode)) {
        if (log != nullptr) *log = "invalid sink name, loopback skipped";
        return 0;
    }
    const std::string source = sinkNode + ".monitor";

    // Already plugged by hand (setup, previous run, ...)? Then reuse it.
    if (FILE* check = popen("pactl list short modules 2>/dev/null", "r")) {
        char line[512];
        while (std::fgets(line, sizeof(line), check) != nullptr) {
            if (std::strstr(line, "module-loopback") != nullptr &&
                std::strstr(line, source.c_str()) != nullptr) {
                pclose(check);
                if (log != nullptr) *log = "loopback already active for " + source;
                return -1;
            }
        }
        pclose(check);
    }

    const std::string command =
        "pactl load-module module-loopback source=" + source + " latency_msec=20 2>/dev/null";

    int moduleId = 0;
    if (FILE* pipe = popen(command.c_str(), "r")) {
        if (std::fscanf(pipe, "%d", &moduleId) != 1) moduleId = 0;
        pclose(pipe);
    }

    if (moduleId <= 0) {
        if (log != nullptr) *log = "could not load module-loopback from " + source;
        return 0;
    }
    if (log != nullptr) {
        *log = "loopback created: " + source + " -> default sink (module " +
               std::to_string(moduleId) + ")";
    }
    return moduleId;
}

void removeLoopback(int moduleId) {
    if (moduleId <= 0) return;
    char command[96];
    std::snprintf(command, sizeof(command), "pactl unload-module %d >/dev/null 2>&1", moduleId);
    const int result = std::system(command);
    (void)result;
}

} // namespace sonar
