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

#include <freerdp/client.h>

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

	/** One graphics form: a codec, its colour (4:4:4 or 4:2:0) and, for HEVC, its bit depth */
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

	/** "Screens on the server" (/screens-on-server), with the desktop's words. Auto sends no wish,
	 * as on the desktop: with nobody else there the server's one screen takes this device's size,
	 * several stay, and another device's are never touched. */
	enum class ServerScreens
	{
		Auto,
		Make,
		Keep
	};

	/** The remote desktop's size, asked for when a screen is made */
	enum class Size
	{
		Phone, /* this device's shape, lying down */
		W1280,
		W1600,
		W1920
	};

	/** With Size::Phone: how many lines the short side gets, fewer make everything bigger */
	enum class TextSize
	{
		Large,
		Medium,
		Small
	};

	struct Pixels
	{
		uint32_t width = 0;
		uint32_t height = 0;
	};

	/** A row of the codec list: the desktop's list (rdp-kit-client codec_list.py), ticked rows
	 * offered in the list's order and passed by name (/gfx:<the ticked forms>, no hidden
	 * fallback). The phone ticks only forms it decodes in hardware (Boss Cong, 2026-12-13: "all
	 * hardware supported and modern codec, 420 first and 444 later"); AV2 4:4:4, in software, is
	 * listed last and unticked. */
	struct CodecRow
	{
		Graphics form;
		bool on = true;
	};

	/** A saved connection, with the desktop's fields that a phone can use (rdp-kit-client
	 * app.py FIELDS). The password is never one: the system keyring keeps it, or it is asked. */
	struct Bookmark
	{
		std::string name;
		std::string host;
		uint16_t port = 3388;
		std::string user;
		std::string domain;
		/** the RDP server certificate's SHA-256, 64 lowercase hex digits, or empty */
		std::string pin;
		Transport transport = Transport::Auto;
		/** the codec list; empty means the phone's Default order */
		std::vector<CodecRow> codecs;
		bool stats = false;
		bool clipboard = true;
		bool sound = true;
		bool microphone = false;
		bool camera = false;
		/** which of the phone's cameras the server's one is (iOS's uniqueID), empty for the back
		 * one: the editor's pick, or the last one of the session's bar */
		std::string lens;
		/** "(default)", or a FreeRDP log level: OFF FATAL ERROR WARN INFO DEBUG TRACE */
		std::string logLevel = "(default)";
		bool rememberPassword = true;
		/** the last pick of the session's Screens menu: 0 for all, or a screen's number */
		uint32_t screen = 0;
		/** one finger slides the pointer (the bar's Pointer), else it is a touch */
		bool pointer = false;
		ServerScreens serverScreens = ServerScreens::Auto;
		Size size = Size::Phone;
		TextSize textSize = TextSize::Large;
	};

	/** What this client was built with (av1: and the phone decodes in hardware) */
	struct Build
	{
		bool quic = false;
		bool udp = false;
		bool hevc = false;
		bool av1 = false;
		bool av2 = false;
		bool h264 = false;
		bool camera = false;
	};

	/** The language of a BCP 47 tag ("zh-Hans-CN", "ja-JP", "fr-CA"); English for any other */
	[[nodiscard]] Lang langOf(const std::string& tag);

	/** What /transport: takes: auto, quic, tcp+udp, tcp */
	[[nodiscard]] const char* modeWord(Transport mode);
	[[nodiscard]] bool modeOf(const std::string& word, Transport& mode);

	/** The kept words: auto, make, keep; phone, 1280x720, 1600x900, 1920x1080; large, medium,
	 * small */
	[[nodiscard]] const char* serverScreensWord(ServerScreens screens);
	[[nodiscard]] bool serverScreensOf(const std::string& word, ServerScreens& screens);
	[[nodiscard]] const char* sizeWord(Size size);
	[[nodiscard]] bool sizeOf(const std::string& word, Size& size);
	[[nodiscard]] const char* textSizeWord(TextSize size);
	[[nodiscard]] bool textSizeOf(const std::string& word, TextSize& size);

	/** The size a connection asks for.
	 * @param device the device's whole screen, held either way: only its shape counts. Without
	 *               one (0), or with one longer than 4:1, 16:9 */
	[[nodiscard]] Pixels desktopSize(const Bookmark& bookmark, Pixels device);

	/** What the running session asked for */
	struct Asked
	{
		ServerScreens screens = ServerScreens::Auto;
		Size size = Size::Phone;
		Pixels pixels; /* desktopSize()'s */
	};

	/** What the user is told, once, about the server's screens and the size: the desktop app's
	 * words for the same answers, "" when there is nothing to say. Another size is told only to
	 * who picked one, or new screens: with Auto and the phone's shape a server's real monitor is
	 * no surprise.
	 * @param got the session's size once its picture is there
	 * @param screens how many screens the server told: several are a session's own, kept */
	[[nodiscard]] std::string screensNote(CLIENT_SCREENS_ANSWER answer, const Asked& asked,
	                                      Pixels got, size_t screens, Lang lang);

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
	/** The phone's codec list in its Default order: HEVC 4:2:0 10-bit, AV1 4:2:0 (where built),
	 * H.264 4:2:0 (for Microsoft's servers), HEVC 4:4:4 10-bit, all ticked and decoded in
	 * hardware; then AV2 4:4:4 (where built), in software and unticked: the user's own choice.
	 * Never AV1 4:4:4 or H.264 4:4:4. */
	[[nodiscard]] std::vector<CodecRow> defaultCodecs(const Build& build);
	/** The list as kept: the bookmark's rows, or the Default order when it has none */
	[[nodiscard]] std::vector<CodecRow> codecsOf(const Bookmark& bookmark, const Build& build);
	/** A row's name: "HEVC 4:2:0 10-bit", "H.264 4:2:0" (the depth in the language) */
	[[nodiscard]] std::string rowName(const Graphics& graphics, Lang lang);
	/** What follows /gfx: the ticked rows in order, as the desktop's gfx_value() joins them, each
	 * codec once (its first row: the client keeps one form per codec, and refuses two);
	 * "" when none is ticked (Connect refuses) */
	[[nodiscard]] std::string gfxList(const std::vector<CodecRow>& rows);
	/** The list as the desktop's gfx_order keeps it: <id>:<on|off>:<i444|i420>:<auto|10|8>,... */
	[[nodiscard]] std::string orderWord(const std::vector<CodecRow>& rows);
	/** The rows of a gfx_order value: forms this phone does not list are dropped, the listed ones
	 * missing from it are added at the end, unticked; empty or unreadable: the Default order */
	[[nodiscard]] std::vector<CodecRow> orderOf(const std::string& word, const Build& build);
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

	/** The note of a session that failed: "{name}: " and, when the server can't send the ticked
	 * codecs (or stopped sending one), that with what to do; for any other reason
	 * didNotConnect().
	 * @param why the session's end (sdl::session_end::dialogText(): a codec's carries its error
	 *            name)
	 * @param rows the codec list the session started with */
	[[nodiscard]] std::string endedNote(const std::string& name, const std::string& why,
	                                    const std::vector<CodecRow>& rows, Lang lang);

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

	/** The command line of a connection (without the program name). The certificate is checked
	 * before the password leaves the phone (over QUIC before the user name too; over TCP RDP's
	 * first packet names the user, before TLS): with a pin only that certificate passes, without
	 * one the client asks the user on the first connection. No tofu (it would trust the first one
	 * unasked) and no deny: both answer ahead of the client's own certificate callbacks, which
	 * ask, or refuse and say why with the SHA-256 the server showed.
	 * @param device the device's screen, for desktopSize() */
	[[nodiscard]] std::vector<std::string> args(const Bookmark& bookmark,
	                                            const std::string& password, Pixels device);

	/** A bookmark as text fields with the desktop's names (name, host, port, user, domain, pin,
	 * transport, gfx, gfx_order, stats, clipboard, sound, microphone, camera, camera_lens,
	 * log_level, remember_password, screen, finger, screens_on_server, size, text_size;
	 * "true"/"false" for the switches), for the platform's own store: no JSON library needed. The
	 * password is never one. */
	using Fields = std::map<std::string, std::string>;
	[[nodiscard]] Fields fieldsOf(const Bookmark& bookmark);
	/** false if there is no host; a damaged port, pin, mode or codec list falls back to its
	 * default (a bookmark saved before the codec list gets the Default order) */
	[[nodiscard]] bool fromFields(const Fields& fields, Bookmark& bookmark);

	/** Whether a camera's uniqueID can stand in the command line: no comma, quote or control
	 * character */
	[[nodiscard]] bool lensIsGood(const std::string& id);

	/** The log levels the editor offers, "(default)" first (the desktop's LOG_LEVELS) */
	[[nodiscard]] const std::vector<std::string>& logLevels();
} // namespace sdl::shell
