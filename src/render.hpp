// ---------------------------------------------------------------------------
// Sound-Radar-Linux - render.hpp
//
// 3D hologram radar: a wireframe sphere seen through a 60 deg perspective
// camera, with a bright equator. The 7.1 mix has no height information, so
// every sound is placed ON THE EQUATOR (world Y = 0); the particles are born
// there and get a small vertical drift so they "float" inside the sphere.
//
// Everything the 2D radar did is kept: unique weighted direction vector,
// intensity -> distance law, green -> red gradient, trail, several sounds
// merged in one continuous direction.
// ---------------------------------------------------------------------------
#pragma once

#include <cstdint>
#include <deque>

#include "imgui.h"
#include "mapping.hpp"

namespace sonar {

struct RadarStyle {
    // Projected radius of the sphere, as a fraction of the smaller screen side.
    float ringRadiusRatio = 0.30f;
    // Global opacity multiplier (0..1).
    float opacity = 1.0f;

    // ---- 3D camera ---------------------------------------------------------
    // Camera yaw (orbit around the vertical axis) and pitch (elevation).
    float rotationRad = 0.0f;
    float pitchRad = 30.0f * 3.14159265358979f / 180.0f;
    float fovDeg = 60.0f;

    // ---- wireframe ---------------------------------------------------------
    int sphereLatitudes = 5;    // parallels, equator excluded
    int sphereLongitudes = 12;  // meridians
    int sphereSegments = 96;    // points per circle
    float wireAlpha = 0.13f;
    float equatorAlpha = 0.55f;
    float wireThickness = 1.0f;
    float equatorThickness = 1.8f;

    // ---- particle cloud ---------------------------------------------------
    int spawnPerFrame = 22;             // particles emitted per frame
    float particleLifetime = 0.60f;     // seconds before a particle disappears
    float particleSizeMin = 4.0f;       // px (at the centre of the sphere)
    float particleSizeMax = 13.6f;      // px
    float particleJitterDeg = 11.0f;    // angular spread along the equator
    float particleJitterPx = 16.0f;     // radial spread of the spray
    float particleFloatPx = 26.0f;      // vertical spread at birth
    float particleFloatSpeed = 9.0f;    // initial vertical speed (px/s)
    int maxParticles = 7000;            // hard cap (performance guard)
    float mixSmoothing = 0.14f;         // time constant of the direction filter
    // How far a loud sound is allowed to come towards the centre, as a
    // fraction of the radius (0.32 => the dots stay in the outer two thirds).
    float intensityPull = 0.32f;
};

// One particle: a direction on the equator, a distance from the centre and a
// vertical offset so it floats inside the sphere. It only fades out.
struct RadarParticle {
    glm::vec2 direction{0.0f, -1.0f}; // unit vector in the equator plane
    float radius = 0.0f;              // px from the centre (law already applied)
    float height = 0.0f;              // world Y offset, px
    float riseSpeed = 0.0f;           // vertical speed, px/s
    float size = 2.0f;                // px
    float intensity = 0.0f;           // 0..1, drives the colour
    float life = 0.0f;                // seconds left
    float maxLife = 1.0f;             // seconds at birth
};

class RadarParticleSystem {
public:
    // Smooths the unique direction vector, emits a spray on the equator and
    // ages the existing particles.
    void update(const RadarFrame& frame, float ringRadiusPx, float dt, const RadarStyle& style);

    void clear();

    const std::deque<RadarParticle>& particles() const { return particles_; }

    glm::vec2 mixDirection() const { return mixDirection_; }
    float mixIntensity() const { return mixIntensity_; }

private:
    float random01();

    std::deque<RadarParticle> particles_;
    glm::vec2 mixDirection_{0.0f, -1.0f};
    float mixIntensity_ = 0.0f;
    std::uint32_t rng_ = 0x1F123BB5u;
};

// Projected radius of the sphere for the current screen size (px).
float RadarRadius(const ImVec2& displaySize, const RadarStyle& style);

// Position law along the equator: maxRadius - intensity * maxRadius * pull,
// clamped so a dot can never reach the centre.
float EffectiveRadius(float maxRadius, float intensity, float pull = 0.5f);

// Green (low) -> yellow -> orange -> red (high).
ImVec4 LevelColorVec4(float level, float alpha);
ImU32 LevelColor(float level, float alpha);

// Draws the wireframe sphere, the equator, the direction line and the cloud.
void DrawRadar(ImDrawList* drawList, const ImVec2& center, const ImVec2& displaySize,
               const RadarFrame& frame, const RadarParticleSystem& system, float timeSeconds,
               const RadarStyle& style);

// Convenience entry point (main viewport, centred).
void RenderOverlay(const RadarFrame& frame, const RadarParticleSystem& system, float timeSeconds,
                   const RadarStyle& style);

} // namespace sonar
