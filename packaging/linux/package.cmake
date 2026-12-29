# SPDX-License-Identifier: GPL-3.0-or-later
# How `cpack` makes a .deb or .rpm; build.sh sets TROPHY_PACKAGE to DEB or RPM.
set(CPACK_GENERATOR ${TROPHY_PACKAGE})
set(CPACK_PACKAGE_NAME trophy-clips)
set(CPACK_PACKAGE_VENDOR SoWhatsGit)
set(CPACK_PACKAGE_CONTACT "SoWhatsGit <72451421+SoWhatsGit@users.noreply.github.com>")
set(CPACK_PACKAGE_HOMEPAGE_URL https://github.com/SoWhatsGit/trophy-clips)
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Replay buffer that saves the last moments of your screen")
set(CPACK_PACKAGE_DESCRIPTION
  "Trophy keeps the last moments of your screen in memory and saves a clip on demand,\nwith the game, the microphone and other programs on sound tracks of their own.")
set(CPACK_PACKAGING_INSTALL_PREFIX /usr)
set(CPACK_STRIP_FILES ON)

# The helper needs a permission to read the screen from the graphics driver.
# A .deb cannot carry it, so a script gives it after every installation.
set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
set(CPACK_DEBIAN_PACKAGE_RELEASE "1~${TROPHY_DISTRO}")
set(CPACK_DEBIAN_PACKAGE_SECTION video)
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_PACKAGE_DEPENDS "libcap2-bin, pipewire")
set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "qt6-wayland, qt6-svg-plugins, xdg-desktop-portal")
set(CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA ${CMAKE_CURRENT_LIST_DIR}/postinst)
set(CPACK_DEBIAN_PACKAGE_CONTROL_STRICT_PERMISSION ON)

set(CPACK_RPM_FILE_NAME RPM-DEFAULT)
set(CPACK_RPM_PACKAGE_RELEASE 1)
set(CPACK_RPM_PACKAGE_RELEASE_DIST ON)
set(CPACK_RPM_PACKAGE_LICENSE "GPL-3.0-or-later AND MIT")
set(CPACK_RPM_PACKAGE_REQUIRES pipewire)
set(CPACK_RPM_USER_FILELIST
  "%caps(cap_sys_admin=ep) %attr(0755,root,root) /usr/lib/trophy-clips/trophy-clips-kms")
set(CPACK_RPM_EXCLUDE_FROM_AUTO_FILELIST_ADDITION /usr/share/icons /usr/share/icons/hicolor
  /usr/share/icons/hicolor/scalable /usr/share/icons/hicolor/scalable/apps /usr/share/applications
  /usr/share/licenses)

if(TROPHY_PACKAGE STREQUAL DEB)
  install(FILES packaging/linux/copyright DESTINATION share/doc/trophy-clips)
else()
  install(FILES LICENSE DESTINATION share/licenses/trophy-clips)
endif()
include(CPack)
