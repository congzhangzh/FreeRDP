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
  include(GNUInstallDirs)
endif()

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(FATAL_ERROR "-DWITH_WEB_GATEWAY=ON: Linux only for now")
endif()

find_package(OpenSSL 1.1.1 REQUIRED)

# what has no socket
add_library(web-gateway-parsers STATIC gw_frame.c gw_frame.h gw_request.c gw_request.h)
target_compile_features(web-gateway-parsers PUBLIC c_std_11)
target_compile_definitions(web-gateway-parsers PUBLIC _GNU_SOURCE)
target_link_libraries(web-gateway-parsers PUBLIC OpenSSL::Crypto)

set(GW_PROGRAM freerdp-web-gateway.c gw_link.c gw_link.h)
add_executable(freerdp-web-gateway ${GW_PROGRAM})
target_link_libraries(freerdp-web-gateway PRIVATE web-gateway-parsers)
install(TARGETS freerdp-web-gateway DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT tools)
