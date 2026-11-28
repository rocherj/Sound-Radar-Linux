// ---------------------------------------------------------------------------
// Sound-Radar-Linux - main.cpp
//
// GTK3 + gtk-layer-shell overlay (transparent, click-through, always on top)
// rendering a Dear ImGui radar with OpenGL, fed by PipeWire (see audio.cpp).
// ---------------------------------------------------------------------------
#include <gtk/gtk.h>
#include <gtk-layer-shell.h>
#include <glib-unix.h>

#ifdef GDK_WINDOWING_WAYLAND
#include <gdk/gdkwayland.h> // gdk_wayland_window_get_wl_surface(), wl_surface_*
#endif

#include "gl_loader.h"

#include "imgui.h"
#include "backends/imgui_impl_opengl3.h"

#include <algorithm>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "audio.hpp"
#include "config.hpp"
#include "mapping.hpp"
#include "pointer_source.hpp"
#include "render.hpp"

namespace {

// ---------------------------------------------------------------------------
// Options
// ---------------------------------------------------------------------------
struct AppOptions {
    sonar::AudioOptions audio{};
    sonar::RadarStyle style{};
    int monitor = -1;   // -1 = let the compositor choose
    int fps = 60;
    bool demo = false;  // synthetic audio, no PipeWire needed
    std::string dumpFrame; // debug: render one frame to a PPM file, then quit
    float probeSeconds = 0.0f; // debug: print the per-channel levels for N seconds

