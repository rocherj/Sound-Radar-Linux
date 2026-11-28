// ---------------------------------------------------------------------------
// Sound-Radar-Linux - imgui_gl_backend.cpp
//
// Dear ImGui's OpenGL3 backend ships its own minimal GL loader whose Linux
// implementation goes through GLX, which is the wrong path on a pure Wayland
// (EGL) GTK3 application. We therefore tell the backend not to load anything
// ("IMGUI_IMPL_OPENGL_LOADER_CUSTOM") and provide the entry points ourselves
// through libepoxy, the loader GTK3 already links against.
//
// This translation unit exists because ImGui 1.91 no longer includes the header
// named by IMGUI_IMPL_OPENGL_LOADER_CUSTOM: it simply expects the GL symbols to
// be visible, so we include both headers in the right order here.
// ---------------------------------------------------------------------------
#include <epoxy/gl.h>

#define IMGUI_IMPL_OPENGL_LOADER_CUSTOM
#include "backends/imgui_impl_opengl3.cpp"
