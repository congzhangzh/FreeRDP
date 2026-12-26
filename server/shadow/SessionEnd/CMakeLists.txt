# FreeRDP: A Remote Desktop Protocol Implementation
# FreeRDP Shadow Server: did the desktop end because its user logged off? (GNOME, KDE Plasma)
#
# Copyright 2026 Cong Zhang <congzhangzh@gmail.com>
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

find_package(PkgConfig REQUIRED)
pkg_check_modules(SYSTEMD REQUIRED IMPORTED_TARGET libsystemd)

add_library(freerdp-shadow-session-end STATIC session_end.h session_end.c session_end_bus.c sharing_end.h
                                              sharing_end.c)
set_target_properties(freerdp-shadow-session-end PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(freerdp-shadow-session-end PRIVATE PkgConfig::SYSTEMD)
target_include_directories(freerdp-shadow-session-end INTERFACE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>)

if(BUILD_TESTING)
  add_subdirectory(test)
endif()
