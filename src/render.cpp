// ---------------------------------------------------------------------------
// Sound-Radar-Linux - render.cpp
//
// 3D hologram radar.
//   * wireframe sphere (parallels + meridians) with a bright equator
//   * 60 deg perspective camera, orbit driven by the mouse (yaw / pitch)
//   * the 7.1 mix has no height, so every sound sits on the equator; the
//     particles are born there and drift vertically to float in the sphere
//   * one continuous direction, one direction line, green -> red gradient
//
// The 3D is done with GLM matrices and projected by hand onto the ImGui draw
// list: the overlay has no depth buffer and everything is already composited by
// the same OpenGL context, so this keeps one single draw path.
// ---------------------------------------------------------------------------
#include "render.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

namespace sonar {
namespace {

constexpr float kPi = 3.14159265358979f;

inline ImU32 white(float alpha) {
    const int a = static_cast<int>(clamp01(alpha) * 255.0f + 0.5f);
    return IM_COL32(255, 255, 255, a);
}

inline float faded(const RadarStyle& style, float alpha) { return clamp01(alpha * style.opacity); }

inline glm::vec2 rotateVector(const glm::vec2& v, float radians) {
    if (radians == 0.0f) return v;
    const float c = std::cos(radians);
    const float s = std::sin(radians);
    return glm::vec2(v.x * c - v.y * s, v.x * s + v.y * c);
}

// Audio -> WORLD, with the camera yaw compensated so the radar stays relative to
// the camera: screen +X stays right, screen +Y (down) becomes +Z ("behind" the
// player), the front is -Z and the elevation (there is no height channel in 7.1,
// it is synthesised from the LFE and the intensity) goes up.
// Counter-rotating by the yaw keeps a sound at the same place on screen whatever
// the direction the player looks at, while the pitch is left as the viewing
// angle so the far side of the sphere still reads as the top of the radar.
inline glm::vec3 audioWorldPoint(const glm::vec2& direction, float radius, float elevation,
                                 float yaw) {
    const float h = std::min(std::max(elevation, -1.0f), 1.0f);
    const float horizontal = std::sqrt(std::max(0.02f, 1.0f - h * h)) * radius;
    const glm::vec3 local(direction.x * horizontal, h * radius, direction.y * horizontal);
    const float c = std::cos(yaw);
    const float s = std::sin(yaw);
    return glm::vec3(local.x * c + local.z * s, local.y, -local.x * s + local.z * c);
}

struct Camera {
    glm::mat4 viewProj{1.0f};
    glm::mat4 view{1.0f};
    ImVec2 center{};
    ImVec2 half{};
    float distance = 3.0f;

