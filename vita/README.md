Rance 01: The Quest for Hikari — PS Vita port (xsystem4)
=========================================================

An unofficial PS Vita port of [xsystem4](https://github.com/nunuhara/xsystem4),
an open-source implementation of AliceSoft's System 4 engine, made to play
**Rance 01: The Quest for Hikari**.

This is a fan project. It is not made, endorsed or supported by AliceSoft or
MangaGamer. **No game files are included.** You need your own copy of the game.

Requirements
------------

* A PS Vita or PS TV with HENkaku/Ensō (or any setup that installs VPKs).
* Your own copy of **Rance 01: The Quest for Hikari**. Tested with the GOG
  English release.

Installation
------------

1. **Find the game on your PC.** Open the folder where Rance 01 is
   installed. In GOG Galaxy: open the game's page, click the settings button
   next to *Play*, then *Manage installation → Show folder*. It is the
   folder with `Rance01.exe` in it.
2. **Connect your Vita.** Open VitaShell and press *Select* to connect by
   USB (or use its FTP mode).
3. **Make the game folder.** On the Vita's memory card, open the `data`
   folder and create a new folder named `rance01`.
4. **Copy the game.** Copy *everything* from the game folder on your PC
   into `rance01` (about 600 MB). Extra Windows files are fine.
5. **Install the VPK.** Copy the `.vpk` file to the Vita and install it
   with VitaShell.
6. **Play.** Start the game from its bubble.

> **Common mistake:** the game files must be *directly* inside `rance01`,
> not in a folder inside it. `data/rance01/Rance01.exe` is right;
> `data/rance01/Rance 01/Rance01.exe` will not work.

The first start takes about 15 seconds longer than later ones: the shaders
are compiled once and kept in `ux0:data/xsystem4/shaders/`.

Saves are written to the game's own folder (`ux0:data/rance01/SaveData`), so
they are compatible with the PC version.

Controls
--------

| Button        | Action                                                  |
|---------------|---------------------------------------------------------|
| D-pad         | Move between buttons and choices                        |
| Left stick    | Move the cursor freely                                  |
| Cross/Circle  | Click                                                   |
| Triangle/Square | Right click (cancel, menus)                           |
| L             | Scroll the message log up (opens the backlog)           |
| R             | Scroll the message log down; hold to skip text          |
| Start         | Escape (menu / back)                                    |
| Select        | Zoom in for small text (press again to cycle/reset)     |

The touch screens are not used.

What the port changes
---------------------

Only the engine is changed; the game's files are read as they are.

* Rendering fixes for vitaGL (CPU fallbacks for draws the Vita's GPU driver
  gets wrong, a checked screen copy for transitions).
* Memory handling for the Vita's 256MB: a pool for large images, a smaller
  image cache.
* Readability on the 960×544 screen: larger text, icons, buttons, status
  panel, clock and place names.
* Button controls and D-pad navigation.
* A shader cache for faster starts.

Known limitations
-----------------

* Only Rance 01 has been tested. Other System 4 games will most likely not
  work with this build.
* The game has been played for many hours but not tested through to the
  ending.
* Some screens are slower than on PC (heavy battle effects).

If something goes wrong, `ux0:data/xsystem4/log.txt` (and `log_1.txt` …
`log_N.txt` from earlier runs) can help to find the cause.

Building
--------

Requirements: [VitaSDK](https://vitasdk.org) with vitaGL, SDL2 and these
vdpm packages: freetype, libpng, libjpeg-turbo, libwebp, zlib, bzip2,
libsndfile (with ogg, vorbis, opus, flac), mpg123, lame. libffi 3.4.6 must be
built for `arm-vita-eabi` and installed into the SDK. You also need meson,
ninja, flex and bison on the host.

    git submodule update --init
    vita/configure.sh          # sets up build-vita
    vita/build.sh out.vpk      # builds and packages the VPK

Optional LiveArea art goes in `vita/sce_sys/` (`icon0.png` and
`livearea/contents/` with `template.xml`, `bg.png` and `startup.png`, all
8-bit palette PNGs). That folder is not part of the repository. The title,
title ID and version can be set with `VITA_TITLE`, `VITA_TITLE_ID` and
`VITA_APP_VER`.

A test build with a cheat mode (Select+Start: no damage taken, 9999 damage
dealt) can be made by adding `-DVITA_TEST_MODE` to `c_args`.

License
-------

xsystem4 is free software under the GNU General Public License, version 2 or
(at your option) any later version; see [COPYING](../COPYING). The Vita build
links vitaGL, which is under the LGPL version 3, so the VPK as a whole is
distributed under the **GNU GPL version 3**. The complete source code for the
VPK is this repository.

Third-party components in the VPK:

* [vitaGL](https://github.com/Rinnegatamante/vitaGL) — LGPL-3.0
* [SDL2](https://libsdl.org) — zlib license
* [libsys4](https://github.com/nunuhara/libsys4) — GPL-2.0-or-later
* [cglm](https://github.com/recp/cglm) — MIT
* libffi — MIT
* FreeType — FreeType License
* libpng, zlib, libjpeg-turbo, libwebp, libsndfile, libogg, libvorbis, opus,
  FLAC, mpg123, LAME — their respective licenses
* Fonts: HanaMinA and VL Gothic — see `fonts/*.license`

The LiveArea artwork in the released VPK is © ALICESOFT. It is not covered by
the GPL and is not part of this repository.

Credits
-------

* xsystem4 by nunuhara and contributors — the engine this port is built on.
* vitaGL by Rinnegatamante, VitaSDK and the Vita homebrew community.
* AliceSoft for Rance 01, and MangaGamer for the English release.
