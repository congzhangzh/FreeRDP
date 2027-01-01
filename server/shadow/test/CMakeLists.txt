set(MODULE_NAME "TestShadow")
set(MODULE_PREFIX "TEST_SHADOW")

disable_warnings_for_directory(${CMAKE_CURRENT_BINARY_DIR})

set(${MODULE_PREFIX}_DRIVER ${MODULE_NAME}.c)

set(${MODULE_PREFIX}_TESTS
    TestShadowCaptureCompare.c
    TestShadowClipHub.c
    TestShadowClipName.c
    TestShadowClipRange.c
    TestShadowCodecOptions.c
    TestShadowGfxCodecOrder.c
    TestShadowGfxChoice.c
    TestShadowConfigLayers.c
    TestShadowConfigEnv.c
    TestShadowGfxBytes.c
    TestShadowGfxStats.c
    TestShadowFrameRate.c
    TestShadowFreeMemory.c
    TestShadowLineRate.c
    TestShadowLinkRate.c
    TestShadowGfxStatsPeriod.c
    TestShadowGfxDefault.c
    TestShadowStatsIpc.c
    TestShadowPipeline.c
    TestShadowMonitors.c
    TestShadowMultitransportDefault.c
    TestShadowLayout.c
    TestShadowLockOwner.c
    TestShadowMonitorList.c
    TestShadowCapsOrder.c
    TestShadowMissedRounds.c
    TestShadowEncoderInfo.c
    TestShadowBindAddress.c
    TestShadowUdpHolder.c
    TestShadowAbilities.c
    TestShadowScreens.c
    TestShadowPacing.c
    TestShadowHeld.c
    TestShadowLarge.c
    TestShadowAutodetect.c
    TestShadowUsbDescriptor.c
    TestShadowUsbHold.c
    TestShadowCertFiles.c
    TestShadowCertPair.c
    TestShadowX11Wheel.c
    TestShadowQuality.c
    TestShadowLogin.c
    TestShadowLoginOrder.c
    TestShadowPam.c
    TestShadowEndReason.c
    TestShadowEndPending.c
    TestShadowControlLevel.c
    TestShadowView.c
    TestShadowCodecSwitch.c
)

# HEVC (WITH_GFX_AZURE only): the caps confirm keeps HEVC to clients that offered it
set(TEST_SHADOW_HEVC_SRCS "")
if(WITH_GFX_AZURE)
  list(APPEND ${MODULE_PREFIX}_TESTS TestShadowGfxHevcCaps.c)
  set(TEST_SHADOW_HEVC_SRCS ../shadow_gfx_caps.c)
  # a session's encoder; its stand-ins for the server's functions clash with a static library
  if(BUILD_SHARED_LIBS)
    list(APPEND ${MODULE_PREFIX}_TESTS TestShadowEncoderFree.c TestShadowEncoderPark.c)
    list(APPEND TEST_SHADOW_HEVC_SRCS ../shadow_encoder.c)
  endif()
endif()
# a client's encoder before there is a desktop, in every build (the stand-ins as above)
if(BUILD_SHARED_LIBS)
  list(APPEND ${MODULE_PREFIX}_TESTS TestShadowEncoderNoScreen.c)
  if(NOT WITH_GFX_AZURE)
    list(APPEND TEST_SHADOW_HEVC_SRCS ../shadow_encoder.c)
  endif()
endif()
# AV1 and AV2: the confirm's 10-bit bit, never an echo of the client's
if(WITH_GFX_AV1 OR WITH_GFX_AV2)
  list(APPEND ${MODULE_PREFIX}_TESTS TestShadowGfxAV1Caps.c)
  list(APPEND TEST_SHADOW_HEVC_SRCS ../shadow_gfx_av1_caps.c)
endif()

# the microphone's formats: Opus ahead of the subsystem's PCM (needs the audin server channel)
set(TEST_SHADOW_AUDIN_SRCS "")
if(CHANNEL_AUDIN_SERVER)
  list(APPEND ${MODULE_PREFIX}_TESTS TestShadowAudinOffer.c)
  set(TEST_SHADOW_AUDIN_SRCS ../shadow_audin.c)
endif()

# the shared clipboard leaves one alone that a subsystem opened (needs the cliprdr server channel;
# a static library brings the file itself)
set(TEST_SHADOW_CLIPRDR_SRCS "")
if(CHANNEL_CLIPRDR_SERVER)
  list(APPEND ${MODULE_PREFIX}_TESTS TestShadowClipboardOwner.c)
  if(BUILD_SHARED_LIBS)
    set(TEST_SHADOW_CLIPRDR_SRCS ../shadow_cliprdr.c)
  endif()
endif()

