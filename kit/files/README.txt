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

Port options (press - and + together, at any time)
- Language: English, German, French, Spanish or Italian, from the text on your own disc. Restart the game to see it.
  The voices stay English.
- 60 fps: up to 60 pictures a second, less where a scene is too heavy. Off: a steady 30.
- Show FPS: the number of pictures a second in a corner of the screen.
- Texture pack: on or off, see below.
- Joy-Con motion: on or off, for Joy-Cons taken off the console.
- Joy-Con aiming speed: 0 to 500 percent (100 is normal; 0 leaves aiming to the right stick).
- Show the buttons: what every button does, in handheld mode, with separate Joy-Cons and with a controller.
The game keeps running behind this screen.

Controls
- Handheld and controllers: left stick moves, right stick looks. L throws the Grapple Lasso; pull the left stick back
  and press L again to yank. "Show the buttons" lists the rest.
- Separate Joy-Cons with motion on, close to the Wii: point the right Joy-Con to aim, the view turns near the edges of
  the screen, X puts the pointer back in the middle. A fires, B or ZR jumps, ZL locks on, R or D-pad down fires a
  missile, Y or L is the Morph Ball, D-pad left (held) changes visors, D-pad right (held) is Hypermode. Flick the
  right one up to jump in the ball; flick the left one to throw the Grapple Lasso and pull it back to yank.
- D-pad up (or -) opens the map and missions. In handheld mode and with a controller R fires a missile.
- Levers and handles: move the right Joy-Con, tilt the console in handheld mode, or use the D-pad.
- The prompts on the screen show the Switch's buttons for the way you play. Pictures and texts for levers still show the
  Wii Remote.

Miis
The Miis you made on your Switch show up on the Mii screen of a new game and on the save slot. The Switch has more
hairstyles, face parts and colours than the Wii, so the game shows the closest match it can. A Mii may not look quite
right, but it is there: yours come first in the list, before the six the game brings along.

Texture packs
Put a pack's files into switch/prime3/textures/prime3 on the SD card; READ_ME.txt in the textures folder says how. Files are
named the way the Dolphin emulator names them, as .dds or .png. No pack is included. A pack needs more memory and can
make loading slower.

Shader cache
The kit includes a shader cache (compiled shaders, no game files), so there are fewer stutters. A new place can still
stutter once while the Switch prepares a shader; it is then saved on the SD card.

Settings: SD:/switch/prime3/perf.cfg, one "name value" per line, for example:
  look_invert 1      up/down inverted on the right stick, also when locked on
                     and on zip lines
  look_speed 120     look and aim speed of the right stick in percent (100 is normal)
  button_icons 0     shows the Wii's buttons in the prompts again
  texture_max 1024   larger DDS pictures of a texture pack are loaded at this size
  texture_mb 384     memory for a texture pack, 64 to 768
  fast_game 0        turns the rewritten, faster parts of the game off (for finding faults)
  miis 0             does not copy the Miis of the Switch
  shader_workers 2   threads that prepare shaders (1-3)
  texture_workers 1  threads that prepare textures ahead (0-2)
The choices of the port options are in options.cfg and prime3.cfg next to it. A log of the last run is written to
SD:/switch/prime3/log.txt, the four before it to log_1.txt to log_4.txt.

Updates from the Switch (new in 0.6): when you load a save slot, the game looks once per start whether there is a newer version
and asks before it loads anything. Without internet it goes straight on. To switch it off, put "update_check 0" in
SD:/switch/prime3/perf.cfg.

Saves are in SD:/switch/prime3/UserData. Back them up before updating; an update goes on with them.

Licences: the kit's own code is GPL-3.0 (see LICENSE); the source is in the "source" folder. Third-party parts and
their licences are listed in LICENSES. Metroid Prime is a trademark of Nintendo; this project is not affiliated
with or endorsed by Nintendo.
