# FreeRDP: A Remote Desktop Protocol Implementation
# SDL client on iPhone and iPad: the screens before a session, in SwiftUI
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

# A library of its own: the compile options and definitions FreeRDP sets for every language
# (-fdebug-prefix-map, -DNAME=value) are C ones, which swiftc refuses.
set_property(DIRECTORY PROPERTY COMPILE_OPTIONS "")
set_property(DIRECTORY PROPERTY COMPILE_DEFINITIONS "")
enable_language(Swift)

set(_bridge ${CMAKE_CURRENT_SOURCE_DIR}/FRDPBridge.h)
add_library(sdl-ios-ui STATIC FRDPBridge.h FRDPShellUI.swift)
set_target_properties(sdl-ios-ui PROPERTIES Swift_LANGUAGE_VERSION 5)
if(CMAKE_GENERATOR STREQUAL "Xcode")
  set_target_properties(sdl-ios-ui PROPERTIES XCODE_ATTRIBUTE_SWIFT_OBJC_BRIDGING_HEADER ${_bridge})
else()
  target_compile_options(sdl-ios-ui PRIVATE "SHELL:-import-objc-header ${_bridge}")
endif()

# The app links with clang, not swiftc: it needs the folders of the Swift libraries the objects
# name (the SDK's for the system ones, the toolchain's for the compatibility ones).
if(CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator" OR PLATFORM MATCHES "SIMULATOR")
  set(_platform iphonesimulator)
else()
  set(_platform iphoneos)
endif()
execute_process(
  COMMAND xcrun --sdk ${_platform} --show-sdk-path OUTPUT_VARIABLE _sdk OUTPUT_STRIP_TRAILING_WHITESPACE
  COMMAND_ERROR_IS_FATAL ANY
)
get_filename_component(_swift_bin "${CMAKE_Swift_COMPILER}" DIRECTORY)
target_link_directories(sdl-ios-ui INTERFACE "${_sdk}/usr/lib/swift" "${_swift_bin}/../lib/swift/${_platform}")
