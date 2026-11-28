# ---------------------------------------------------------------------------
# Sound-Radar-Linux - CMakeLists.txt
#
#   mkdir build && cd build
#   cmake .. -DCMAKE_BUILD_TYPE=Release
#   cmake --build . -j$(nproc)
# ---------------------------------------------------------------------------
cmake_minimum_required(VERSION 3.20)

project(sound-radar-linux
        VERSION 1.0.0
        DESCRIPTION "7.1 audio radar overlay for low-vision gamers (Wayland)"
        LANGUAGES CXX)

# ---------------------------------------------------------------------------
# Global settings
# ---------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

include(FetchContent)
include(GNUInstallDirs)

find_package(PkgConfig REQUIRED)
find_package(OpenGL REQUIRED)
find_package(Threads REQUIRED)

# ---------------------------------------------------------------------------
# System dependencies (Arch/CachyOS package names in comments)
# ---------------------------------------------------------------------------
pkg_check_modules(GTK3 REQUIRED IMPORTED_TARGET gtk+-3.0)              # gtk3
pkg_check_modules(GLSS REQUIRED IMPORTED_TARGET gtk-layer-shell-0)     # gtk-layer-shell
pkg_check_modules(PIPEWIRE REQUIRED IMPORTED_TARGET libpipewire-0.3)   # pipewire
pkg_check_modules(EPOXY IMPORTED_TARGET epoxy)                         # libepoxy (gtk3 dep)
pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client) # wl_surface input region

# Relative mouse motion, read in the background (no pointer grab).
#   * XInput2 raw events: works under XWayland while the game holds the cursor
#   * evdev            : fallback for Wayland native games (see pointer_source)
pkg_check_modules(X11 IMPORTED_TARGET x11)
pkg_check_modules(XI IMPORTED_TARGET xi)

# glm is used for the 2D vector math (header only library).
find_package(glm QUIET)
if(TARGET glm::glm)
    set(SONAR_GLM_TARGET glm::glm)
else()
    find_path(GLM_INCLUDE_DIR glm/glm.hpp)
    if(NOT GLM_INCLUDE_DIR)
        message(FATAL_ERROR "glm not found: install 'glm' (pacman -S glm)")
    endif()
    add_library(sonar_glm INTERFACE)
    target_include_directories(sonar_glm INTERFACE ${GLM_INCLUDE_DIR})
    set(SONAR_GLM_TARGET sonar_glm)
endif()

# ---------------------------------------------------------------------------
# Dear ImGui, fetched at configure time so the project is self contained.
# Override with: -DSONAR_IMGUI_TAG=v1.91.5  or point
# -DFETCHCONTENT_SOURCE_DIR_IMGUI=/path/to/dear-imgui for an offline build.
# ---------------------------------------------------------------------------
set(SONAR_IMGUI_TAG "v1.91.5" CACHE STRING "Dear ImGui git tag to build against")

FetchContent_Declare(imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG        ${SONAR_IMGUI_TAG}
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(imgui)

# The OpenGL3 backend is compiled through our own wrapper: it feeds libepoxy
# to Dear ImGui instead of its GLX based internal loader (see the file header).
if(EPOXY_FOUND)
    set(SONAR_IMGUI_BACKEND ${CMAKE_CURRENT_SOURCE_DIR}/src/imgui_gl_backend.cpp)
else()
    set(SONAR_IMGUI_BACKEND ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp)
endif()

add_library(imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${SONAR_IMGUI_BACKEND}
)

target_include_directories(imgui PUBLIC
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_definitions(imgui PUBLIC IMGUI_DISABLE_OBSOLETE_FUNCTIONS)

if(EPOXY_FOUND)
    # Share libepoxy with the rest of the binary: one GL loader for everyone.
    target_link_libraries(imgui PUBLIC PkgConfig::EPOXY)
else()
    # No libepoxy: let Dear ImGui use its own embedded loader.
    target_link_libraries(imgui PUBLIC OpenGL::GL)
endif()

# ---------------------------------------------------------------------------
# Sound Radar executable
# ---------------------------------------------------------------------------
add_executable(sound-radar
    src/main.cpp
    src/audio.cpp
    src/render.cpp
    src/pointer_source.cpp
)

target_include_directories(sound-radar PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

target_link_libraries(sound-radar PRIVATE
    imgui
    PkgConfig::GTK3
    PkgConfig::GLSS
    PkgConfig::PIPEWIRE
    PkgConfig::WAYLAND_CLIENT   # click-through: wl_surface_set_input_region()
    OpenGL::GL
    Threads::Threads
    ${SONAR_GLM_TARGET}
)

if(EPOXY_FOUND)
    target_link_libraries(sound-radar PRIVATE PkgConfig::EPOXY)
endif()

# XInput2 raw motion (optional: without it only the evdev backend is compiled).
if(X11_FOUND AND XI_FOUND)
    target_link_libraries(sound-radar PRIVATE PkgConfig::X11 PkgConfig::XI)
    target_compile_definitions(sound-radar PRIVATE SONAR_HAVE_X11=1)
    message(STATUS "  XInput2    : ${XI_VERSION} (mouse rotation, XWayland)")
else()
    target_compile_definitions(sound-radar PRIVATE SONAR_HAVE_X11=0)
    message(STATUS "  XInput2    : not found (evdev only)")
endif()

target_compile_options(sound-radar PRIVATE
    -Wall -Wextra
    -Wno-unused-parameter
)

install(TARGETS sound-radar RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

# ---------------------------------------------------------------------------
# Unit test for the audio -> 2D mapping (no hardware, no PipeWire needed)
# ---------------------------------------------------------------------------
option(SONAR_BUILD_TESTS "Build the mapping unit test" ON)
if(SONAR_BUILD_TESTS)
    enable_testing()
    add_executable(mapping_test tests/mapping_test.cpp)
    target_include_directories(mapping_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(mapping_test PRIVATE ${SONAR_GLM_TARGET})
    add_test(NAME mapping_test COMMAND mapping_test)
endif()

message(STATUS "sound-radar-linux ${PROJECT_VERSION}")
message(STATUS "  ImGui      : ${imgui_SOURCE_DIR} (${SONAR_IMGUI_TAG})")
message(STATUS "  GTK3       : ${GTK3_VERSION}")
message(STATUS "  layer shell: ${GLSS_VERSION}")
message(STATUS "  PipeWire   : ${PIPEWIRE_VERSION}")
message(STATUS "  epoxy      : ${EPOXY_FOUND}")
