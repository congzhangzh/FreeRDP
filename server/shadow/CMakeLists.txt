# FreeRDP: A Remote Desktop Protocol Implementation
# FreeRDP Shadow Server cmake build script
#
# Copyright 2014 Marc-Andre Moreau <marcandre.moreau@gmail.com>
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#	 http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

# freerdp-shadow  library

set(MODULE_NAME "freerdp-shadow")

set(SRCS
    shadow_client.c
    shadow_client.h
    shadow_caps_order.c
    shadow_caps_order.h
    shadow_autodetect.c
    shadow_autodetect.h
    shadow_lobby.c
    shadow_lobby.h
    shadow_input.c
    shadow_input.h
    shadow_screen.c
    shadow_screen.h
    shadow_surface.c
    shadow_surface.h
    shadow_encoder.c
    shadow_encoder_info.c
    shadow_encoder_info.h
    shadow_abilities.c
    shadow_abilities.h
    shadow_encode_floor.c
    shadow_encode_floor.h
    shadow_screens.c
    shadow_screens.h
    shadow_webtransport.c
    shadow_webtransport.h
    shadow_encoder.h
    shadow_link_rate.c
    shadow_link_rate.h
    shadow_bind.c
    shadow_bind.h
    shadow_cert_pair.c
    shadow_cert_pair.h
    shadow_udp_holder.c
    shadow_udp_holder.h
    shadow_pacing.c
    shadow_pacing.h
    shadow_held.c
    shadow_held.h
    shadow_large.c
    shadow_large.h
    shadow_rfx_dirty.c
    shadow_rfx_dirty.h
    shadow_capture.c
    shadow_capture.h
    shadow_gfx_stats.c
    shadow_gfx_stats.h
    shadow_gfx_bytes.c
    shadow_gfx_bytes.h
    shadow_quality.c
    shadow_quality.h
    shadow_layout.c
    shadow_layout.h
    shadow_lock.h
    shadow_stats_ipc.c
    shadow_stats_ipc.h
    shadow_channels.c
    shadow_channels.h
    shadow_encomsp.c
    shadow_encomsp.h
    shadow_remdesk.c
    shadow_remdesk.h
    shadow_rdpsnd.c
    shadow_rdpsnd.h
    shadow_audin.c
    shadow_audin.h
    shadow_cliprdr.c
    shadow_cliprdr.h
    shadow_disp.c
    shadow_disp.h
    shadow_rdpgfx.c
    shadow_rdpgfx.h
    shadow_subsystem.c
    shadow_subsystem.h
    shadow_gfx_choice.c
    shadow_gfx_choice.h
    shadow_view.c
    shadow_view.h
    shadow_codec_switch.c
    shadow_codec_switch.h
    shadow_mcevent.c
    shadow_mcevent.h
    shadow_config.c
    shadow_config.h
    shadow_login.c
    shadow_pam.h
    shadow_server.c
    shadow.h
)

# the HEVC caps decision: its constants exist only with WITH_GFX_AZURE
if(WITH_GFX_AZURE)
  list(APPEND SRCS shadow_gfx_caps.c shadow_gfx_caps.h)
endif()
# the AV1 and AV2 bit depth of a caps confirm
if(WITH_GFX_AV1 OR WITH_GFX_AV2)
  list(APPEND SRCS shadow_gfx_av1_caps.c shadow_gfx_av1_caps.h)
endif()

# RDP's UDP through the session manager (sesman/sesman_udp.h): the session manager owns the UDP
# port and relays each tunnel to the user's shadow server with libfreerdp's relay API
# (libfreerdp/core/udplistener.h), which is FREERDP_LOCAL: only a static build links it
if(WITH_SHADOW_SESMAN AND WITH_RDPEUDP_SERVER AND NOT BUILD_SHARED_LIBS)
  set(WITH_SHADOW_SESMAN_UDP ON)
  list(APPEND SRCS shadow_sesman_udp.c shadow_sesman_udp.h sesman/sesman_udp.c sesman/sesman_udp.h
              sesman/sesman_door.c sesman/sesman_door.h shadow_door.c shadow_door.h)
else()
  set(WITH_SHADOW_SESMAN_UDP OFF)
endif()

# the line of a client behind the session manager (sesman/sesman_life.h), read with libfreerdp's
# own freerdp_tcp_get_life(): only a static build links it
if(WITH_SHADOW_SESMAN AND NOT BUILD_SHARED_LIBS)
  set(WITH_SHADOW_SESMAN_LIFE ON)
  list(APPEND SRCS shadow_sesman_life.c shadow_sesman_life.h sesman/sesman_life.c sesman/sesman_life.h)
