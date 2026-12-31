set(MODULE_NAME "TestClient")
set(MODULE_PREFIX "TEST_CLIENT")

set(${MODULE_PREFIX}_DRIVER ${MODULE_NAME}.c)

disable_warnings_for_directory(${CMAKE_CURRENT_BINARY_DIR})

set(${MODULE_PREFIX}_TESTS
    TestClientRdpFile.c
    TestClientChannels.c
    TestClientCmdLine.c
    TestClientCmdLineStatus.c
    TestClientAutoReconnect.c
    TestClientWindowInfoService.c
    TestClientStats.c
    TestClientCodec.c
    TestClientLoginRefused.c
    TestClientLost.c
    TestClientLostClosed.c
    TestClientLostAddress.c
    TestClientMonitorScale.c
    TestClientCliprdrDownload.c
)
if(BUILD_TESTING_INTERNAL)
  list(APPEND ${MODULE_PREFIX}_TESTS TestClientTouch.c TestClientPointerPlace.c)
endif()

set(FUZZERS TestFuzzClientRdpFile.c)

create_test_sourcelist(${MODULE_PREFIX}_SRCS ${${MODULE_PREFIX}_DRIVER} ${${MODULE_PREFIX}_TESTS})

# the download is not exported: the test has its own copy
add_executable(${MODULE_NAME} ${${MODULE_PREFIX}_SRCS} ../client_cliprdr_download.c)
target_compile_definitions(${MODULE_NAME} PRIVATE TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

set(${MODULE_PREFIX}_LIBS ${${MODULE_PREFIX}_LIBS} freerdp-client)

target_link_libraries(${MODULE_NAME} PRIVATE ${${MODULE_PREFIX}_LIBS})

include(AddFuzzerTest)
add_fuzzer_test("${FUZZERS}" "freerdp-client freerdp winpr")

set_target_properties(${MODULE_NAME} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")

foreach(test ${${MODULE_PREFIX}_TESTS})
  get_filename_component(TestName ${test} NAME_WE)
  add_test(NAME ${TestName} COMMAND ${MODULE_NAME} ${TestName})
endforeach()

set_property(TARGET ${MODULE_NAME} PROPERTY FOLDER "FreeRDP/Client/Test")

# the parse path never asks whether a decoder exists (no-decoder-probe.cmake says why)
set(CLIENT_PARSE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/../cmdline.c" "${CMAKE_CURRENT_SOURCE_DIR}/../file.c"
                         "${CMAKE_CURRENT_SOURCE_DIR}/../gfx_default_order.c"
)
add_test(NAME TestClientParseNoDecoderProbe
         COMMAND ${CMAKE_COMMAND} "-DSOURCES=${CLIENT_PARSE_SOURCES}" -P
                 "${CMAKE_CURRENT_SOURCE_DIR}/no-decoder-probe.cmake"
)