    bool loopback = true;   // keep the game audible (monitor -> default sink)
    sonar::PointerOptions pointer{}; // mouse driven radar rotation
    float initialYawRad = 0.0f;   // camera yaw
    float initialPitchRad = 30.0f * 3.14159265358979f / 180.0f; // camera elevation
};

void printUsage(const char* argv0) {
    std::printf(
        "Sound-Radar-Linux - accessibility audio radar overlay\n"
        "\n"
        "Usage: %s [options]\n"
        "\n"
        "  --target NAME      PipeWire node.name of the virtual sink  (default: SoundRadar)\n"
        "  --channels N       channels to request                     (default: 8)\n"
        "  --rate HZ          sample rate to request                  (default: 48000)\n"
        "  --monitor N        GDK monitor index (0 = first)           (default: compositor choice)\n"
        "  --radius R         sphere radius, fraction of the screen   (default: 0.30)\n"
        "  --ring-alpha A     opacity of the equator / wireframe      (default: 0.55)\n"
        "  --pull F           how close a loud sound may come, 0..0.9 (default: 0.32)\n"
        "  --opacity O        global overlay opacity 0..1             (default: 1.0)\n"
        "  --fps N            render rate                             (default: 60)\n"
        "  --trail N          particles emitted per sound and per frame (default: 22)\n"

        "  --dot-size F       dot size multiplier                     (default: 4.0)\n"
        "  --no-trail         disable the particle cloud\n"
        "  --no-loopback      do not plug SoundRadar.monitor -> default sink\n"
        "  --sensitivity F     mouse rotation multiplier (camera follow) (default: 1.0)\n"
        "  --mouse-source S   auto | evdev | x11                      (default: auto)\n"
        "  --mouse-invert     invert the mouse rotation direction\n"
        "  --no-mouse         disable mouse driven rotation (fixed radar)\n"
        "  --yaw DEG          initial camera yaw                      (default: 0)\n"
        "  --pitch DEG        initial camera elevation                (default: 30)\n"
        "  --fov DEG          perspective field of view               (default: 60)\n"
        "  --dump-frame FILE  render one frame to a PPM file and quit (debug)\n"
        "  --probe SECONDS    print the level of each of the 8 channels, then quit\n"
        "  --demo             synthetic sound source (no audio hardware needed)\n"
        "  -h, --help         this message\n"
        "\n"
        "Quit with Ctrl+C in the terminal that started it.\n",
        argv0);
}

enum class ParseResult { Ok, Help, Error };

ParseResult parseArgs(int argc, char** argv, AppOptions& opts) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto next = [&](const char* what) -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "error: %s expects a value\n", what);
                return nullptr;
            }
            return argv[++i];
        };

        if (arg == "-h" || arg == "--help") {
            printUsage(argv[0]);
            return ParseResult::Help;
        } else if (arg == "--demo") {
            opts.demo = true;
        } else if (arg == "--no-trail") {
            opts.style.spawnPerFrame = 0;
        } else if (arg == "--no-loopback") {
            opts.loopback = false;
        } else if (arg == "--no-mouse") {
            opts.pointer.enabled = false;
        } else if (arg == "--mouse-invert") {
            opts.pointer.invert = true;
        } else if (arg == "--mouse-source") {
            const char* v = next("--mouse-source");
            if (v == nullptr) return ParseResult::Error;
            const std::string source = v;
            if (source == "evdev") {
                opts.pointer.backend = sonar::PointerBackend::Evdev;
            } else if (source == "x11") {
                opts.pointer.backend = sonar::PointerBackend::X11;
            } else if (source == "auto") {
                opts.pointer.backend = sonar::PointerBackend::Auto;
            } else {
                std::fprintf(stderr, "error: --mouse-source expects auto|evdev|x11\n");
                return ParseResult::Error;
            }
        } else if (arg == "--sensitivity" || arg == "--mouse-sens" ||
                   arg == "--mouse-lean") {
            const char* v = next(arg.c_str());
            if (v == nullptr) return ParseResult::Error;
            opts.pointer.sensitivity =
                std::min(10.0f, std::max(0.0f, static_cast<float>(std::atof(v))));
        } else if (arg == "--yaw") {
            const char* v = next("--yaw");
            if (v == nullptr) return ParseResult::Error;
            opts.initialYawRad = static_cast<float>(std::atof(v)) * 3.14159265358979f / 180.0f;
        } else if (arg == "--pitch") {
            const char* v = next("--pitch");
            if (v == nullptr) return ParseResult::Error;
            const float deg = std::min(80.0f, std::max(-80.0f, static_cast<float>(std::atof(v))));
            opts.initialPitchRad = deg * 3.14159265358979f / 180.0f;
        } else if (arg == "--fov") {
            const char* v = next("--fov");
            if (v == nullptr) return ParseResult::Error;
            opts.style.fovDeg = std::min(110.0f, std::max(30.0f, static_cast<float>(std::atof(v))));
        } else if (arg == "--target") {
            const char* v = next("--target");
            if (v == nullptr) return ParseResult::Error;
            opts.audio.targetNode = v;
        } else if (arg == "--channels") {
            const char* v = next("--channels");
            if (v == nullptr) return ParseResult::Error;
            opts.audio.channels = std::max(1, std::atoi(v));
        } else if (arg == "--rate") {
            const char* v = next("--rate");
            if (v == nullptr) return ParseResult::Error;
            opts.audio.rate = std::max(8000, std::atoi(v));
        } else if (arg == "--monitor") {
            const char* v = next("--monitor");
            if (v == nullptr) return ParseResult::Error;
            opts.monitor = std::atoi(v);
        } else if (arg == "--radius") {
            const char* v = next("--radius");
            if (v == nullptr) return ParseResult::Error;
            const float ratio = static_cast<float>(std::atof(v));
            opts.style.ringRadiusRatio = std::min(0.49f, std::max(0.05f, ratio));
        } else if (arg == "--ring-alpha") {
            const char* v = next("--ring-alpha");
            if (v == nullptr) return ParseResult::Error;
            const float alpha = sonar::clamp01(static_cast<float>(std::atof(v)));
            opts.style.equatorAlpha = alpha;
            opts.style.wireAlpha = std::min(0.5f, alpha * 0.45f);
        } else if (arg == "--pull") {
            const char* v = next("--pull");
            if (v == nullptr) return ParseResult::Error;
            opts.style.intensityPull =
                std::min(0.9f, std::max(0.0f, static_cast<float>(std::atof(v))));
        } else if (arg == "--opacity") {
            const char* v = next("--opacity");
            if (v == nullptr) return ParseResult::Error;
            opts.style.opacity = sonar::clamp01(static_cast<float>(std::atof(v)));
        } else if (arg == "--fps") {
            const char* v = next("--fps");
            if (v == nullptr) return ParseResult::Error;
            opts.fps = std::min(240, std::max(10, std::atoi(v)));
        } else if (arg == "--dump-frame") {
            const char* v = next("--dump-frame");
            if (v == nullptr) return ParseResult::Error;
            opts.dumpFrame = v;
        } else if (arg == "--dot-size") {
            const char* v = next("--dot-size");
            if (v == nullptr) return ParseResult::Error;
            const float scale = std::min(10.0f, std::max(0.5f, static_cast<float>(std::atof(v))));
            opts.style.particleSizeMin = 1.0f * scale;
            opts.style.particleSizeMax = 3.4f * scale;
        } else if (arg == "--probe") {
            const char* v = next("--probe");
            if (v == nullptr) return ParseResult::Error;
            opts.probeSeconds = std::min(120.0f, std::max(1.0f, static_cast<float>(std::atof(v))));
        } else if (arg == "--trail") {
            const char* v = next("--trail");
            if (v == nullptr) return ParseResult::Error;
            opts.style.spawnPerFrame = std::min(12, std::max(0, std::atoi(v)));
        } else {
            std::fprintf(stderr, "error: unknown option '%s' (try --help)\n", arg.c_str());
            return ParseResult::Error;
        }
    }
    return ParseResult::Ok;
}