else()
  set(WITH_SHADOW_SESMAN_LIFE OFF)
endif()
if(WITH_SHADOW_SESMAN_UDP OR WITH_SHADOW_SESMAN_LIFE)
  list(APPEND SRCS sesman/sesman_fd.c sesman/sesman_fd.h)
endif()

if(WITH_RDTK)
  if(NOT FREERDP_UNIFIED_BUILD)
    find_package(rdtk 0 REQUIRED)
    include_directories(SYSTEM ${RDTK_INCLUDE_DIR})
  else()
    include_directories(${PROJECT_SOURCE_DIR}/rdtk/include)
    include_directories(${PROJECT_BINARY_DIR}/rdtk/include)
  endif()
endif()

# a client's camera (MS-RDPECAM) as a camera of the host: server/shadow/camera
option(WITH_SHADOW_CAMERA "Share a client's camera as a virtual camera of the host" OFF)
if(WITH_SHADOW_CAMERA)
  if(NOT CHANNEL_RDPECAM_SERVER)
    message(FATAL_ERROR "WITH_SHADOW_CAMERA needs CHANNEL_RDPECAM_SERVER")
  endif()
  add_subdirectory(camera)
  list(APPEND SRCS ${SHADOW_CAMERA_SRCS})
endif()

# a client's USB devices plugged into this host (MS-RDPEUSB): server/shadow/usb, Linux's vhci-hcd.
# Off by default here too; at run time FREERDP_SHADOW_USB and its list of devices turn it on
option(WITH_SHADOW_USB "Plug a client's USB devices into the host (Linux: vhci-hcd)" OFF)
if(WITH_SHADOW_USB)
  if(NOT CHANNEL_URBDRC_SERVER)
    message(FATAL_ERROR "WITH_SHADOW_USB needs CHANNEL_URBDRC_SERVER")
  endif()
  add_subdirectory(usb)
  list(APPEND SRCS ${SHADOW_USB_SRCS})
endif()

# a client's shared drives in the session (MS-RDPEFS): server/shadow/drive, at ~/RemoteDrives/<name>
# with a FUSE 3 mount of the session's user. Off by default here; at run time FREERDP_SHADOW_DRIVE=off
# turns it off again
option(WITH_SHADOW_DRIVE "Show a client's shared drives in the session (Linux: FUSE 3)" OFF)
if(WITH_SHADOW_DRIVE)
  if(NOT CHANNEL_RDPDR_SERVER)
    message(FATAL_ERROR "WITH_SHADOW_DRIVE needs CHANNEL_RDPDR_SERVER")
  endif()
  if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "WITH_SHADOW_DRIVE is for Linux only (FUSE 3)")
  endif()
  # the listings' file names are UTF-8 (char) for the FUSE side
  if(WITH_WCHAR_FILE_DIRECTORY_INFORMATION)
    message(FATAL_ERROR "WITH_SHADOW_DRIVE needs WITH_WCHAR_FILE_DIRECTORY_INFORMATION=OFF")
  endif()
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(FUSE3 REQUIRED IMPORTED_TARGET fuse3)
  add_subdirectory(drive)
  list(APPEND SRCS ${SHADOW_DRIVE_SRCS})
endif()

addtargetwithresourcefile(${MODULE_NAME} "FALSE" "${FREERDP_VERSION}" SRCS)

# the login of the session's own user (shadow_login.c)
if(UNIX)
  find_package(PAM)
  if(PAM_FOUND)
    set_property(SOURCE shadow_login.c APPEND PROPERTY COMPILE_DEFINITIONS WITH_PAM)
    target_include_directories(${MODULE_NAME} SYSTEM PRIVATE ${PAM_INCLUDE_DIR})
    target_link_libraries(${MODULE_NAME} PRIVATE ${PAM_LIBRARY})
  endif()
endif()

if(WITH_SHADOW_USB)
  target_compile_definitions(${MODULE_NAME} PRIVATE WITH_SHADOW_USB)
  # the USB/IP wire format, shared with the urbdrc client's usbip backend
  target_include_directories(${MODULE_NAME} PRIVATE ${PROJECT_SOURCE_DIR}/channels/urbdrc/common)
  target_link_libraries(${MODULE_NAME} PRIVATE urbdrc-common)
