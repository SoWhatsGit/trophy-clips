# SPDX-License-Identifier: GPL-3.0-or-later
# Builds the Windows version on Linux with llvm-mingw:
#   cmake -B build-win --toolchain data/windows-toolchain.cmake
# Expects llvm-mingw in .win/llvm, a shared FFmpeg build in .win/ffmpeg and, for the
# GUI, Qt's own llvm-mingw build in .win/qt. Qt of the same version must be installed
# on this machine, for its build tools.
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(ROOT "${CMAKE_CURRENT_LIST_DIR}/../.win")
set(CMAKE_C_COMPILER "${ROOT}/llvm/bin/x86_64-w64-mingw32-clang")
set(CMAKE_CXX_COMPILER "${ROOT}/llvm/bin/x86_64-w64-mingw32-clang++")
set(CMAKE_RC_COMPILER "${ROOT}/llvm/bin/x86_64-w64-mingw32-windres")
set(CMAKE_FIND_ROOT_PATH "${ROOT}/llvm/x86_64-w64-mingw32" "${ROOT}/ffmpeg" "${ROOT}/qt")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
# Only the Windows libraries, never this machine's.
set(ENV{PKG_CONFIG_LIBDIR} "${ROOT}/ffmpeg/lib/pkgconfig")
set(ENV{PKG_CONFIG_PATH} "")
set(QT_HOST_PATH "/usr" CACHE PATH "")
set(QT_HOST_PATH_CMAKE_DIR "/usr/lib/cmake" CACHE PATH "")
