# Sound-Radar-Linux

An accessibility overlay that turns the 7.1 audio mix of a game into a spatial
radar, for low-vision players and players who have trouble locating sounds.

The overlay runs on Wayland as a transparent, always-on-top, click-through
layer surface. It captures the monitor of a dedicated 8-channel PipeWire
virtual sink, computes one direction vector and one intensity from the eight
channels, and draws the result as a wireframe sphere with a particle trail,
using Dear ImGui and OpenGL.

The overlay has been tested on CachyOS (Arch Linux) with a Wayland session,
on Hunt: Showdown and Minecraft, and with eight-channel test files.

## Demonstration

Video, 15 s, 1080p, with sound:
<https://www.youtube.com/watch?v=jr2-iOWVl2k>

[![The overlay in game](media/showcase.png)](https://www.youtube.com/watch?v=jr2-iOWVl2k)

The screenshot is a link to the video.

## Features

* 7.1 (8 channels) capture through the PipeWire `pw_stream` API, monitor ports
  of a virtual sink, no audio device hijacking.
* One continuous direction vector instead of eight discrete emitters: a sound
  between two speakers is placed between them.
* Distance and colour follow the intensity: a quiet sound stays green at the
  edge of the sphere, a loud sound turns red and moves towards the centre,
  never closer than a configurable fraction of the radius.
* Particle trail with decreasing opacity, so the movement of a source stays
  readable for a few hundred milliseconds.
* 3D rendering: wireframe sphere with a brighter equator, perspective camera,
  elevation synthesised from the LFE channel and the intensity.
* Radar relative to the camera: the yaw of the mouse is compensated, the front
  of the radar stays aligned with the front of the view.
* Click-through and no focus stealing: an empty Wayland input region,
  keyboard mode `none`, and `accept-focus` disabled.
* Optional loopback so the game stays audible on the physical output while
  being analysed.

## Tested configurations

The following games were used for the in-game validation of the overlay, with
their own surround output routed to the virtual sink.

| Game | Audio path | Notes |
| --- | --- | --- |
| Hunt: Showdown | CryEngine, 7.1 output | routed to the virtual sink through the default output device and `pavucontrol` |
| Minecraft (Java) | OpenAL, XWayland | routed to the virtual sink; mouse rotation read through XInput2 |

Any application that can output eight discrete channels to the `SoundRadar`
sink is supported; those two games are the reference cases, not a limitation.

## Requirements

* CachyOS or Arch Linux, Wayland session with a compositor supporting
  `zwlr_layer_shell_v1` (KWin, Mutter, Sway, Hyprland, ...).
* PipeWire with WirePlumber (PipeWire 0.3.x or newer).
* An OpenGL 3.3 capable GPU driver.

Build dependencies, installed by `setup.sh`:

```
gtk3  gtk-layer-shell  libepoxy  libx11  libxi  pipewire  glm
cmake  ninja  make  git  pkgconf  mesa  libglvnd
```

`Dear ImGui` is fetched by CMake at configure time and is not vendored.

## Compilation

```bash
git clone https://github.com/rocherj/Sound-Radar-Linux.git
cd Sound-Radar-Linux
./setup.sh                 # dependencies, virtual sink, udev rule
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

`setup.sh` accepts `--no-restart`, `--skip-packages`, `--dir <path>` and
`--help`.

The unit test of the channel mapping does not need any audio hardware:

```bash
ctest --test-dir build --output-on-failure
```

## Audio routing

### Virtual sink

`setup.sh` writes `~/.config/pipewire/pipewire.conf.d/99-sound-radar-sink.conf`
and restarts the user services. The configuration declares a null sink named
`SoundRadar` with the canonical 7.1 channel order `FL FR FC LFE RL RR SL SR`.

```bash
systemctl --user restart pipewire pipewire-pulse wireplumber
pactl list short sinks | grep SoundRadar
```

### Sending the game to the sink

In the game, select the surround output and enable 7.1 where the audio options
allow it (under Proton, `winecfg`, Audio tab, Channels = 7.1). Then route the
stream:

* graphical: `pavucontrol`, Playback tab, choose
  `Sound Radar Virtual Sink (7.1)` for the game stream;
* command line:

```bash
pactl list short sink-inputs          # find the stream index
pactl move-sink-input <index> SoundRadar
```

Check that the stream really carries eight channels:

```bash
pactl list sink-inputs | grep -A2 "Sample Specification"
```

It must report `8ch` with the eight channel positions. A stereo stream only
lights up two directions.

### Hearing the game while it is analysed

The virtual sink is silent by design. Plug its monitor back into the physical
output; the overlay creates this loopback itself at startup, and `--no-loopback`
disables it. The equivalent manual command is:

```bash
pactl load-module module-loopback source=SoundRadar.monitor \
    sink="$(pactl get-default-sink)" latency_msec=20
pactl unload-module <module-index>     # to remove it
```

## Usage

Run the overlay next to the game, in windowed or borderless windowed mode:

```bash
./build/sound-radar
```

`Ctrl+C` in that terminal stops it. It must not be started with `sudo`.

Verification helpers that do not need the game:

```bash
./build/sound-radar --probe 20        # level of each of the eight channels
./build/sound-radar --demo            # synthetic source, no audio hardware
pw-play --target SoundRadar file.wav  # eight-channel test file
```

### Options

| Option | Description | Default |
| --- | --- | --- |
| `--target NAME` | PipeWire `node.name` of the virtual sink | `SoundRadar` |
| `--channels N` | channels requested from the sink | `8` |
| `--rate HZ` | sample rate requested | `48000` |
| `--monitor N` | GDK monitor index, `0` is the first | compositor choice |
| `--radius R` | sphere radius, fraction of the screen | `0.30` |
| `--ring-alpha A` | opacity of the wireframe and the equator | `0.55` |
| `--pull F` | how close a loud sound may come, 0 to 0.9 | `0.32` |
| `--opacity O` | global overlay opacity | `1.0` |
| `--fps N` | render rate | `60` |
| `--trail N` | particles emitted per sound and per frame | `22` |
| `--dot-size F` | particle size multiplier | `4.0` |
| `--no-trail` | disable the particle cloud | off |
| `--no-loopback` | do not create the monitor to default sink loopback | off |
| `--sensitivity F` | mouse rotation multiplier | `1.0` |
| `--mouse-source S` | `auto`, `evdev` or `x11` | `auto` |
| `--mouse-invert` | invert the mouse rotation | off |
| `--no-mouse` | fixed radar, no mouse rotation | off |
| `--yaw DEG` | initial camera yaw | `0` |
| `--pitch DEG` | initial camera elevation | `30` |
| `--fov DEG` | perspective field of view | `60` |
| `--dump-frame FILE` | render one frame to a PPM file and quit | off |

## Mouse rotation without a pointer grab

The overlay never grabs the pointer, so it receives no pointer events. The
relative motion is read in the background, read-only:

| Backend | Used for | Permission |
| --- | --- | --- |
| XInput2 `XI_RawMotion` | X11 and XWayland games (Proton, Minecraft) | none |
| evdev `/dev/input/event*` | Wayland native games | logind ACL through `TAG+="uaccess"` |

The repository ships `udev/70-sound-radar-input.rules`, which grants a logind
ACL on mice and touchpads only (keyboards are excluded). `setup.sh` installs
it; the manual equivalent is:

```bash
sudo cp udev/70-sound-radar-input.rules /etc/udev/rules.d/
sudo udevadm control --reload-rules
sudo udevadm trigger --subsystem-match=input
```

The rule number must stay below 73 so that systemd's `73-seat-late.rules`
converts the tag into an ACL. Reconnect the device, or log out and back in, if
`/dev/input/event*` is still not readable. Joining the `input` group also works
but is broader than necessary.

## Implementation notes

* The capture stream is created in `PW_STREAM_FLAG_MAP_BUFFERS` mode against
  the monitor ports of the sink; the `process` callback performs no
  allocation, no locking and no I/O. Frames are handed over through atomic
  slots with release/acquire ordering.
* Channel mapping: the eight speaker directions are summed with squared level
  weights. The median level of the eight channels is subtracted first, so a
  diffuse bed (rain, engine, stereo upmix) does not pull the direction
  towards a false centre. When nothing is localisable, the last known
  direction is kept and no particle is emitted.
* Elevation: 7.1 has no height channel. The radar synthesises it from the LFE
  level, the global intensity and a slow drift, smoothed over half a second,
  and projects it on the vertical axis of the world.
* Camera: the sphere is rendered with GLM (`perspective` and `lookAt`) and
  drawn into the ImGui foreground draw list. The audio position is
  counter-rotated by the camera yaw, so a source keeps its place on screen
  while the player turns, and the pitch is used as the viewing angle.
* Click-through is applied on the GTK window and on the Wayland surface
  (empty `wl_surface_set_input_region`).

## Third-party assets

The demonstration screenshot and video show Hunt: Showdown. The game and its
visual assets belong to Crytek; they are used here only to illustrate the
overlay.

## License

MIT, see `LICENSE`.
