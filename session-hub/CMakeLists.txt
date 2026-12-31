# FreeRDP: A Remote Desktop Protocol Implementation
# freerdp-session-hub: reach a computer by its name through a hub, over a sealed line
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

# A guest here: it needs nothing of FreeRDP, only ngtcp2 and OpenSSL, and builds alone as well
# (cmake -S session-hub).
cmake_minimum_required(VERSION 3.13)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(freerdp-session-hub LANGUAGES C)
  include(CTest)
  include(GNUInstallDirs)
endif()

if(NOT CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin|Windows)$")
  message(FATAL_ERROR "-DWITH_SESSION_HUB=ON: Linux, macOS and Windows only for now")
endif()

find_package(OpenSSL 3.5 REQUIRED)
find_package(PkgConfig REQUIRED)
# ..._get_expiry2 and its family: 1.23
pkg_check_modules(HUB_NGTCP2 REQUIRED IMPORTED_TARGET libngtcp2_crypto_ossl libngtcp2>=1.23)

if(WIN32)
  set(HUB_OS hub_os_win.c)
else()
  set(HUB_OS hub_os_posix.c)
endif()

add_library(
  session-hub-line STATIC
  hub_direct.c
  hub_direct.h
  hub_file.c
  hub_file.h
  hub_known.c
  hub_known.h
  hub_limit.c
  hub_limit.h
  hub_line.c
  hub_line.h
  hub_offer.c
  hub_offer.h
  hub_os.h
  ${HUB_OS}
  hub_pipe.c
  hub_pipe.h
  hub_places.c
  hub_places.h
  hub_queue.c
  hub_queue.h
  hub_register.c
  hub_register.h
  hub_seal.c
  hub_seal.h
  hub_stream.c
  hub_stream.h
  hub_web.c
  hub_web.h
  # a browser's HTTP/3 and its certificates, the same files the desktop server has (web/: what they
  # need of WinPR)
  ${CMAKE_CURRENT_SOURCE_DIR}/../libfreerdp/core/h3wt.c
  ${CMAKE_CURRENT_SOURCE_DIR}/../libfreerdp/core/wtcerts.c
)
target_include_directories(
  session-hub-line BEFORE PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/web ${CMAKE_CURRENT_SOURCE_DIR}/../libfreerdp/core
)
target_compile_features(session-hub-line PUBLIC c_std_11)
target_link_libraries(session-hub-line PUBLIC PkgConfig::HUB_NGTCP2 OpenSSL::SSL OpenSSL::Crypto)
if(WIN32)
  target_compile_definitions(session-hub-line PUBLIC _WIN32_WINNT=0x0A00)
  target_link_libraries(session-hub-line PUBLIC ws2_32 iphlpapi winmm crypt32 bcrypt)
  # ngtcp2's headers import from a DLL unless NGTCP2_STATICLIB says the library is static
  foreach(dir ${HUB_NGTCP2_LIBRARY_DIRS})
    if(EXISTS "${dir}/libngtcp2.a" AND NOT EXISTS "${dir}/libngtcp2.dll.a")
      target_compile_definitions(session-hub-line PUBLIC NGTCP2_STATICLIB)
    endif()
  endforeach()
endif()

add_executable(freerdp-session-hub freerdp-session-hub.c)
if(WIN32)
  # the names of folders are UTF-8, and no terminal opens when the app starts it
  file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/hub.manifest.rc "1 24 \"${CMAKE_CURRENT_SOURCE_DIR}/hub.manifest\"\n")
  enable_language(RC)
  target_sources(freerdp-session-hub PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/hub.manifest.rc)
endif()
target_link_libraries(freerdp-session-hub PRIVATE session-hub-line)
install(TARGETS freerdp-session-hub DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT tools)

if(BUILD_TESTING)
  add_executable(TestHubAsked test/TestHubAsked.c)
  target_link_libraries(TestHubAsked PRIVATE session-hub-line)
  add_test(NAME TestHubAsked COMMAND TestHubAsked)
  set_tests_properties(TestHubAsked PROPERTIES TIMEOUT 60)
  add_executable(TestHubKnown test/TestHubKnown.c)
  target_link_libraries(TestHubKnown PRIVATE session-hub-line)
  add_test(NAME TestHubKnown COMMAND TestHubKnown)
  set_tests_properties(TestHubKnown PROPERTIES TIMEOUT 60)
  add_executable(TestHubLimit test/TestHubLimit.c)
  target_link_libraries(TestHubLimit PRIVATE session-hub-line)
  add_test(NAME TestHubLimit COMMAND TestHubLimit)
  set_tests_properties(TestHubLimit PROPERTIES TIMEOUT 60)
  add_executable(TestHubLine test/TestHubLine.c)
  target_link_libraries(TestHubLine PRIVATE session-hub-line)
  add_test(NAME TestHubLine COMMAND TestHubLine)
  set_tests_properties(TestHubLine PROPERTIES TIMEOUT 60)
  add_executable(TestHubOs test/TestHubOs.c)
  target_link_libraries(TestHubOs PRIVATE session-hub-line)
  add_test(NAME TestHubOs COMMAND TestHubOs)
  set_tests_properties(TestHubOs PROPERTIES TIMEOUT 60)
  add_executable(TestHubRegister test/TestHubRegister.c)
  target_link_libraries(TestHubRegister PRIVATE session-hub-line)
  add_test(NAME TestHubRegister COMMAND TestHubRegister)
  set_tests_properties(TestHubRegister PROPERTIES TIMEOUT 60)
  add_executable(TestHubWeb test/TestHubWeb.c)
  target_link_libraries(TestHubWeb PRIVATE session-hub-line)
  add_test(NAME TestHubWeb COMMAND TestHubWeb)
  set_tests_properties(TestHubWeb PROPERTIES TIMEOUT 60)
  add_executable(TestHubPlaces test/TestHubPlaces.c)
  target_link_libraries(TestHubPlaces PRIVATE session-hub-line)
  add_test(NAME TestHubPlaces COMMAND TestHubPlaces)
  set_tests_properties(TestHubPlaces PROPERTIES TIMEOUT 60)
  add_executable(TestHubDirect test/TestHubDirect.c)
  target_link_libraries(TestHubDirect PRIVATE session-hub-line)
  add_test(NAME TestHubDirect COMMAND TestHubDirect)
  set_tests_properties(TestHubDirect PROPERTIES TIMEOUT 60)
  add_executable(TestHubStream test/TestHubStream.c)
  target_link_libraries(TestHubStream PRIVATE session-hub-line)
  add_test(NAME TestHubStream COMMAND TestHubStream)
  set_tests_properties(TestHubStream PROPERTIES TIMEOUT 60)
endif()
