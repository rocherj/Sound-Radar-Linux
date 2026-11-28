// ---------------------------------------------------------------------------
// Sound-Radar-Linux - tests/mapping_test.cpp
//
// Verifies the pure part of the audio pipeline: dBFS conversion, the 7.1 -> 2D
// mapping and the attack/release smoothing. No hardware, no PipeWire, no GTK.
//
//   cmake --build build --target mapping_test && ./build/mapping_test
// or standalone:
//   g++ -std=c++17 -Isrc tests/mapping_test.cpp -o /tmp/mapping_test
// ---------------------------------------------------------------------------
#include <cmath>
#include <cstdio>
#include <string>

#include "config.hpp"
#include "mapping.hpp"

namespace {

int gFailures = 0;

void check(bool condition, const std::string& what, int line) {
    if (!condition) {
        std::printf("FAIL (line %d): %s\n", line, what.c_str());
        ++gFailures;
    }
}

void checkNear(float actual, float expected, float epsilon, const std::string& what, int line) {
    if (!(std::fabs(actual - expected) <= epsilon)) {
        char buffer[256];
        std::snprintf(buffer, sizeof(buffer), "%s (got %.4f, expected %.4f +/- %.4f)", what.c_str(),
                      static_cast<double>(actual), static_cast<double>(expected),
                      static_cast<double>(epsilon));
        check(false, buffer, line);
    }
}

#define CHECK(cond) check((cond), #cond, __LINE__)
#define CHECK_NEAR(actual, expected, eps) checkNear((actual), (expected), (eps), #actual, __LINE__)

using sonar::kChannels;

std::array<float, kChannels> only(int index, float level) {
    std::array<float, kChannels> levels{};
    levels.fill(0.0f);
    levels[static_cast<std::size_t>(index)] = level;
    return levels;
}

} // namespace

int main() {
    // ---------------------------------------------------------------- dBFS
    CHECK_NEAR(sonar::rmsToLevel(0.0f), 0.0f, 1e-6f);
    CHECK_NEAR(sonar::rmsToLevel(-1.0f), 0.0f, 1e-6f); // invalid input is clamped
    CHECK_NEAR(sonar::rmsToLevel(1.0f), 1.0f, 1e-6f);  // 0 dBFS > ceiling -> 1
    // -20 dBFS with the [-60, -3] window -> (-20 + 60) / 57
    CHECK_NEAR(sonar::rmsToLevel(0.1f), 40.0f / 57.0f, 1e-3f);
    // Silent input must never produce NaN.
    CHECK(!std::isnan(sonar::rmsToLevel(0.0f)));

    // ------------------------------------------------------- single channels
    {
        const auto frame = sonar::makeFrame(only(2, 0.9f), {}); // FC
        CHECK(frame.dominant == 2);
        CHECK_NEAR(frame.direction.x, 0.0f, 1e-4f);
        CHECK_NEAR(frame.direction.y, -1.0f, 1e-4f);
        CHECK_NEAR(frame.spread, 0.0f, 1e-4f);
        CHECK(frame.intensity > 0.6f);
    }
    {
        const auto frame = sonar::makeFrame(only(7, 1.0f), {}); // SR = hard right
        CHECK(frame.dominant == 7);
        CHECK_NEAR(frame.direction.x, 1.0f, 1e-4f);
        CHECK_NEAR(frame.direction.y, 0.0f, 1e-4f);
    }
    {
        const auto frame = sonar::makeFrame(only(4, 1.0f), {}); // RL = rear left
        CHECK(frame.dominant == 4);
        CHECK_NEAR(frame.direction.x, -0.7071f, 1e-3f);
        CHECK_NEAR(frame.direction.y, 0.7071f, 1e-3f);
    }
    {
        // FL + FR equally loud: the mix points straight ahead and is "spread".
        auto levels = only(0, 1.0f);
        levels[1] = 1.0f;
        const auto frame = sonar::makeFrame(levels, {});
        CHECK_NEAR(frame.direction.x, 0.0f, 1e-4f);
        CHECK_NEAR(frame.direction.y, -1.0f, 1e-4f);
        CHECK(frame.spread > 0.25f);
        CHECK(frame.dominant == 0 || frame.dominant == 1);
    }
    {
        // Left/right symmetric: no dominant side.
        std::array<float, kChannels> levels{};
        for (int i = 0; i < kChannels; ++i) levels[static_cast<std::size_t>(i)] = 0.5f;
        const auto frame = sonar::makeFrame(levels, {});
        CHECK_NEAR(frame.direction.x, 0.0f, 1e-4f);
        CHECK_NEAR(frame.direction.y, -1.0f, 1e-4f);
        CHECK(frame.spread > 0.8f);
    }
    {
        // Silence: no dominant channel, zero intensity, sane direction.
        const auto frame = sonar::makeFrame({}, {});
        CHECK(frame.dominant == -1);
        CHECK_NEAR(frame.intensity, 0.0f, 1e-6f);
        CHECK(frame.silent());
        CHECK(!std::isnan(frame.direction.x) && !std::isnan(frame.direction.y));
    }
    {
        // A quiet rear-right sound must still be located on that side.
        const auto frame = sonar::makeFrame(only(5, 0.15f), {}); // RR
        CHECK(frame.direction.x > 0.5f);
        CHECK(frame.direction.y > 0.5f);
        CHECK(frame.intensity < 0.3f);
    }
    {
        // Mono-mapped 8 channel sink (all channels report FC): direction front.
        std::array<float, kChannels> levels{};
        levels[2] = 1.0f;
        levels[3] = 0.1f; // LFE bleeds a little
        const auto frame = sonar::makeFrame(levels, {});
        CHECK(frame.direction.y < -0.9f);
    }

    // ------------------------------------------------------------ smoothing
    {
        sonar::LevelSmoother smoother;
        std::array<float, kChannels> target = only(2, 1.0f);

        // One attack time constant reaches ~63% of the target.
        smoother.update(target, sonar::kAttackTau);
        CHECK_NEAR(smoother.value[2], 0.632f, 0.05f);

        // 100 ms of attack: essentially settled.
        for (int i = 0; i < 10; ++i) smoother.update(target, 0.01f);
        CHECK(smoother.value[2] > 0.95f);
        CHECK_NEAR(smoother.peak[2], smoother.value[2], 1e-3f);

        // Release is slower than attack: after one release time constant we are
        // still well above the 37% a symmetric filter would give.
        smoother.update(only(2, 0.0f), sonar::kReleaseTau);
        CHECK(smoother.value[2] > 0.30f);

        // Peak-hold decays but never below the value.
        for (int i = 0; i < 100; ++i) smoother.update(only(2, 0.0f), 0.01f);
        CHECK(smoother.value[2] < 0.01f);
        CHECK(smoother.peak[2] >= smoother.value[2]);
        CHECK(smoother.peak[2] < 0.05f);
        CHECK(!std::isnan(smoother.value[2]));
    }

    // ---------------------------------------------------------- demo source
    {
        bool ok = true;
        for (int i = 0; i < 400; ++i) {
            const auto levels = sonar::syntheticLevels(static_cast<float>(i) * 0.02f);
            for (int c = 0; c < kChannels; ++c) {
                const float v = levels[static_cast<std::size_t>(c)];
                if (std::isnan(v) || v < 0.0f || v > 1.0f) ok = false;
            }
        }
        CHECK(ok);
    }

    if (gFailures == 0) {
        std::printf("mapping_test: all checks passed\n");
        return 0;
    }
    std::printf("mapping_test: %d check(s) failed\n", gFailures);
    return 1;
}