// ---------------------------------------------------------------------------
// Application state
// ---------------------------------------------------------------------------
struct App {
    AppOptions options{};
    sonar::AudioCapture capture{};
    sonar::RadarParticleSystem particles{};

    GtkWidget* window = nullptr;
    GtkWidget* glArea = nullptr;
    guint tickSource = 0;

    bool imguiReady = false;
    bool glFailed = false;

    // Demo mode state
    float demoTime = 0.0f;
    sonar::LevelSmoother demoSmoother{};

    // Frame timing (monotonic, in microseconds)
    gint64 lastFrameUs = 0;

    // Debug: dump exactly one frame then quit (empty = disabled)
    std::string dumpFramePath;
    int framesRendered = 0;

    // Re-assert the click-through state periodically (surfaces can be recreated)
    guint clickThroughTicks = 0;

    // Radar rotation, driven by the relative mouse motion and smoothed.
    sonar::PointerMotionSource pointer{};
    // 3D camera orbit, driven by the mouse: horizontal motion = yaw around the
    // vertical axis, vertical motion = pitch. The whole hologram turns with it.
    float cameraYaw = 0.0f;
    float cameraPitch = 0.35f;

    // module-loopback we created (0 = none, -1 = already existed)
    int loopbackModule = 0;
};

App* gApp = nullptr; // single window application: a plain global is enough

// ---------------------------------------------------------------------------
// Radar rotation (mouse)
//
// The overlay is click-through and never grabs anything: it cannot receive
// pointer events, and it must not take them away from the game. The relative
// motion is therefore read in the background by PointerMotionSource (XInput2
// raw events under XWayland, evdev devices for Wayland native games) and turned
// into a yaw delta for the whole radar, so the top of the circle keeps facing
// the front of the camera.
// ---------------------------------------------------------------------------
void wrapAngle(float& radians) {
    const float twoPi = 6.283185307179586f;
    const float pi = 3.14159265358979f;
    radians = std::fmod(radians + pi, twoPi);
    if (radians < 0.0f) radians += twoPi;
    radians -= pi;
}

// Built-in conversion from one REL_X unit to a camera yaw, in degrees.
// 0.05 deg/unit matches a high resolution mouse (1900 dpi) on Wayland, where
// the compositor already divides the raw counts; --sensitivity scales it.
constexpr float kDegreesPerCount = 0.05f;

void applyPointerMotion(App& app) {
    float dx = 0.0f;
    float dy = 0.0f;
    if (!app.pointer.pollMotion(&dx, &dy)) return;

    // Mouse right => the camera orbits to the right (yaw); mouse down => the
    // camera goes down (pitch). --mouse-invert flips both axes.
    const float sign = app.options.pointer.invert ? -1.0f : 1.0f;
    const float scale = kDegreesPerCount * app.options.pointer.sensitivity *
                        3.14159265358979f / 180.0f;
    app.cameraYaw -= dx * scale * sign;
    app.cameraPitch -= dy * scale * sign;

    wrapAngle(app.cameraYaw);
    const float limit = 80.0f * 3.14159265358979f / 180.0f;
    app.cameraPitch = std::min(limit, std::max(-limit, app.cameraPitch));
}

