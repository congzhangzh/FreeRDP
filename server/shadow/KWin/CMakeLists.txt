# The screen of a KDE Plasma session, the way KRdp (Plasma's RDP server) shares it: KWin's Wayland
# protocol zkde_screencast_unstable_v1 casts an output to a PipeWire stream (damage and cursor as
# buffer metadata), its D-Bus interface org.kde.KWin.EIS.RemoteDesktop takes the keys and the
# pointer through libei. From KWin 6.8 on, KWin offers the cast to every client that is not
# sandboxed, and casts without a GPU.
find_package(PkgConfig REQUIRED)
pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
pkg_check_modules(PIPEWIRE REQUIRED IMPORTED_TARGET libpipewire-0.3)
# sd-bus: the input (above), and logind: a session of the user's own locked when a client came is
# locked again after
pkg_check_modules(SYSTEMD REQUIRED IMPORTED_TARGET libsystemd)
pkg_check_modules(LIBEI REQUIRED IMPORTED_TARGET libei-1.0)
find_program(WAYLAND_SCANNER_EXECUTABLE NAMES wayland-scanner REQUIRED)

# KDE's protocol files (plasma-wayland-protocols: dpms and zkde-screencast LGPL-2.1-or-later,
# kde-output-device-v2 and kde-output-management-v2 MIT-CMU): only the code
# wayland-scanner generates from them is built in. Its CMake package, or the folder that has them
# (the release tarball's src/protocols needs no install).
set(PLASMA_WAYLAND_PROTOCOLS_DIR "" CACHE PATH "The folder of KDE's Wayland protocol files")
if(NOT PLASMA_WAYLAND_PROTOCOLS_DIR)
  find_package(PlasmaWaylandProtocols QUIET)
endif()
if(NOT PLASMA_WAYLAND_PROTOCOLS_DIR OR NOT EXISTS "${PLASMA_WAYLAND_PROTOCOLS_DIR}/zkde-screencast-unstable-v1.xml")
  message(FATAL_ERROR "WITH_SHADOW_KWIN needs plasma-wayland-protocols: install it, or set "
                      "PLASMA_WAYLAND_PROTOCOLS_DIR to the folder with zkde-screencast-unstable-v1.xml"
  )
endif()

set(KWIN_PROTOCOLS dpms zkde-screencast-unstable-v1 kde-output-device-v2 kde-output-management-v2)
set(KWIN_GENERATED "")
foreach(protocol ${KWIN_PROTOCOLS})
  set(xml "${PLASMA_WAYLAND_PROTOCOLS_DIR}/${protocol}.xml")
  set(header "${CMAKE_CURRENT_BINARY_DIR}/${protocol}-client-protocol.h")
  set(code "${CMAKE_CURRENT_BINARY_DIR}/${protocol}-protocol.c")
  add_custom_command(
    OUTPUT "${header}" COMMAND "${WAYLAND_SCANNER_EXECUTABLE}" client-header "${xml}" "${header}" DEPENDS "${xml}"
  )
  add_custom_command(
    OUTPUT "${code}" COMMAND "${WAYLAND_SCANNER_EXECUTABLE}" private-code "${xml}" "${code}" DEPENDS "${xml}"
  )
  list(APPEND KWIN_GENERATED "${header}" "${code}")
endforeach()

# the clipboard is the Wayland module's (../Wayland), shared with the wlroots subsystem
set(LIBS PkgConfig::WAYLAND_CLIENT PkgConfig::PIPEWIRE PkgConfig::SYSTEMD PkgConfig::LIBEI freerdp-shadow-pipewire freerdp-shadow-wayland
    freerdp-shadow-session-end
)

find_package(PAM)
if(PAM_FOUND)
  add_compile_definitions(WITH_PAM)
  include_directories(SYSTEM ${PAM_INCLUDE_DIR})
  list(APPEND LIBS ${PAM_LIBRARY})
else()
  message("building without PAM authentication support")
endif()

add_library(freerdp-shadow-subsystem-kwin STATIC kwin_shadow.h kwin_shadow.c ${KWIN_GENERATED})
target_include_directories(freerdp-shadow-subsystem-kwin PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(freerdp-shadow-subsystem-kwin PRIVATE ${LIBS})