endif()

if(WITH_SHADOW_DRIVE)
  target_compile_definitions(${MODULE_NAME} PRIVATE WITH_SHADOW_DRIVE)
  target_link_libraries(${MODULE_NAME} PRIVATE PkgConfig::FUSE3)
endif()

if(WITH_SHADOW_CAMERA)
  target_compile_definitions(${MODULE_NAME} PRIVATE WITH_SHADOW_CAMERA)
  target_link_libraries(${MODULE_NAME} PRIVATE ${SHADOW_CAMERA_LIBS})
endif()

if(WITH_SHADOW_SESMAN_UDP)
  target_compile_definitions(${MODULE_NAME} PRIVATE WITH_SHADOW_SESMAN_UDP)
endif()
if(WITH_SHADOW_SESMAN_LIFE)
  target_compile_definitions(${MODULE_NAME} PRIVATE WITH_SHADOW_SESMAN_LIFE)
endif()
if(WITH_RDTK)
  target_compile_definitions(${MODULE_NAME} PRIVATE WITH_RDTK)
  list(APPEND LIBS rdtk)
endif()

list(APPEND LIBS freerdp-server)
# log10() of the quality floor's PSNR (shadow_encode_floor.c)
include(CheckLibraryExists)
check_library_exists(m log10 "" SHADOW_HAVE_LIB_M)
if(SHADOW_HAVE_LIB_M)
  list(APPEND LIBS m)
endif()
if(WITH_WINPR_TOOLS)
  target_compile_definitions(${MODULE_NAME} PRIVATE WITH_WINPR_TOOLS)
  list(APPEND LIBS winpr-tools)
endif()

target_include_directories(${MODULE_NAME} INTERFACE $<INSTALL_INTERFACE:include/freerdp${FREERDP_VERSION_MAJOR}>)
target_link_libraries(${MODULE_NAME} PRIVATE ${LIBS})

installwithrpath(
  TARGETS
  ${MODULE_NAME}
  COMPONENT
  server
  EXPORT
  FreeRDP-ShadowTargets
  ARCHIVE
  DESTINATION
  ${CMAKE_INSTALL_LIBDIR}
  LIBRARY
  DESTINATION
  ${CMAKE_INSTALL_LIBDIR}
  RUNTIME
  DESTINATION
  ${CMAKE_INSTALL_BINDIR}
)

set_property(TARGET ${MODULE_NAME} PROPERTY FOLDER "Server/shadow")

# subsystem library

set(MODULE_NAME "freerdp-shadow-subsystem")

set(SRCS shadow_subsystem_builtin.c)

