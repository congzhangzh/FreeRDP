# FreeRDP: A Remote Desktop Protocol Implementation
# freerdp-shadow-sesman: route each RDP connection to the GNOME session of the
# user it names (see README.md)
#
# Copyright 2026 Cong Zhang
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

set(MODULE_NAME "freerdp-shadow-sesman")

add_executable(
  ${MODULE_NAME} sesman.c sesman_env.c sesman_env.h sesman_peer.c sesman_peer.h sesman_usb.c sesman_usb.h
                 ../shadow_usb_helper.c ../shadow_usb_helper.h sesman_tcp.c sesman_tcp.h sesman_bind.c sesman_bind.h
                 ../shadow_bind.c ../shadow_bind.h sesman_prestart.c sesman_prestart.h sesman_brake.c
                 sesman_brake.h sesman_start.c
                 sesman_start.h sesman_process.c sesman_process.h sesman_relay.c sesman_relay.h
                 sesman_llvmpipe.h sesman_fd.c sesman_fd.h sesman_life.c sesman_life.h
)
# --udp: FreeRDP's UDP listener in the session manager, relaying each tunnel to the user's
# shadow server (WITH_SHADOW_SESMAN_UDP, set in ../CMakeLists.txt: a static build only)
if(WITH_SHADOW_SESMAN_UDP)
  target_sources(${MODULE_NAME} PRIVATE sesman_udp.c sesman_udp.h sesman_door.c sesman_door.h sesman_door_rules.c
                                         sesman_door_rules.h sesman_door_cert.c sesman_door_cert.h)
  target_compile_definitions(${MODULE_NAME} PRIVATE WITH_SHADOW_SESMAN_UDP)
  target_link_libraries(${MODULE_NAME} PRIVATE freerdp winpr)
endif()
# --quic: the port answers before a user's shadow server holds it (sesman_quic.h), with the
# ngtcp2 that libfreerdp's QUIC uses (WITH_QUIC, found in libfreerdp/CMakeLists.txt)
if(WITH_QUIC)
  target_sources(${MODULE_NAME} PRIVATE sesman_quic.c sesman_quic.h sesman_key.c sesman_key.h sesman_ticket.c sesman_ticket.h)
  target_compile_definitions(${MODULE_NAME} PRIVATE WITH_SESMAN_QUIC)
  target_link_libraries(${MODULE_NAME} PRIVATE PkgConfig::ngtcp2_crypto_ossl PkgConfig::ngtcp2 ${OPENSSL_LIBRARIES})
endif()
# the shadow server it starts for each user, where it is installed
target_compile_definitions(
  ${MODULE_NAME} PRIVATE SESMAN_SHADOW="${CMAKE_INSTALL_FULL_BINDIR}/$<TARGET_FILE_NAME:freerdp-shadow-cli>"
)

install(TARGETS ${MODULE_NAME} DESTINATION ${CMAKE_INSTALL_SBINDIR} COMPONENT server)
configure_file(freerdp-shadow-sesman.service.in ${CMAKE_CURRENT_BINARY_DIR}/freerdp-shadow-sesman.service @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/freerdp-shadow-sesman.service DESTINATION lib/systemd/system COMPONENT server)

if(BUILD_TESTING)
  add_subdirectory(test)
endif()
