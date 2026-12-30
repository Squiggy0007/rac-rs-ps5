# RAC-RS for PS5

A **personal, unofficial build** of [RAC-RS](https://github.com/AsobiCodes/rac-rs) for jailbroken PS5 consoles. It is not made, supported or endorsed by RAC-RS's authors. Please don't send them problems with this build: open an issue here.

**No game is included.** You need your own disc images: Ratchet & Clank (2002, United States, SCUS-97199) and, for Going Commando, its United States disc v2.00 (SCUS-97268). Nothing from the disc is in this repository or in the app, and no PC is needed: the console builds the game's code from your disc image each time the game starts.

## Install

1. Download `RAC-RS-PS5` from the [releases](https://github.com/Squiggy0007/rac-rs-ps5/releases) and unzip it.
2. Copy the folder `PPSA94792` to where your homebrew lives, such as `/data/homebrew`, and install it as you do other apps.
3. Copy your disc image (.iso) to `/data/rac-ps5/iso`. An image that the OpenRAC port already has in `/data/openrac/iso` is found by itself.

## Updates

The app updates itself: Settings, Updates. **Latest** gets every build; **Stable** only those that were played and found good.

## Games

Every game is a program of its own in the app, listed in `launcher/games.json`, and can be removed and installed again from its menu (Options). Ratchet & Clank is the first; more come later. Saves stay when a game is removed.

## Files

Everything is in `/data/rac-ps5`: saves in `player`, mods in `mods`. After a problem, `start.txt`, `stderr.txt`, `crash.txt` and `launcher.txt` tell what happened.

## Build

Pushing to `main` builds the app on GitHub and publishes it on the channel Latest; raise `VERSION` and write `NOTES` first. The workflow *Stable* makes a build the stable one. By hand: `build.sh`.

- `patches/rac-rs.patch`, `overlay/`: the changes to RAC-RS and the files this port adds. `overlay/jit` is the compiler that runs on the console; `overlay/ps5` starts the game there.
- `launcher/`: the app's first program.
- `vendor/`, `fsr/`: winit, cpal and AMD's FSR 3.1 with changes for the PS5, each under its own licence.

Files named `vu0_prog*`, `skinff_*`, `vu1aot_gen` and `orb_tables` are empty stand-ins for what RAC-RS makes from a disc on a PC.

## Licence

GPL-3.0-or-later, as RAC-RS. See `LICENSE` and `NOTICE.md`. The launcher comes from the [OpenRAC PS5 port](https://github.com/Squiggy0007/openrac-ps5). Built on PS5_Vulkan, PS5_Mesa and PS5_PayloadSDK by Mihawk-99, ps5-payload-dev's SDK, Mesa's RADV and RUFFLE5. Ratchet & Clank is a trademark of Sony Interactive Entertainment; this project is not affiliated with Sony or Insomniac Games.
