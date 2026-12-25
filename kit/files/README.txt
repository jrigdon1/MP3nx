Metroid Prime 3: Corruption for Nintendo Switch homebrew - builder kit
=====================================================================

This kit turns YOUR OWN copy of Metroid Prime 3: Corruption into a Switch homebrew program. It contains no game
code or data: the game is translated from your disc image on your PC, and everything made from it stays on your PC
and your SD card. Do not share the files the builder makes (the SD folder or the work folder).

What you need
- A Windows 10/11 PC (64-bit) with about 15 GB free, in a folder whose path has no spaces (e.g. C:\Prime3NX).
- Your disc image of Metroid Prime 3: Corruption, USA version (game ID RM3E01): .iso, .wbfs, .rvz, .wia, .ciso or
  .gcz. The Metroid Prime Trilogy disc and PAL/Japanese discs are not supported.
- A Switch that runs homebrew (Atmosphere) and about 4.5 GB free on its SD card.
- devkitPro with the Switch tools: run the official installer from https://devkitpro.org/wiki/Getting_Started and
  choose "Switch Development" (it installs to C:\devkitPro). The other compilers and tools are in the kit's "tools"
  folder.

How to build
1. Extract this kit to a folder with no spaces in its path.
2. Drag your disc image onto Build.cmd (or double-click Build.cmd and pick the image).
3. Wait. Extracting takes a few minutes, translating about a minute, compiling 10-40 minutes depending on your PC.
   If it stops, run Build.cmd again: finished steps are skipped.
4. Copy the "switch" folder from the kit's "SD" folder to the root of your SD card (merge with the switch folder
   that is already there). It holds switch/prime3: prime3.nro, the game's files (disc) and a few small files.
5. On the Switch, start it from the homebrew menu. Launch the homebrew menu by holding R while starting a game
   (title takeover), not from the album applet: the album applet has too little memory.

After a successful build you may delete the "work" folder (several GB). Keep SD\switch\prime3\disc if you want to
rebuild a newer kit version without the disc image.

Controls (Prime 4-like)
- Left stick: move. Right stick or aiming with the Joy-Cons' motion: look/aim.
- L: Grapple Lasso while on foot: press to throw; then pull the left stick back and press L
  again to yank. B jumps. In menus L goes back, in the
  Morph Ball it boosts.
- See the on-screen button prompts; motion gestures (pull, push, twist) use the Joy-Cons when docked and tilting
  the console in handheld mode.

The first time you play, short stutters happen while the Switch prepares each new shader; they are saved on the SD
card and go away as you play.

Settings: SD:/switch/prime3/perf.cfg, one "name value" per line, for example:
  look_invert 1      up/down inverted on the right stick, also when locked on
                     and on zip lines
  look_speed 120     look and aim speed in percent (100 is normal)
  steady 2           always 30 fps in handheld mode (saves battery)
  shader_workers 2   threads that prepare shaders (1-3)
  texture_workers 1  threads that prepare textures ahead (0-2)
A log of the last run is written to SD:/switch/prime3/log.txt.

Saves are in SD:/switch/prime3/UserData. Back them up before updating.

Licences: the kit's own code is GPL-3.0 (see LICENSE); the source is in the "source" folder. Third-party parts and
their licences are listed in LICENSES. Metroid Prime is a trademark of Nintendo; this project is not affiliated
with or endorsed by Nintendo.
