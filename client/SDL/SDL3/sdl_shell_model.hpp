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

	/** The graphics codecs, as the desktop app's codec list names them (rdp-kit-client
	 * codec_list.py) */
	enum class Codec
	{
		Hevc,
		Av1,
		Av2,
		H264,
		Progressive,
		Rfx
	};

	/** HEVC's bit depth: Automatic names none (the best this client decodes), or 10 or 8 */
	enum class Bits
	{
		Auto,
		Ten,
		Eight
	};

	/** The ONE graphics form the user chose, passed as it is (/gfx:HEVC:i444...): the choice is
	 * the user's and explicit; FreeRDP's own default never decides it. HEVC 4:4:4 at the best
	 * depth is the app's default (Boss Cong, 2026-12-13: "hevc 444 is must"), the form that
	 * keeps coloured text sharp on a phone and on a monitor it drives. */
	struct Graphics
	{
		Codec codec = Codec::Hevc;
		bool i444 = true;
		Bits bits = Bits::Auto;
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
		Graphics graphics;
	};

	/** What this client was built with */
	struct Build
	{
		bool quic = false;
		bool udp = false;
		bool hevc = false;
		bool av1 = false;
		bool av2 = false;
		bool h264 = false;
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

	/** The forms offered in the list, those this build decodes, in the desktop list's order
	 * (HEVC, AV1, AV2, H.264, RemoteFX progressive, RemoteFX; 4:4:4 before 4:2:0) */
	[[nodiscard]] std::vector<Graphics> forms(const Build& build);
	/** Whether the codec has a 4:4:4 and a 4:2:0 form, and a bit depth to choose (HEVC) */
	[[nodiscard]] bool hasColour(Codec codec);
	[[nodiscard]] bool hasBits(Codec codec);
	/** "HEVC 4:4:4", "H.264 4:2:0", "RemoteFX": the codec names are the desktop's, not translated
	 */
	[[nodiscard]] std::string formName(const Graphics& graphics);
	/** "Automatic", "10-bit", "8-bit" in the language */
	[[nodiscard]] std::string bitsName(Bits bits, Lang lang);
	/** What follows /gfx: for the form, as the desktop's gfx_value() writes one row:
	 * HEVC:i444[:10|:8], AV1:i420, AVC444,AVC420 (H.264 4:4:4 keeps 4:2:0 as its own fallback),
	 * progressive, RFX */
	[[nodiscard]] std::string gfxValue(const Graphics& graphics);
	/** The form as kept in the store: <codec>:<i444|i420>:<auto|10|8> (hevc:i444:auto) */
	[[nodiscard]] std::string formWord(const Graphics& graphics);
	[[nodiscard]] bool formOf(const std::string& word, Graphics& graphics);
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

	/** A bookmark as text fields (name, host, port, user, pin, transport, gfx), for the platform's
	 * own store (NSUserDefaults on iOS): no JSON library needed. The password is never one. */
	using Fields = std::map<std::string, std::string>;
	[[nodiscard]] Fields fieldsOf(const Bookmark& bookmark);
	/** false if there is no host; a damaged port, pin, mode or graphics form falls back to its
	 * default (a bookmark saved before the codec choice gets HEVC 4:4:4) */
	[[nodiscard]] bool fromFields(const Fields& fields, Bookmark& bookmark);
} // namespace sdl::shell
