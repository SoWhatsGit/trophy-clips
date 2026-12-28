#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds the Windows version on Linux: the folder, a zip of it, and the installer.
# Needs what data/windows-toolchain.cmake says and, in .win/nsis, the zip version
# of NSIS (nsis.sourceforge.io), which runs in Wine; or makensis itself.
# With --nvidia-test: the version that takes turns in how NVENC gets its pictures and
# measures games meanwhile (src/core/trial.h). Its setup has that in its name.
set -e
cd "$(dirname "$0")/../.."
top=$PWD build=$PWD/build-win folder=$PWD/trophy-clips-windows kind= option=OFF
if [ "${1:-}" = --nvidia-test ]; then
    build=$build-nvidia kind=-nvidia-test option=ON
fi
version=$(sed -n 's/^project(.* VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)

[ -f "$build/CMakeCache.txt" ] || cmake -B "$build" --toolchain data/windows-toolchain.cmake -DTROPHY_NVIDIA_TEST=$option
cmake --build "$build" -j "${JOBS:-4}"
rm -rf "$folder"
cmake --install "$build" --prefix "$folder" --strip >/dev/null
# What tells the places in a crash (Trophy's report) apart: llvm-symbolizer --obj=FILE ADDRESS,
# with ImageBase added to what the report says. Keep them for every release.
mkdir -p "$build/symbols-$version"
cp "$build"/trophy-clips*.exe "$build/symbols-$version/"
rm -f "$build/symbols-$version"/*setup* "$build/trophy-clips-windows.zip"
python3 -c 'import shutil, sys; shutil.make_archive(sys.argv[1], "zip", ".", "trophy-clips-windows")' \
    "$build/trophy-clips-windows"

# What the uninstaller removes: these files, and folders that are empty then.
lists=$build/installer
mkdir -p "$lists"
(cd "$folder" && find . -type f | sed 's|^\./||; s|/|\\|g; s|.*|Delete "$INSTDIR\\&"|'
 find . -mindepth 1 -depth -type d | sed 's|^\./||; s|/|\\|g; s|.*|RMDir "$INSTDIR\\&"|') >"$lists/remove.nsh"

out=trophy-clips-setup-$version$kind.exe
rm -f "$build/$out"
if command -v makensis >/dev/null; then
    makensis -V2 -DVERSION="$version" -DFROM="$folder" -DOUT="$build/$out" -DLISTS="$lists" \
        -DICON="$top/data/trophy.ico" -DSIDE="$top/packaging/windows/side.bmp" packaging/windows/trophy-clips.nsi
else
    win() { printf 'Z:%s' "$1" | tr / '\\'; }
    # A Windows of its own, and nothing on the screen
    env -u DISPLAY -u WAYLAND_DISPLAY WINEPREFIX="$build/wine" WINEDEBUG=-all \
        WINEDLLOVERRIDES='mscoree,mshtml=;winemenubuilder.exe=d' \
        wine .win/nsis/makensis.exe /V2 "/DVERSION=$version" "/DFROM=$(win "$folder")" \
        "/DOUT=$(win "$build/$out")" "/DLISTS=$(win "$lists")" "/DICON=$(win "$top/data/trophy.ico")" \
        "/DSIDE=$(win "$top/packaging/windows/side.bmp")" \
        "$(win "$top/packaging/windows/trophy-clips.nsi")"
fi
ls -l "$build/$out" "$build/trophy-clips-windows.zip"