// ---------------------------------------------------------------------------
// Click-through
//
// GTK3's gtk_widget_input_shape_combine_region() is only really implemented by
// the X11 backend: on Wayland the wl_surface keeps its default (infinite) input
// region and the overlay swallows every click. We therefore do all three:
//
//   1. gdk_window_set_pass_through()          (GDK level, 3.18+)
//   2. gtk_widget_input_shape_combine_region(empty)  (X11 / XWayland)
//   3. wl_surface_set_input_region(empty)     (Wayland, the actual fix)
//
// The GtkGLArea is a *native* child window: on Wayland it gets its own
// wl_surface/subsurface, so it must be treated exactly like the toplevel,
// otherwise it keeps capturing the pointer on its own.
// ---------------------------------------------------------------------------
void applyClickThrough(GtkWidget* widget) {
    if (widget == nullptr || !gtk_widget_get_realized(widget)) return;

    GdkWindow* gdkWindow = gtk_widget_get_window(widget);
    if (gdkWindow == nullptr) return;

    // (1) GDK: "this window is a ghost, never receive input".
    gdk_window_set_pass_through(gdkWindow, TRUE);

    // (2) GDK/X11: empty input shape. Note: gtk_widget_input_shape_combine_region()
    // asserts when the widget has no GdkWindow of its own (a plain GtkWindow never
    // does), so we go through the GdkWindow directly.
    cairo_region_t* emptyRegion = cairo_region_create();
    gdk_window_input_shape_combine_region(gdkWindow, emptyRegion, 0, 0);
    cairo_region_destroy(emptyRegion);

    // (3) Wayland: an empty wl_region as the surface input region.
    bool waylandApplied = false;
#ifdef GDK_WINDOWING_WAYLAND
    if (GDK_IS_WAYLAND_WINDOW(gdkWindow)) {
        GdkDisplay* gdkDisplay = gdk_window_get_display(gdkWindow);
        struct wl_surface* surface = gdk_wayland_window_get_wl_surface(gdkWindow);
        if (surface != nullptr && gdkDisplay != nullptr && GDK_IS_WAYLAND_DISPLAY(gdkDisplay)) {
            // wl_region objects are created by wl_compositor.create_region()
            // (there is no standalone wl_region_create()); GDK gives us the
            // compositor it marshals the protocol through.
            struct wl_compositor* compositor = gdk_wayland_display_get_wl_compositor(gdkDisplay);
            if (compositor != nullptr) {
                struct wl_region* emptyWlRegion = wl_compositor_create_region(compositor);
                if (emptyWlRegion != nullptr) {
                    wl_surface_set_input_region(surface, emptyWlRegion);
                    wl_surface_commit(surface);
                    wl_region_destroy(emptyWlRegion); // the server keeps its own reference
                    waylandApplied = true;
                }
            }
        }
    }
#endif

    if (waylandApplied &&
        g_object_get_data(G_OBJECT(widget), "sonar-click-through") == nullptr) {
        g_object_set_data(G_OBJECT(widget), "sonar-click-through", GINT_TO_POINTER(1));
        std::printf("[sound-radar] click-through: empty wl_surface input region applied\n");
    }
}

void applyClickThroughAll(App& app) {
    applyClickThrough(app.window);
    applyClickThrough(app.glArea);
}

gboolean onIdleClickThrough(gpointer userData) {
    auto* app = static_cast<App*>(userData);
    if (app != nullptr) applyClickThroughAll(*app);
    return G_SOURCE_REMOVE;
}

void onWindowRealize(GtkWidget* widget, gpointer /*userData*/) {
    applyClickThrough(widget);
}

// GtkWidget::map is VOID__VOID: it does NOT pass a GdkEvent. Getting this
// signature wrong means userData is read from a stale register and the next
// dereference segfaults.
void onWindowMap(GtkWidget* widget, gpointer /*userData*/) {
    // Surfaces can be (re)created on map: re-apply.
    applyClickThrough(widget);
    if (gApp != nullptr) applyClickThroughAll(*gApp);
}

// ---------------------------------------------------------------------------
// Dear ImGui / OpenGL
// ---------------------------------------------------------------------------
void onGlRealize(GtkGLArea* area, gpointer /*userData*/) {
    gtk_gl_area_make_current(area);
    if (gtk_gl_area_get_error(area) != nullptr) {
        std::fprintf(stderr, "[sound-radar] OpenGL context creation failed: %s\n",
                     gtk_gl_area_get_error(area)->message);
        if (gApp != nullptr) gApp->glFailed = true;
        return;
    }

    std::printf("[sound-radar] OpenGL %s / %s\n",
                reinterpret_cast<const char*>(glGetString(GL_VERSION)),
                reinterpret_cast<const char*>(glGetString(GL_RENDERER)));

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;   // we never persist any window layout
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouse; // overlay is click-through
    ImGui::StyleColorsDark();

    // Mesa gives us a 4.6 Core Profile context: GLSL 1.30 is a compatibility
    // profile version, so ask for 1.50 when the context is core profile.
    GLint profileMask = 0;
    glGetIntegerv(GL_CONTEXT_PROFILE_MASK, &profileMask);
    const bool coreProfile = (profileMask & GL_CONTEXT_CORE_PROFILE_BIT) != 0;
    const char* glslVersion = coreProfile ? "#version 150" : "#version 130";
    std::printf("[sound-radar] GLSL version: %s\n", glslVersion);

    if (!ImGui_ImplOpenGL3_Init(glslVersion)) {
        std::fprintf(stderr, "[sound-radar] ImGui OpenGL3 backend init failed\n");
        return;
    }
    if (gApp != nullptr) gApp->imguiReady = true;

    // The GL area is its own wl_surface: make it invisible to the pointer too.
    applyClickThrough(GTK_WIDGET(area));
}

