# codec

option(WITH_CURSOR_DUMP "Dump mouse cursor data to binary directory" OFF)
set(YUV_TILE_SIZE "512" CACHE STRING "YUV decoder per thread tile width/height")
add_compile_definitions(YUV_TILE_SIZE=${YUV_TILE_SIZE})

if(WITH_CURSOR_DUMP)
  add_compile_definitions(WITH_CURSOR_DUMP)
  add_compile_definitions(CURSOR_DUMP_DIR="${CMAKE_CURRENT_BINARY_DIR}")
endif()

set(CODEC_SRCS
    bulk.c
    bulk.h
    dsp.c
    decode_order.c
    codec_system.c
    render_node.c
    render_node.h
    dxgi_adapters.c
    dxgi_adapters.h
    encode_floor.c
    color.c
    color.h
    audio.c
    planar.c
    bitmap.c
    interleaved.c
    progressive.c
    rfx_bitstream.h
    rfx_constants.h
    rfx_decode.c
    rfx_decode.h
    rfx_differential.h
    rfx_dwt.c
    rfx_dwt.h
    rfx_encode.c
    rfx_encode.h
    rfx_quantization.c
    rfx_quantization.h
    rfx_rlgr.c
    rfx_rlgr.h
    rfx_types.h
    rfx.c
    region.c
    nsc.c
    nsc_encode.c
    nsc_encode.h
    nsc_types.h
    ncrush.c
    xcrush.c
    mppc.c
    zgfx.c
    clear.c
    jpeg.c
    h264.c
    yuv.c
    video.c
)

if(WITH_GFX_AV1)
  include(WarnExperimental)
  warn_experimental("AV1 codec support for GFX channel" "-DWITH_GFX_AV1=OFF")
  list(APPEND CODEC_SRCS av1.c)
  if(EMSCRIPTEN)
    # in the browser, decode AV1 with WebCodecs (dav1d stays as the fallback)
    option(WITH_AV1_WEBCODECS "Decode AV1 with the browser's WebCodecs API" ON)
    if(WITH_AV1_WEBCODECS)
      add_compile_definitions(WITH_AV1_WEBCODECS)
      list(APPEND CODEC_SRCS av1_webcodecs.c av1_webcodecs.h)
      # The JavaScript side, for the executable's link: a link item, so that it
      # also reaches the executable through static libraries (link options of
      # their private dependencies don't).
      freerdp_library_add_public(
        "--js-library=$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>$<INSTALL_INTERFACE:$<INSTALL_PREFIX>/${FREERDP_PLUGIN_PATH}>/av1_webcodecs.js"
      )
      # so that editing the JavaScript recompiles this file, and so relinks the
      # executables
      set_source_files_properties(
        av1_webcodecs.c PROPERTIES OBJECT_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/av1_webcodecs.js
      )
      if(NOT BUILD_SHARED_LIBS)
        install(FILES av1_webcodecs.js DESTINATION ${FREERDP_PLUGIN_PATH})
      endif()
    endif()
  endif()
endif()

if(WITH_GFX_AV2)
  include(WarnExperimental)
  warn_experimental("AV2 codec support for GFX channel" "-DWITH_GFX_AV2=OFF")
  list(APPEND CODEC_SRCS av2.c)
endif()

if(WITH_GFX_AZURE)
  include(WarnExperimental)
  warn_experimental("HEVC codec support for GFX channel" "-DWITH_GFX_AZURE=OFF")
  list(APPEND CODEC_SRCS hevc.c)
endif()

if(WITH_GFX_AZURE OR (WIN32 AND WITH_VIDEO_FFMPEG AND WITH_FFMPEG_HWACCEL))
  # the DXVA H.264 and HEVC profiles by name (the D3D11VA and D3D12VA probes on Windows; pure,
  # tested everywhere)
  list(APPEND CODEC_SRCS dxva_hevc.c dxva_hevc.h)
endif()