    bool project(const glm::vec3& world, ImVec2* screen, float* depth) const {
        const glm::vec4 clip = viewProj * glm::vec4(world, 1.0f);
        if (clip.w <= 1e-3f) return false;
        const glm::vec3 ndc = glm::vec3(clip) / clip.w;
        if (screen != nullptr) {
            *screen = ImVec2(center.x + ndc.x * half.x, center.y - ndc.y * half.y);
        }
        if (depth != nullptr) {
            const glm::vec4 viewPos = view * glm::vec4(world, 1.0f);
            *depth = -viewPos.z; // positive in front of the camera
        }
        return true;
    }
};

Camera makeCamera(const ImVec2& center, const ImVec2& displaySize, float projectedRadiusPx,
                  const RadarStyle& style) {
    const float fovRad = glm::radians(std::min(std::max(style.fovDeg, 25.0f), 120.0f));
    const float halfHeight = std::max(displaySize.y, 1.0f) * 0.5f;
    // Distance that makes a unit sphere cover the requested radius on screen.
    const float distance =
        halfHeight / std::max(projectedRadiusPx * std::tan(fovRad * 0.5f), 1.0f);

    const float pitch = glm::clamp(style.pitchRad, glm::radians(-80.0f), glm::radians(80.0f));
    const float yaw = style.rotationRad;
    const glm::vec3 eye(std::sin(yaw) * std::cos(pitch) * distance, std::sin(pitch) * distance,
                        std::cos(yaw) * std::cos(pitch) * distance);

    Camera camera;
    camera.view = glm::lookAt(eye, glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    const float aspect = displaySize.x / std::max(displaySize.y, 1.0f);
    const glm::mat4 projection =
        glm::perspective(fovRad, aspect, std::max(distance * 0.02f, 0.01f), distance * 6.0f);
    camera.viewProj = projection * camera.view;
    camera.center = center;
    camera.half = ImVec2(displaySize.x * 0.5f, displaySize.y * 0.5f);
    camera.distance = distance;
    return camera;
}

// A point on the unit sphere from a latitude (deg, -90..90) and a longitude.
inline glm::vec3 spherePoint(float latitudeRad, float longitudeRad) {
    const float c = std::cos(latitudeRad);
    return glm::vec3(c * std::cos(longitudeRad), std::sin(latitudeRad), c * std::sin(longitudeRad));
}

} // namespace

// ---------------------------------------------------------------------------
// Colour ramp: green below 0.3, yellow/orange in between, red above 0.7.
// ---------------------------------------------------------------------------
ImVec4 LevelColorVec4(float level, float alpha) {
    struct Stop {
        float at;
        float r, g, b;
    };
    static constexpr Stop kStops[] = {
        {0.00f, 0.00f, 1.00f, 0.00f}, // green
        {0.25f, 0.10f, 1.00f, 0.00f}, // green
        {0.45f, 1.00f, 1.00f, 0.00f}, // yellow
        {0.70f, 1.00f, 0.45f, 0.00f}, // orange
        {0.85f, 1.00f, 0.15f, 0.00f},
        {1.00f, 1.00f, 0.00f, 0.00f}, // red
    };
    constexpr int kCount = static_cast<int>(sizeof(kStops) / sizeof(kStops[0]));

    const float t = clamp01(level);
    const float a = clamp01(alpha);
    if (t <= kStops[0].at) return ImVec4(kStops[0].r, kStops[0].g, kStops[0].b, a);

    for (int i = 1; i < kCount; ++i) {
        if (t <= kStops[i].at) {
            const Stop& lo = kStops[i - 1];
            const Stop& hi = kStops[i];
            const float span = std::max(1e-5f, hi.at - lo.at);
            const float k = (t - lo.at) / span;
            return ImVec4(lerp(lo.r, hi.r, k), lerp(lo.g, hi.g, k), lerp(lo.b, hi.b, k), a);
        }
    }
    return ImVec4(1.0f, 0.0f, 0.0f, a);
}

ImU32 LevelColor(float level, float alpha) {
    return ImGui::ColorConvertFloat4ToU32(LevelColorVec4(level, alpha));
}

// ---------------------------------------------------------------------------
// Geometry
// ---------------------------------------------------------------------------
float RadarRadius(const ImVec2& displaySize, const RadarStyle& style) {
    return std::min(displaySize.x, displaySize.y) * style.ringRadiusRatio;
}

float EffectiveRadius(float maxRadius, float intensity, float pull) {
    const float t = clamp01(intensity);
    const float ratio = std::min(std::max(pull, 0.0f), 0.95f);
    const float radius = maxRadius - t * (maxRadius * ratio);
    return std::max(radius, maxRadius * (1.0f - ratio));
}

// ---------------------------------------------------------------------------
// Particle system: single source on the equator, with a floating height
// ---------------------------------------------------------------------------
float RadarParticleSystem::random01() {
    rng_ ^= rng_ << 13;
    rng_ ^= rng_ >> 17;
    rng_ ^= rng_ << 5;
    return static_cast<float>(rng_ >> 8) * (1.0f / 16777216.0f);
}

void RadarParticleSystem::update(const RadarFrame& frame, float ringRadiusPx, float dt,
                                 const RadarStyle& style) {
    float step = dt;
    if (!(step > 0.0f)) step = 1.0f / 60.0f;
    step = std::min(step, 0.1f);

    // 1. age the cloud, let it float and drop the dead particles
    const float maxHeight = ringRadiusPx * 0.55f;
    for (RadarParticle& particle : particles_) {
        particle.life -= step;
        particle.height += particle.riseSpeed * step;
        particle.riseSpeed *= std::exp(-step / 0.55f); // the drift damps out
        // stay inside the sphere
        if (particle.height > maxHeight) {
            particle.height = maxHeight;
            particle.riseSpeed = -std::fabs(particle.riseSpeed) * 0.5f;
        } else if (particle.height < -maxHeight) {
            particle.height = -maxHeight;
            particle.riseSpeed = std::fabs(particle.riseSpeed) * 0.5f;
        }
    }
    while (!particles_.empty() && particles_.front().life <= 0.0f) particles_.pop_front();

    // 2. smooth the unique direction / intensity (continuous average, so the
    //    cloud glides between speakers instead of snapping on them)
    const float tau = std::max(style.mixSmoothing, 1e-3f);
    const float alpha = 1.0f - std::exp(-step / tau);

    const glm::vec2 target = (frame.dominant >= 0) ? frame.direction : mixDirection_;
    const glm::vec2 blended = mixDirection_ + (target - mixDirection_) * alpha;
    const float length = std::sqrt(blended.x * blended.x + blended.y * blended.y);
    if (length > 1e-3f) mixDirection_ = glm::vec2(blended.x / length, blended.y / length);
    mixIntensity_ += (clamp01(frame.intensity) - mixIntensity_) * alpha;

    // 3. emit on the equator, with a small vertical offset so the spray floats
    const float intensity = clamp01(mixIntensity_);
    if (frame.dominant >= 0 && intensity > kGateLevel) {
        const float sourceRadius = EffectiveRadius(ringRadiusPx, intensity, style.intensityPull);
        const float maxJitter = style.particleJitterDeg * kPi / 180.0f;
        const float halfRing =
            ringRadiusPx * (1.0f - std::min(std::max(style.intensityPull, 0.0f), 0.95f));

        const int spawn = std::max(1, style.spawnPerFrame);
        const int count =
            std::max(1, static_cast<int>(std::lround(spawn * (0.35f + 0.65f * intensity))));

        for (int n = 0; n < count; ++n) {
            RadarParticle particle;
            const float angle = (random01() * 2.0f - 1.0f) * maxJitter;
            particle.direction = rotateVector(mixDirection_, angle);
            particle.radius = sourceRadius + (random01() * 2.0f - 1.0f) * style.particleJitterPx;
            particle.radius = std::min(std::max(particle.radius, halfRing), ringRadiusPx);
            particle.intensity = clamp01(intensity * (0.9f + 0.2f * random01()));
            particle.maxLife = style.particleLifetime * (0.7f + 0.6f * random01());
            particle.life = particle.maxLife;
            particle.size = lerp(style.particleSizeMax, style.particleSizeMin, random01());
            // Estimated height of the sound (no Z channel in 7.1), plus the
            // small vertical drift that makes the cloud float in the sphere.
            particle.height = std::min(std::max(frame.elevation, -1.0f), 1.0f) * ringRadiusPx * 0.85f +
                              (random01() * 2.0f - 1.0f) * style.particleFloatPx * 0.5f;
            particle.height = std::min(std::max(particle.height, -ringRadiusPx), ringRadiusPx);
            particle.riseSpeed = (random01() * 2.0f - 1.0f) * style.particleFloatSpeed;
            particles_.push_back(particle);
        }
    }

    // 4. performance guard
    const int cap = std::max(64, style.maxParticles);
    while (static_cast<int>(particles_.size()) > cap) particles_.pop_front();
}

void RadarParticleSystem::clear() {
    particles_.clear();
    mixDirection_ = glm::vec2(0.0f, -1.0f);
    mixIntensity_ = 0.0f;
}

// ---------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------
void DrawRadar(ImDrawList* drawList, const ImVec2& center, const ImVec2& displaySize,
               const RadarFrame& frame, const RadarParticleSystem& system, float timeSeconds,
               const RadarStyle& style) {
    (void)timeSeconds;
    const float projectedRadius = RadarRadius(displaySize, style);
    if (drawList == nullptr || projectedRadius < 8.0f) return;

    const Camera camera = makeCamera(center, displaySize, projectedRadius, style);

    // Depth cue: lines and dots on the far side are fainter.
    auto depthFade = [&camera](float depth) {
        const float t = clamp01((camera.distance + 1.0f - depth) * 0.5f);
        return 0.30f + 0.70f * t;
    };

    auto segment = [&](const glm::vec3& a, const glm::vec3& b, float baseAlpha, float thickness) {
        ImVec2 pa;
        ImVec2 pb;
        float depthA = 0.0f;
        float depthB = 0.0f;
        if (!camera.project(a, &pa, &depthA)) return;
        if (!camera.project(b, &pb, &depthB)) return;
        const float alpha = faded(style, baseAlpha * depthFade(0.5f * (depthA + depthB)));
        if (alpha < 0.01f) return;
        drawList->AddLine(pa, pb, white(alpha), thickness);
    };

    auto circle3d = [&](float latitudeRad, float longitudeStep, float baseAlpha, float thickness) {
        const int segments = std::max(24, style.sphereSegments);
        const float stepAngle = 2.0f * kPi / static_cast<float>(segments);
        glm::vec3 previous = spherePoint(latitudeRad, 0.0f);
        for (int i = 1; i <= segments; ++i) {
            const glm::vec3 current = spherePoint(latitudeRad, static_cast<float>(i) * stepAngle);
            segment(previous, current, baseAlpha, thickness);
            previous = current;
        }
        (void)longitudeStep;
    };

    auto meridian = [&](float longitudeRad, float baseAlpha, float thickness) {
        const int segments = std::max(24, style.sphereSegments / 2);
        const float stepAngle = kPi / static_cast<float>(segments);
        glm::vec3 previous = spherePoint(-0.5f * kPi, longitudeRad);
        for (int i = 1; i <= segments; ++i) {
            const float lat = -0.5f * kPi + static_cast<float>(i) * stepAngle;
            const glm::vec3 current = spherePoint(lat, longitudeRad);
            segment(previous, current, baseAlpha, thickness);
            previous = current;
        }
    };

    // ---- parallels (equator excluded) --------------------------------------
    const int latitudes = std::max(0, style.sphereLatitudes);
    for (int i = 1; i <= latitudes; ++i) {
        const float lat = -0.5f * kPi + static_cast<float>(i) * kPi / static_cast<float>(latitudes + 1);
        circle3d(lat, 0.0f, style.wireAlpha, style.wireThickness);
    }

    // ---- meridians ---------------------------------------------------------
    const int longitudes = std::max(2, style.sphereLongitudes);
    for (int i = 0; i < longitudes; ++i) {
        const float lon = static_cast<float>(i) * kPi / static_cast<float>(longitudes);
        meridian(lon, style.wireAlpha, style.wireThickness);
    }

    // ---- equator (the audio plane, drawn brighter) -------------------------
    circle3d(0.0f, 0.0f, style.equatorAlpha, style.equatorThickness);

    // ---- direction line, from the centre to the sound ----------------------
    {
        const float level = clamp01(system.mixIntensity());
        const float length = EffectiveRadius(1.0f, level, style.intensityPull);
        const glm::vec2 dir = system.mixDirection();
        const glm::vec3 tipWorld =
            audioWorldPoint(dir, length, std::min(std::max(frame.elevation, -1.0f), 1.0f),
                            style.rotationRad);

        ImVec2 origin;
        ImVec2 tip;
        float depthOrigin = 0.0f;
        float depthTip = 0.0f;
        if (camera.project(glm::vec3(0.0f), &origin, &depthOrigin) &&
            camera.project(tipWorld, &tip, &depthTip)) {
            const ImU32 color = LevelColor(level, faded(style, 0.80f));
            drawList->AddLine(origin, tip, LevelColor(level, faded(style, 0.14f)), 6.0f);
            drawList->AddLine(origin, tip, color, 2.0f);
            drawList->AddCircleFilled(tip, 3.0f + 2.0f * level, color, 16);
        }
    }

    // ---- particle cloud, on and around the equator -------------------------
    // The system works in pixels; the sphere is a unit sphere, so everything is
    // normalised before being placed in the world.
    const float toWorld = 1.0f / std::max(projectedRadius, 1.0f);
    for (const RadarParticle& particle : system.particles()) {
        const float lifeRatio = clamp01(particle.life / std::max(particle.maxLife, 1e-3f));
        const float alpha = faded(style, 0.80f * lifeRatio * lifeRatio);
        if (alpha < 0.01f) continue;

        glm::vec3 world = audioWorldPoint(particle.direction, particle.radius * toWorld,
                                         particle.height * toWorld, style.rotationRad);
        const float length = glm::length(world);
        if (length > 0.98f) world *= 0.98f / length; // stay inside the sphere
        ImVec2 pos;
        float depth = 0.0f;
        if (!camera.project(world, &pos, &depth)) continue;

        const float perspective = camera.distance / std::max(depth, 0.05f);
        const float size =
            std::max(0.6f, particle.size * (0.35f + 0.65f * lifeRatio) * perspective);
        drawList->AddCircleFilled(pos, size, LevelColor(particle.intensity, alpha), 8);
    }

    // ---- centre marker -----------------------------------------------------
    {
        ImVec2 origin;
        float depth = 0.0f;
        if (camera.project(glm::vec3(0.0f), &origin, &depth)) {
            const float arm = 9.0f;
            const ImU32 color = white(faded(style, 0.35f));
            drawList->AddLine(ImVec2(origin.x - arm, origin.y), ImVec2(origin.x + arm, origin.y),
                              color, 1.0f);
            drawList->AddLine(ImVec2(origin.x, origin.y - arm), ImVec2(origin.x, origin.y + arm),
                              color, 1.0f);
            drawList->AddCircleFilled(origin, 1.5f + 2.5f * clamp01(frame.intensity),
                                      LevelColor(clamp01(frame.intensity), faded(style, 0.80f)),
                                      12);
        }
    }
}

void RenderOverlay(const RadarFrame& frame, const RadarParticleSystem& system, float timeSeconds,
                   const RadarStyle& style) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    if (viewport == nullptr) return;

    ImDrawList* drawList = ImGui::GetForegroundDrawList();
    if (drawList == nullptr) return;

    const ImVec2 center = ImVec2(viewport->Pos.x + viewport->Size.x * 0.5f,
                                 viewport->Pos.y + viewport->Size.y * 0.5f);
    DrawRadar(drawList, center, viewport->Size, frame, system, timeSeconds, style);
}

} // namespace sonar
