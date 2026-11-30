# What the subsystems that are Wayland clients of their compositor share (KWin, wlroots): the
# session's clipboard through ext_data_control_v1, behind the shadow server's clipboard core.
find_package(PkgConfig REQUIRED)
pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
find_program(WAYLAND_SCANNER_EXECUTABLE NAMES wayland-scanner REQUIRED)

# The clipboard: ext-data-control-v1 of wayland-protocols (staging, 1.39 and newer, MIT); without
# it the subsystems have no clipboard
set(WAYLAND_PROTOCOLS_DIR "" CACHE PATH "The folder of wayland-protocols (its staging/ folder)")
if(NOT WAYLAND_PROTOCOLS_DIR)
  pkg_get_variable(WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
endif()
set(WAYLAND_DATA_CONTROL_XML "${WAYLAND_PROTOCOLS_DIR}/staging/ext-data-control/ext-data-control-v1.xml")
set(WAYLAND_GENERATED "")
if(WAYLAND_PROTOCOLS_DIR AND EXISTS "${WAYLAND_DATA_CONTROL_XML}")
  set(header "${CMAKE_CURRENT_BINARY_DIR}/ext-data-control-v1-client-protocol.h")
  set(code "${CMAKE_CURRENT_BINARY_DIR}/ext-data-control-v1-protocol.c")
  add_custom_command(
    OUTPUT "${header}" COMMAND "${WAYLAND_SCANNER_EXECUTABLE}" client-header "${WAYLAND_DATA_CONTROL_XML}" "${header}"
    DEPENDS "${WAYLAND_DATA_CONTROL_XML}"
  )
  add_custom_command(
    OUTPUT "${code}" COMMAND "${WAYLAND_SCANNER_EXECUTABLE}" private-code "${WAYLAND_DATA_CONTROL_XML}" "${code}"
    DEPENDS "${WAYLAND_DATA_CONTROL_XML}"
  )
  list(APPEND WAYLAND_GENERATED "${header}" "${code}")
  set(WAYLAND_DATA_CONTROL ON)
else()
  message("WITH_SHADOW_KWIN/WITH_SHADOW_WLROOTS: no ext-data-control-v1.xml (wayland-protocols 1.39 or newer): no clipboard")
  set(WAYLAND_DATA_CONTROL OFF)
endif()

add_library(freerdp-shadow-wayland STATIC wayland_clipboard.h wayland_clipboard.c ${WAYLAND_GENERATED})
set_target_properties(freerdp-shadow-wayland PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(WAYLAND_DATA_CONTROL)
  target_compile_definitions(freerdp-shadow-wayland PRIVATE WAYLAND_HAVE_DATA_CONTROL)
endif()
target_include_directories(freerdp-shadow-wayland PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_include_directories(freerdp-shadow-wayland INTERFACE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>)
target_link_libraries(freerdp-shadow-wayland PUBLIC PkgConfig::WAYLAND_CLIENT)
