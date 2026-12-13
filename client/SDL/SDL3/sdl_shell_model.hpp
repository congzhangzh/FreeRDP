/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the connection list of a phone or tablet (the shell before a session), its model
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

#include <cstdint>
#include <map>
#include <string>
#include <vector>

/* No SDL and no UI toolkit here: the native list (UIKit on iOS) shows what this says, and the
 * tests run it on any desktop. */
namespace sdl::shell
{
	/** The four transport modes, as the desktop app (rdp-kit-client) offers them */
	enum class Transport
	{
		Auto,
		Quic,
		TcpUdp,
		Tcp
	};

	enum class Lang
	{
		En,
		Zh,
		Ja,
		Fr
	};

	/** A saved connection. The password is never kept: it is asked at every connect. */
	struct Bookmark
	{
		std::string name;
		std::string host;
		uint16_t port = 3388;
		std::string user;
		/** the RDP server certificate's SHA-256, 64 lowercase hex digits, or empty */
		std::string pin;
		Transport transport = Transport::Auto;
	};

	/** What this client was built with */
	struct Build
	{
		bool quic = false;
		bool udp = false;
	};

	/** The language of a BCP 47 tag ("zh-Hans-CN", "ja-JP", "fr-CA"); English for any other */
	[[nodiscard]] Lang langOf(const std::string& tag);

	/** What /transport: takes: auto, quic, tcp+udp, tcp */
	[[nodiscard]] const char* modeWord(Transport mode);
	[[nodiscard]] bool modeOf(const std::string& word, Transport& mode);

	/** The list's words: "Transport", "Saved connections", "Name", "Host", ... (English is the key)
	 */
	[[nodiscard]] std::string word(const std::string& english, Lang lang);
	/** The mode's name in the list, and its gray help line */
	[[nodiscard]] std::string label(Transport mode, Lang lang);
	[[nodiscard]] std::string help(Transport mode, Lang lang);

	[[nodiscard]] Build thisBuild();
	/** Why this build cannot connect with the mode (red under the list, Connect refuses), or "" */
	[[nodiscard]] std::string refusal(Transport mode, const Build& build, Lang lang);
	/** "{name}: it did not connect: {why}" */
	[[nodiscard]] std::string didNotConnect(const std::string& name, const std::string& why,
	                                        Lang lang);

	/** Why a pinned server was refused: it showed another certificate (its SHA-256) */
	[[nodiscard]] std::string certNotPinned(const std::string& sha256, Lang lang);
	/** Why a server trusted on first use was refused: its certificate changed */
	[[nodiscard]] std::string certChanged(const std::string& was, const std::string& now,
	                                      Lang lang);

	/** The name shown in the list: the bookmark's name, or its host */
	[[nodiscard]] std::string title(const Bookmark& bookmark);

	/** The pin as kept: 64 lowercase hex digits from any case, with or without ':' between
	 * bytes; false if it is not a SHA-256 (empty is fine: no pin) */
	[[nodiscard]] bool normalPin(const std::string& text, std::string& pin);

	/** The server's ready link (`rdp-kit-server link`:
	 * <page>#wt=<host:port>&hashes=<sha256,...>&pin=<sha256>[&user=<name>]), or only its part
	 * after '#'. The RDP port is the link's port: the kit serves RDP, RDP-UDP, QUIC and
	 * WebTransport on one port. On false, why says what is wrong (a word() key). */
	[[nodiscard]] bool parseLink(const std::string& text, Bookmark& bookmark, std::string& why);

	/** The command line of a connection (without the program name). The certificate is
	 * checked before the user name or password leaves the phone: with a pin only that
	 * certificate passes; without one the first is trusted (tofu) and a changed one is refused.
	 * No deny: the client's own certificate callbacks refuse, never ask, and say why with the
	 * SHA-256 the server showed (deny would refuse before them, without a word). */
	[[nodiscard]] std::vector<std::string> args(const Bookmark& bookmark,
	                                            const std::string& password);

	/** A bookmark as text fields (name, host, port, user, pin, transport), for the platform's
	 * own store (NSUserDefaults on iOS): no JSON library needed. The password is never one. */
	using Fields = std::map<std::string, std::string>;
	[[nodiscard]] Fields fieldsOf(const Bookmark& bookmark);
	/** false if there is no host; a damaged port, pin or mode falls back to its default */
	[[nodiscard]] bool fromFields(const Fields& fields, Bookmark& bookmark);
} // namespace sdl::shell
