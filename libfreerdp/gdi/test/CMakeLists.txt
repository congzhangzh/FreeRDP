set(MODULE_NAME "TestGdi")
set(MODULE_PREFIX "TEST_GDI")

disable_warnings_for_directory(${CMAKE_CURRENT_BINARY_DIR})

set(${MODULE_PREFIX}_DRIVER ${MODULE_NAME}.c)

set(${MODULE_PREFIX}_TESTS
    TestGdiRop3.c
    #	TestGdiLine.c # TODO: This test is broken
    TestGdiRegion.c
    TestGdiRect.c
    TestGdiBitBlt.c
    TestGdiCreate.c
    TestGdiEllipse.c
    TestGdiClip.c
    TestGdiGfx.c
    TestGdiGfxPipeline.c
    TestGdiGfxDecodeResult.c
    TestGdiGfxStrict.c
)

create_test_sourcelist(${MODULE_PREFIX}_SRCS ${${MODULE_PREFIX}_DRIVER} ${${MODULE_PREFIX}_TESTS})

include_directories(..)

add_library(helpers STATIC helpers.c)
target_link_libraries(helpers PRIVATE freerdp)

# TestGdiGfxStrict calls gfx_strict.c's decisions, which libfreerdp keeps to itself: its own copy
add_executable(${MODULE_NAME} ${${MODULE_PREFIX}_SRCS} ../gfx_strict.c)

target_link_libraries(${MODULE_NAME} PRIVATE freerdp helpers)

set_target_properties(${MODULE_NAME} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")

foreach(test ${${MODULE_PREFIX}_TESTS})
  get_filename_component(TestName ${test} NAME_WE)
  add_test(NAME ${TestName} COMMAND ${MODULE_NAME} ${TestName})
endforeach()

set_property(TARGET ${MODULE_NAME} PROPERTY FOLDER "FreeRDP/Test")