set(CODEC_SSE3_SRCS sse/rfx_sse2.c sse/rfx_sse2.h sse/nsc_sse2.c sse/nsc_sse2.h)

set(CODEC_NEON_SRCS neon/rfx_neon.c neon/rfx_neon.h neon/nsc_neon.c neon/nsc_neon.h)

# Append initializers
set(CODEC_LIBS "")
list(APPEND CODEC_SRCS ${CODEC_SSE3_SRCS})
list(APPEND CODEC_SRCS ${CODEC_NEON_SRCS})

include(CompilerDetect)
include(DetectIntrinsicSupport)

if(WITH_SIMD)
  set_simd_source_file_properties("sse3" ${CODEC_SSE3_SRCS})
  set_simd_source_file_properties("neon" ${CODEC_NEON_SRCS})
endif()

if(WITH_DSP_FFMPEG)
  set(CODEC_SRCS ${CODEC_SRCS} dsp_ffmpeg.c dsp_ffmpeg.h)
  include_directories(SYSTEM ${FFMPEG_INCLUDE_DIRS})
  list(APPEND CODEC_LIBS ${FFMPEG_LIBRARIES})
  freerdp_pc_add_requires_private("libavfilter;libavformat;libavcodec;libavutil;libswresample")
endif(WITH_DSP_FFMPEG)

if(WITH_SOXR)
  list(APPEND CODEC_LIBS ${SOXR_LIBRARIES})
  include_directories(SYSTEM ${SOXR_INCLUDE_DIR})
  freerdp_pc_add_requires_private("soxr")
endif(WITH_SOXR)

if(GSM_FOUND)
  list(APPEND CODEC_LIBS ${GSM_LIBRARIES})
  include_directories(SYSTEM ${GSM_INCLUDE_DIRS})
  freerdp_pc_add_library_private("gsm")
endif()

if(LAME_FOUND)
  list(APPEND CODEC_LIBS ${LAME_LIBRARIES})
  include_directories(SYSTEM ${LAME_INCLUDE_DIRS})
  freerdp_pc_add_requires_private("lame")
endif()

if(WITH_FDK_AAC)
  list(APPEND CODEC_SRCS dsp_fdk_impl.c dsp_fdk_impl.h dsp_fdk_aac.c dsp_fdk_aac.h)
  freerdp_pc_add_requires_private("fdk-aac")
endif()

if(FAAD2_FOUND)
  list(APPEND CODEC_LIBS ${FAAD2_LIBRARIES})
  include_directories(SYSTEM ${FAAD2_INCLUDE_DIRS})
  freerdp_pc_add_requires_private("faad2")
endif()

if(FAAC_FOUND)
  list(APPEND CODEC_LIBS ${FAAC_LIBRARIES})
  include_directories(SYSTEM ${FAAC_INCLUDE_DIRS})
  freerdp_pc_add_requires_private("faac")
endif()

cmake_dependent_option(WITH_AOM "[AV1] compile with AOM" OFF "WITH_GFX_AV1" OFF)
cmake_dependent_option(WITH_DAV1D "[AV1] compile with DAV1D" OFF "WITH_GFX_AV1" OFF)
cmake_dependent_option(
  WITH_AOM_INTRABC_DV_FIX "[AV1] libaom carries b57fd4438b (real-time intra block copy vectors), keep intra block copy"
  OFF "WITH_AOM" OFF
)
if(WITH_AOM AND AOM_FOUND)
  add_compile_definitions(WITH_LIBAOM)
  if(WITH_AOM_INTRABC_DV_FIX)
    add_compile_definitions(WITH_AOM_INTRABC_DV_FIX)
  endif()
  list(APPEND CODEC_LIBS aom)
  freerdp_pc_add_requires_private("aom")
endif()

if(WITH_DAV1D AND DAV1D_FOUND)
  add_compile_definitions(WITH_DAV1D)
  list(APPEND CODEC_LIBS dav1d)
  freerdp_pc_add_requires_private("dav1d")