void onGlUnrealize(GtkGLArea* area, gpointer /*userData*/) {
    if (gApp == nullptr || !gApp->imguiReady) return;
    gtk_gl_area_make_current(area);
    ImGui_ImplOpenGL3_Shutdown();
    ImGui::DestroyContext();
    gApp->imguiReady = false;
}

// Builds the frame to display (real capture or synthetic demo source).
sonar::RadarFrame nextFrame(App& app, float dt) {
    if (!app.options.demo) return app.capture.latestFrame();

    app.demoTime += dt;
    const auto raw = sonar::syntheticLevels(app.demoTime);
    app.demoSmoother.update(raw, dt);
    return app.demoSmoother.frame();
}

// Debug helper: writes the current framebuffer as a binary PPM and reports how
// much of it is fully transparent. Used by --dump-frame to prove that the
// overlay really draws something (without screenshotting the whole desktop).
void dumpFramebuffer(const char* path, int width, int height) {
    if (width <= 0 || height <= 0) return;

    std::vector<unsigned char> pixels(static_cast<std::size_t>(width) * height * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);

    GLint readFbo = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFbo);
    glReadBuffer(readFbo != 0 ? GL_COLOR_ATTACHMENT0 : GL_BACK);
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());

    FILE* file = std::fopen(path, "wb");
    if (file == nullptr) {
        std::fprintf(stderr, "[sound-radar] cannot write %s\n", path);
        return;
    }
    std::fprintf(file, "P6\n%d %d\n255\n", width, height);

    std::size_t transparent = 0;
    for (int y = height - 1; y >= 0; --y) { // GL rows are bottom-up
        for (int x = 0; x < width; ++x) {
            const unsigned char* p = &pixels[(static_cast<std::size_t>(y) * width + x) * 4];
            if (p[3] == 0) ++transparent;
            const unsigned char rgb[3] = {p[0], p[1], p[2]};
            std::fwrite(rgb, 1, 3, file);
        }
    }
    std::fclose(file);

    std::printf("[sound-radar] frame dumped to %s (%dx%d, %.1f%% fully transparent)\n", path,
                width, height,
                100.0 * static_cast<double>(transparent) / (static_cast<double>(width) * height));
}

gboolean onGlRender(GtkGLArea* area, GdkGLContext* /*context*/, gpointer /*userData*/) {
    if (gApp == nullptr || gApp->glArea != reinterpret_cast<GtkWidget*>(area)) return TRUE;
    gtk_gl_area_make_current(area);
    if (gtk_gl_area_get_error(area) != nullptr) return TRUE;
    // With auto_render disabled we are responsible for attaching the drawable.
    gtk_gl_area_attach_buffers(area);

    App& app = *gApp;
    if (!app.imguiReady) return TRUE;

    // Physical size of the framebuffer, logical size for ImGui.
    const int logicalWidth = gtk_widget_get_allocated_width(GTK_WIDGET(area));
    const int logicalHeight = gtk_widget_get_allocated_height(GTK_WIDGET(area));
    if (logicalWidth <= 0 || logicalHeight <= 0) return TRUE;
    const int scale = std::max(1, gtk_widget_get_scale_factor(GTK_WIDGET(area)));

    // Fully transparent clear: the compositor blends this surface over the game.
    glViewport(0, 0, logicalWidth * scale, logicalHeight * scale);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    // Frame timing (ImGui needs a delta time when no platform backend is used).
    const gint64 nowUs = g_get_monotonic_time();
    float dt = 1.0f / 60.0f;
    if (app.lastFrameUs != 0) {
        dt = static_cast<float>(nowUs - app.lastFrameUs) * 1e-6f;
        dt = std::min(std::max(dt, 1.0f / 1000.0f), 0.25f);
    }
    app.lastFrameUs = nowUs;

    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(logicalWidth), static_cast<float>(logicalHeight));
    io.DisplayFramebufferScale = ImVec2(static_cast<float>(scale), static_cast<float>(scale));
    io.DeltaTime = dt;

    ImGui_ImplOpenGL3_NewFrame();
    ImGui::NewFrame();

    // The 3D camera follows the mouse: the whole hologram turns with it.
    app.options.style.rotationRad = app.cameraYaw;
    app.options.style.pitchRad = app.cameraPitch;

    const sonar::RadarFrame frame = nextFrame(app, dt);
    const float ringRadius = sonar::RadarRadius(io.DisplaySize, app.options.style);
    app.particles.update(frame, ringRadius, dt, app.options.style);
    sonar::RenderOverlay(frame, app.particles, ImGui::GetTime(), app.options.style);

    ImGui::Render();
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

    // Dump once the audio/particles have settled (about half a second), so the
    // captured frame is representative instead of the very first empty one.
    if (!app.dumpFramePath.empty() && ++app.framesRendered >= 40) {
        dumpFramebuffer(app.dumpFramePath.c_str(), logicalWidth * scale, logicalHeight * scale);
        app.dumpFramePath.clear();
        gtk_main_quit();
    }
    return TRUE;
}