option(WITH_SHADOW_SUBSYSTEM "Build actual shadow platform subsystem implementation" ON)
# Each subsystem is a static library; the server picks one when it starts (/subsystem)
set(SHADOW_SUBSYSTEM_LIBS "")
set(SHADOW_SUBSYSTEM_DEFS "")
if(WITH_SHADOW_SUBSYSTEM)
  if(WIN32)
    add_subdirectory(Win)
    list(APPEND SHADOW_SUBSYSTEM_LIBS freerdp-shadow-subsystem-impl)
  elseif(APPLE)
    if(NOT IOS)
      # a virtual camera the clients' cameras feed: a CoreMediaIO Camera Extension, its sink
      # helper and the activation (camera/mac; the packager signs and embeds the extension)
      option(WITH_SHADOW_CAMERA_MAC "macOS: a virtual camera the clients' cameras feed" OFF)
      if(WITH_SHADOW_CAMERA_MAC)
        add_compile_definitions(WITH_SHADOW_CAMERA_MAC)
        add_subdirectory(camera/mac)
      endif()
      add_subdirectory(Mac)
      list(APPEND SHADOW_SUBSYSTEM_LIBS freerdp-shadow-subsystem-impl)
    endif()
  else()
    option(WITH_SHADOW_X11 "Share an X11 display" ON)
    # GNOME, also on Wayland: Mutter's ScreenCast and RemoteDesktop APIs
    option(WITH_SHADOW_MUTTER "Share a GNOME session through Mutter" OFF)
    # KDE Plasma: KWin's screen cast (Wayland) and its libei input (D-Bus), KWin 6.8 and newer
    option(WITH_SHADOW_KWIN "Share a KDE Plasma session through KWin" OFF)
    # wlroots compositors (sway, labwc): ext-image-copy-capture-v1 and the virtual pointer and
    # keyboard, wlroots 0.19 (sway 1.11) and newer
    option(WITH_SHADOW_WLROOTS "Share a wlroots compositor's session (sway)" OFF)
    if(NOT WITH_SHADOW_X11 AND NOT WITH_SHADOW_MUTTER AND NOT WITH_SHADOW_KWIN AND NOT WITH_SHADOW_WLROOTS)
      message(FATAL_ERROR "WITH_SHADOW_SUBSYSTEM needs WITH_SHADOW_X11, WITH_SHADOW_MUTTER, WITH_SHADOW_KWIN or WITH_SHADOW_WLROOTS")
    endif()
    # The sound of the session; the Mutter, KWin and wlroots backends always have it
    option(WITH_SHADOW_PIPEWIRE "Sound and microphone through PipeWire for all Linux subsystems" OFF)
    if(WITH_SHADOW_MUTTER OR WITH_SHADOW_KWIN OR WITH_SHADOW_WLROOTS OR WITH_SHADOW_PIPEWIRE)
      add_subdirectory(PipeWire)
    endif()
    # GNOME and KDE say when their user logged off
    if(WITH_SHADOW_MUTTER OR WITH_SHADOW_KWIN)
      add_subdirectory(SessionEnd)
    endif()
    # what the Wayland clients among them share: the clipboard
    if(WITH_SHADOW_KWIN OR WITH_SHADOW_WLROOTS)
      add_subdirectory(Wayland)
    endif()
    if(WITH_SHADOW_KWIN)
      add_subdirectory(KWin)
      list(APPEND SHADOW_SUBSYSTEM_LIBS freerdp-shadow-subsystem-kwin)
      list(APPEND SHADOW_SUBSYSTEM_DEFS WITH_SHADOW_KWIN)
    endif()
    if(WITH_SHADOW_WLROOTS)
      add_subdirectory(Wlroots)
      list(APPEND SHADOW_SUBSYSTEM_LIBS freerdp-shadow-subsystem-wlroots)
      list(APPEND SHADOW_SUBSYSTEM_DEFS WITH_SHADOW_WLROOTS)
    endif()
    if(WITH_SHADOW_MUTTER)
      add_subdirectory(Mutter)
      list(APPEND SHADOW_SUBSYSTEM_LIBS freerdp-shadow-subsystem-mutter)
      list(APPEND SHADOW_SUBSYSTEM_DEFS WITH_SHADOW_MUTTER)
    endif()
    if(WITH_SHADOW_X11)
      add_subdirectory(X11)
      list(APPEND SHADOW_SUBSYSTEM_LIBS freerdp-shadow-subsystem-impl)
    endif()
  endif()
else()
  add_subdirectory(Sample)
  list(APPEND SHADOW_SUBSYSTEM_LIBS freerdp-shadow-subsystem-impl)
endif()

addtargetwithresourcefile(${MODULE_NAME} FALSE "${FREERDP_VERSION}" SRCS)

if(TARGET freerdp-shadow-subsystem-impl)
  list(APPEND SHADOW_SUBSYSTEM_DEFS WITH_SHADOW_PLATFORM)
endif()
target_compile_definitions(${MODULE_NAME} PRIVATE ${SHADOW_SUBSYSTEM_DEFS})

list(APPEND LIBS ${SHADOW_SUBSYSTEM_LIBS} freerdp-shadow freerdp winpr)

target_include_directories(${MODULE_NAME} INTERFACE $<INSTALL_INTERFACE:include/freerdp${FREERDP_VERSION_MAJOR}>)
target_link_libraries(${MODULE_NAME} PRIVATE ${LIBS})

if(NOT BUILD_SHARED_LIBS AND SHADOW_SUBSYSTEM_LIBS)
  set(SHADOW_INSTALL_LIBS ${SHADOW_SUBSYSTEM_LIBS})
  if(TARGET freerdp-shadow-pipewire)
    list(APPEND SHADOW_INSTALL_LIBS freerdp-shadow-pipewire)
  endif()
  if(TARGET freerdp-shadow-session-end)
    list(APPEND SHADOW_INSTALL_LIBS freerdp-shadow-session-end)
  endif()
  if(TARGET freerdp-shadow-wayland)
    list(APPEND SHADOW_INSTALL_LIBS freerdp-shadow-wayland)
  endif()
  if(TARGET freerdp-shadow-camera-mac)
    list(APPEND SHADOW_INSTALL_LIBS freerdp-shadow-camera-mac freerdp-shadow-camera-frame)
  endif()
  installwithrpath(TARGETS ${SHADOW_INSTALL_LIBS} DESTINATION ${CMAKE_INSTALL_LIBDIR} EXPORT FreeRDP-ShadowTargets)
