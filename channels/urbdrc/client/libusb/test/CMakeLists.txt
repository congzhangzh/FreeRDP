set(MODULE_NAME "TestUrbdrcLibusb")
set(MODULE_PREFIX "TEST_URBDRC_LIBUSB")

disable_warnings_for_directory(${CMAKE_CURRENT_BINARY_DIR})

set(${MODULE_PREFIX}_DRIVER ${MODULE_NAME}.c)

set(${MODULE_PREFIX}_TESTS TestUsbChoice.c TestUsbList.c)

create_test_sourcelist(${MODULE_PREFIX}_SRCS ${${MODULE_PREFIX}_DRIVER} ${${MODULE_PREFIX}_TESTS})

add_executable(${MODULE_NAME} ${${MODULE_PREFIX}_SRCS} ../libusb_choice.c)
target_include_directories(${MODULE_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/.. ${CMAKE_CURRENT_SOURCE_DIR}/../..)

target_link_libraries(${MODULE_NAME} PRIVATE ${LIBUSB_1_LIBRARIES} winpr freerdp)
if(WIN32)
  target_link_libraries(${MODULE_NAME} PRIVATE cfgmgr32 iphlpapi)
elseif(APPLE)
  target_link_libraries(${MODULE_NAME} PRIVATE "-framework IOKit" "-framework CoreFoundation")
endif()

set_target_properties(${MODULE_NAME} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")

foreach(test ${${MODULE_PREFIX}_TESTS})
  get_filename_component(TestName ${test} NAME_WE)
  add_test(NAME ${TestName} COMMAND ${MODULE_NAME} ${TestName})
endforeach()

set_property(TARGET ${MODULE_NAME} PROPERTY FOLDER "Channels/URBDRC/Test")
