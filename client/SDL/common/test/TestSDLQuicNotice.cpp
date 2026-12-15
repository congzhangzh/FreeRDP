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
	/* no answer: UDP blocked or no server serves QUIC yet; both said, neither as fact */
	const std::string notReady =
	    sdl_quic_fallback_notice(true, "TCP (QUIC got no answer at 192.0.2.5:3389 in 0.1 s)");
	CHECK(notReady.find("got no answer") != std::string::npos);
	CHECK(notReady.find("UDP may be blocked") != std::string::npos);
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

	/* /transport:auto puts the reason in the mode's brackets, last, also after a tunnel */
	CHECK(sdl_quic_fallback_notice(true, "QUIC (UDP 192.0.2.5:3389, BBRv3) (auto)").empty());
	CHECK(sdl_quic_fallback_notice(true, "TCP (forced)").empty());
	const std::string autoNoAnswer =
	    sdl_quic_fallback_notice(true, "TCP (auto: QUIC got no answer at 192.0.2.5:3389 in 5.0 s)");
	CHECK(autoNoAnswer.find("UDP may be blocked") != std::string::npos);
	const std::string remembered = sdl_quic_fallback_notice(
	    true, "TCP (auto: QUIC got no answer at 192.0.2.5:3389 in 5.0 s, remembered)");
	CHECK(remembered.find("will not wait for it") != std::string::npos);
	CHECK(remembered.find("The next connection tries QUIC again") == std::string::npos);
	for (const char* name :
	     { "TCP (auto: QUIC skipped, no answer last time at 192.0.2.5:3389)",
	       "TCP + RDP-UDP (UDP 192.0.2.5:3389) (auto: QUIC skipped, no answer last time at "
	       "192.0.2.5:3389)" })
		CHECK(sdl_quic_fallback_notice(true, name).find("did not wait for it") !=
		      std::string::npos);
	CHECK(sdl_quic_fallback_notice(true, "TCP (auto: this FreeRDP was built without QUIC)") ==
	      "Connected over TCP, not QUIC: this client was built without QUIC.");
	/* a reason not in the list: the library's words, not a guess */
	CHECK(sdl_quic_fallback_notice(true, "TCP (auto: QUIC hit something new)") ==
	      "Connected over TCP, not QUIC: QUIC hit something new.");
	const std::string autoTunnel = sdl_quic_fallback_notice(
	    true, "TCP + RDP-UDP (UDP 192.0.2.5:3389) (auto: QUIC at 192.0.2.5:3389 sent nothing "
	          "back after the handshake)");
	CHECK(autoTunnel.find("nothing came back") != std::string::npos);
	const std::string autoProxy = sdl_quic_fallback_notice(
	    true, "TCP through a proxy (auto: QUIC not tried through a proxy)");
	CHECK(autoProxy.find("gateway or a proxy") != std::string::npos);
	/* a tunnel's own words are not the mode's: "(UDP ..." never reads as a reason */
	CHECK(sdl_quic_fallback_notice(true, "TCP + RDP-UDP (UDP 192.0.2.5:3389) (auto)").empty());
	return 0;
}
