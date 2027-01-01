# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.20)
project(trophy-clips VERSION 0.2.3 LANGUAGES C)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

option(TROPHY_GUI "Build the GUI (needs Qt 6)" ON)
option(TROPHY_SANITIZE "Build with ASan and UBSan" OFF)

add_compile_options(-Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
if(TROPHY_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()

find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(AV REQUIRED IMPORTED_TARGET libavcodec libavformat libavfilter libavutil)

if(WIN32)
  set(OS_SOURCES src/core/os_common.c src/core/diary.c src/core/os_win32.c src/core/ipc_win32.c)
  set(OS_LIBS avrt advapi32 wevtapi)
  set(OS_DEFS _WIN32_WINNT=0x0A00 WINVER=0x0A00 NTDDI_VERSION=0x0A00000B __USE_MINGW_ANSI_STDIO=1)
  set(PLATFORM_SOURCES src/platform/windows/capture.c src/platform/windows/video.c src/platform/windows/picture.c
    src/platform/windows/audio.c src/platform/windows/shortcut.c src/platform/windows/focus.c
    src/platform/windows/sound.c src/platform/windows/card.c src/platform/windows/usage.c)
  set(PLATFORM_LIBS d3d11 d3dcompiler_47 dxgi dxguid ole32 uuid mmdevapi user32 gdi32 version dwmapi winmm pdh)
else()
  set(OS_SOURCES src/core/os_common.c src/core/diary.c src/core/os_posix.c src/core/ipc_posix.c)
  set(OS_LIBS Threads::Threads)
  set(OS_DEFS _GNU_SOURCE)
  set(PLATFORM_SOURCES src/platform/linux/capture.c src/platform/linux/pw_audio.c
    src/platform/linux/pw_video.c src/platform/linux/portal.c src/platform/linux/shortcut.c
    src/platform/linux/kms.c src/platform/linux/nv12.c src/platform/linux/reader.c src/platform/linux/focus.c
    src/platform/linux/white.c src/platform/linux/sound.c src/platform/linux/card.c src/platform/linux/usage.c)
  pkg_check_modules(PW REQUIRED IMPORTED_TARGET libpipewire-0.3)
  pkg_search_module(SDBUS REQUIRED IMPORTED_TARGET libsystemd libelogind basu)
  pkg_check_modules(GPU REQUIRED IMPORTED_TARGET libdrm gbm egl glesv2 xcb xcb-randr wayland-client)
  # Our own copy of the protocol: Debian and Ubuntu have older ones.
  find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
  set(COLOURS ${CMAKE_CURRENT_BINARY_DIR}/color-management-v1)
  foreach(PART client-header=-client-protocol.h private-code=-protocol.c)
    string(REPLACE "=" ";" PART ${PART})
    list(GET PART 0 KIND)
    list(GET PART 1 END)
    add_custom_command(OUTPUT ${COLOURS}${END}
      COMMAND ${WAYLAND_SCANNER} ${KIND} ${CMAKE_CURRENT_SOURCE_DIR}/src/platform/linux/color-management-v1.xml ${COLOURS}${END}
      DEPENDS src/platform/linux/color-management-v1.xml VERBATIM)
    list(APPEND PLATFORM_SOURCES ${COLOURS}${END})
  endforeach()
  set(PLATFORM_LIBS PkgConfig::PW PkgConfig::SDBUS PkgConfig::GPU)
endif()

# The sounds, as C, so that there is no file to look for
set(SOUNDS "")
foreach(SOUND saved leaner failed)
  file(READ data/sounds/${SOUND}.wav HEX HEX)
  string(REGEX REPLACE "(................................)" "\\1\n" HEX "${HEX}")
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," HEX "${HEX}")
  string(APPEND SOUNDS "static const unsigned char ${SOUND}_wav[] = {\n${HEX}};\n")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS data/sounds/${SOUND}.wav)
endforeach()
file(CONFIGURE OUTPUT sounds.h CONTENT "${SOUNDS}" @ONLY)
# Which programs are games and which are not, for name.c; the same way.
file(READ data/programs.txt HEX HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," HEX "${HEX}")
string(REGEX REPLACE "(0x0a,)" "\\1\n" HEX "${HEX}")
file(CONFIGURE OUTPUT programs.h CONTENT "static const unsigned char programs_txt[] = {\n${HEX}0};\n" @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS data/programs.txt)

add_library(clipcore STATIC
  ${OS_SOURCES} src/core/config.c src/core/decoder.c src/core/gpu.c src/core/hotkey.c src/core/name.c src/core/park.c src/core/pool.c src/core/ring.c src/core/trial.c src/core/usage.c src/core/venc.c
  src/platform/sound.c src/core/atrack.c src/core/mux.c src/core/compress.c src/core/recorder.c src/core/health.c
  ${PLATFORM_SOURCES})
target_include_directories(clipcore PUBLIC src PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_compile_definitions(clipcore PUBLIC ${OS_DEFS} TROPHY_VERSION="${PROJECT_VERSION}")
if(SDBUS_MODULE_NAME STREQUAL "basu")
  set(SDBUS_DEF HAVE_BASU)
elseif(SDBUS_MODULE_NAME STREQUAL "libelogind")
  set(SDBUS_DEF HAVE_ELOGIND)
endif()
target_compile_definitions(clipcore PRIVATE ${SDBUS_DEF})
target_link_libraries(clipcore PUBLIC PkgConfig::AV ${PLATFORM_LIBS} ${OS_LIBS} m)

if(WIN32)
  enable_language(RC)
  set(MANIFEST data/trophy.rc) # UTF-8 file names, real pixels
endif()
add_executable(trophy-clips src/cli/main.c ${MANIFEST})
target_link_libraries(trophy-clips PRIVATE clipcore)
if(WIN32)
  # One folder that runs anywhere: the programs with the libraries beside them.
  set(CMAKE_INSTALL_BINDIR .)
  install(FILES LICENSE DESTINATION . RENAME LICENSE.txt)
  foreach(DIR IN LISTS CMAKE_FIND_ROOT_PATH)
    file(GLOB DLLS "${DIR}/bin/Qt6Core.dll" "${DIR}/bin/Qt6Gui.dll" "${DIR}/bin/Qt6Widgets.dll"
      "${DIR}/bin/Qt6Network.dll" "${DIR}/bin/Qt6Multimedia.dll"
      "${DIR}/bin/libc++.dll" "${DIR}/bin/libunwind.dll" "${DIR}/bin/libwinpthread-1.dll")
    install(FILES ${DLLS} DESTINATION .)
    # Qt brings an FFmpeg of its own, with the same file names and few encoders.
    if(EXISTS "${DIR}/include/libavcodec")
      file(GLOB DLLS "${DIR}/bin/avcodec-*.dll" "${DIR}/bin/avformat-*.dll" "${DIR}/bin/avfilter-*.dll"
        "${DIR}/bin/avutil-*.dll" "${DIR}/bin/swscale-*.dll" "${DIR}/bin/swresample-*.dll")
      install(FILES ${DLLS} DESTINATION .)
      if(EXISTS "${DIR}/LICENSE.txt")
        install(FILES "${DIR}/LICENSE.txt" DESTINATION licenses RENAME FFmpeg.txt)
      endif()
      file(STRINGS "${DIR}/include/libavutil/ffversion.h" FFMPEG_VERSION REGEX "FFMPEG_VERSION")
      string(REGEX REPLACE ".*\"(.*)\".*" "\\1" FFMPEG_VERSION "${FFMPEG_VERSION}")
    endif()
    foreach(PLUGIN platforms/qwindows.dll styles/qmodernwindowsstyle.dll tls/qschannelbackend.dll
        multimedia/windowsmediaplugin.dll)
      if(EXISTS "${DIR}/plugins/${PLUGIN}")
        get_filename_component(SUB ${PLUGIN} DIRECTORY)
        install(FILES "${DIR}/plugins/${PLUGIN}" DESTINATION ${SUB})
      endif()
    endforeach()
  endforeach()
endif()
install(TARGETS trophy-clips)
if(NOT WIN32 AND NOT TROPHY_PACKAGE STREQUAL "DEB") # which has it in packaging/linux/copyright
  install(FILES data/licenses/FluidR3.txt DESTINATION share/licenses/trophy-clips)
endif()
if(NOT WIN32)
  # Reads the screen for the recorder; needs `setcap cap_sys_admin+ep` for that.
  pkg_check_modules(DRM REQUIRED IMPORTED_TARGET libdrm)
  add_executable(trophy-clips-kms src/platform/linux/kms_helper.c)
  target_include_directories(trophy-clips-kms PRIVATE src)
  target_compile_definitions(trophy-clips-kms PRIVATE _GNU_SOURCE)
  target_link_libraries(trophy-clips-kms PRIVATE PkgConfig::DRM)
  install(TARGETS trophy-clips-kms DESTINATION lib/trophy-clips)
endif()

if(TROPHY_GUI)
  enable_language(CXX) # Qt's own CMake files need it
  find_package(Qt6 6.4 QUIET COMPONENTS Widgets Test)
  if(Qt6_FOUND)
    set(CMAKE_CXX_STANDARD 17)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_AUTOMOC ON)
    # Only the small shared C parts; the GUI does not link FFmpeg or PipeWire.
    add_library(clipgui STATIC
      src/gui/window.cpp src/gui/window.h src/gui/settings.cpp src/gui/settings.h
      src/gui/link.cpp src/gui/link.h src/gui/login.cpp src/gui/report.cpp src/gui/folder.cpp src/gui/core.h src/gui/copies.cpp src/gui/copies.h
      src/core/config.c src/core/hotkey.c src/core/name.c src/core/pool.c src/core/trial.c ${OS_SOURCES})
    target_include_directories(clipgui PUBLIC src PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
    target_compile_definitions(clipgui PUBLIC ${OS_DEFS} TROPHY_VERSION="${PROJECT_VERSION}")
    target_link_libraries(clipgui PUBLIC Qt6::Widgets ${OS_LIBS})
    if(WIN32)
      find_package(Qt6 REQUIRED COMPONENTS Network) # for updates, which other systems get from their packages
      target_sources(clipgui PRIVATE src/gui/update.cpp src/gui/update.h)
      target_link_libraries(clipgui PUBLIC Qt6::Network PRIVATE shell32 ole32 bcrypt)
    else()
      target_link_libraries(clipgui PRIVATE PkgConfig::SDBUS)
      target_compile_definitions(clipgui PRIVATE ${SDBUS_DEF})
    endif()
    add_executable(trophy-clips-gui WIN32 src/gui/main.cpp ${MANIFEST})
    target_link_libraries(trophy-clips-gui PRIVATE clipgui)
    install(TARGETS trophy-clips-gui)
    if(WIN32)
      configure_file(data/licenses/THIRD-PARTY.txt.in THIRD-PARTY.txt @ONLY NEWLINE_STYLE CRLF)
      install(FILES ${CMAKE_CURRENT_BINARY_DIR}/THIRD-PARTY.txt data/licenses/LGPL-3.0.txt
        data/licenses/LLVM.txt data/licenses/winpthreads.txt data/licenses/FluidR3.txt DESTINATION licenses)
    endif()
    if(NOT WIN32)
      install(FILES data/trophy-clips.desktop DESTINATION share/applications)
      install(FILES data/trophy-clips.svg DESTINATION share/icons/hicolor/scalable/apps)
    endif()

    # A program of its own, so that the one in the tray stays small.
    find_package(Qt6 6.4 QUIET OPTIONAL_COMPONENTS Multimedia Network)
    pkg_check_modules(AVPLAY IMPORTED_TARGET libavcodec libavformat libavutil libswscale libswresample)
    if(TARGET Qt6::Multimedia AND TARGET Qt6::Network AND AVPLAY_FOUND)
      add_library(clipshare STATIC
        src/share/window.cpp src/share/window.h src/share/player.cpp src/share/player.h
        src/share/timeline.cpp src/share/timeline.h src/share/upload.cpp src/share/upload.h
        src/share/history.cpp src/share/history.h
        src/core/clip.c src/core/decoder.c src/core/gpu.c)
      target_compile_definitions(clipshare PUBLIC TROPHY_VERSION="${PROJECT_VERSION}")
      target_link_libraries(clipshare PUBLIC clipgui Qt6::Multimedia Qt6::Network PkgConfig::AVPLAY)
      add_executable(trophy-clips-share WIN32 src/share/main.cpp ${MANIFEST})
      target_link_libraries(trophy-clips-share PRIVATE clipshare)
      install(TARGETS trophy-clips-share)
      if(NOT WIN32)
        install(FILES data/trophy-clips-share.desktop DESTINATION share/applications)
      endif()
    else()
      message(STATUS "Qt 6 Multimedia or Network not found: skipping trophy-clips-share")
    endif()
  else()
    message(STATUS "Qt 6 not found: skipping trophy-clips-gui")
  endif()
endif()

enable_testing()
add_executable(test_core tests/test_core.c ${MANIFEST})
target_link_libraries(test_core PRIVATE clipcore)
add_test(NAME core COMMAND test_core)

add_executable(test_compress tests/test_compress.c ${MANIFEST})
target_link_libraries(test_compress PRIVATE clipcore)
add_test(NAME compress COMMAND test_compress)
add_test(NAME compress_fights COMMAND test_compress fights)
set_tests_properties(compress compress_fights PROPERTIES ENVIRONMENT "TROPHY_DECODER=cuda")

if(NOT WIN32)
  add_executable(test_nv12 tests/test_nv12.c)
  target_link_libraries(test_nv12 PRIVATE clipcore)
  add_test(NAME nv12 COMMAND test_nv12)
  set_tests_properties(nv12 PROPERTIES ENVIRONMENT "LIBGL_ALWAYS_SOFTWARE=1;__EGL_VENDOR_LIBRARY_FILENAMES=/usr/share/glvnd/egl_vendor.d/50_mesa.json" SKIP_RETURN_CODE 77)
else()
  add_executable(test_picture tests/test_picture.c ${MANIFEST})
  target_link_libraries(test_picture PRIVATE clipcore)
  add_test(NAME picture COMMAND test_picture)
  set_tests_properties(picture PROPERTIES SKIP_RETURN_CODE 77)
endif()

# Drives the recorder with synthetic media and writes a clip to inspect.
add_executable(test_pipeline tests/test_pipeline.c ${MANIFEST})
target_link_libraries(test_pipeline PRIVATE clipcore)
add_test(NAME pipeline COMMAND test_pipeline ${CMAKE_CURRENT_BINARY_DIR}/clips encoder=software)
# Decodes with an NVIDIA GPU if there is one, but leaves others alone: one that
# hangs takes the desktop with it.
set_tests_properties(pipeline PROPERTIES ENVIRONMENT "TROPHY_DECODER=cuda")

# "Instant" saving of a clip with a hole in it
if(NOT WIN32)
  add_test(NAME stall COMMAND test_pipeline ${CMAKE_CURRENT_BINARY_DIR}/clips encoder=software codec=h264
           save_codec=copy stall=1)
  add_test(NAME stall_compressed COMMAND test_pipeline ${CMAKE_CURRENT_BINARY_DIR}/clips encoder=software codec=h264
           save_codec=h264 save_effort=fast stall=1)
  set_tests_properties(stall stall_compressed PROPERTIES ENVIRONMENT "TROPHY_DECODER=cuda")
endif()
# Two clips in a row, put end to end.
add_executable(test_seam tests/test_seam.c ${MANIFEST})
target_link_libraries(test_seam PRIVATE clipcore)
add_test(NAME seam COMMAND test_seam ${CMAKE_CURRENT_BINARY_DIR}/clips encoder=software save_codec=copy)
add_test(NAME seam_compressed COMMAND test_seam ${CMAKE_CURRENT_BINARY_DIR}/clips encoder=software
         save_codec=h264 save_effort=fast)
# The same, but there is no memory for the second while it waits.
foreach(HOW copy hevc)
  add_test(NAME seam_leaner_${HOW} COMMAND test_seam ${CMAKE_CURRENT_BINARY_DIR}/clips encoder=software save_codec=${HOW} leaner=50)
endforeach()
add_test(NAME seam_parked COMMAND test_seam ${CMAKE_CURRENT_BINARY_DIR}/clips encoder=software
         save_codec=h264 save_effort=fast tight=1)
set_tests_properties(seam seam_compressed seam_leaner_copy seam_leaner_hevc seam_parked PROPERTIES ENVIRONMENT "TROPHY_DECODER=cuda")

# What becomes of clips when the recorder ends: stopped, told to leave, or killed.
add_executable(drawn tests/drawn.c src/cli/main.c ${MANIFEST})
target_link_libraries(drawn PRIVATE clipcore)
if(NOT WIN32)
  add_test(NAME finish COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/finish.sh $<TARGET_FILE:drawn> ${CMAKE_CURRENT_BINARY_DIR}/finish)
  set_tests_properties(finish PROPERTIES ENVIRONMENT "TROPHY_DECODER=cuda")
endif()

# Run by hand, with tests/stress.sh.
add_executable(squeeze tests/squeeze.c ${MANIFEST})
target_link_libraries(squeeze PRIVATE clipcore)

if(TARGET clipshare)
  add_executable(test_share tests/test_share.cpp)
  target_link_libraries(test_share PRIVATE clipshare PkgConfig::AV Qt6::Test)
  add_test(NAME share COMMAND test_share)
  set_tests_properties(share PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()
if(TARGET clipgui)
  add_executable(test_gui tests/test_gui.cpp)
  target_link_libraries(test_gui PRIVATE clipgui Qt6::Test)
  add_test(NAME gui COMMAND test_gui)
  set_tests_properties(gui PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

# .deb and .rpm: see packaging/linux/build.sh
if(TROPHY_PACKAGE)
  include(packaging/linux/package.cmake)
endif()
