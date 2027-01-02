# FreeRDP: A Remote Desktop Protocol Implementation
# FreeRDP SDL Client
#
# Copyright 2022 Armin Novak <anovak@thincast.com>
# Copyright 2024 Armin Novak <anovak@thincast.com>
# Copyright 2024 Thincast Technologies GmbH
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.
set(MODULE_NAME "sdl3-freerdp")

find_package(SDL3 REQUIRED)

find_package(Threads REQUIRED)

add_subdirectory(dialogs)
set(SRCS
    sdl_types.hpp
    sdl_utils.cpp
    sdl_utils.hpp
    sdl_input.cpp
    sdl_input.hpp
    sdl_touch.cpp
    sdl_touch_gestures.cpp
    sdl_touch_gestures.hpp
    sdl_view_screen.cpp
    sdl_view_screen.hpp
    sdl_view_zoom.cpp
    sdl_view_zoom.hpp
    sdl_drawn_pointer.cpp
    sdl_drawn_pointer.hpp
    sdl_pointer_place.hpp
    sdl_key_row.cpp
    sdl_key_row.hpp
    sdl_phone_mouse.cpp
    sdl_phone_mouse.hpp
    sdl_touch.hpp
    sdl_pointer.cpp
    sdl_pointer.hpp
    sdl_disp.cpp
    sdl_disp.hpp
    sdl_display_offsets.hpp
    sdl_monitor.cpp
    sdl_monitor.hpp
    sdl_nested.hpp
    sdl_freerdp.hpp
    sdl_freerdp.cpp
    sdl_channels.hpp
    sdl_channels.cpp
    sdl_window.hpp
    sdl_window.cpp
    sdl_gpu_video.hpp
    sdl_gpu_video.cpp
    sdl_overlay.hpp
    sdl_overlay.cpp
    sdl_overlay_model.hpp
    sdl_overlay_model.cpp
    sdl_fullscreen_ask.hpp
    sdl_lost_model.hpp
    sdl_lost_model.cpp
    sdl_grab_model.hpp
    sdl_grab_model.cpp
    sdl_events_of.hpp
    sdl_events_of.cpp
    sdl_context_sessions.cpp
    sdl_panel_model.hpp
    sdl_panel_model.cpp
    sdl_codec_model.hpp
    sdl_codec_model.cpp
    sdl_panel.hpp
    sdl_panel.cpp
    sdl_slow_link.hpp
    sdl_screens_answer.hpp
    sdl_topbar_model.hpp
    sdl_topbar_model.cpp
    sdl_topbar_touch.cpp
    sdl_topbar.hpp
    sdl_topbar.cpp
    sdl_stats_json.hpp
    sdl_stats_json.cpp
    sdl_hidpi.hpp
    sdl_monitor_refresh.hpp
    sdl_server_layout.hpp
    sdl_stall.hpp
    sdl_hidpi.cpp
    sdl_clip.hpp
    sdl_clip_requests.hpp
    sdl_clip_phone.hpp
    sdl_clip.cpp
    sdl_web_clip_offers.hpp
    sdl_context.hpp
    sdl_context.cpp
    sdl_context_panel.cpp
    sdl_usb_model.hpp
    sdl_usb_model.cpp
    sdl_usb.hpp
    sdl_usb.cpp
    sdl_devices.hpp
    sdl_devices.cpp
    sdl_devices_watch.hpp
    sdl_context_lost.cpp
    sdl_render_service.cpp
    sdl_render_service.hpp
    sdl_rail.hpp
    sdl_rail.cpp
    sdl_rail_platform.hpp
    sdl_rail_platform.cpp
    sdl_rail_window.hpp
    sdl_rail_window.cpp
    sdl_rail_window_style.hpp
    sdl_wayland.hpp
    sdl_wayland.cpp
    sdl_win32.hpp
    sdl_win32.cpp
    sdl_win32_ime.hpp
    sdl_win32_ime.cpp
    sdl_x11.hpp
    sdl_x11.cpp
)

