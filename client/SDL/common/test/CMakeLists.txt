set(MODULE_NAME "TestSDL2")
set(MODULE_PREFIX "TEST_SDL")

set(${MODULE_PREFIX}_DRIVER ${MODULE_NAME}.cpp)

set(${MODULE_PREFIX}_TESTS TestSDLPrefs.cpp TestSDLAadHelper.cpp)
if(WITH_CLIENT_SDL3)
  list(APPEND ${MODULE_PREFIX}_TESTS TestSDLRailWindowStyle.cpp TestSDLWebClipOffers.cpp TestSDLWheel.cpp
       TestSDLOverlayModel.cpp TestSDLStatsJson.cpp TestSDLHiDpi.cpp TestSDLTopBar.cpp TestSDLGrab.cpp TestSDLPanel.cpp
       TestSDLPanelKey.cpp TestSDLCodec.cpp TestSDLUsb.cpp TestSDLLost.cpp
       TestSDLQuicNotice.cpp TestSDLSlowLink.cpp TestSDLSlowLinkCut.cpp TestSDLTouchGestures.cpp TestSDLShellModel.cpp TestSDLViewZoom.cpp TestSDLViewScreen.cpp
       TestSDLDrawnPointer.cpp TestSDLKeyRow.cpp TestSDLPhoneMouse.cpp TestSDLClipFiles.cpp
       TestSDLScreensAnswer.cpp TestSDLEventsOf.cpp
  )
  if(NOT EMSCRIPTEN)
    list(APPEND ${MODULE_PREFIX}_TESTS TestSDLStatsIpc.cpp)
  endif()
endif()

disable_warnings_for_directory(${CMAKE_CURRENT_BINARY_DIR})

create_test_sourcelist(${MODULE_PREFIX}_SRCS ${${MODULE_PREFIX}_DRIVER} ${${MODULE_PREFIX}_TESTS})

include_directories("${CMAKE_CURRENT_SOURCE_DIR}/..")
include_directories("${CMAKE_CURRENT_BINARY_DIR}/..")

add_executable(${MODULE_NAME} ${${MODULE_PREFIX}_SRCS})

set(${MODULE_PREFIX}_LIBS freerdp-client sdl-common-prefs freerdp-cxx-filesystem)

target_link_libraries(${MODULE_NAME} PRIVATE ${${MODULE_PREFIX}_LIBS})
if(WITH_CLIENT_SDL3)
  target_sources(
    ${MODULE_NAME} PRIVATE ../../SDL3/sdl_overlay_model.cpp ../../SDL3/sdl_stats_json.cpp ../../SDL3/sdl_hidpi.cpp
                           ../../SDL3/sdl_topbar_model.cpp ../../SDL3/sdl_topbar_touch.cpp
                           ../../SDL3/sdl_grab_model.cpp ../../SDL3/sdl_panel_model.cpp
                           ../../SDL3/sdl_codec_model.cpp
                           ../../SDL3/sdl_lost_model.cpp ../../SDL3/sdl_usb_model.cpp
                           ../../SDL3/sdl_touch_gestures.cpp ../../SDL3/sdl_view_zoom.cpp
                           ../../SDL3/sdl_view_screen.cpp ../../SDL3/sdl_drawn_pointer.cpp
                           ../../SDL3/sdl_key_row.cpp ../../SDL3/sdl_phone_mouse.cpp
                           ../../SDL3/sdl_shell_model.cpp ../../SDL3/sdl_clip_files.cpp
                           ../../SDL3/sdl_events_of.cpp
  )
  if(NOT EMSCRIPTEN)
    find_package(Threads REQUIRED)
    if(WIN32)
      target_sources(${MODULE_NAME} PRIVATE ../../SDL3/sdl_stats_ipc_win32.cpp ../../SDL3/sdl_stats_ipc_common.cpp)
      target_link_libraries(${MODULE_NAME} PRIVATE advapi32)
    else()
      target_sources(${MODULE_NAME} PRIVATE ../../SDL3/sdl_stats_ipc.cpp ../../SDL3/sdl_stats_ipc_common.cpp)
    endif()
    target_link_libraries(${MODULE_NAME} PRIVATE Threads::Threads)
  endif()
endif()

set_target_properties(${MODULE_NAME} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")

set(TEST_SRC_AREA "${CMAKE_CURRENT_SOURCE_DIR}")
set(TEST_BIN_AREA "${CMAKE_CURRENT_BINARY_DIR}")

if(WIN32)
  string(REPLACE "\\" "\\\\" TEST_SRC_AREA "${TEST_SRC_AREA}")
  string(REPLACE "\\" "\\\\" TEST_BIN_AREA "${TEST_BIN_AREA}")
endif()

add_compile_definitions(TEST_SRC_AREA="${TEST_SRC_AREA}")
add_compile_definitions(TEST_BIN_AREA="${TEST_BIN_AREA}")

foreach(test ${${MODULE_PREFIX}_TESTS})
  get_filename_component(TestName ${test} NAME_WE)
  add_test(NAME ${TestName} COMMAND ${MODULE_NAME} ${TestName})
endforeach()

set_property(TARGET ${MODULE_NAME} PROPERTY FOLDER "FreeRDP/Client/Test")
