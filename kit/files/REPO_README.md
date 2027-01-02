# MP3nx: Metroid Prime 3: Corruption for Nintendo Switch (homebrew builder)

A builder that turns **your own** copy of Metroid Prime 3: Corruption (Wii, USA, RM3E01) into a Switch homebrew
program (`.nro`). The game's PowerPC code is translated to C++ and compiled for the Switch on your PC; graphics run
through Aurora (GX on WebGPU/Dawn) on deko3d.

**This repository and the kit contain no game code or data.** You need your own disc image. Do not share the files
the builder makes from it.

> Want all three games? [PrimeTrilogyNX](https://github.com/jrigdon1/PrimeTrilogyNX) does the same for the Metroid Prime
> Trilogy disc. Since build 60 both use the same code for Prime 3.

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

- Earlier builds were tested on a real Switch from the start through Bryyo and into SkyTown. Later areas are not tested
  yet. Version 0.6 (build 61) itself has only been tested in an emulator so far, see its release notes.
- **Languages:** English, German, French, Spanish and Italian, from the text on your own USA disc (voices stay English).
- **60 fps option.** It reaches 60 in most places; heavy fights drop below it. Off is a steady 30.
- **Faster in heavy scenes:** effects, the loop over a room's objects, room drawing, animated bodies and parts of the
  sound are native code now.
- **Updates from inside the game** (from 0.6 on). When you load a save slot, the game looks for a newer version and offers to
  load it, in place of the old WiiConnect24 connection. It loads only what changed.
- **Port options** (press − and + together): language, 60 fps, Show FPS, texture pack, Joy-Con motion, aiming speed, and
  a page that shows what every button does.
- **Button prompts** show the Switch's buttons for the way you play: handheld, separate Joy-Cons or a controller.
- **Texture packs** with Dolphin file names, see below.
- **Shader cache** included (compiled shaders, no game files), for fewer stutters.
- **Motion controls** with separate Joy-Cons: point the right one to aim and turn as on the Wii, flick and pull for the
  Morph Ball jump and the Grapple Lasso. Handheld mode and controllers use a dual-stick layout.
- **Miis from your Switch** on the Mii screen and the save slots, see below.
- Saves, sound, scanning.

### About the Miis

The Switch has more hairstyles, face parts and colours than the Wii. The port tries to interpret each Mii and come as
close to it as the game allows. Yours may not look quite right, but it is there: your own Miis come first in the list,
before the six that are built into the game.

### Texture packs

Put the files (`.dds` or `.png`, named as in the Dolphin emulator) into `switch/prime3/textures/prime3` on the SD card and
turn on "Texture pack" in the port options. DDS with mipmaps (BC1, BC3 or BC7) loads fastest. No pack is included.

### Known issues

- A short stutter can still happen the first time a new area is seen.
- Big fights can still drop below 30 fps.
- Pictures and texts for levers still show the Wii Remote.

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
