#include "../../SDL3/sdl_quic_notice.hpp"

#include <iostream>

#define CHECK(cond)                                                               \
	do                                                                            \
	{                                                                             \
		if (!(cond))                                                              \
		{                                                                         \
			std::cerr << "[TestSDLQuicNotice] check failed: " #cond << std::endl; \
			return -1;                                                            \
		}                                                                         \
	} while (0)

int TestSDLQuicNotice(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	/* QUIC: nothing to say */
	CHECK(sdl_quic_fallback_notice(true, "QUIC (UDP 192.0.2.5:3389, BBRv3)").empty());
	/* not asked: nothing */
	CHECK(sdl_quic_fallback_notice(false, "TCP (QUIC got no answer at 192.0.2.5:3389 in 0.1 s)")
	          .empty());
	CHECK(sdl_quic_fallback_notice(true, "TCP").empty());
	/* refused (no server serves QUIC yet) */
	const std::string notReady =
	    sdl_quic_fallback_notice(true, "TCP (QUIC got no answer at 192.0.2.5:3389 in 0.1 s)");
	CHECK(notReady.find("not ready yet") != std::string::npos);
	/* another user's server on a shared machine */
	const std::string other =
	    sdl_quic_fallback_notice(true, "TCP (QUIC at 192.0.2.5:3389 showed another certificate)");
	CHECK(other.find("another user") != std::string::npos);
	/* that server closed the QUIC connection, "connect over TCP" (QUIC_RDP_ERROR_USE_TCP) */
	const std::string closed =
	    sdl_quic_fallback_notice(true, "TCP (QUIC at 192.0.2.5:3389 is another user's desktop)");
	CHECK(closed.find("another user's desktop") != std::string::npos);
	CHECK(closed.find("certificate") == std::string::npos);
	/* the handshake passed, then nothing came back (quic.c QUIC_ANSWER_TIMEOUT): not "not ready" */
	const std::string silent = sdl_quic_fallback_notice(
	    true, "TCP (QUIC at 192.0.2.5:3389 sent nothing back after the handshake)");
	CHECK(silent.find("nothing came back") != std::string::npos);
	CHECK(silent.find("not ready") == std::string::npos);
	return 0;
}
