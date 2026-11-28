#!/usr/bin/env bash
# ===========================================================================
#  Sound-Radar-Linux - setup.sh
#
#  Installs the build/runtime dependencies on CachyOS / Arch Linux, creates the
#  8 channel (7.1) PipeWire virtual sink, enables it and lays out the project
#  tree.
#
#  Usage:
#     chmod +x setup.sh
#     ./setup.sh                       # full install
#     ./setup.sh --no-restart          # configure, restart PipeWire yourself
#     ./setup.sh --skip-packages       # only (re)write the PipeWire config
#     ./setup.sh --dir ~/src/sonar     # where to create the project tree
#     ./setup.sh --help
# ===========================================================================
set -Eeuo pipefail

# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------
readonly C_RESET='\033[0m'
readonly C_INFO='\033[1;34m'
readonly C_OK='\033[1;32m'
readonly C_WARN='\033[1;33m'
readonly C_ERR='\033[1;31m'

info() { printf "${C_INFO}[*]${C_RESET} %s\n" "$*"; }
ok()   { printf "${C_OK}[+]${C_RESET} %s\n" "$*"; }
warn() { printf "${C_WARN}[!]${C_RESET} %s\n" "$*"; }
die()  { printf "${C_ERR}[x]${C_RESET} %s\n" "$*" >&2; exit 1; }

trap 'die "setup.sh failed at line $LINENO (command: $BASH_COMMAND)"' ERR

# ---------------------------------------------------------------------------
# Configuration
# ---------------------------------------------------------------------------
SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="${PROJECT_DIR:-${SCRIPT_DIR}}"
CONF_DIR="${XDG_CONFIG_HOME:-${HOME}/.config}/pipewire/pipewire.conf.d"
CONF_FILE="${CONF_DIR}/99-sound-radar-sink.conf"
SINK_NAME="SoundRadar"

DO_PACKAGES=1
DO_RESTART=1
FAILED=()

# Packages that must be present to build and run the overlay.
# Note: on Arch/CachyOS the PipeWire development headers (pipewire/*.h,
# spa/*.h) ship inside the "pipewire" package itself - there is no
# "pipewire-devel" package, unlike on Fedora/Debian. The line below is kept
# for compatibility with older guides and is only installed if it exists.
REQUIRED_PACKAGES=(
    gtk3
    gtk-layer-shell
    libepoxy
    libx11
    libxi
    pipewire
    pipewire-audio
    pipewire-pulse
    wireplumber
    mesa
    libglvnd
    glm
    cmake
    ninja
    make
    git
    pkgconf
    pavucontrol
)

# Nice to have, failure is not fatal.
OPTIONAL_PACKAGES=(
    alsa-utils      # speaker-test, handy to validate the 8 channels
    pipewire-jack   # lets JACK aware games show up in the graph
    helvum          # graphical PipeWire patchbay
)

# ---------------------------------------------------------------------------
# Arguments
# ---------------------------------------------------------------------------
usage() {
    sed -n '3,18p' "${BASH_SOURCE[0]}" | sed 's/^#//'
    exit 0
}

while (($# > 0)); do
    case "$1" in
        --no-restart)     DO_RESTART=0 ;;
        --skip-packages)  DO_PACKAGES=0 ;;
        --dir)            [[ $# -ge 2 ]] || die "--dir needs a value"; PROJECT_DIR="$2"; shift ;;
        -h|--help)        usage ;;
        *)                die "unknown option: $1 (try --help)" ;;
    esac
    shift
done

# ---------------------------------------------------------------------------
# Pre-flight checks
# ---------------------------------------------------------------------------
info "checking the environment"
[[ ${EUID} -ne 0 ]] || die "do not run this script as root (sudo is used internally)"
command -v pacman >/dev/null || die "pacman not found: this script targets Arch/CachyOS"
[[ -f /etc/os-release ]] && ok "$(grep -E '^PRETTY_NAME=' /etc/os-release | cut -d= -f2- | tr -d '\"')"
if [[ "${XDG_SESSION_TYPE:-}" != "wayland" ]]; then
    warn "XDG_SESSION_TYPE='${XDG_SESSION_TYPE:-unset}': the overlay needs a Wayland session"
fi
if ! command -v sudo >/dev/null && (( EUID != 0 )); then
    warn "sudo not found and not root: package installation will fail"
fi

# ---------------------------------------------------------------------------
# 1. Packages
# ---------------------------------------------------------------------------
install_with_aur_helper() {
    local package="$1"
    if command -v yay >/dev/null; then
        yay -S --needed --noconfirm "${package}"
    elif command -v paru >/dev/null; then
        paru -S --needed --noconfirm "${package}"
    else
        return 1
    fi
}

