# Contributing

## Scope

The project targets Arch based distributions on Wayland with PipeWire. Changes
that depend on PulseAudio only, on X11 only sessions, or on a specific game
engine are out of scope unless they are strictly optional and disabled by
default.

## Building and testing

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
ctest --test-dir build --output-on-failure
```

The build must stay warning free with `-Wall -Wextra`. The unit test of the
channel mapping must pass without audio hardware.

## Code style

* C++17, four spaces, no tabs.
* `snake_case` for functions and members, `PascalCase` for types, `kConstant`
  for compile time constants.
* Comments explain a constraint or a decision, not the syntax of the code.
* Real time constraints: the PipeWire `process` callback must not allocate,
  lock, log or perform I/O.
* Public behaviour changes must update the option table in `README.md`.

## Submitting a change

1. Open an issue describing the problem, or the behaviour that is missing.
2. Keep the change focused; unrelated cleanups belong in a separate commit.
3. State how the change was verified: command, option set, and observed
   result. Screenshots are welcome for rendering changes.
4. Mention the hardware and the compositor used when the change touches
   Wayland, PipeWire or OpenGL.

## Reporting a bug

Provide the output of the overlay at startup, the operating system and
compositor versions, the game and its audio backend (native, Proton,
XWayland), the output of `pactl list short sinks`, and the eight levels
printed by:

```bash
./build/sound-radar --probe 10
```

## License

By contributing you agree that your contribution is released under the MIT
license, see `LICENSE`.