endif()

installwithrpath(
  TARGETS
  ${MODULE_NAME}
  COMPONENT
  server
  EXPORT
  FreeRDP-ShadowTargets
  ARCHIVE
  DESTINATION
  ${CMAKE_INSTALL_LIBDIR}
  LIBRARY
  DESTINATION
  ${CMAKE_INSTALL_LIBDIR}
  RUNTIME
  DESTINATION
  ${CMAKE_INSTALL_BINDIR}
)

set_property(TARGET ${MODULE_NAME} PROPERTY FOLDER "Server/shadow")

# command-line executable

option(WITH_SERVER_SHADOW_CLI "Build shadow server cli tool" ON)
if(WITH_SERVER_SHADOW_CLI)
  add_subdirectory(cli)
endif()

# Linux: a session manager in front of the shadow server, one per user
option(WITH_SHADOW_SESMAN "Linux: route RDP connections to the desktop (GNOME, KDE Plasma, sway) of the user they name" OFF)
if(WITH_SHADOW_SESMAN)
  if(WIN32 OR APPLE OR NOT (WITH_SHADOW_MUTTER OR WITH_SHADOW_KWIN OR WITH_SHADOW_WLROOTS) OR NOT WITH_SERVER_SHADOW_CLI)
    message(FATAL_ERROR "WITH_SHADOW_SESMAN needs Linux, WITH_SHADOW_MUTTER, WITH_SHADOW_KWIN or WITH_SHADOW_WLROOTS, and WITH_SERVER_SHADOW_CLI")
  endif()
  add_subdirectory(sesman)
endif()

if(BUILD_TESTING)
  add_subdirectory(test)
endif()

set_property(TARGET ${MODULE_NAME} PROPERTY FOLDER "Server/shadow")

# Do not set Requires.Private if not a static build
if(NOT BUILD_SHARED_LIBS)
  set(FREERDP_SHADOW_PC_REQUIRES_PRIVATE "freerdp${FREERDP_API_VERSION}")

  include(PkgConfigAddThreads)
  pkg_config_add_threads(FREERDP_SHADOW_PC_LIBRARY_PRIVATE)
endif()
set(FREERDP_SHADOW_PC_REQUIRES freerdp-server${FREERDP_API_VERSION})

include(pkg-config-install-prefix)
cleaning_configure_file(
  ${CMAKE_CURRENT_SOURCE_DIR}/freerdp-shadow.pc.in
  ${CMAKE_CURRENT_BINARY_DIR}/freerdp-shadow${FREERDP_VERSION_MAJOR}.pc @ONLY
)

install(FILES ${CMAKE_CURRENT_BINARY_DIR}/freerdp-shadow${FREERDP_VERSION_MAJOR}.pc
        DESTINATION ${PKG_CONFIG_PC_INSTALL_DIR}
)

export(PACKAGE freerdp-shadow)

setfreerdpcmakeinstalldir(FREERDP_SERVER_CMAKE_INSTALL_DIR "FreeRDP-Shadow${FREERDP_VERSION_MAJOR}")

configure_package_config_file(
  FreeRDP-ShadowConfig.cmake.in ${CMAKE_CURRENT_BINARY_DIR}/FreeRDP-ShadowConfig.cmake
  INSTALL_DESTINATION ${FREERDP_SERVER_CMAKE_INSTALL_DIR} PATH_VARS FREERDP_INCLUDE_DIR
)

write_basic_package_version_file(
  ${CMAKE_CURRENT_BINARY_DIR}/FreeRDP-ShadowConfigVersion.cmake VERSION ${FREERDP_VERSION}
  COMPATIBILITY SameMajorVersion
)

install(FILES ${CMAKE_CURRENT_BINARY_DIR}/FreeRDP-ShadowConfig.cmake
              ${CMAKE_CURRENT_BINARY_DIR}/FreeRDP-ShadowConfigVersion.cmake
        DESTINATION ${FREERDP_SERVER_CMAKE_INSTALL_DIR}
)

install(EXPORT FreeRDP-ShadowTargets DESTINATION ${FREERDP_SERVER_CMAKE_INSTALL_DIR})
