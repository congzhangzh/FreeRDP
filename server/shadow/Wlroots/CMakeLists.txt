# The screen of a wlroots compositor's session (sway, labwc, ...) through the protocols wlroots
# offers every client: ext-image-copy-capture-v1 copies an output into shared memory (damage
# driven, the cursor painted in), zwlr_output_manager_v1 gives the outputs the client's sizes and
# places (sway's IPC makes the outputs of its other monitors), zwlr_virtual_pointer_v1 and
# zwp_virtual_keyboard_v1 take the pointer and the keys. wlroots has the capture protocols from
# 0.19 (sway 1.11).
find_package(PkgConfig REQUIRED)
pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
pkg_check_modules(XKBCOMMON REQUIRED IMPORTED_TARGET xkbcommon)
find_program(WAYLAND_SCANNER_EXECUTABLE NAMES wayland-scanner REQUIRED)

# The capture: ext-image-capture-source-v1 and ext-image-copy-capture-v1 of wayland-protocols
# (staging, 1.37 and newer, MIT); ext-foreign-toplevel-list-v1 too, whose interface the source's
# code refers to
set(WAYLAND_PROTOCOLS_DIR "" CACHE PATH "The folder of wayland-protocols (its staging/ folder)")
if(NOT WAYLAND_PROTOCOLS_DIR)
  pkg_get_variable(WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
endif()
set(WLROOTS_CAPTURE_SOURCE_XML "${WAYLAND_PROTOCOLS_DIR}/staging/ext-image-capture-source/ext-image-capture-source-v1.xml")
set(WLROOTS_COPY_CAPTURE_XML "${WAYLAND_PROTOCOLS_DIR}/staging/ext-image-copy-capture/ext-image-copy-capture-v1.xml")
set(WLROOTS_TOPLEVEL_LIST_XML "${WAYLAND_PROTOCOLS_DIR}/staging/ext-foreign-toplevel-list/ext-foreign-toplevel-list-v1.xml")
if(NOT WAYLAND_PROTOCOLS_DIR
   OR NOT EXISTS "${WLROOTS_CAPTURE_SOURCE_XML}"
   OR NOT EXISTS "${WLROOTS_COPY_CAPTURE_XML}"
   OR NOT EXISTS "${WLROOTS_TOPLEVEL_LIST_XML}"
)
  message(FATAL_ERROR "WITH_SHADOW_WLROOTS needs wayland-protocols 1.37 or newer (ext-image-copy-capture-v1): "
                      "install it, or set WAYLAND_PROTOCOLS_DIR to the folder with staging/"
  )
endif()

# The code of those and of wlroots' own protocols, vendored in protocols/ as no package installs
# them: the virtual pointer and the input method's virtual keyboard (MIT), the output management
# (the outputs' sizes and places, HPND-style)
set(WLROOTS_PROTOCOL_XMLS
    "${WLROOTS_CAPTURE_SOURCE_XML}" "${WLROOTS_COPY_CAPTURE_XML}" "${WLROOTS_TOPLEVEL_LIST_XML}"
    "${CMAKE_CURRENT_SOURCE_DIR}/protocols/virtual-keyboard-unstable-v1.xml"
    "${CMAKE_CURRENT_SOURCE_DIR}/protocols/wlr-virtual-pointer-unstable-v1.xml"
    "${CMAKE_CURRENT_SOURCE_DIR}/protocols/wlr-output-management-unstable-v1.xml"
)
set(WLROOTS_GENERATED "")
foreach(xml ${WLROOTS_PROTOCOL_XMLS})
  get_filename_component(protocol "${xml}" NAME_WE)
  set(header "${CMAKE_CURRENT_BINARY_DIR}/${protocol}-client-protocol.h")
  set(code "${CMAKE_CURRENT_BINARY_DIR}/${protocol}-protocol.c")
  add_custom_command(
    OUTPUT "${header}" COMMAND "${WAYLAND_SCANNER_EXECUTABLE}" client-header "${xml}" "${header}" DEPENDS "${xml}"
  )
  add_custom_command(
    OUTPUT "${code}" COMMAND "${WAYLAND_SCANNER_EXECUTABLE}" private-code "${xml}" "${code}" DEPENDS "${xml}"
  )
  list(APPEND WLROOTS_GENERATED "${header}" "${code}")
endforeach()

# the sound: the shared PipeWire module (it brings libpipewire)
set(LIBS PkgConfig::WAYLAND_CLIENT PkgConfig::XKBCOMMON freerdp-shadow-pipewire freerdp-shadow-wayland)

find_package(PAM)
if(PAM_FOUND)
  add_compile_definitions(WITH_PAM)
  include_directories(SYSTEM ${PAM_INCLUDE_DIR})
  list(APPEND LIBS ${PAM_LIBRARY})
else()
  message("building without PAM authentication support")
endif()

# wlroots_keymap.c compiles in libfreerdp's private table of xkb layouts
# (libfreerdp/locale/xkb_layout_ids.c), read the other way: a client's layout to its keymap
add_library(
  freerdp-shadow-subsystem-wlroots STATIC wlroots_shadow.h wlroots_shadow.c wlroots_keymap.h wlroots_keymap.c
                                          ${WLROOTS_GENERATED}
)
target_include_directories(freerdp-shadow-subsystem-wlroots PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(freerdp-shadow-subsystem-wlroots PRIVATE ${LIBS})