# shared drives (WITH_SHADOW_DRIVE only): the folder names, which mounts are this server's, and
# a drive through a real FUSE mount against a fake client (skipped without /dev/fuse;
# SHADOW_DRIVE_TEST_TIMEOUT=1 adds the 60 s no-answer case)
set(TEST_SHADOW_DRIVE_SRCS "")
if(WITH_SHADOW_DRIVE)
  list(APPEND ${MODULE_PREFIX}_TESTS TestShadowDriveNames.c TestShadowDriveFuse.c)
  set(TEST_SHADOW_DRIVE_SRCS ../drive/shadow_drive_names.c ../drive/shadow_drive_fuse.c)
endif()

# the server's end over QUIC, through a relay that loses datagrams; a held key on a line that hangs
if(WITH_QUIC)
  list(APPEND ${MODULE_PREFIX}_TESTS TestShadowEndLinger.c TestShadowHeldLine.c)
endif()

# QUIC through the session manager, over its restarts (sesman/sesman_udp.h; a static build)
if(WITH_SHADOW_SESMAN_UDP AND WITH_QUIC)
  list(APPEND ${MODULE_PREFIX}_TESTS TestShadowSesmanQuic.c)
endif()

# a server that waits for a login without a desktop (shadow_door.h), and what it shares when the
# desktop it was told is not there (both use the library's private functions: a static build)
if(WITH_SHADOW_SESMAN_UDP)
  list(APPEND ${MODULE_PREFIX}_TESTS TestShadowDoor.c TestShadowOtherScreen.c)
endif()

set(TEST_SHADOW_WIN_SRCS "")
if(WIN32)
  list(APPEND ${MODULE_PREFIX}_TESTS TestShadowWinStop.c)
  set(TEST_SHADOW_WIN_SRCS ../Win/win_stop.c)
else()
  # the local socket a session manager finds the server by: not on Windows
  list(APPEND ${MODULE_PREFIX}_TESTS TestShadowEndSocket.c)
endif()

create_test_sourcelist(${MODULE_PREFIX}_SRCS ${${MODULE_PREFIX}_DRIVER} ${${MODULE_PREFIX}_TESTS})

# the 5 s line, the stats socket and the layout compare are private to the library: their files
# are built in
add_executable(${MODULE_NAME} ${${MODULE_PREFIX}_SRCS} ../shadow_gfx_stats.c ../shadow_stats_ipc.c
                              ../shadow_mcevent.c ../shadow_layout.c ../shadow_caps_order.c
                              ../shadow_gfx_choice.c ../shadow_view.c ../shadow_codec_switch.c
                              ../shadow_link_rate.c ../shadow_encoder_info.c ../shadow_bind.c
                              ../shadow_abilities.c ../shadow_encode_floor.c ../shadow_screens.c
                              ../shadow_udp_holder.c ../shadow_pacing.c ../shadow_held.c ../shadow_large.c ../shadow_gfx_bytes.c
                              ../shadow_quality.c ../shadow_cert_pair.c
                              ${TEST_SHADOW_HEVC_SRCS} ${TEST_SHADOW_DRIVE_SRCS}
                              ${TEST_SHADOW_AUDIN_SRCS} ${TEST_SHADOW_CLIPRDR_SRCS}
                              ${TEST_SHADOW_WIN_SRCS})

target_link_libraries(${MODULE_NAME} PRIVATE freerdp-shadow freerdp-server freerdp winpr)
# log10() of shadow_encode_floor.c's PSNR
if(SHADOW_HAVE_LIB_M)
  target_link_libraries(${MODULE_NAME} PRIVATE m)
endif()
if(WITH_SHADOW_SESMAN_UDP AND WITH_QUIC)
  target_link_libraries(${MODULE_NAME} PRIVATE OpenSSL::SSL OpenSSL::Crypto)
endif()
# TestShadowCertPair makes certificates and keys of its own
if(TARGET OpenSSL::Crypto)
  target_link_libraries(${MODULE_NAME} PRIVATE OpenSSL::Crypto)
  target_compile_definitions(${MODULE_NAME} PRIVATE TEST_SHADOW_OPENSSL)
endif()
if(WITH_SHADOW_DRIVE)
  target_link_libraries(${MODULE_NAME} PRIVATE PkgConfig::FUSE3)
endif()
if(WIN32)
  target_link_libraries(${MODULE_NAME} PRIVATE advapi32)
endif()

set_target_properties(${MODULE_NAME} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${TESTING_OUTPUT_DIRECTORY}")

foreach(test ${${MODULE_PREFIX}_TESTS})
  get_filename_component(TestName ${test} NAME_WE)
  add_test(NAME ${TestName} COMMAND ${MODULE_NAME} ${TestName})
endforeach()

set_property(TARGET ${MODULE_NAME} PROPERTY FOLDER "Server/shadow/Test")
