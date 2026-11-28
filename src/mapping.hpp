// ---------------------------------------------------------------------------
// Sound-Radar-Linux - mapping.hpp
//
// Pure, dependency-free (glm + STL only) audio -> geometry math:
//   * RMS to perceptual level conversion (dBFS window)
//   * per channel attack/release smoothing + peak hold
//   * 8 channels (7.1) -> one 2D direction vector + one intensity value
//
// No PipeWire / ImGui / GTK here on purpose: this file is unit-testable
// (see tests/mapping_test.cpp).
// ---------------------------------------------------------------------------
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include <glm/vec2.hpp>

#include "config.hpp"

namespace sonar {

inline float clamp01(float v) {
    if (v < 0.0f) return 0.0f;
    if (v > 1.0f) return 1.0f;
    return v;
}

inline float lerp(float a, float b, float t) { return a + (b - a) * t; }

// Linear RMS (0..1) -> perceptual level (0..1) using a dBFS window.
inline float rmsToLevel(float rms) {
    if (!(rms > 1e-7f)) return 0.0f; // also rejects NaN
    const float db = 20.0f * std::log10(rms);
    return clamp01((db - kNoiseFloorDb) / (kCeilingDb - kNoiseFloorDb));
}

// One analysed frame, ready to be handed to the renderer.
struct RadarFrame {
    std::array<float, kChannels> levels{}; // smoothed 0..1 per channel
    std::array<float, kChannels> peaks{};  // decaying 0..1 per channel
    glm::vec2 direction{0.0f, -1.0f};      // normalized 2D direction of the mix
    float intensity = 0.0f;                // 0..1 overall loudness ("proximity")
    float spread = 0.0f;                   // 0 = one channel, 1 = fully diffuse
    int dominant = -1;                     // loudest channel, -1 when silent
    // Estimated height of the sound, -1 = below, +1 = above. The 7.1 stream has
    // no height channel, so this is inferred from the LFE and the intensity
    // (see audio.cpp); it drives the vertical position on the sphere.
    float elevation = 0.0f;

    bool silent() const { return dominant < 0 && intensity < kGateLevel; }
};

// Weighted vector sum of the 8 speaker directions, normalized.
// Returns the raw (unnormalized) sum so callers can measure how "spread" the
// sound field is: |sum| ~= 1 when a single speaker dominates, ~0 when diffuse.
inline glm::vec2 mixVector(const std::array<float, kChannels>& levels, float* totalWeight = nullptr) {
    glm::vec2 sum(0.0f, 0.0f);
    float weight = 0.0f;
    for (int i = 0; i < kChannels; ++i) {
        const float lvl = clamp01(levels[i]);
        const float w = lvl * kChannelDirs[i].weight;
        sum.x += kChannelDirs[i].x * w;
        sum.y += kChannelDirs[i].y * w;
        weight += w;
    }
    if (totalWeight != nullptr) *totalWeight = weight;
    return sum;
}

// Build a RadarFrame out of already smoothed per channel levels.
inline RadarFrame makeFrame(const std::array<float, kChannels>& levels,
                            const std::array<float, kChannels>& peaks) {
    RadarFrame f;
    f.levels = levels;
    f.peaks = peaks;

    float loudest = 0.0f;
    int loudestIndex = -1;
    float sum = 0.0f;
    for (int i = 0; i < kChannels; ++i) {
        const float lvl = clamp01(levels[i]);
        sum += lvl;
        if (lvl > loudest) {
            loudest = lvl;
            loudestIndex = i;
        }
    }
    const float mean = sum / static_cast<float>(kChannels);

    // Proximity/intensity: the loudest channel dominates, the mean gives body
    // so a wide but quiet ambience still registers a little.
    f.intensity = clamp01(0.72f * loudest + 0.28f * mean * 3.0f);
    f.dominant = (loudest >= kGateLevel) ? loudestIndex : -1;

    float weight = 0.0f;
    glm::vec2 sumVec = mixVector(levels, &weight);
    if (weight > 1e-5f) {
        // Divide by the accumulated weight: the resulting magnitude is < 1 when
        // several channels are active (diffuse field) and ~1 for a single one.
        sumVec /= weight;
        const float magnitude = std::sqrt(sumVec.x * sumVec.x + sumVec.y * sumVec.y);
        f.spread = clamp01(1.0f - magnitude);
        if (magnitude > 1e-4f) {
            f.direction = glm::vec2(sumVec.x / magnitude, sumVec.y / magnitude);
        } else {
            f.direction = glm::vec2(0.0f, -1.0f); // no clear direction: front
            f.spread = 1.0f;
        }
    } else {
        f.direction = glm::vec2(0.0f, -1.0f);
        f.spread = 0.0f;
    }
    return f;
}

// ---------------------------------------------------------------------------
// Attack / release smoothing. Used by the audio thread and by the demo mode.
// ---------------------------------------------------------------------------
struct LevelSmoother {
    std::array<float, kChannels> value{};
    std::array<float, kChannels> peak{};

