// ---------------------------------------------------------------------------
// Sound-Radar-Linux - config.hpp
//
// Single place to tune both the audio analysis and the radar visuals.
// Everything here is constexpr/inline so it costs nothing at runtime.
// ---------------------------------------------------------------------------
#pragma once

#include <array>
#include <cstddef>

namespace sonar {

// The virtual sink is created with 8 channels in the canonical 7.1 order used
// by ALSA / WAV / PipeWire: FL FR FC LFE RL RR SL SR.
inline constexpr int kChannels = 8;

inline constexpr std::array<const char*, kChannels> kChannelNames = {
    "FL", "FR", "FC", "LFE", "RL", "RR", "SL", "SR"};

inline constexpr std::array<const char*, kChannels> kChannelLongNames = {
    "Front Left", "Front Right", "Front Center", "Low Frequency",
    "Rear Left",  "Rear Right",  "Side Left",    "Side Right"};

// Screen space is ImGui space: +X right, +Y DOWN.
// => "front" (in front of the player) is -Y, "rear" is +Y.
struct ChannelDirection {
    float x;      // -1 .. +1
    float y;      // -1 .. +1 (negative = front)
    float weight; // relative contribution to the mix vector
};

inline constexpr std::array<ChannelDirection, kChannels> kChannelDirs = {{
    {-0.7071f, -0.7071f, 1.00f}, // FL  : 45 deg front-left
    {+0.7071f, -0.7071f, 1.00f}, // FR  : 45 deg front-right
    { 0.0000f, -1.0000f, 0.80f}, // FC  : straight ahead (strong but narrow)
    { 0.0000f, -0.5500f, 0.35f}, // LFE : no real direction, front-ish rumble
    {-0.7071f, +0.7071f, 1.00f}, // RL  : 135 deg rear-left
    {+0.7071f, +0.7071f, 1.00f}, // RR  : 135 deg rear-right
    {-1.0000f,  0.0000f, 0.90f}, // SL  : 90 deg hard left
    {+1.0000f,  0.0000f, 0.90f}, // SR  : 90 deg hard right
}};

// ---------------------------------------------------------------------------
// Analysis tuning
// ---------------------------------------------------------------------------

// RMS -> level conversion window, in dBFS. Anything under the floor is silence
// (games/browsers rarely go above -3 dBFS).
inline constexpr float kNoiseFloorDb = -60.0f;
inline constexpr float kCeilingDb = -3.0f;

// Exponential smoothing time constants. Short attack so that gunshots and
// footsteps are instantly visible, longer release so a blip does not flicker.
inline constexpr float kAttackTau = 0.020f;  // seconds
inline constexpr float kReleaseTau = 0.220f; // seconds

// Peak-hold indicator decay (level units per second).
inline constexpr float kPeakFallPerSecond = 0.9f;

// Levels below this are considered digital silence and snapped to 0 so that the
// release curve actually reaches zero instead of trailing forever.
inline constexpr float kSilenceLevel = 0.004f;

// A channel blip is drawn "active" above this level.
inline constexpr float kGateLevel = 0.05f;

} // namespace sonar