gboolean onTick(gpointer userData) {
    auto* app = static_cast<App*>(userData);

    // Drain the mouse motion of the last frame before asking for a repaint, so
    // the held direction is always up to date when the frame is drawn.
    applyPointerMotion(*app);

    if (app->glArea != nullptr) gtk_gl_area_queue_render(GTK_GL_AREA(app->glArea));

    // Compositors (and GDK) may recreate the wl_surface on configure; re-assert
    // the empty input region about once per second so the overlay can never
    // start swallowing clicks again.
    if (++app->clickThroughTicks >= 60) {
        app->clickThroughTicks = 0;
        applyClickThroughAll(*app);
    }
    return G_SOURCE_CONTINUE;
}

gboolean onUnixSignal(gpointer /*userData*/) {
    gtk_main_quit();
    return G_SOURCE_CONTINUE;
}

void onWindowDestroy(GtkWidget* /*widget*/, gpointer /*userData*/) {
    // GTK is about to finalise the whole hierarchy: do not touch the widgets
    // again from main().
    if (gApp != nullptr) {
        gApp->glArea = nullptr;
        gApp->window = nullptr;
    }
    gtk_main_quit();
}

// ---------------------------------------------------------------------------
// Window setup: transparent, click-through, always on top, full screen
// ---------------------------------------------------------------------------
bool setupWindow(App& app) {
    if (!gtk_layer_is_supported()) {
        std::fprintf(stderr,
                     "[sound-radar] fatal: this Wayland compositor does not implement "
                     "wlr-layer-shell (required). KWin, Mutter (GNOME 45+), Hyprland, Sway and "
                     "wlroots based compositors do.\n");
        return false;
    }

    GtkWidget* window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    app.window = window;

    gtk_window_set_title(GTK_WINDOW(window), "Sound Radar");
    gtk_window_set_decorated(GTK_WINDOW(window), FALSE);
    gtk_window_set_skip_taskbar_hint(GTK_WINDOW(window), TRUE);
    gtk_window_set_skip_pager_hint(GTK_WINDOW(window), TRUE);
    // Never take focus, never steal keys from the game.
    gtk_window_set_accept_focus(GTK_WINDOW(window), FALSE);
    gtk_window_set_focus_on_map(GTK_WINDOW(window), FALSE);
    gtk_widget_set_can_focus(window, FALSE);
    gtk_widget_set_app_paintable(window, TRUE); // do not let GTK paint a background

    // Alpha capable visual: mandatory for a transparent overlay.
    GdkScreen* screen = gtk_widget_get_screen(window);
    GdkVisual* visual = gdk_screen_get_rgba_visual(screen);
    if (visual != nullptr && gdk_screen_is_composited(screen)) {
        gtk_widget_set_visual(window, visual);
    } else {
        std::fprintf(stderr, "[sound-radar] warning: no RGBA visual available, "
                             "the overlay will not be transparent\n");
    }

    // ---- layer shell: OVERLAY layer, anchored to all four edges
    gtk_layer_init_for_window(GTK_WINDOW(window));
    gtk_layer_set_namespace(GTK_WINDOW(window), "sound-radar");
    gtk_layer_set_layer(GTK_WINDOW(window), GTK_LAYER_SHELL_LAYER_OVERLAY);
    gtk_layer_set_anchor(GTK_WINDOW(window), GTK_LAYER_SHELL_EDGE_TOP, TRUE);
    gtk_layer_set_anchor(GTK_WINDOW(window), GTK_LAYER_SHELL_EDGE_BOTTOM, TRUE);
    gtk_layer_set_anchor(GTK_WINDOW(window), GTK_LAYER_SHELL_EDGE_LEFT, TRUE);
    gtk_layer_set_anchor(GTK_WINDOW(window), GTK_LAYER_SHELL_EDGE_RIGHT, TRUE);
    gtk_layer_set_margin(GTK_WINDOW(window), GTK_LAYER_SHELL_EDGE_TOP, 0);
    gtk_layer_set_margin(GTK_WINDOW(window), GTK_LAYER_SHELL_EDGE_BOTTOM, 0);
    gtk_layer_set_margin(GTK_WINDOW(window), GTK_LAYER_SHELL_EDGE_LEFT, 0);
    gtk_layer_set_margin(GTK_WINDOW(window), GTK_LAYER_SHELL_EDGE_RIGHT, 0);
    // -1: reserve no space for panels/docks, the overlay is purely floating.
    gtk_layer_set_exclusive_zone(GTK_WINDOW(window), -1);

    // Keyboard: NONE means the compositor never gives this surface the
    // keyboard focus, so every keystroke keeps going to the game.
    gtk_layer_set_keyboard_mode(GTK_WINDOW(window), GTK_LAYER_SHELL_KEYBOARD_MODE_NONE);

    if (app.options.monitor >= 0) {
        GdkDisplay* display = gdk_display_get_default();
        GdkMonitor* monitor = gdk_display_get_monitor(display, app.options.monitor);
        if (monitor != nullptr) {
            gtk_layer_set_monitor(GTK_WINDOW(window), monitor);
        } else {
            std::fprintf(stderr, "[sound-radar] warning: monitor %d not found, using default\n",
                         app.options.monitor);
        }
    }

    // ---- OpenGL widget
    GtkWidget* area = gtk_gl_area_new();
    app.glArea = area;
    gtk_gl_area_set_has_alpha(GTK_GL_AREA(area), TRUE);
    gtk_gl_area_set_has_depth_buffer(GTK_GL_AREA(area), FALSE);
    gtk_gl_area_set_has_stencil_buffer(GTK_GL_AREA(area), FALSE);
    // We drive the redraws ourselves, so that the overlay only repaints when a
    // new audio frame has been analysed.
    gtk_gl_area_set_auto_render(GTK_GL_AREA(area), FALSE);
    g_signal_connect(area, "realize", G_CALLBACK(onGlRealize), nullptr);
    g_signal_connect(area, "unrealize", G_CALLBACK(onGlUnrealize), nullptr);
    g_signal_connect(area, "render", G_CALLBACK(onGlRender), nullptr);
    gtk_container_add(GTK_CONTAINER(window), area);

    // ---- click-through hooks: as early as possible and again on map
    g_signal_connect(window, "realize", G_CALLBACK(onWindowRealize), nullptr);
    g_signal_connect(window, "map", G_CALLBACK(onWindowMap), &app);
    g_signal_connect(area, "map", G_CALLBACK(onWindowMap), &app);
    g_signal_connect(window, "destroy", G_CALLBACK(onWindowDestroy), nullptr);

    gtk_widget_show_all(window);

    // Surfaces are effectively created during show_all(): one extra pass once
    // the main loop is idle guarantees the input region is in place before the
    // user can click on anything.
    g_idle_add(onIdleClickThrough, &app);
    return true;
}

