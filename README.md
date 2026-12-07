# Virus: native port

A C decompilation of *Virus* (Firebird, 1988, DOS: D. J. Braben's *Zarch*, converted to the PC by C. W. Sawyer) that builds as:

- a **desktop** version: SDL2 and OpenGL;
- a **Dreamcast** version: KallistiOS, drawn by the PowerVR, with sound on the AICA.

The whole game is decompiled from the EGA version, `VIRUSEGA.EXE`. That covers the title and demo, the game with its waves, enemies and landscape, the scanner, the high scores, and the PC-speaker sound. It is native C with no emulator or recompiler. The game logic runs step for step as the original's.

An optional **enhanced mode** changes only what is drawn and heard:

- a deeper landscape (24 cells instead of 19, adjustable);
- sunlight shading, with smooth-shaded models;
- procedural ground textures;
- a fade into the distance;
- synthesized stereo sound effects in place of the PC speaker.

In both modes the picture is drawn at the display's rate, with in-between pictures, while the game runs at its own 17.5 frames per second.

**No game data is included.** You need your own copy of the DOS game. The build reads the original executable's tables, models, fonts and initial values from your `VIRUSEGA.EXE`. At run time the game reads its landscape graphics from your `VIRUS.ART`.

## The game files

The port was made from the PC release with these files:

| File         | SHA-1                                      |
|--------------|--------------------------------------------|
| VIRUSEGA.EXE | `efc2dde611e26e0f2fc2e30588f520d223ff1cc3` |
| VIRUS.ART    | `0adda4dc8cbae864394f044269800a688a1c5243` |

The tables are read from `VIRUSEGA.EXE` at fixed offsets, so other releases are unlikely to work. The build warns if your `VIRUSEGA.EXE` is a different one.

## Getting the source

```sh
git clone https://github.com/jnmartin84/zarchvirus.git
cd zarchvirus
```

Then copy the game's files into the repository's root (any case of their names will do):

```sh
cp /path/to/virus/VIRUSEGA.EXE /path/to/virus/VIRUS.ART .
```

They are ignored by git. If you would rather leave them where they are, pass `GAME=/path/to/virus` to `make`, and `--data /path/to/virus` to the desktop game.

## Desktop (SDL2 + OpenGL)

You need a C compiler, make, Python 3, and SDL2 with its development files:

- macOS: `xcode-select --install`, then `brew install sdl2`
- Debian/Ubuntu: `sudo apt install build-essential python3 libsdl2-dev libgl-dev`

```sh
make                  # build/virus
./build/virus         # or ./build/virus --enhanced
```

Run it from the folder holding `VIRUS.ART`, or pass `--data DIR`.

**Controls** are the original's. The game starts on its DEFINE CONTROLS screen. R on the title screen brings it back.

- **K**, keyboard: you press the keys you want for lower nose, raise nose, rotate left, rotate right, thrust, fire gun, fire missile and pause.
- **J**, joystick or game pad: the stick sets the craft's attitude. Its direction is the heading and its distance from the centre is the tilt. Button 1 thrusts, button 2 fires, and M fires a missile. On a game pad's short stick the distance goes through a dead zone and a response curve, so that small tilts are easy to hold (`--stick-dead`, `--stick-expo`).
- **M**, mouse: the same as the stick, with the left button thrusting and the right one firing.

**Options:**

| Option | |
|---|---|
| `--data DIR` | the folder with `VIRUS.ART` (default: the current folder) |
| `--enhanced` | the enhanced mode (below) |
| `--enhanced-depth N` | its landscape's depth in cells, 16 to 124 (default 24; the original's is 19); `original` keeps the original's view, shaded |
| `--enhanced-smooth D` | models smooth-shaded across edges under D degrees (default 180: all; 0: flat) |
| `--enhanced-texture S` | ground textures' strength (default 0.45; 0: none) |
| `--enhanced-fade S` | fade into the distance, 0 to 1 (default 1) |
| `--enhanced-relief F` | slopes shaded F times steeper (default 4) |
| `--enhanced-sound 0\|1` | the synthesized effects (default 1 with `--enhanced`); 0 for the original's PC speaker |
| `--renderer gl` | the default: drawn by OpenGL at the window's resolution |
| `--renderer soft` | the original's own 320×200 EGA rasterizers |
| `--interpolate 0\|1` | in-between pictures (default 1) |
| `--frame-pace N` | display refreshes (70 Hz) per game frame (default 4: 17.5 frames per second, the original's speed) |
| `--vga` | the original's VGA colours (VIRUSEGA run with a command-line argument) |
| `--scale N` | window size, 320N×200N (default 3) |
| `--stick-dead D`, `--stick-expo E` | a game pad stick's dead zone and response curve, 0 to 1 (defaults 0.1 and 0.7) |
| `--no-audio` | no sound |

## Dreamcast

You need a [KallistiOS](https://github.com/KallistiOS/KallistiOS) toolchain, and [mkdcdisc](https://gitlab.com/simulant/mkdcdisc) to make a disc image. The data step runs on your computer with Python 3.

```sh
source /opt/toolchains/dc/kos/environ.sh
make -f dc/Makefile cdi                 # build/dc/virus.cdi
```

If `mkdcdisc` isn't on your `PATH`, add `MKDCDISC=/path/to/mkdcdisc`. The CDI holds the game and `VIRUS.ART`. Its data track is unpadded.

To run it through dcload instead, build the ELF (`make -f dc/Makefile`, giving `build/dc/virus.elf`). Then serve the repository's root as `/pc`, for example with `dc-tool-ip -t <ip> -c . -x build/dc/virus.elf`. The game reads `VIRUS.ART` from `/pc` when it is there, otherwise from `/cd`.

The Dreamcast version always runs in the enhanced mode, and answers DEFINE CONTROLS with the joystick.

**Controls:**

- Stick: the joystick (direction = heading, distance = tilt). The D-pad is a full push.
- A or the right trigger: thrust. A is also Space, which starts a game.
- B: fire.
- X: missile.
- Start: pause.
- Y: Enter.
- L + D-pad tunes the stick: up/down for the response curve, right/left for the dead zone. The values are printed to the dcload console.
- A Dreamcast keyboard works as the PC keyboard. High-score names are typed on it; without one, Y keeps the name as it stands.
- A+B+X+Y+Start exits.

## How it fits together

- `src/`: the decompiled game and its desktop platform layer. Addresses in the comments (`0x2EC9`, `DS:005E`) refer to the original executable.
- `src/render_soft.c`: the original's rasterizers, pixel for pixel.
- `src/render_hw.c`: the same drawing as lists of operations, for 3D hardware, drawn by `src/render_gl.c` (OpenGL 1.x) or `dc/render_pvr.c` (PowerVR). The enhanced mode's lighting is done here, and `src/hw_tex.c` makes the ground textures.
- `src/landscape.c`: the original's landscape, and the enhanced mode's deeper one.
- `src/interp.c`: the in-between pictures, with the camera and every object moved to where they are between one game frame and the next. In the enhanced mode each game frame's picture is recorded once and replayed moved, so no game code runs for them.
- `src/esnd.c`: the synthesized sound effects, mixed in software on the desktop (`src/audio.c`) and played on the AICA on the Dreamcast (`dc/audio_dc.c`).
- `tools/gen_data.py`, `tools/gen_vars.py` (with `tools/vars/`) and `tools/unexepack.py`: read the executable's data out of `VIRUSEGA.EXE` into `build/vdata.c` and `build/vars.c`.
- `dc/`: the Dreamcast platform layer (video, input, sound). `src/sh4math.h` holds the SH-4's fast maths (`fsrra`, `fipr`, `ftrv`).

## License

This project's code is licensed under [CC BY-NC-SA 4.0](LICENSE): free to share and adapt, with credit, for non-commercial purposes, under the same license.

*Virus* is © 1988 D. J. Braben and C. W. Sawyer. This repository contains none of the game's data.
