set(MODULE_NAME "TestShadowSessionEnds")
set(MODULE_PREFIX "TEST_SHADOW_SESSION_ENDS")

disable_warnings_for_directory(${CMAKE_CURRENT_BINARY_DIR})

set(${MODULE_PREFIX}_DRIVER ${MODULE_NAME}.c)
set(${MODULE_PREFIX}_TESTS TestShadowSessionEnd.c TestShadowSessionEndBus.c TestShadowSharingEnd.c)

create_test_sourcelist(${MODULE_PREFIX}_SRCS ${${MODULE_PREFIX}_DRIVER} ${${MODULE_PREFIX}_TESTS})

add_executable(${MODULE_NAME} ${${MODULE_PREFIX}_SRCS})
target_link_libraries(${MODULE_NAME} PRIVATE freerdp-shadow-session-end PkgConfig::SYSTEMD freerdp winpr)
set_target_properties(${MODULE_NAME} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")

foreach(test ${${MODULE_PREFIX}_TESTS})
  get_filename_component(TestName ${test} NAME_WE)
  add_test(NAME ${TestName} COMMAND ${MODULE_NAME} ${TestName})
endforeach()
set_tests_properties(TestShadowSessionEndBus TestShadowSharingEnd PROPERTIES TIMEOUT 60)

set_property(TARGET ${MODULE_NAME} PROPERTY FOLDER "Server/shadow/Test")
