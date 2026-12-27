# Trophy

Keeps the last moments of your screen in memory and writes a clip when you ask.
Nothing touches the disk until then, and nothing is ever drawn on the screen.

**Status:** Linux works (PipeWire, any desktop with a ScreenCast portal). The
Windows version (10 version 2004 or later) is new: it has only run under Wine,
which has neither Desktop Duplication nor sound capture of single applications.

## Build

Needs CMake, a C17 compiler, FFmpeg, PipeWire, libsystemd (or elogind/basu),
libdrm, gbm, EGL, GLES and xcb-randr with their headers. Qt 6 is optional, for the GUI.

    cmake -B build && cmake --build build -j
    ctest --test-dir build

### Arch Linux

    cd packaging/arch && makepkg -si

This builds the last commit, installs it and gives the helper described below
its permission, also after updates.

### Reading the screen on Linux

A small helper, `trophy-clips-kms`, gets the picture straight from the graphics
driver: no question, on any desktop. The kernel requires a permission for that,
which has to be given again whenever the file is replaced:

    sudo setcap cap_sys_admin+ep build/trophy-clips-kms

Any program you run can then use the helper to see the screen without asking.
Without the permission, Trophy asks the desktop through its ScreenCast portal,
as it does with `capture = portal`. With several monitors it records the primary
one; `monitor = DP-1` picks another.

### Windows

Built on Linux with [llvm-mingw](https://github.com/mstorsjo/llvm-mingw);
`data/windows-toolchain.cmake` says what it expects where.

    cmake -B build-win --toolchain data/windows-toolchain.cmake
    cmake --build build-win -j
    cmake --install build-win --prefix trophy-clips-windows --strip

The resulting folder has everything it needs and runs from anywhere.

## Use

    trophy-clips run
    trophy-clips save                 # the whole buffer
    trophy-clips save 15 --size 10    # the last 15 seconds, in at most 10 MB
    trophy-clips status | stop | apps | encoders | help

**Alt+F10** saves a clip while recording. `shortcut = Ctrl+Shift+F9` changes it,
as does the GUI. On Linux the desktop has the last word: it asks you to confirm
the keys, and changes them in its own shortcut settings from then on. Where a
desktop cannot give programs shortcuts, bind a key to `trophy-clips save --no-wait`.

`trophy-clips-gui` is a window and tray icon for the same things. The recorder is a
separate program and keeps going without it.

Settings live in `~/.config/trophy-clips/config`, or `%APPDATA%\trophy-clips\config`, as `key = value`, with the names of
the options in `trophy-clips help`.

### Audio tracks

`audio = single` records one track: everything you hear, plus the microphone.

`audio = multi` (the default) has a fixed layout:

1. **mix**: the same as `single`. Video players play only the first track, so
   this is what you hear when you browse your clips. Mute it when editing with
   the others.
2. **game**: the applications in the pool `games`. While that is empty, every
   application no other track claims.
3. **mic**: the default input device.
4. and up: whatever you add, one line each: `track = discord = app:discord`

A pool is a saved list of applications that share a track, such as every game
you play. Start a game, then add it by the name `trophy-clips apps` shows, or with
one click in the GUI. That also works while recording:

    trophy-clips pool games add factorio "Hades II.exe"

## How it works

    capture -> fast GPU encode -> packets in memory -> slow, efficient encode -> file

* Recording uses a high bitrate and a cheap encoder, because it only costs RAM.
* Saving re-encodes with a slow software encoder (AV1 by default) at constant
  quality and the lowest priority. With a size limit it searches for the best
  quality that fits. Clips always keep the monitor's resolution.
  `save_codec = copy` skips all this and saves instantly.
* The screen comes from the graphics driver (KMS) on Linux, or from the desktop's
  ScreenCast portal, and from Desktop Duplication on Windows.
* Application tracks are PipeWire links from each matching application to that
  track, or process loopback on Windows. What you hear is not changed.

## Layout

    src/core        portable: config, ring, encoders, compressor, muxer, IPC
    src/platform    what a platform implements, and linux/ and windows/
    src/cli, src/gui

## License

Copyright (C) 2026 SoWhatsGit

Trophy is free software: you can redistribute it and/or modify it under the
terms of the GNU General Public License, version 3 or, at your option, any later
version. It comes without any warranty. See [LICENSE](LICENSE).