if(IOS)
  # the iPhone and iPad keyboard: UIKit, so Objective-C++. Compiled as C++ by clang in its
  # Objective-C++ mode: enable_language(OBJCXX) in this directory leaves the generator without
  # the language's rules elsewhere ("CMAKE_OBJCXX_COMPILE_OBJECT" missing).
  # the connection list before a session (UIKit too) and its model (plain C++, tested anywhere)
  list(APPEND SRCS sdl_ios.hpp sdl_ios.mm sdl_ios_shell.mm sdl_shell_model.hpp sdl_shell_model.cpp
       sdl_clip_files.hpp sdl_clip_files.cpp sdl_ios_files.mm sdl_ios_camera.mm sdl_ios_float.mm
  )
  # no file clipboard there that SDL or the pasteboard could give us: the app copies files itself
  add_compile_definitions(WITH_SDL_CLIP_FILES)
  set_source_files_properties(
    sdl_ios.mm sdl_ios_shell.mm sdl_ios_files.mm sdl_ios_camera.mm sdl_ios_float.mm PROPERTIES LANGUAGE CXX COMPILE_OPTIONS "-xobjective-c++;-fobjc-arc"
  )
  # the screens before a session in SwiftUI (a library, ios/); they see the client through
  # ios/FRDPBridge.h
  add_subdirectory(ios)
endif()

if(APPLE AND NOT IOS)
  # AppKit, so Objective-C++, as above
  list(APPEND SRCS sdl_clip_mac.hpp sdl_clip_mac.mm sdl_devices_mac.mm)
  set_source_files_properties(
    sdl_clip_mac.mm sdl_devices_mac.mm PROPERTIES LANGUAGE CXX COMPILE_OPTIONS "-xobjective-c++;-fobjc-arc"
  )
else()
  list(APPEND SRCS sdl_devices_watch.cpp)
endif()

# Native X11 helpers for RAIL (_NET_WM_MOVERESIZE, compositor detection); no-op stubs without libX11.
set(SDL_X11_NATIVE OFF)
if(NOT WIN32 AND NOT APPLE)
  find_package(X11 QUIET)
  if(X11_FOUND)
    set(SDL_X11_NATIVE ON)
  endif()
endif()

