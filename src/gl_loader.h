// ---------------------------------------------------------------------------
// Sound-Radar-Linux - gl_loader.h
//
// Single place that pulls in the OpenGL entry points. GTK3 already depends on
// libepoxy, which resolves every GL symbol for the current context (EGL on
// Wayland). Dear ImGui's OpenGL3 backend is told to use this header through
// IMGUI_IMPL_OPENGL_LOADER_CUSTOM so that the whole binary shares one loader.
// ---------------------------------------------------------------------------
#pragma once

#include <epoxy/gl.h>
