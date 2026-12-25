# MP3nx: Metroid Prime 3: Corruption for Nintendo Switch (homebrew builder)

A builder that turns **your own** copy of Metroid Prime 3: Corruption (Wii, USA, RM3E01) into a Switch homebrew
program (`.nro`). The game's PowerPC code is translated to C++ and compiled for the Switch on your PC; graphics run
through Aurora (GX on WebGPU/Dawn) on deko3d.

**This repository and the kit contain no game code or data.** You need your own disc image. Do not share the files
the builder makes from it.

## Using it

1. Download `Prime3NX-kit.zip` from the latest [release](../../releases) and extract it to a folder with no spaces in
   its path (for example `C:\Prime3NX`).
2. Install devkitPro with the Switch tools: run the official installer from
   <https://devkitpro.org/wiki/Getting_Started> and choose *Switch Development*.
3. Drag your disc image (`.iso`, `.wbfs`, `.rvz`, ...) onto `Build.cmd`. It takes 15-45 minutes.
4. Copy the `switch` folder from the kit's `SD` folder to the root of your SD card and start *Metroid Prime 3* from
   the homebrew menu (launched through title takeover, holding R while starting a game).

See `README.txt` in the kit for controls and settings.

## What works

- Tested on a real Switch from the start through Bryyo and into SkyTown, at 720p; aims at 30 fps, with a steady-30
  option. Later areas are not tested yet.
- Prime 4-style button layout (the prompts on screen still show the Wii buttons); motion gestures by tilting in handheld, Joy-Con motion docked.
- Saves, sound, scanning.

Known issues: short stutters the first time each new shader or area is seen; occasional sound drops in heavy combat.

## Source layout

- `wiicompiled/`: the translator (C#/.NET 8) and the runtime (C++), with the Prime 3 project in
  `wiicompiled/projects/prime3`, and Aurora in `wiicompiled/aurora-main`.
- `switch/`: the Switch layer (start-up, input, file system, deko3d back end) and the build scripts.
- `KartPadNX/`: the parts of KartPadNX used here (uam shader compiler, Switch link tools).
- `kit/`: `make_kit.py` assembles the kit from a full build; `files/build.py` is the builder users run.

## Licences

GPL-3.0 (see `LICENSE`). Aurora is MIT; other third-party parts carry their own licences, listed in the kit's
`LICENSES` folder.

Metroid Prime is a trademark of Nintendo. This project is not affiliated with or endorsed by Nintendo.