# Native Wayland helpers for RAIL (xdg_toplevel.move/resize); no-op stubs without wayland-client.
set(SDL_WAYLAND_NATIVE OFF)
if(NOT WIN32 AND NOT APPLE)
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(WAYLAND_CLIENT QUIET wayland-client)
    # Host scanner and canonical protocol, so a cross build does not pick the target ones.
    pkg_get_variable(WAYLAND_SCANNER_BIN wayland-scanner wayland_scanner)
    pkg_get_variable(WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
  endif()
  if(NOT WAYLAND_SCANNER_BIN)
    find_program(WAYLAND_SCANNER_BIN wayland-scanner)
  endif()
  # Prefer wayland-protocols; fall back to the copy bundled with uwac.
  if(WAYLAND_PROTOCOLS_DIR AND EXISTS ${WAYLAND_PROTOCOLS_DIR}/stable/xdg-shell/xdg-shell.xml)
    set(XDG_SHELL_XML ${WAYLAND_PROTOCOLS_DIR}/stable/xdg-shell/xdg-shell.xml)
  else()
    set(XDG_SHELL_XML ${CMAKE_SOURCE_DIR}/uwac/protocols/xdg-shell.xml)
  endif()
  if(WAYLAND_CLIENT_FOUND AND WAYLAND_SCANNER_BIN AND EXISTS ${XDG_SHELL_XML})
    set(SDL_WAYLAND_NATIVE ON)
    set(WAYLAND_SOURCE_NAME_NO_EXT ${CMAKE_CURRENT_BINARY_DIR}/wayland/xdg-shell-client-protocol)

    add_custom_command(
      OUTPUT ${WAYLAND_SOURCE_NAME_NO_EXT}.h COMMAND ${CMAKE_COMMAND} -E make_directory
                                                     ${CMAKE_CURRENT_BINARY_DIR}/wayland
      COMMAND ${WAYLAND_SCANNER_BIN} client-header ${XDG_SHELL_XML} ${WAYLAND_SOURCE_NAME_NO_EXT}.h
      DEPENDS ${XDG_SHELL_XML}
    )
    add_custom_command(
      OUTPUT ${WAYLAND_SOURCE_NAME_NO_EXT}.c COMMAND ${CMAKE_COMMAND} -E make_directory
                                                     ${CMAKE_CURRENT_BINARY_DIR}/wayland
      COMMAND ${WAYLAND_SCANNER_BIN} private-code ${XDG_SHELL_XML} ${WAYLAND_SOURCE_NAME_NO_EXT}.c
      DEPENDS ${XDG_SHELL_XML}
    )

    set(WAYLAND_SRCS ${WAYLAND_SOURCE_NAME_NO_EXT}.c ${WAYLAND_SOURCE_NAME_NO_EXT}.h)

    # Silence warnings from generated files:
    # 1. compile without warnings
    # 2. place files in binary subdirectory not in include path
    # 3. add the subdirectory as SYSTEM include directory, which silences warnings
    set_source_files_properties(${WAYLAND_SRCS} PROPERTIES COMPILE_FLAGS "-w")
    include_directories(SYSTEM ${CMAKE_CURRENT_BINARY_DIR}/wayland)
    list(APPEND SRCS ${WAYLAND_SRCS})
  endif()
endif()

# /sdl-stats-ipc: a named pipe on Windows, a local socket elsewhere; the web client has none
# /control: the same door, two-way, or stdin and stdout
if(WIN32)
  list(APPEND SRCS sdl_stats_ipc.hpp sdl_stats_ipc_win32.cpp sdl_win32_clip.hpp sdl_win32_clip.cpp)
elseif(NOT EMSCRIPTEN)
  list(APPEND SRCS sdl_stats_ipc.hpp sdl_stats_ipc.cpp)
endif()
if(EMSCRIPTEN)
  # the page's switches for sound, microphone and cameras
  list(APPEND SRCS sdl_web_devices.hpp sdl_web_devices.cpp)
endif()
if(NOT EMSCRIPTEN)
  list(APPEND SRCS sdl_stats_ipc_common.cpp sdl_control.hpp sdl_control.cpp sdl_control_model.hpp
       sdl_control_model.cpp
  )
endif()

add_win_console_manifest(SRCS)

list(
  APPEND
  LIBS
  winpr
  freerdp
  freerdp-client
  Threads::Threads
  sdl3_client_res
  sdl3-dialogs
  sdl-common-prefs
)

if(WIN32)
  list(APPEND LIBS advapi32 imm32 cfgmgr32)
endif()

if(NOT WITH_SDL_LINK_SHARED)
  list(APPEND LIBS SDL3::SDL3-static)
else()
  list(APPEND LIBS SDL3::SDL3)
endif()
set_target_properties(SDL3::Headers PROPERTIES SYSTEM TRUE)

include_directories(${CMAKE_CURRENT_BINARY_DIR})

addtargetwithresourcefile(${MODULE_NAME} "${WIN32_GUI_FLAG}" "${PROJECT_VERSION}" SRCS)
if(IOS)
  # whole: the app finds the SwiftUI screens by name only, so nothing would pull them in
  target_link_libraries(${MODULE_NAME} PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,sdl-ios-ui>")
  # the pickers of sdl_ios_files.mm
  target_link_libraries(${MODULE_NAME} PRIVATE "-framework PhotosUI" "-framework UniformTypeIdentifiers")
  # the floating window of sdl_ios_float.mm
  target_link_libraries(${MODULE_NAME} PRIVATE "-framework AVKit" "-framework AVFoundation" "-framework CoreMedia" "-framework CoreVideo")
endif()

if(APPLE AND NOT IOS)
  target_link_libraries(${MODULE_NAME} PRIVATE "-framework AppKit" "-framework AVFoundation" "-framework UniformTypeIdentifiers")
endif()

if(SDL_WAYLAND_NATIVE)
  target_compile_definitions(${MODULE_NAME} PRIVATE WITH_SDL_WAYLAND_NATIVE)
  target_include_directories(${MODULE_NAME} PRIVATE ${WAYLAND_CLIENT_INCLUDE_DIRS})
  list(APPEND LIBS ${WAYLAND_CLIENT_LIBRARIES})
endif()

if(SDL_X11_NATIVE)
  target_compile_definitions(${MODULE_NAME} PRIVATE WITH_SDL_X11_NATIVE)
  target_include_directories(${MODULE_NAME} PRIVATE ${X11_INCLUDE_DIR})
  list(APPEND LIBS ${X11_LIBRARIES})
endif()

target_link_libraries(${MODULE_NAME} PRIVATE ${LIBS})

# /control's test hooks (FREERDP_SDL_CONTROL_TEST_STUCK_STOP) exist only in test builds
if(BUILD_TESTING AND NOT EMSCRIPTEN)
  target_compile_definitions(${MODULE_NAME} PRIVATE SDL_CONTROL_TEST_HOOKS)
endif()

if(EMSCRIPTEN)
  # JavaScript side of the browser clipboard in sdl_clip.cpp, of the page's monitors in
  # sdl_context.cpp and of its device switches in sdl_web_devices.cpp
  foreach(_js sdl_clip_emscripten.js sdl_monitors_emscripten.js sdl_web_devices_emscripten.js)
    target_link_options(${MODULE_NAME} PRIVATE "--js-library=${CMAKE_CURRENT_SOURCE_DIR}/${_js}")
    set_property(TARGET ${MODULE_NAME} APPEND PROPERTY LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/${_js})
  endforeach()
  get_property(_assets GLOBAL PROPERTY FREERDP_EMSCRIPTEN_ASSETS)
  foreach(_asset ${_assets})
    add_custom_command(
      TARGET ${MODULE_NAME} POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_asset}
                                               $<TARGET_FILE_DIR:${MODULE_NAME}>
    )
  endforeach()
  install(FILES ${_assets} DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT client)
endif()

set_property(TARGET ${MODULE_NAME} PROPERTY FOLDER "Client/SDL")
get_target_property(SDL_CLIENT_BINARY_NAME ${MODULE_NAME} OUTPUT_NAME)
if(NOT WITH_CLIENT_SDL_VERSIONED)
  string(REPLACE "${MODULE_NAME}" "${PROJECT_NAME}" SDL_CLIENT_BINARY_NAME "${SDL_CLIENT_BINARY_NAME}")
  set_target_properties(${MODULE_NAME} PROPERTIES OUTPUT_NAME ${SDL_CLIENT_BINARY_NAME})
endif()

string(TIMESTAMP SDL_CLIENT_YEAR "%Y")
set(SDL_CLIENT_UUID "com.freerdp.client.sdl3")
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/sdl_config.hpp.in ${CMAKE_CURRENT_BINARY_DIR}/sdl_config.hpp @ONLY)