// Debug helper: watches the captured stream for N seconds and prints the peak
// level seen on each of the 8 channels. This is the same audio path as the
// radar, so it tells exactly what the game really sends (a stereo game shows
// only FL/FR, a binaural mix shows all the energy on the front pair while a
// real 7.1 mix lights up RL/RR/SL/SR).
int runChannelProbe(const AppOptions& options) {
    sonar::AudioCapture capture;
    if (!capture.start(options.audio)) {
        std::fprintf(stderr, "[sound-radar] probe: cannot start capture: %s\n",
                     capture.lastError().c_str());
        return 1;
    }

    std::array<float, sonar::kChannels> peak{};
    peak.fill(0.0f);
    float peakIntensity = 0.0f;

    const gint64 endUs = g_get_monotonic_time() +
                         static_cast<gint64>(options.probeSeconds * 1.0e6);
    while (g_get_monotonic_time() < endUs) {
        const sonar::RadarFrame frame = capture.latestFrame();
        for (int i = 0; i < sonar::kChannels; ++i) {
            peak[static_cast<std::size_t>(i)] =
                std::max(peak[static_cast<std::size_t>(i)], frame.levels[static_cast<std::size_t>(i)]);
        }
        peakIntensity = std::max(peakIntensity, frame.intensity);
        g_usleep(20000);
    }
    capture.stop();

    std::printf("\n[probe] listening for %.0f s on '%s' (%d channels)\n", options.probeSeconds,
                options.audio.targetNode.c_str(), options.audio.channels);
    for (int i = 0; i < sonar::kChannels; ++i) {
        const float level = peak[static_cast<std::size_t>(i)];
        std::printf("  %-3s %6.1f %%  ", sonar::kChannelNames[static_cast<std::size_t>(i)],
                   100.0f * level);
        const int bars = static_cast<int>(std::lround(level * 40.0f));
        for (int b = 0; b < bars; ++b) std::printf("#");
        std::printf("\n");
    }
    std::printf("  peak global intensity: %.1f %%\n", 100.0f * peakIntensity);

    // Direction the radar currently draws, in degrees
    // (0 = right, 90 = rear, 180 = left, 270 = front).
    const sonar::RadarFrame last = capture.latestFrame();
    const float deg = std::atan2(last.direction.y, last.direction.x) * 180.0f / 3.14159265358979f;
    std::printf("  direction: %.0f deg (intensity %.0f %%, %s)\n", deg,
                100.0f * last.intensity, last.dominant >= 0 ? "located" : "held");
    return 0;
}

} // namespace