endif()

if(WITH_GFX_AV1)
  if(WITH_DAV1D AND DAV1D_FOUND)
    message(STATUS "AV1 decoder: dav1d")
  elseif(WITH_AOM AND AOM_FOUND)
    message(STATUS "AV1 decoder: libaom")
  elseif(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    message(STATUS "AV1 decoder: the device's hardware only (VideoToolbox)")
  else()
    message(STATUS "AV1 decoder: none (need -DWITH_DAV1D=ON or -DWITH_AOM=ON)")
  endif()
endif()

# Hardware AV1 decoding on Apple silicon (M3, A17 Pro and later); dav1d or libaom stays the
# fallback for older machines and streams the hardware doesn't take. A phone needs none: one
# without the hardware doesn't offer AV1 (decoding it in software costs its battery).
set(_av1_software_decoder OFF)
if((WITH_DAV1D AND DAV1D_FOUND) OR (WITH_AOM AND AOM_FOUND) OR (CMAKE_SYSTEM_NAME STREQUAL "iOS"))
  set(_av1_software_decoder ON)
endif()
cmake_dependent_option(
  WITH_AV1_VIDEOTOOLBOX "[AV1] decode with Apple VideoToolbox when the hardware can" ON
  "WITH_GFX_AV1;_videotoolbox_platform_supported;_av1_software_decoder" OFF
)
if(WITH_AV1_VIDEOTOOLBOX)
  add_compile_definitions(WITH_AV1_VIDEOTOOLBOX)
  list(APPEND CODEC_SRCS av1_videotoolbox.c av1_videotoolbox.h)
  find_library(VIDEOTOOLBOX_FRAMEWORK VideoToolbox REQUIRED)
  find_library(COREMEDIA_FRAMEWORK CoreMedia REQUIRED)
  find_library(COREVIDEO_FRAMEWORK CoreVideo REQUIRED)
  find_library(COREFOUNDATION_FRAMEWORK CoreFoundation REQUIRED)
  list(APPEND CODEC_LIBS ${VIDEOTOOLBOX_FRAMEWORK} ${COREMEDIA_FRAMEWORK} ${COREVIDEO_FRAMEWORK}
       ${COREFOUNDATION_FRAMEWORK}
  )
  message(STATUS "AV1 decoder: VideoToolbox first")
endif()

# Hardware AV1 decoding on Windows with any GPU (NVIDIA, AMD, Intel): the driver's DXVA AV1
# decoder through Direct3D 11 video. The headers DXVA needs come from av1_obu.c (dav1d's parser,
# into dav1d's header structures), and dav1d stays the fallback for the streams the GPU doesn't
# take.
cmake_dependent_option(
  WITH_AV1_D3D11VA "[AV1] decode with Direct3D 11 video acceleration when the GPU can" ON
  "WITH_GFX_AV1;WIN32;WITH_DAV1D;DAV1D_FOUND" OFF
)
if(WITH_AV1_D3D11VA)
  add_compile_definitions(WITH_AV1_D3D11VA)
  list(APPEND CODEC_SRCS av1_d3d11va.c av1_d3d11va.h)
  list(APPEND CODEC_LIBS d3d11 dxgi dxguid)
  message(STATUS "AV1 decoder: D3D11VA first")
endif()
# Hardware AV1 encoding on Windows: a GPU's encoder behind Media Foundation (e.g. the NVIDIA AV1
# Encoder MFT); libaom stays the encoder for 4:4:4, the quality modes and when the GPU refuses or
# fails. mfplat.dll is loaded at run time.
cmake_dependent_option(
  WITH_AV1_MF "[AV1] encode with a Media Foundation hardware encoder when the GPU can" ON
  "WITH_GFX_AV1;WIN32;WITH_AOM;AOM_FOUND" OFF
)
if(WITH_AV1_MF)
  add_compile_definitions(WITH_AV1_MF)
  list(APPEND CODEC_SRCS av1_mf.c av1_mf.h)
  list(APPEND CODEC_LIBS ole32 oleaut32)
  message(STATUS "AV1 encoder: Media Foundation hardware first")
endif()
# AV1 decode through FFmpeg (libavcodec: libdav1d, or the av1 decoder with a hwaccel), chosen at
# run time by FREERDP_AV1_FFMPEG=<sw|vaapi|d3d11va|d3d12va|cuda|videotoolbox>[:device]; without it
# the decode order is unchanged. OFF: FreeRDP's own backends stay first until FFmpeg's path is
# proven at least as fast with the same pixels.
cmake_dependent_option(WITH_AV1_FFMPEG "[AV1] decode through FFmpeg when FREERDP_AV1_FFMPEG is set" OFF
                       "WITH_FFMPEG;WITH_GFX_AV1" OFF
)
if(WITH_AV1_FFMPEG)
  add_compile_definitions(WITH_AV1_FFMPEG)
  list(APPEND CODEC_SRCS av1_ffmpeg.c av1_ffmpeg.h)
  include_directories(SYSTEM ${FFMPEG_INCLUDE_DIRS})
  list(APPEND CODEC_LIBS ${FFMPEG_LIBRARIES})
  if(WIN32)
    list(APPEND CODEC_LIBS d3d11)
  endif()
  message(STATUS "AV1 decoder: FFmpeg when FREERDP_AV1_FFMPEG names it")
endif()
# Hardware AV1 on Windows through D3D12 Video Encode (FFmpeg's av1_d3d12va): the thin path to the
# GPU, before Media Foundation (the decided encode order, 2026-12-04). 4:2:0 8-bit; libaom stays the
# fallback and the 4:4:4 encoder. Needs an FFmpeg built with d3d12va and that encoder.
cmake_dependent_option(
  WITH_AV1_D3D12VA "[AV1] encode 4:2:0 8-bit with D3D12 Video Encode (FFmpeg's av1_d3d12va), before Media Foundation" OFF
  "WITH_AV1_MF;WITH_FFMPEG" OFF
)
if(WITH_AV1_D3D12VA)
  add_compile_definitions(WITH_AV1_D3D12VA)
  list(APPEND CODEC_SRCS av1_d3d12va.c av1_d3d12va.h)
  include_directories(SYSTEM ${FFMPEG_INCLUDE_DIRS})
  list(APPEND CODEC_LIBS ${FFMPEG_LIBRARIES} dxgi dxguid)
  message(STATUS "AV1 encoder: D3D12VA hardware first (4:2:0 8-bit), then Media Foundation")
endif()
# Hardware AV1 on Linux with any GPU through VA-API (Mesa for AMD and Intel, intel-media,
# nvidia-vaapi-driver for decoding) on a DRM render node. Decoding: the headers from av1_obu.c
# like D3D11VA, dav1d as the fallback. Encoding: the encoder's headers written here, libaom as
# the fallback (and for 4:4:4). libva is loaded at run time (libva.so.2, libva-drm.so.2), so only
# its headers are needed to build and a machine without it decodes and encodes in software.
set(_av1_vaapi_codec OFF)
if((WITH_DAV1D AND DAV1D_FOUND) OR (WITH_AOM AND AOM_FOUND))
  set(_av1_vaapi_codec ON)
endif()
cmake_dependent_option(
  WITH_AV1_VAAPI "[AV1] decode (dav1d) and encode (libaom) with VA-API when the GPU can (libva loaded at run time)" OFF
  "WITH_GFX_AV1;UNIX;NOT APPLE;NOT ANDROID;NOT EMSCRIPTEN;_av1_vaapi_codec" OFF
)
if(WITH_AV1_VAAPI)
  find_path(VAAPI_INCLUDE_DIR NAMES va/va_dec_av1.h va/va_enc_av1.h va/va_drm.h REQUIRED)
  include_directories(SYSTEM ${VAAPI_INCLUDE_DIR})
  list(APPEND CODEC_SRCS av1_vaapi_lib.c av1_vaapi_lib.h)
  list(APPEND CODEC_LIBS ${CMAKE_DL_LIBS})
  if(WITH_DAV1D AND DAV1D_FOUND)
    add_compile_definitions(WITH_AV1_VAAPI_DECODE)
    list(APPEND CODEC_SRCS av1_vaapi.c av1_vaapi.h)
    message(STATUS "AV1 decoder: VA-API first")
  endif()
  if(WITH_AOM AND AOM_FOUND)
    add_compile_definitions(WITH_AV1_VAAPI_ENCODE)
    list(APPEND CODEC_SRCS av1_vaapi_enc.c av1_vaapi_enc.h)
    message(STATUS "AV1 encoder: VA-API hardware first")
  endif()
endif()
# Hardware HEVC 4:2:0 8-bit on Linux through VA-API (intel-media, Mesa): the parameter sets and the
# slice headers written here, the next encoder (x265, Kvazaar) the fallback and the one for 4:4:4
# and 10 bits. libva is loaded at run time as for AV1; on by default where AV1's VA-API is.
cmake_dependent_option(
  WITH_HEVC_VAAPI "[HEVC] encode 4:2:0 8-bit with VA-API when the GPU can (libva loaded at run time)"
  ${WITH_AV1_VAAPI} "WITH_GFX_AZURE;UNIX;NOT APPLE;NOT ANDROID;NOT EMSCRIPTEN" OFF
)
if(WITH_HEVC_VAAPI)
  find_path(VAAPI_HEVC_INCLUDE_DIR NAMES va/va_enc_hevc.h va/va_drm.h REQUIRED)
  include_directories(SYSTEM ${VAAPI_HEVC_INCLUDE_DIR})
  if(NOT WITH_AV1_VAAPI)
    list(APPEND CODEC_SRCS av1_vaapi_lib.c av1_vaapi_lib.h)
    list(APPEND CODEC_LIBS ${CMAKE_DL_LIBS})
  endif()
  add_compile_definitions(WITH_HEVC_VAAPI_ENCODE)
  list(APPEND CODEC_SRCS hevc_vaapi_enc.c hevc_vaapi_enc.h h264_vaapi_hevc.c)
  message(STATUS "HEVC encoder: VA-API hardware first (4:2:0 8-bit)")
endif()
# Hardware HEVC 4:2:0 8-bit on Windows: a GPU's encoder behind Media Foundation (an asynchronous
# hardware MFT, e.g. the NVIDIA HEVC Encoder MFT), the next encoder (x265, Kvazaar) the fallback and
# the one for 4:4:4 and 10 bits. The same driver makes H.264 with the GPU's H.264 encoder MFT,
# before Microsoft's software one. mfplat.dll is loaded at run time; on where AV1's MF encoder is.
cmake_dependent_option(
  WITH_HEVC_MF "[HEVC] encode HEVC 4:2:0 8-bit and H.264 with a Media Foundation hardware encoder when the GPU can"
  ON "WITH_GFX_AZURE;WIN32" OFF
)
if(WITH_HEVC_MF)
  add_compile_definitions(WITH_HEVC_MF_ENCODE)
  list(APPEND CODEC_SRCS hevc_mf_enc.c hevc_mf_enc.h h264_mf_hevc.c)
  list(APPEND CODEC_LIBS ole32 oleaut32)
  message(STATUS "HEVC (4:2:0 8-bit) and H.264 encoders: Media Foundation hardware first")
endif()
# Hardware HEVC 4:2:0 8-bit on Windows through D3D12 Video Encode (FFmpeg's hevc_d3d12va): the thin
# path to the GPU, before Media Foundation. Needs an FFmpeg built with d3d12va and that encoder.
cmake_dependent_option(
  WITH_HEVC_D3D12VA "[HEVC] encode 8-bit (4:2:0; 4:4:4 with a patched FFmpeg) with D3D12 Video Encode (FFmpeg's hevc_d3d12va)" OFF
  "WITH_GFX_AZURE;WIN32;WITH_FFMPEG" OFF
)
if(WITH_HEVC_D3D12VA)
  add_compile_definitions(WITH_HEVC_D3D12VA_ENCODE)
  list(APPEND CODEC_SRCS h264_d3d12va_hevc.c)
  include_directories(SYSTEM ${FFMPEG_INCLUDE_DIRS})
  list(APPEND CODEC_LIBS ${FFMPEG_LIBRARIES} dxgi dxguid)
  message(STATUS "HEVC encoder: D3D12VA hardware first (8-bit 4:2:0, 4:4:4), then Media Foundation (4:2:0)")
endif()
if(WITH_AV1_D3D11VA OR (WITH_AV1_VAAPI AND WITH_DAV1D AND DAV1D_FOUND) OR (BUILD_TESTING_INTERNAL AND WITH_GFX_AV1 AND WITH_DAV1D AND DAV1D_FOUND))
  list(APPEND CODEC_SRCS av1_obu.c av1_obu.h)
endif()

cmake_dependent_option(WITH_AVM "[AV2] compile with AVM" OFF "WITH_GFX_AV2" OFF)
cmake_dependent_option(WITH_DAV2D "[AV2] compile with DAV2D" OFF "WITH_GFX_AV2" OFF)
if(WITH_GFX_AV2)
  if(WITH_AVM AND AVM_FOUND)
    add_compile_definitions(WITH_LIBAVM)
    list(APPEND CODEC_LIBS avm)
    include_directories(SYSTEM ${AVM_INCLUDE_DIRS})
    freerdp_pc_add_requires_private("avm")
    # a libavm built with CONFIG_AV2_ENCODER=0 decodes only (a client, a
    # browser): it has neither the encoder's headers nor its functions, and AV2
    # encoding is then unavailable
    option(WITH_AVM_ENCODER "libavm has its encoder (OFF for a decoder-only libavm)" ON)
    if(WITH_AVM_ENCODER)
      add_compile_definitions(WITH_LIBAVM_ENCODER)
    endif()
  endif()

  # libavm, the reference, decodes when present: dav2d is the decoder without it
  if(WITH_AVM AND AVM_FOUND)
    message(STATUS "AV2 decoder: libavm")
  elseif(WITH_DAV2D AND DAV2D_FOUND)
    add_compile_definitions(WITH_DAV2D)
    list(APPEND CODEC_LIBS dav2d)
    include_directories(SYSTEM ${DAV2D_INCLUDE_DIRS})
    freerdp_pc_add_requires_private("dav2d")
    message(STATUS "AV2 decoder: dav2d")
  else()
    message(STATUS "AV2 decoder: none (need -DWITH_DAV2D=ON or -DWITH_AVM=ON)")
  endif()
endif()

option(WITH_YUV "compile with YUV" OFF)
if(WITH_YUV AND YUV_FOUND)
  add_compile_definitions(WITH_LIBYUV)
  list(APPEND CODEC_LIBS yuv)
  freerdp_pc_add_requires_private("yuv")
endif()

if(WITH_APPLE_VIDEOTOOLBOX)
  list(APPEND CODEC_SRCS h264_videotoolbox.m)
  find_library(VIDEOTOOLBOX_FRAMEWORK VideoToolbox REQUIRED)
  find_library(COREMEDIA_FRAMEWORK CoreMedia REQUIRED)
  find_library(COREVIDEO_FRAMEWORK CoreVideo REQUIRED)
  find_library(COREFOUNDATION_FRAMEWORK CoreFoundation REQUIRED)
  list(APPEND CODEC_LIBS ${VIDEOTOOLBOX_FRAMEWORK} ${COREMEDIA_FRAMEWORK} ${COREVIDEO_FRAMEWORK}
       ${COREFOUNDATION_FRAMEWORK}
  )
endif()

if(WITH_H264_WEBCODECS)
  list(APPEND CODEC_SRCS h264_webcodecs.c)
  # The JavaScript side, for the executable's link: a link item, so that it also
  # reaches the executable through static libraries (link options of their
  # private dependencies don't).
  freerdp_library_add_public(
    "--js-library=$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>$<INSTALL_INTERFACE:$<INSTALL_PREFIX>/${FREERDP_PLUGIN_PATH}>/h264_webcodecs.js"
  )
  # so that editing the JavaScript recompiles this file, and so relinks the
  # executables
  set_source_files_properties(h264_webcodecs.c PROPERTIES OBJECT_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/h264_webcodecs.js)
  if(NOT BUILD_SHARED_LIBS)
    install(FILES h264_webcodecs.js DESTINATION ${FREERDP_PLUGIN_PATH})
  endif()
endif()

if(WITH_KVAZAAR)
  list(APPEND CODEC_SRCS h264_kvazaar.c)
  include_directories(SYSTEM ${KVAZAAR_INCLUDE_DIRS})
  list(APPEND CODEC_LIBS ${KVAZAAR_LINK_LIBRARIES})
  if(NOT BUILD_SHARED_LIBS)
    # a static libkvazaar needs its own libraries (pkg-config Libs.private: threads, libm) at the
    # program's link, which a static libfreerdp passes on
    foreach(lib ${KVAZAAR_STATIC_LIBRARIES})
      if(NOT lib STREQUAL "kvazaar")
        list(APPEND CODEC_LIBS ${lib})
      endif()
    endforeach()
  endif()
  freerdp_pc_add_requires_private("kvazaar")
endif()

if(WITH_X265)
  list(APPEND CODEC_SRCS h264_x265.c)
  include_directories(SYSTEM ${X265_INCLUDE_DIRS})
  list(APPEND CODEC_LIBS ${X265_LINK_LIBRARIES})
  if(NOT BUILD_SHARED_LIBS)
    # a static libx265 needs its own libraries (Libs.private: stdc++, threads, libm, numa)
    foreach(lib ${X265_STATIC_LIBRARIES})
      if(NOT lib STREQUAL "x265")
        list(APPEND CODEC_LIBS ${lib})
      endif()
    endforeach()
  endif()
  freerdp_pc_add_requires_private("x265")
endif()

if(WITH_OPENH264)
  set(CODEC_SRCS ${CODEC_SRCS} h264_openh264.c)
  include_directories(SYSTEM ${OPENH264_INCLUDE_DIR})
  if(NOT WITH_OPENH264_LOADING)
    list(APPEND CODEC_LIBS ${OPENH264_LIBRARIES})
    freerdp_pc_add_requires_private("openh264")
  endif(NOT WITH_OPENH264_LOADING)
endif()

if(WITH_SWSCALE OR WITH_VIDEO_FFMPEG)
  # 4:2:0 to RGB through libswscale, for the H.264/HEVC and AV1 decoders (yuv_swscale.h)
  set(CODEC_SRCS ${CODEC_SRCS} yuv_swscale.c yuv_swscale.h)
endif()

if(WITH_SWSCALE)
  if(WITH_SWSCALE_LOADING)
    set(CODEC_SRCS ${CODEC_SRCS} image_ffmpeg.c image_ffmpeg.h)
  else()
    include_directories(SYSTEM ${SWSCALE_INCLUDE_DIRS})
  endif(WITH_SWSCALE_LOADING)
endif()

if(WITH_DSP_EXPERIMENTAL)
  include(WarnExperimental)
  warn_experimental("Experimental encoders/decoders for audio channels" "-DWITH_DSP_EXPERIMENTAL=OFF")
endif()

if(WITH_VIDEO_FFMPEG)
  if(WITH_FFMPEG_HWACCEL)
    include(WarnExperimental)
    warn_experimental("Hardware encoder/decoder support for FFMPEG" "-DWITH_FFMPEG_HWACCEL=OFF")
  endif()

  set(CODEC_SRCS ${CODEC_SRCS} h264_ffmpeg.c)
  if(WITH_FFMPEG_HWACCEL AND (WITH_AV1_VAAPI OR WITH_HEVC_VAAPI))
    # VA-API (Linux): every render node is tried, each asked for the stream's profile through
    # FreeRDP's own libva (av1_vaapi_lib.c, loaded at run time) before FFmpeg decodes on it
    add_compile_definitions(WITH_FFMPEG_VAAPI_PROBE)
  endif()
  if(WITH_FFMPEG_HWACCEL AND UNIX AND NOT APPLE AND NOT ANDROID AND NOT EMSCRIPTEN)
    # the GPU's H.264 encoder (FFmpeg's h264_vaapi) before OpenH264: the decided encode order
    add_compile_definitions(H264_WITH_VAAPI_ENCODE)
    message(STATUS "H.264 encoder: VA-API (FFmpeg's h264_vaapi) first, then OpenH264")
  endif()
  if(WITH_FFMPEG_HWACCEL AND UNIX AND NOT APPLE AND NOT ANDROID AND NOT EMSCRIPTEN)
    # NVDEC (Linux): the GPU's decoder capabilities asked before FFmpeg opens it, through
    # nv-codec-headers (MIT, header only: libcuda and libnvcuvid are loaded at run time)
    find_package(PkgConfig QUIET)
    if(PKG_CONFIG_FOUND)
      pkg_check_modules(FFNVCODEC QUIET ffnvcodec)
    endif()
    if(FFNVCODEC_FOUND)
      include_directories(SYSTEM ${FFNVCODEC_INCLUDE_DIRS})
      add_compile_definitions(WITH_FFMPEG_NVDEC_PROBE)
      list(APPEND CODEC_LIBS ${CMAKE_DL_LIBS})
      message(STATUS "H.264/HEVC decoder: NVDEC probed through ffnvcodec ${FFNVCODEC_VERSION}")
    endif()
  endif()
  if(WIN32 AND WITH_FFMPEG_HWACCEL)
    # H.264 and HEVC on the GPU through FFmpeg's D3D11VA and D3D12VA: the probes of what the
    # GPU decodes (DXVA profiles; D3D12 Video Decode support)
    list(APPEND CODEC_SRCS h264_d3d11va.c h264_d3d11va.h h264_d3d12va_decode.c
         h264_d3d12va_decode.h)
    list(APPEND CODEC_LIBS dxguid dxgi)
  endif()
  include_directories(SYSTEM ${FFMPEG_INCLUDE_DIRS})
  list(APPEND CODEC_LIBS ${FFMPEG_LIBRARIES})
  freerdp_pc_add_requires_private("libavfilter;libavformat;libavcodec;libavutil")
endif()

if(WIN32 AND WITH_MEDIA_FOUNDATION)
  include(WarnExperimental)
  warn_experimental("Experimental encoders/decoders for H264" "-DWITH_MEDIA_FOUNDATION=OFF")
  set(CODEC_SRCS ${CODEC_SRCS} h264_mf.c)
endif()

if(ANDROID AND WITH_MEDIACODEC)
  include(WarnExperimental)
  warn_experimental("Experimental encoders/decoders for H264 and AAC" "-DWITH_MEDIACODEC=OFF")
  list(APPEND CODEC_SRCS h264_mediacodec.c dsp_mediacodec.c)

  find_library(MEDIACODEC mediandk REQUIRED)
  list(APPEND CODEC_LIBS ${MEDIACODEC})
endif()

add_library(freerdp-codecs OBJECT ${CODEC_SRCS})
freerdp_library_add(${CODEC_LIBS})
freerdp_object_library_add(freerdp-codecs)

if(BUILD_TESTING)
  add_subdirectory(test)
endif()
