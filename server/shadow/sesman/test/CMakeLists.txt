set(MODULE_NAME "TestSesman")
set(MODULE_PREFIX "TEST_SESMAN")

disable_warnings_for_directory(${CMAKE_CURRENT_BINARY_DIR})

set(${MODULE_PREFIX}_DRIVER ${MODULE_NAME}.c)

set(${MODULE_PREFIX}_TESTS TestSesmanEnv.c TestSesmanPeer.c TestSesmanUsb.c TestSesmanUdp.c TestSesmanTcp.c TestSesmanBind.c TestSesmanPrestart.c TestSesmanStart.c TestSesmanBrake.c TestSesmanWatch.c TestSesmanProcess.c TestSesmanRelay.c TestSesmanLlvmpipe.c TestSesmanLife.c TestSesmanDoor.c TestSesmanDoorRules.c TestSesmanDoorCert.c TestSesmanHold.c TestSesmanFirstPacket.c)
if(WITH_QUIC)
  list(APPEND ${MODULE_PREFIX}_TESTS TestSesmanQuic.c TestSesmanKey.c TestSesmanTicket.c)
endif()

create_test_sourcelist(${MODULE_PREFIX}_SRCS ${${MODULE_PREFIX}_DRIVER} ${${MODULE_PREFIX}_TESTS})

add_executable(${MODULE_NAME} ${${MODULE_PREFIX}_SRCS} ../sesman_env.c ../sesman_peer.c ../sesman_usb.c ../../shadow_usb_helper.c ../sesman_udp.c ../sesman_door.c ../sesman_door_rules.c ../sesman_door_cert.c ../sesman_tcp.c ../sesman_bind.c
                              ../../shadow_bind.c ../sesman_prestart.c ../sesman_start.c ../sesman_brake.c ../sesman_process.c ../sesman_relay.c ../sesman_fd.c ../sesman_life.c)
find_package(Threads REQUIRED)
target_link_libraries(${MODULE_NAME} PRIVATE Threads::Threads)
if(WITH_QUIC)
  target_sources(${MODULE_NAME} PRIVATE ../sesman_quic.c ../sesman_key.c ../sesman_ticket.c ../../../../libfreerdp/core/quic_cid.c)
  target_link_libraries(${MODULE_NAME} PRIVATE PkgConfig::ngtcp2_crypto_ossl PkgConfig::ngtcp2 ${OPENSSL_LIBRARIES} winpr)
endif()

set_target_properties(${MODULE_NAME} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")

foreach(test ${${MODULE_PREFIX}_TESTS})
  get_filename_component(TestName ${test} NAME_WE)
  add_test(NAME ${TestName} COMMAND ${MODULE_NAME} ${TestName})
endforeach()

set_property(TARGET ${MODULE_NAME} PROPERTY FOLDER "Server/shadow/sesman/Test")