// ---------------------------------------------------------------------------
int main(int argc, char** argv) {
    AppOptions options;
    switch (parseArgs(argc, argv, options)) {
    case ParseResult::Help:
        return 0;
    case ParseResult::Error:
        return 2;
    case ParseResult::Ok:
        break;
    }

    if (options.probeSeconds > 0.0f) {
        return runChannelProbe(options);
    }

    App app;
    app.options = options;
    app.options.style.rotationRad = options.initialYawRad;
    app.options.style.pitchRad = options.initialPitchRad;
    app.dumpFramePath = options.dumpFrame;
    app.cameraYaw = options.initialYawRad;
    app.cameraPitch = options.initialPitchRad;
    gApp = &app;

    // Audio first: the UI should already have data on its very first frame.
    if (!options.demo) {
        if (!app.capture.start(options.audio)) {
            std::fprintf(stderr,
                         "[sound-radar] could not start audio capture: %s\n"
                         "[sound-radar] check that PipeWire is running and that the sink '%s' "
                         "exists (see pipewire/99-sound-radar-sink.conf).\n"
                         "[sound-radar] tip: '%s --demo' runs the overlay with synthetic audio.\n",
                         app.capture.lastError().c_str(), options.audio.targetNode.c_str(),
                         argv[0]);
            return 1;
        }
    }

    // ---- keep the game audible: SoundRadar.monitor -> default sink
    const bool oneShot = !options.dumpFrame.empty();
    if (!options.demo && !oneShot && options.loopback) {
        std::string loopbackLog;
        app.loopbackModule = sonar::ensureMonitorLoopback(options.audio.targetNode, &loopbackLog);
        if (!loopbackLog.empty()) std::printf("[sound-radar] %s\n", loopbackLog.c_str());
    }

    gtk_init(&argc, &argv);

    if (!setupWindow(app)) {
        sonar::removeLoopback(app.loopbackModule);
        app.capture.stop();
        return 1;
    }

    // ---- mouse driven radar rotation (never grabs the pointer)
    {
        std::string pointerLog;
        app.pointer.start(options.pointer, &pointerLog);
        for (std::size_t start = 0; start < pointerLog.size();) {
            const std::size_t end = pointerLog.find('\n', start);
            const std::string line = pointerLog.substr(
                start, end == std::string::npos ? std::string::npos : end - start);
            if (!line.empty()) std::printf("[sound-radar] %s\n", line.c_str());
            if (end == std::string::npos) break;
            start = end + 1;
        }
        if (app.pointer.running()) {
            std::printf("[sound-radar] rotation source: %s, sensitivity %.2f%s\n",
                        app.pointer.backendName().c_str(), options.pointer.sensitivity,
                        options.pointer.invert ? ", inverted" : "");
        }
    }
    g_unix_signal_add(SIGINT, onUnixSignal, nullptr);
    g_unix_signal_add(SIGTERM, onUnixSignal, nullptr);

    app.tickSource = g_timeout_add(static_cast<guint>(std::max(1, 1000 / std::max(1, options.fps))),
                                   onTick, &app);

    gtk_main();

    // ---- orderly shutdown
    if (app.tickSource != 0) {
        g_source_remove(app.tickSource);
        app.tickSource = 0;
    }
    app.pointer.stop();
    sonar::removeLoopback(app.loopbackModule);
    app.capture.stop();
    if (app.glArea != nullptr) {
        // Destroying the GL area runs "unrealize" (ImGui shutdown) if it is still alive.
        gtk_widget_destroy(app.glArea);
        app.glArea = nullptr;
    }
    gApp = nullptr;
    return 0;
}
