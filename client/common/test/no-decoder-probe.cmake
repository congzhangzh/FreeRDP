# The command line and .rdp parsing never ask whether a decoder exists (freerdp_codec_supported):
# the answer is taken once per process, and in a browser it is FALSE on the main thread, where the
# command line is parsed. The GFX channel asks it later, on its own thread.
#   cmake -DSOURCES="<file>;<file>" -P no-decoder-probe.cmake
foreach(f ${SOURCES})
  file(READ "${f}" text)
  if(text MATCHES "freerdp_codec_supported")
    message(FATAL_ERROR "${f} calls freerdp_codec_supported while parsing")
  endif()
endforeach()
message(STATUS "no decoder probe in: ${SOURCES}")