if (( DO_PACKAGES )); then
    info "syncing the package databases"
    sudo pacman -Sy --noconfirm

    info "installing dependencies (${#REQUIRED_PACKAGES[@]} packages)"
    for package in "${REQUIRED_PACKAGES[@]}"; do
        if sudo pacman -S --needed --noconfirm "${package}" >/dev/null 2>&1; then
            ok "${package}"
        else
            # gtk-layer-shell is in [extra] but a very old mirror may lack it.
            if install_with_aur_helper "${package}" >/dev/null 2>&1; then
                ok "${package} (AUR)"
            else
                warn "${package} could not be installed automatically"
                FAILED+=("${package}")
            fi
        fi
    done

    # "pipewire-devel" only exists on some distributions.
    if sudo pacman -S --needed --noconfirm pipewire-devel >/dev/null 2>&1; then
        ok "pipewire-devel"
    else
        info "pipewire-devel: not needed on Arch (headers are in 'pipewire')"
    fi

    for package in "${OPTIONAL_PACKAGES[@]}"; do
        sudo pacman -S --needed --noconfirm "${package}" >/dev/null 2>&1 \
            && ok "${package} (optional)" \
            || warn "${package} (optional) not installed"
    done

    if (( ${#FAILED[@]} > 0 )); then
        warn "these packages could not be installed: ${FAILED[*]}"
    fi

    info "verifying the important build dependencies"
    pkg-config --exists gtk+-3.0           && ok "pkg-config: gtk+-3.0"        || die "gtk+-3.0 not found"
    pkg-config --exists gtk-layer-shell-0  && ok "pkg-config: gtk-layer-shell" || die "gtk-layer-shell-0 not found"
    pkg-config --exists libpipewire-0.3    && ok "pkg-config: libpipewire-0.3" || die "libpipewire-0.3 not found"
    pkg-config --exists epoxy              && ok "pkg-config: epoxy"           || warn "epoxy not found (GTK dependency, should be there)"
    command -v cmake >/dev/null            && ok "cmake $(cmake --version | head -1 | awk '{print $3}')" || die "cmake missing"
    [[ -f /usr/include/glm/glm.hpp ]]      && ok "glm headers"                 || die "glm headers missing"
else
    info "package installation skipped (--skip-packages)"
fi

# ---------------------------------------------------------------------------
# 2. PipeWire virtual sink (7.1 = 8 channels)
# ---------------------------------------------------------------------------
info "configuring the 8 channel virtual sink '${SINK_NAME}'"
mkdir -p "${CONF_DIR}"

read -r -d '' SINK_CONF <<EOF || true
# Generated by Sound-Radar-Linux setup.sh
#
# A null sink with 8 explicit speaker positions: games routed here produce a
# clean 7.1 stream that the overlay can capture from its monitor ports.
context.objects = [
    {   factory = adapter
        args = {
            factory.name            = support.null-audio-sink
            node.name               = "${SINK_NAME}"
            node.description        = "Sound Radar Virtual Sink (7.1)"
            media.class             = "Audio/Sink"
            object.linger           = true
            audio.position          = [ FL FR FC LFE RL RR SL SR ]
            monitor.channel-volumes = true

            adapter.auto-port-config = {
                mode     = dsp
                monitor  = true
                position = preserve
            }
        }
    }
]
EOF

if [[ -f "${CONF_FILE}" ]]; then
    if cmp -s <(printf '%s\n' "${SINK_CONF}") "${CONF_FILE}"; then
        ok "configuration already up to date: ${CONF_FILE}"
    else
        cp "${CONF_FILE}" "${CONF_FILE}.bak.$(date +%Y%m%d%H%M%S)"
        printf '%s\n' "${SINK_CONF}" > "${CONF_FILE}"
        ok "configuration updated (previous version backed up): ${CONF_FILE}"
    fi
else
    printf '%s\n' "${SINK_CONF}" > "${CONF_FILE}"
    ok "configuration written: ${CONF_FILE}"
fi

# ---------------------------------------------------------------------------
# 3. Restart the user PipeWire services (required to load the new config)
# ---------------------------------------------------------------------------
restart_pipewire() {
    info "restarting PipeWire user services (audio drops for ~1 second)"
    systemctl --user daemon-reload || true
    systemctl --user restart pipewire.service || warn "pipewire.service restart failed"
    systemctl --user restart pipewire-pulse.service || warn "pipewire-pulse.service restart failed"
    systemctl --user restart wireplumber.service || warn "wireplumber.service restart failed"
    sleep 1
}

wait_for_sink() {
    local tries=20
    while (( tries-- > 0 )); do
        if command -v pactl >/dev/null && pactl list short sinks 2>/dev/null | grep -q "${SINK_NAME}"; then
            return 0
        fi
        sleep 0.5
    done
    return 1
}

if (( DO_RESTART )); then
    restart_pipewire
    if wait_for_sink; then
        ok "virtual sink '${SINK_NAME}' is online"
        pactl list short sinks 2>/dev/null | grep "${SINK_NAME}" | sed 's/^/    /'
    else
        warn "sink '${SINK_NAME}' not visible yet"
        warn "check the logs:  journalctl --user -u pipewire -b --no-pager | tail -40"
        warn "then run:        systemctl --user restart pipewire pipewire-pulse wireplumber"
    fi
else
    warn "PipeWire was NOT restarted (--no-restart). Run:"
    printf '    systemctl --user restart pipewire pipewire-pulse wireplumber\n'
fi

# ---------------------------------------------------------------------------
# 4. Project tree
# ---------------------------------------------------------------------------
info "preparing the project tree in ${PROJECT_DIR}"
mkdir -p "${PROJECT_DIR}"/{src,tests,pipewire,udev,build}
if [[ ! -f "${PROJECT_DIR}/pipewire/99-sound-radar-sink.conf" ]]; then
    cp -f "${CONF_FILE}" "${PROJECT_DIR}/pipewire/99-sound-radar-sink.conf" 2>/dev/null || true
fi
ok "directories: src/ tests/ pipewire/ udev/ build/"

# ---------------------------------------------------------------------------
# 5. Mouse access for the Wayland native fallback (evdev)
#
# The radar follows the mouse. X11 / XWayland games are covered by XInput2 raw
# events, which need no permission at all. Wayland native games never reach
# XWayland, so the radar has to read /dev/input/event* directly: the udev rule
# below grants the active session user a read-only ACL on mice and touchpads.
# ---------------------------------------------------------------------------
INPUT_RULE_SRC="${PROJECT_DIR}/udev/70-sound-radar-input.rules"
if [[ -f "${INPUT_RULE_SRC}" ]]; then
    info "installing the udev rule for read-only mouse access"
    sudo rm -f /etc/udev/rules.d/99-sound-radar-input.rules
    if sudo cp -f "${INPUT_RULE_SRC}" /etc/udev/rules.d/70-sound-radar-input.rules; then
        sudo udevadm control --reload-rules >/dev/null 2>&1 || warn "udevadm control failed"
        sudo udevadm trigger --subsystem-match=input >/dev/null 2>&1 || warn "udevadm trigger failed"
        ok "rule installed: /etc/udev/rules.d/70-sound-radar-input.rules"
    else
        warn "could not install the udev rule (XInput2 raw motion still works for XWayland games)"
        warn "alternative: sudo usermod -aG input ${USER}  (then log out and back in)"
    fi
else
    warn "udev/70-sound-radar-input.rules not found, skipping the evdev setup"
fi

# ---------------------------------------------------------------------------
# Summary
# ---------------------------------------------------------------------------
cat <<EOF

$(printf "${C_OK}")Done.$(printf "${C_RESET}")

Next steps:

  1) Build
       cd ${PROJECT_DIR}
       cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
       cmake --build build -j"\$(nproc)"

  2) Quick check without any game (synthetic sound source)
       ./build/sound-radar --demo

  3) Route your game to the virtual sink
       pavucontrol -> Playback tab -> your game -> "Sound Radar Virtual Sink (7.1)"
       (or: pw-cli / helvum to move the stream node)

  4) Run the overlay next to the game
       ./build/sound-radar &
       Ctrl+C in its terminal (or: pkill -f build/sound-radar) stops it.

Troubleshooting:
  * nothing drawn at all              -> compositor without wlr-layer-shell
  * overlay drawn but no blips        -> wrong sink name: ./build/sound-radar --target <node.name>
  * blips but wrong direction         -> sink not 8 channels: pactl list short sinks | grep SoundRadar
                                          must report "float32le 8ch 48000Hz"
  * radar does not turn with the mouse-> read the startup log: it prints either
                                          "mouse: XInput2 raw motion active" (XWayland game)
                                          or "mouse: evdev active" (Wayland native game)
                                          For a Wayland native game run this script once more so
                                          the udev rule is installed, then log out / back in.
EOF
