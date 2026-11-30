# The screen of a KDE Plasma session through KWin's own Wayland protocols, the ones KRdp (Plasma's
# RDP server) uses: zkde_screencast_unstable_v1 casts an output to a PipeWire stream (damage and
# cursor as buffer metadata), org_kde_kwin_fake_input takes the keys and the pointer. From KWin
# 6.8 on, KWin offers both to every client that is not sandboxed, and casts without a GPU.
find_package(PkgConfig REQUIRED)
pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
pkg_check_modules(PIPEWIRE REQUIRED IMPORTED_TARGET libpipewire-0.3)
find_program(WAYLAND_SCANNER_EXECUTABLE NAMES wayland-scanner REQUIRED)

# KDE's protocol files (plasma-wayland-protocols: fake-input and zkde-screencast LGPL-2.1-or-later,
# kde-output-device-v2 and kde-output-management-v2 MIT-CMU): only the code
# wayland-scanner generates from them is built in. Its CMake package, or the folder that has them
# (the release tarball's src/protocols needs no install).
set(PLASMA_WAYLAND_PROTOCOLS_DIR "" CACHE PATH "The folder of KDE's Wayland protocol files")
if(NOT PLASMA_WAYLAND_PROTOCOLS_DIR)
  find_package(PlasmaWaylandProtocols QUIET)
endif()
if(NOT PLASMA_WAYLAND_PROTOCOLS_DIR OR NOT EXISTS "${PLASMA_WAYLAND_PROTOCOLS_DIR}/fake-input.xml")
  message(FATAL_ERROR "WITH_SHADOW_KWIN needs plasma-wayland-protocols: install it, or set "
                      "PLASMA_WAYLAND_PROTOCOLS_DIR to the folder with fake-input.xml"
  )
endif()

set(KWIN_PROTOCOLS fake-input zkde-screencast-unstable-v1 kde-output-device-v2 kde-output-management-v2)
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

# The clipboard: ext-data-control-v1 of wayland-protocols (staging, 1.39 and newer, MIT); without
# it the subsystem has no clipboard
set(WAYLAND_PROTOCOLS_DIR "" CACHE PATH "The folder of wayland-protocols (its staging/ folder)")
if(NOT WAYLAND_PROTOCOLS_DIR)
  pkg_get_variable(WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
endif()
set(KWIN_DATA_CONTROL_XML "${WAYLAND_PROTOCOLS_DIR}/staging/ext-data-control/ext-data-control-v1.xml")
if(WAYLAND_PROTOCOLS_DIR AND EXISTS "${KWIN_DATA_CONTROL_XML}")
  set(header "${CMAKE_CURRENT_BINARY_DIR}/ext-data-control-v1-client-protocol.h")
  set(code "${CMAKE_CURRENT_BINARY_DIR}/ext-data-control-v1-protocol.c")
  add_custom_command(
    OUTPUT "${header}" COMMAND "${WAYLAND_SCANNER_EXECUTABLE}" client-header "${KWIN_DATA_CONTROL_XML}" "${header}"
    DEPENDS "${KWIN_DATA_CONTROL_XML}"
  )
  add_custom_command(
    OUTPUT "${code}" COMMAND "${WAYLAND_SCANNER_EXECUTABLE}" private-code "${KWIN_DATA_CONTROL_XML}" "${code}"
    DEPENDS "${KWIN_DATA_CONTROL_XML}"
  )
  list(APPEND KWIN_GENERATED "${header}" "${code}")
  set(KWIN_DATA_CONTROL ON)
else()
  message("WITH_SHADOW_KWIN: no ext-data-control-v1.xml (wayland-protocols 1.39 or newer): no clipboard")
  set(KWIN_DATA_CONTROL OFF)
endif()

set(LIBS PkgConfig::WAYLAND_CLIENT PkgConfig::PIPEWIRE freerdp-shadow-pipewire)

find_package(PAM)
if(PAM_FOUND)
  add_compile_definitions(WITH_PAM)
  include_directories(SYSTEM ${PAM_INCLUDE_DIR})
  list(APPEND LIBS ${PAM_LIBRARY})
else()
  message("building without PAM authentication support")
endif()

add_library(
  freerdp-shadow-subsystem-kwin STATIC kwin_shadow.h kwin_shadow.c kwin_clipboard.h kwin_clipboard.c
                                       ${KWIN_GENERATED}
)
if(KWIN_DATA_CONTROL)
  target_compile_definitions(freerdp-shadow-subsystem-kwin PRIVATE KWIN_HAVE_DATA_CONTROL)
endif()
target_include_directories(freerdp-shadow-subsystem-kwin PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(freerdp-shadow-subsystem-kwin PRIVATE ${LIBS})