# iOS simulator: it runs only signed code, and ad hoc (no identity, no keychain) is enough there. A device
# build is signed by who installs it (Xcode or codesign with their identity), so it is left unsigned here.
# The bundle and its Info.plist: ../CMakeLists.txt.
set(_sdl_ios_simulator OFF)
if(IOS AND (CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator" OR PLATFORM MATCHES "SIMULATOR"))
  set(_sdl_ios_simulator ON)
endif()
if(_sdl_ios_simulator AND NOT CMAKE_GENERATOR STREQUAL "Xcode")
  # a host tool: not under the iOS SDK the toolchain re-roots searches into
  find_program(CODESIGN_EXECUTABLE codesign PATHS /usr/bin NO_CMAKE_FIND_ROOT_PATH REQUIRED)
  add_custom_command(
    TARGET ${MODULE_NAME} POST_BUILD COMMAND ${CODESIGN_EXECUTABLE} --force --sign - $<TARGET_BUNDLE_DIR:${MODULE_NAME}>
    VERBATIM
  )
endif()

installwithrpath(TARGETS ${MODULE_NAME} DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT client)
install_freerdp_desktop("${MODULE_NAME}" "${SDL_CLIENT_UUID}")

if(BUILD_TESTING_INTERNAL OR BUILD_TESTING)
  add_executable(TestSDLDisplayOffsets test/TestSDLDisplayOffsets.cpp)
  target_link_libraries(TestSDLDisplayOffsets PRIVATE freerdp SDL3::Headers)
  set_target_properties(TestSDLDisplayOffsets PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")
  add_test(NAME TestSDLDisplayOffsets COMMAND ${TESTING_OUTPUT_DIRECTORY}/TestSDLDisplayOffsets)
  set_property(TARGET TestSDLDisplayOffsets PROPERTY FOLDER "FreeRDP/Client/Test")

  # when a window is asked for full screen again (no display needed)
  add_executable(TestSDLFullscreenAsk test/TestSDLFullscreenAsk.cpp)
  set_target_properties(TestSDLFullscreenAsk PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")
  add_test(NAME TestSDLFullscreenAsk COMMAND ${TESTING_OUTPUT_DIRECTORY}/TestSDLFullscreenAsk)
  set_property(TARGET TestSDLFullscreenAsk PROPERTY FOLDER "FreeRDP/Client/Test")

  # how the session is drawn once the user has left full screen (no display needed)
  add_executable(TestSDLFullscreenLeft test/TestSDLFullscreenLeft.cpp sdl_hidpi.cpp)
  target_link_libraries(TestSDLFullscreenLeft PRIVATE freerdp SDL3::Headers)
  set_target_properties(TestSDLFullscreenLeft PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")
  add_test(NAME TestSDLFullscreenLeft COMMAND ${TESTING_OUTPUT_DIRECTORY}/TestSDLFullscreenLeft)
  set_property(TARGET TestSDLFullscreenLeft PROPERTY FOLDER "FreeRDP/Client/Test")

  add_executable(TestSDLLocalFit test/TestSDLLocalFit.cpp sdl_hidpi.cpp)
  target_link_libraries(TestSDLLocalFit PRIVATE freerdp SDL3::Headers)
  set_target_properties(TestSDLLocalFit PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")
  add_test(NAME TestSDLLocalFit COMMAND ${TESTING_OUTPUT_DIRECTORY}/TestSDLLocalFit)
  set_property(TARGET TestSDLLocalFit PROPERTY FOLDER "FreeRDP/Client/Test")

  add_executable(TestSDLMonitorRefresh test/TestSDLMonitorRefresh.cpp sdl_hidpi.cpp)
  target_link_libraries(TestSDLMonitorRefresh PRIVATE freerdp SDL3::Headers)
  set_target_properties(TestSDLMonitorRefresh PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")
  add_test(NAME TestSDLMonitorRefresh COMMAND ${TESTING_OUTPUT_DIRECTORY}/TestSDLMonitorRefresh)
  set_property(TARGET TestSDLMonitorRefresh PROPERTY FOLDER "FreeRDP/Client/Test")

  # the connection dialog's notice during the session: never ends it (no display needed)
  add_executable(TestSDLDialogNotice test/TestSDLDialogNotice.cpp)
  target_include_directories(TestSDLDialogNotice PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
  target_link_libraries(TestSDLDialogNotice PRIVATE sdl3-dialogs freerdp-client freerdp winpr)
  set_target_properties(TestSDLDialogNotice PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")
  add_test(NAME TestSDLDialogNotice COMMAND ${TESTING_OUTPUT_DIRECTORY}/TestSDLDialogNotice)
  set_property(TARGET TestSDLDialogNotice PROPERTY FOLDER "FreeRDP/Client/Test")

  # the real SDL, its event queue only: what a display probe leaves in it
  add_executable(TestSDLProbeEvents test/TestSDLProbeEvents.cpp)
  if(NOT WITH_SDL_LINK_SHARED)
    target_link_libraries(TestSDLProbeEvents PRIVATE SDL3::SDL3-static)
  else()
    target_link_libraries(TestSDLProbeEvents PRIVATE SDL3::SDL3)
  endif()
  set_target_properties(TestSDLProbeEvents PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")
  add_test(NAME TestSDLProbeEvents COMMAND ${TESTING_OUTPUT_DIRECTORY}/TestSDLProbeEvents)
  set_property(TARGET TestSDLProbeEvents PROPERTY FOLDER "FreeRDP/Client/Test")

  add_executable(TestSDLPointerPlace test/TestSDLPointerPlace.cpp)
  target_link_libraries(TestSDLPointerPlace PRIVATE SDL3::Headers)
  set_target_properties(TestSDLPointerPlace PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")
  add_test(NAME TestSDLPointerPlace COMMAND ${TESTING_OUTPUT_DIRECTORY}/TestSDLPointerPlace)
  set_property(TARGET TestSDLPointerPlace PROPERTY FOLDER "FreeRDP/Client/Test")

  add_executable(TestSDLRefusedLogin test/TestSDLRefusedLogin.cpp)
  set_target_properties(TestSDLRefusedLogin PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")
  add_test(NAME TestSDLRefusedLogin COMMAND ${TESTING_OUTPUT_DIRECTORY}/TestSDLRefusedLogin)
  set_property(TARGET TestSDLRefusedLogin PROPERTY FOLDER "FreeRDP/Client/Test")

  # a failed login of a lost connection: end, wait for the user or try again
  add_executable(TestSDLLostRefusal test/TestSDLLostRefusal.cpp)
  target_link_libraries(TestSDLLostRefusal PRIVATE SDL3::Headers freerdp-client freerdp winpr)
  set_target_properties(TestSDLLostRefusal PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")
  add_test(NAME TestSDLLostRefusal COMMAND ${TESTING_OUTPUT_DIRECTORY}/TestSDLLostRefusal)
  set_property(TARGET TestSDLLostRefusal PROPERTY FOLDER "FreeRDP/Client/Test")

  # the box that asks about a certificate: its keys and clicks, one result for each question, and
  # the names out of the certificate
  find_package(Threads REQUIRED)
  foreach(NAME TestSDLCertKeys TestSDLCertName TestSDLQuestions)
    add_executable(${NAME} test/${NAME}.cpp)
    target_link_libraries(${NAME} PRIVATE SDL3::Headers Threads::Threads)
    set_target_properties(${NAME} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")
    add_test(NAME ${NAME} COMMAND ${TESTING_OUTPUT_DIRECTORY}/${NAME})
    set_property(TARGET ${NAME} PROPERTY FOLDER "FreeRDP/Client/Test")
  endforeach()

  # a question that could not be shown is not a "no"; no window opens (the dummy video driver)
  add_executable(TestSDLNotAsked test/TestSDLNotAsked.cpp)
  if(NOT WITH_SDL_LINK_SHARED)
    target_link_libraries(TestSDLNotAsked PRIVATE SDL3::SDL3-static)
  else()
    target_link_libraries(TestSDLNotAsked PRIVATE SDL3::SDL3)
  endif()
  set_target_properties(TestSDLNotAsked PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")
  add_test(NAME TestSDLNotAsked COMMAND ${TESTING_OUTPUT_DIRECTORY}/TestSDLNotAsked)
  set_property(TARGET TestSDLNotAsked PROPERTY FOLDER "FreeRDP/Client/Test")

  # the exit code of a session that ended: /gfx-codec-strict's after an ERRINFO_SUCCESS
  add_executable(TestSDLTextFit test/TestSDLTextFit.cpp)
  set_target_properties(TestSDLTextFit PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")
  add_test(NAME TestSDLTextFit COMMAND ${TESTING_OUTPUT_DIRECTORY}/TestSDLTextFit)
  set_property(TARGET TestSDLTextFit PROPERTY FOLDER "FreeRDP/Client/Test")

  add_executable(TestSDLSessionEnd test/TestSDLSessionEnd.cpp)
  target_link_libraries(TestSDLSessionEnd PRIVATE freerdp)
  set_target_properties(TestSDLSessionEnd PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")
  add_test(NAME TestSDLSessionEnd COMMAND ${TESTING_OUTPUT_DIRECTORY}/TestSDLSessionEnd)
  set_property(TARGET TestSDLSessionEnd PROPERTY FOLDER "FreeRDP/Client/Test")

  # /control: the command words, and on Linux and macOS the two-way socket
  if(NOT EMSCRIPTEN)
    set(CONTROL_TEST_SRCS test/TestSDLControl.cpp sdl_control_model.cpp sdl_stats_json.cpp sdl_overlay_model.cpp)
    if(NOT WIN32)
      list(APPEND CONTROL_TEST_SRCS sdl_stats_ipc.cpp sdl_stats_ipc_common.cpp)
    endif()
    add_executable(TestSDLControl ${CONTROL_TEST_SRCS})
    if(NOT WIN32)
      target_compile_definitions(TestSDLControl PRIVATE TEST_SDL_CONTROL_SOCKET)
    endif()
    target_link_libraries(TestSDLControl PRIVATE freerdp-client freerdp winpr Threads::Threads SDL3::Headers)
    set_target_properties(TestSDLControl PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")
    add_test(NAME TestSDLControl COMMAND ${TESTING_OUTPUT_DIRECTORY}/TestSDLControl)
    set_property(TARGET TestSDLControl PROPERTY FOLDER "FreeRDP/Client/Test")
  endif()

  # how long the window thread was blocked, and by what
  add_executable(TestSDLStall test/TestSDLStall.cpp)
  target_link_libraries(TestSDLStall PRIVATE Threads::Threads)
  set_target_properties(TestSDLStall PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")
  add_test(NAME TestSDLStall COMMAND ${TESTING_OUTPUT_DIRECTORY}/TestSDLStall)
  set_property(TARGET TestSDLStall PROPERTY FOLDER "FreeRDP/Client/Test")

  # a late clipboard answer is not the next request's
  add_executable(TestSDLClipRequests test/TestSDLClipRequests.cpp)
  set_target_properties(TestSDLClipRequests PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")
  add_test(NAME TestSDLClipRequests COMMAND ${TESTING_OUTPUT_DIRECTORY}/TestSDLClipRequests)
  set_property(TARGET TestSDLClipRequests PROPERTY FOLDER "FreeRDP/Client/Test")

  # programs that paste one inside of the other
  add_executable(TestSDLNested test/TestSDLNested.cpp)
  set_target_properties(TestSDLNested PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")
  add_test(NAME TestSDLNested COMMAND ${TESTING_OUTPUT_DIRECTORY}/TestSDLNested)
  set_property(TARGET TestSDLNested PROPERTY FOLDER "FreeRDP/Client/Test")

  # a paste whose data came too late (macOS)
  add_executable(TestSDLClipUnpasted test/TestSDLClipUnpasted.cpp)
  set_target_properties(TestSDLClipUnpasted PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")
  add_test(NAME TestSDLClipUnpasted COMMAND ${TESTING_OUTPUT_DIRECTORY}/TestSDLClipUnpasted)
  set_property(TARGET TestSDLClipUnpasted PROPERTY FOLDER "FreeRDP/Client/Test")

  add_executable(TestSDLClipPhone test/TestSDLClipPhone.cpp)
  set_target_properties(TestSDLClipPhone PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")
  add_test(NAME TestSDLClipPhone COMMAND ${TESTING_OUTPUT_DIRECTORY}/TestSDLClipPhone)
  set_property(TARGET TestSDLClipPhone PROPERTY FOLDER "FreeRDP/Client/Test")

  add_executable(TestSDLServerLayout test/TestSDLServerLayout.cpp)
  target_link_libraries(TestSDLServerLayout PRIVATE freerdp)
  set_target_properties(TestSDLServerLayout PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")
  add_test(NAME TestSDLServerLayout COMMAND ${TESTING_OUTPUT_DIRECTORY}/TestSDLServerLayout)
  set_property(TARGET TestSDLServerLayout PROPERTY FOLDER "FreeRDP/Client/Test")

  # the real SDL on Windows: the session's windows have no local input method (a CJK IME)
  if(WIN32)
    add_executable(TestSDLWin32Ime test/TestSDLWin32Ime.cpp sdl_win32_ime.cpp)
    if(NOT WITH_SDL_LINK_SHARED)
      target_link_libraries(TestSDLWin32Ime PRIVATE SDL3::SDL3-static imm32)
    else()
      target_link_libraries(TestSDLWin32Ime PRIVATE SDL3::SDL3 imm32)
    endif()
    set_target_properties(TestSDLWin32Ime PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")
    add_test(NAME TestSDLWin32Ime COMMAND ${TESTING_OUTPUT_DIRECTORY}/TestSDLWin32Ime)
    set_property(TARGET TestSDLWin32Ime PROPERTY FOLDER "FreeRDP/Client/Test")

    # the server's clipboard: a picture is fetched at a paste, by a thread of its own
    add_executable(TestSDLWin32Clip test/TestSDLWin32Clip.cpp sdl_win32_clip.cpp)
    target_link_libraries(TestSDLWin32Clip PRIVATE winpr Threads::Threads)
    set_target_properties(TestSDLWin32Clip PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")
    add_test(NAME TestSDLWin32Clip COMMAND ${TESTING_OUTPUT_DIRECTORY}/TestSDLWin32Clip)
    set_property(TARGET TestSDLWin32Clip PROPERTY FOLDER "FreeRDP/Client/Test")
  endif()
endif()

add_subdirectory(man)
