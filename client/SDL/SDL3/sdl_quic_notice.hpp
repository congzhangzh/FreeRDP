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

/** The user asked for QUIC (/quic) and the transport says why it is TCP (the library names it
 *  "TCP (QUIC ...)", rdpMetrics::Transport): the sentence to show, never a silent fallback.
 *  Empty when QUIC was not asked for or the connection is QUIC. */
static inline std::string sdl_quic_fallback_notice(bool quicAsked, const std::string& transport)
{
	static const std::string prefix = "TCP (QUIC";
	if (!quicAsked || (transport.compare(0, prefix.size(), prefix) != 0))
		return {};
	if (transport.find("another user's desktop") != std::string::npos)
		return "Connected over TCP, not QUIC: QUIC on this machine is served by another "
		       "user's desktop.";
	if (transport.find("another certificate") != std::string::npos)
		return "Connected over TCP, not QUIC: QUIC on this machine is served by another "
		       "user's desktop (it showed another certificate than the one saved for this "
		       "server).";
	if (transport.find("sent nothing back") != std::string::npos)
		return "Connected over TCP, not QUIC: QUIC connected, but nothing came back over it "
		       "(something on the way may block UDP after the first packets).";
	return "Connected over TCP, not QUIC: the server's QUIC was not ready yet (its desktop "
	       "server had not started). The next connection can use QUIC.";
}
