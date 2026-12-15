/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The notice when a connection asked for QUIC took TCP
 *
 * Copyright 2026 Cong Zhang <congzhangzh@gmail.com>
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#pragma once

#include <string>

/** The user asked for QUIC (/quic, /transport:auto) and the transport says why it is TCP: the
 *  library names it "TCP (QUIC ...)" without a mode, and puts the reason in the mode's brackets
 *  with /transport:auto, last in the name, after a tunnel: "TCP + RDP-UDP (UDP ...) (auto: QUIC
 *  ...)" (rdpMetrics::Transport). The sentence to show, never a silent fallback. Empty when QUIC
 *  was not asked for or the connection is QUIC. */
static inline std::string sdl_quic_fallback_notice(bool quicAsked, const std::string& transport)
{
	static const std::string legacy = "TCP (QUIC";
	static const std::string automatic = "(auto: "; /* any reason auto took TCP for */
	if (!quicAsked || (transport.compare(0, 3, "TCP") != 0))
		return {};
	const auto at = transport.rfind(automatic);
	if ((transport.compare(0, legacy.size(), legacy) != 0) && (at == std::string::npos))
		return {};
	const std::string why = (at == std::string::npos) ? transport : transport.substr(at);
	if (why.find("not tried through") != std::string::npos)
		return "Connected over TCP, not QUIC: QUIC does not go through a gateway or a proxy.";
	if (why.find("another user's desktop") != std::string::npos)
		return "Connected over TCP, not QUIC: QUIC on this machine is served by another "
		       "user's desktop.";
	if (why.find("another certificate") != std::string::npos)
		return "Connected over TCP, not QUIC: QUIC on this machine is served by another "
		       "user's desktop (it showed another certificate than the one saved for this "
		       "server).";
	if (why.find("sent nothing back") != std::string::npos)
		return "Connected over TCP, not QUIC: QUIC connected, but nothing came back over it "
		       "(something on the way may block UDP after the first packets).";
	/* /transport:auto remembers a host whose silence it waited for (quicmemory.h) */
	if (why.find("QUIC skipped") != std::string::npos)
		return "Connected over TCP, not QUIC: QUIC got no answer from this server last time, so "
		       "this connection did not wait for it. QUIC is tried again in the background; once "
		       "it answers, the next connection uses it.";
	if (why.find(", remembered") != std::string::npos)
		return "Connected over TCP, not QUIC: QUIC got no answer (UDP may be blocked on the way, "
		       "or the server has no QUIC). The next connections to this server will not wait for "
		       "it; QUIC is tried again in the background.";
	if (why.find("got no answer") != std::string::npos)
		/* no answer cannot tell the two apart: say both, never one as fact */
		return "Connected over TCP, not QUIC: QUIC got no answer (UDP may be blocked on the way, "
		       "or the server's QUIC was not ready yet, its desktop not started). The next "
		       "connection tries QUIC again.";
	if (why.find("built without QUIC") != std::string::npos)
		return "Connected over TCP, not QUIC: this client was built without QUIC.";
	/* a reason this list does not know yet: the library's own words */
	const auto open = why.find('(');
	const auto close = why.rfind(')');
	const std::string words =
	    ((open != std::string::npos) && (close != std::string::npos) && (close > open + 1))
	        ? why.substr(open + 1, close - open - 1)
	        : why;
	static const std::string autoTag = "auto: ";
	return "Connected over TCP, not QUIC: " +
	       ((words.compare(0, autoTag.size(), autoTag) == 0) ? words.substr(autoTag.size())
	                                                         : words) +
	       ".";
}