    // target: raw 0..1 levels, dt: seconds since the previous update.
    void update(const std::array<float, kChannels>& target, float dtSeconds) {
        float dt = dtSeconds;
        if (!(dt > 0.0f)) dt = 1.0f / 100.0f;
        dt = std::min(dt, 0.25f); // a huge stall must not teleport the values

        for (int i = 0; i < kChannels; ++i) {
            const float t = clamp01(target[i]);
            const float tau = (t > value[i]) ? kAttackTau : kReleaseTau;
            const float alpha = 1.0f - std::exp(-dt / tau);
            float v = value[i] + (t - value[i]) * alpha;
            if (v < kSilenceLevel && t <= 0.0f) v = 0.0f;
            if (v > 1.0f) v = 1.0f;
            value[i] = v;

            // Peak hold: jump up instantly, decay linearly.
            const float decayed = peak[i] - dt * kPeakFallPerSecond;
            peak[i] = std::max(v, std::max(decayed, 0.0f));
        }
    }

    RadarFrame frame() const { return makeFrame(value, peak); }

    void reset() {
        value.fill(0.0f);
        peak.fill(0.0f);
    }
};

// ---------------------------------------------------------------------------
// Demo signal generator (--demo). Not used in normal operation: it lets you
// check that the overlay is visible and correctly placed without a game.
// ---------------------------------------------------------------------------
inline std::array<float, kChannels> syntheticLevels(float t) {
    std::array<float, kChannels> out{};
    out.fill(0.0f);

    // Source A: a "helicopter" orbiting the player once every ~5 s.
    {
        const float angle = t * 1.25f;
        const glm::vec2 src(std::sin(angle), -std::cos(angle));
        const float amp = 0.55f + 0.45f * std::sin(t * 6.0f);
        for (int i = 0; i < kChannels; ++i) {
            const glm::vec2 d(kChannelDirs[i].x, kChannelDirs[i].y);
            const float len = std::sqrt(d.x * d.x + d.y * d.y);
            const float cosAngle = (src.x * d.x + src.y * d.y) / len;
            if (cosAngle > 0.0f) out[i] += amp * cosAngle * cosAngle * cosAngle;
        }
    }
    // Source B: a pulsing "footstep" straight ahead, twice per second.
    {
        const float phase = std::fmod(t * 2.0f, 1.0f);
        const float pulse = std::exp(-phase * 9.0f);
        out[2] += 0.85f * pulse;                 // FC
        out[0] += 0.18f * pulse;                 // a bit of FL bleed
        out[1] += 0.18f * pulse;                 // ... and FR
    }
    // Source C: a slow low rumble in LFE.
    out[3] += 0.30f + 0.20f * std::sin(t * 0.7f);

    for (int i = 0; i < kChannels; ++i) out[i] = clamp01(out[i]);
    return out;
}

} // namespace sonar
