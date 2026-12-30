# Building Trophy

## Linux

Needs CMake, a C17 compiler, FFmpeg, PipeWire, libsystemd (or elogind or basu), libdrm, gbm, EGL, GLES, xcb-randr and libwayland with their headers.
Qt 6 is optional, for the window, and its Multimedia module for the sharing window.

    cmake -B build && cmake --build build -j
    ctest --test-dir build

The helper that reads the screen needs a permission, again after every build. Without it, Trophy asks the desktop.
[What that means](ADVANCED.md#reading-the-screen-on-linux)

    sudo setcap cap_sys_admin+ep build/trophy-clips-kms

### Arch Linux

    cd packaging/arch && makepkg -si

builds the last commit, installs it, and gives the helper its permission, also after updates.

### Packages for Debian, Ubuntu and Fedora

    packaging/linux/build.sh OUT

makes a `.deb` or `.rpm` for the distribution it runs in and puts it into the folder `OUT`. It installs what building needs, so run it as root in
a fresh container. Every release of a distribution needs a package of its own, because their FFmpegs differ.

## Windows

Built on Linux with [llvm-mingw](https://github.com/mstorsjo/llvm-mingw); `data/windows-toolchain.cmake` says what it expects where.

    packaging/windows/build.sh

makes, in `build-win`, a zip of a folder that runs from anywhere, and the installer. That needs [NSIS](https://nsis.sourceforge.io): `makensis`, or its zip
version in `.win/nsis`, which runs in Wine.

The installer is for one user or for everyone. A newer one closes Trophy, replaces the old version, and leaves settings and clips alone; `/S` does so
without questions.

For a release, `packaging/windows/sign.sh SETUP` writes `SETUP.sig`. Trophy installs an update only if both are in the release and the signature is from the key that is
built in (`updateKey` in `src/gui/update.cpp`). If you publish your own version, put your own key and address there.

## Where things are

    src/core        portable: settings, memory, encoders, compressing, files, talking to each other
    src/platform    what a system has to provide, and linux/ and windows/
    src/cli         trophy-clips, the recorder
    src/gui         the window and the tray icon
    src/share       "Trim and share"

[How it works](../HOW-IT-WORKS.md) shows the way of a clip through all this.
