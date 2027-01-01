# FreeRDP: A Remote Desktop Protocol Implementation
# freerdp-web-gateway: the desktop server for a page without a direct way, over a WebSocket
#
# Copyright 2026 Cong Zhang <congzhangzh@gmail.com>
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

# A guest here: it needs nothing of FreeRDP, only OpenSSL's SHA-1, and builds alone as well
# (cmake -S web-gateway).
cmake_minimum_required(VERSION 3.13)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(freerdp-web-gateway LANGUAGES C)
  include(CTest)
  include(GNUInstallDirs)
  option(BUILD_FUZZERS "Build the fuzzers of the two parsers (clang)" OFF)
endif()

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(FATAL_ERROR "-DWITH_WEB_GATEWAY=ON: Linux only for now")
endif()

find_package(OpenSSL 1.1.1 REQUIRED)

# what has no socket, for the tests and the fuzzers
add_library(web-gateway-parsers STATIC gw_frame.c gw_frame.h gw_request.c gw_request.h)
target_compile_features(web-gateway-parsers PUBLIC c_std_11)
target_compile_definitions(web-gateway-parsers PUBLIC _GNU_SOURCE)
target_link_libraries(web-gateway-parsers PUBLIC OpenSSL::Crypto)

set(GW_PROGRAM freerdp-web-gateway.c gw_link.c gw_link.h)
add_executable(freerdp-web-gateway ${GW_PROGRAM})
target_link_libraries(freerdp-web-gateway PRIVATE web-gateway-parsers)
install(TARGETS freerdp-web-gateway DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT tools)

if(BUILD_TESTING)
  add_executable(TestGwRequest test/TestGwRequest.c)
  target_link_libraries(TestGwRequest PRIVATE web-gateway-parsers)
  add_test(NAME TestGwRequest COMMAND TestGwRequest)
  set_tests_properties(TestGwRequest PROPERTIES TIMEOUT 60)
  add_executable(TestGwFrame test/TestGwFrame.c)
  target_link_libraries(TestGwFrame PRIVATE web-gateway-parsers)
  add_test(NAME TestGwFrame COMMAND TestGwFrame)
  set_tests_properties(TestGwFrame PROPERTIES TIMEOUT 60)

  add_executable(TestGwLink test/TestGwLink.c gw_link.c gw_link.h)
  target_link_libraries(TestGwLink PRIVATE web-gateway-parsers)
  add_test(NAME TestGwLink COMMAND TestGwLink)
  set_tests_properties(TestGwLink PROPERTIES TIMEOUT 60)

  # the same program with short times and few places: a test needn't wait a minute
  add_executable(web-gateway-hasty ${GW_PROGRAM})
  target_compile_definitions(
    web-gateway-hasty
    PRIVATE GW_SILENT_TIME=2500
            GW_SILENT_KEEP=1500
            GW_SILENT_PLACES=16
            GW_REQUEST_TIME=1000
            GW_CONNECT_TIME=1000
            GW_STALL_TIME=1500
            GW_END_TIME=1500
  )
  target_link_libraries(web-gateway-hasty PRIVATE web-gateway-parsers)
  find_package(Threads REQUIRED)
  add_executable(TestGwRun test/TestGwRun.c)
  target_link_libraries(TestGwRun PRIVATE web-gateway-parsers Threads::Threads)
  add_test(NAME TestGwRun COMMAND TestGwRun $<TARGET_FILE:freerdp-web-gateway> $<TARGET_FILE:web-gateway-hasty>)
  set_tests_properties(TestGwRun PROPERTIES TIMEOUT 300)
endif()

if(BUILD_FUZZERS)
  # the sanitizers come with the build's own flags, for the parsers too
  foreach(fuzzer TestFuzzGwRequest TestFuzzGwFrame)
    add_executable(${fuzzer} test/${fuzzer}.c)
    target_link_libraries(${fuzzer} PRIVATE web-gateway-parsers)
    if(TARGET fuzzer_config)
      target_link_libraries(${fuzzer} PRIVATE fuzzer_config)
      add_dependencies(fuzzers ${fuzzer})
    else()
      target_link_options(${fuzzer} PRIVATE -fsanitize=fuzzer)
    endif()
  endforeach()
endif()
