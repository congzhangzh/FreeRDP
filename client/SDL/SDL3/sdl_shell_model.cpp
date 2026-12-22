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

#include <freerdp/config.h>

#include "sdl_shell_model.hpp"
#include "sdl_drawn_pointer.hpp"
#include "sdl_view_screen.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <tuple>
#include <utility>

#include <freerdp/channels/rdpecam.h>
#include <freerdp/codecs.h>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace sdl::shell
{
	using sdl::view::Finger;

	namespace
	{
		using Words = std::array<const char*, 3>; /* zh, ja, fr; English is the key */

		/* Field words: the desktop app's own (rdp-kit-client i18n.py), so the clients say the
		 * same. The last group is new with the phone's list. */
		const std::map<std::string, Words>& table()
		{
			static const std::map<std::string, Words> words = {
				{ "Transport", { "传输方式", "転送方式", "Transport" } },
				{ "Saved connections",
				  { "已保存的连接", "保存済みの接続", "Connexions enregistrées" } },
				{ "Empty connection", { "空白连接", "空の接続", "Connexion vide" } },
				{ "Name", { "名称", "名前", "Nom" } },
				{ "Host", { "主机", "ホスト", "Hôte" } },
				{ "Port", { "端口", "ポート", "Port" } },
				{ "User", { "用户", "ユーザー", "Utilisateur" } },
				{ "Password", { "密码", "パスワード", "Mot de passe" } },
				{ "Connect", { "连接", "接続", "Connecter" } },
				{ "Delete", { "删除", "削除", "Supprimer" } },
				{ "Save", { "保存", "保存", "Enregistrer" } },
				{ "Cancel", { "取消", "キャンセル", "Annuler" } },
				{ "Certificate", { "证书", "証明書", "Certificat" } },
				{ "OK", { "确定", "OK", "OK" } },
				{ "Graphics codec",
				  { "图形编解码器", "グラフィックコーデック", "Codec graphique" } },
				{ "Automatic", { "自动", "自動", "Automatique" } },
				{ "10-bit", { "10 位", "10 ビット", "10 bits" } },
				{ "8-bit", { "8 位", "8 ビット", "8 bits" } },
				/* the second sentence of the desktop list's help line, which the phone's one
				 * choice keeps (its first is about the list's order) */
				{ "4:4:4 keeps coloured text sharp; 10-bit gives smoother gradients.",
				  { "4:4:4 让彩色文字清晰；10 位让渐变更平滑。",
				    "4:4:4 は色付きの文字をくっきりさせ、10 "
				    "ビットはグラデーションをなめらかにします。",
				    "Le 4:4:4 garde le texte en couleur net ; le 10 bits donne des dégradés plus "
				    "doux." } },
				/* new with the phone's list */
				{ "Paste link", { "粘贴链接", "リンクを貼り付け", "Coller le lien" } },
				{ "The server's certificate SHA-256 (optional)",
				  { "服务器证书的 SHA-256（可选）", "サーバー証明書のSHA-256(任意)",
				    "SHA-256 du certificat du serveur (facultatif)" } },
				{ "The clipboard holds no ready link (…#wt=…)",
				  { "剪贴板里没有就绪链接（…#wt=…）",
				    "クリップボードに準備済みリンク(…#wt=…)がありません",
				    "Le presse-papiers ne contient pas de lien prêt (…#wt=…)" } },
				{ "The link has no address (wt=host:port)",
				  { "链接里没有地址（wt=主机:端口）",
				    "リンクにアドレス(wt=ホスト:ポート)がありません",
				    "Le lien n'a pas d'adresse (wt=hôte:port)" } },
				{ "Not a SHA-256: it takes 64 hex digits",
				  { "不是 SHA-256：需要 64 位十六进制数字",
				    "SHA-256ではありません。16進数64桁が必要です",
				    "Ce n'est pas un SHA-256 : il faut 64 chiffres hexadécimaux" } },
				{ "A host is needed", { "需要主机", "ホストが必要です", "Il faut un hôte" } },
				{ "Not a port: 1 to 65535",
				  { "不是端口：1 到 65535", "ポートではありません：1〜65535",
				    "Ce n'est pas un port : de 1 à 65535" } },
			};
			return words;
		}

		const char* pick(Lang lang, const char* en, const Words& other)
		{
			switch (lang)
			{
				case Lang::Zh:
					return other[0];
				case Lang::Ja:
					return other[1];
				case Lang::Fr:
					return other[2];
				case Lang::En:
				default:
					return en;
			}
		}

		std::string replaced(std::string text, const std::string& what, const std::string& with)
		{
			const auto at = text.find(what);
			if (at != std::string::npos)
				text.replace(at, what.size(), with);
			return text;
		}

		std::string lower(std::string text)
		{
			for (auto& c : text)
				c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			return text;
		}

		std::string trimmed(const std::string& text)
		{
			const auto first = text.find_first_not_of(" \t\r\n");
			if (first == std::string::npos)
				return {};
			const auto last = text.find_last_not_of(" \t\r\n");
			return text.substr(first, last - first + 1);
		}

		int hexValue(char c)
		{
			if ((c >= '0') && (c <= '9'))
				return c - '0';
			if ((c >= 'a') && (c <= 'f'))
				return c - 'a' + 10;
			if ((c >= 'A') && (c <= 'F'))
				return c - 'A' + 10;
			return -1;
		}

		/* a URL query value: %XX and '+' for a space (Python's urlencode writes both) */
		std::string unquoted(const std::string& text)
		{
			std::string out;
			for (size_t x = 0; x < text.size(); x++)
			{
				const char c = text[x];
				if (c == '+')
					out += ' ';
				else if ((c == '%') && (x + 2 < text.size()) && (hexValue(text[x + 1]) >= 0) &&
				         (hexValue(text[x + 2]) >= 0))
				{
					out += static_cast<char>(hexValue(text[x + 1]) * 16 + hexValue(text[x + 2]));
					x += 2;
				}
				else
					out += c;
			}
			return out;
		}

		bool portOf(const std::string& text, uint16_t& port)
		{
			if (text.empty() || (text.size() > 5))
				return false;
			unsigned long value = 0;
			for (const char c : text)
			{
				if (!std::isdigit(static_cast<unsigned char>(c)))
					return false;
				value = value * 10 + static_cast<unsigned long>(c - '0');
			}
			if ((value == 0) || (value > 65535))
				return false;
			port = static_cast<uint16_t>(value);
			return true;
		}

		/* host:port, [v6]:port, host, [v6] */
		bool addressOf(const std::string& text, std::string& host, uint16_t& port)
		{
			std::string rest;
			if (!text.empty() && (text.front() == '['))
			{
				const auto close = text.find(']');
				if (close == std::string::npos)
					return false;
				host = text.substr(1, close - 1);
				rest = text.substr(close + 1);
			}
			else
			{
				const auto colon = text.rfind(':');
				host = text.substr(0, colon);
				if (colon != std::string::npos)
					rest = text.substr(colon);
			}
			if (host.empty())
				return false;
			if (rest.empty())
				return true;
			if (rest.front() != ':')
				return false;
			return portOf(rest.substr(1), port);
		}

	} // namespace

	Lang langOf(const std::string& tag)
	{
		const auto low = lower(tag);
		const auto starts = [&](const char* prefix)
		{
			const std::string p = prefix;
			return (low.compare(0, p.size(), p) == 0) &&
			       ((low.size() == p.size()) || (low[p.size()] == '-') || (low[p.size()] == '_'));
		};
		if (starts("zh"))
			return Lang::Zh;
		if (starts("ja"))
			return Lang::Ja;
		if (starts("fr"))
			return Lang::Fr;
		return Lang::En;
	}

	const char* modeWord(Transport mode)
	{
		switch (mode)
		{
			case Transport::Quic:
				return "quic";
			case Transport::TcpUdp:
				return "tcp+udp";
			case Transport::Tcp:
				return "tcp";
			case Transport::Auto:
			default:
				return "auto";
		}
	}

	bool modeOf(const std::string& word, Transport& mode)
	{
		for (const auto m : { Transport::Auto, Transport::Quic, Transport::TcpUdp, Transport::Tcp })
		{
			if (word == modeWord(m))
			{
				mode = m;
				return true;
			}
		}
		return false;
	}

	namespace
	{
		template <typename T, size_t N>
		const char* wordIn(const std::array<std::pair<T, const char*>, N>& words, T value)
		{
			for (const auto& [have, name] : words)
			{
				if (have == value)
					return name;
			}
			return words[0].second;
		}

		template <typename T, size_t N>
		bool valueIn(const std::array<std::pair<T, const char*>, N>& words, const std::string& word,
		             T& value)
		{
			for (const auto& [have, name] : words)
			{
				if (word == name)
				{
					value = have;
					return true;
				}
			}
			return false;
		}

		constexpr std::array<std::pair<ServerScreens, const char*>, 3> serverScreensWords = {
			{ { ServerScreens::Auto, "auto" },
			  { ServerScreens::Make, "make" },
			  { ServerScreens::Keep, "keep" } }
		};
		constexpr std::array<std::pair<Size, const char*>, 4> sizeWords = {
			{ { Size::Phone, "phone" },
			  { Size::W1280, "1280x720" },
			  { Size::W1600, "1600x900" },
			  { Size::W1920, "1920x1080" } }
		};
		constexpr std::array<std::pair<TextSize, const char*>, 3> textSizeWords = {
			{ { TextSize::Large, "large" },
			  { TextSize::Medium, "medium" },
			  { TextSize::Small, "small" } }
		};
	} // namespace

	const char* serverScreensWord(ServerScreens screens)
	{
		return wordIn(serverScreensWords, screens);
	}

	bool serverScreensOf(const std::string& word, ServerScreens& screens)
	{
		return valueIn(serverScreensWords, word, screens);
	}

	const char* sizeWord(Size size)
	{
		return wordIn(sizeWords, size);
	}

	bool sizeOf(const std::string& word, Size& size)
	{
		return valueIn(sizeWords, word, size);
	}

	const char* textSizeWord(TextSize size)
	{
		return wordIn(textSizeWords, size);
	}

	bool textSizeOf(const std::string& word, TextSize& size)
	{
		return valueIn(textSizeWords, word, size);
	}

	Pixels desktopSize(const Bookmark& bookmark, Pixels device)
	{
		switch (bookmark.size)
		{
			case Size::W1280:
				return { 1280, 720 };
			case Size::W1600:
				return { 1600, 900 };
			case Size::W1920:
				return { 1920, 1080 };
			case Size::Phone:
			default:
				break;
		}
		uint64_t across = std::max(device.width, device.height);
		uint64_t down = std::min(device.width, device.height);
		if ((down == 0) || (across > down * 4))
		{
			across = 16;
			down = 9;
		}
		const uint32_t height = (bookmark.textSize == TextSize::Small)    ? 1080
		                        : (bookmark.textSize == TextSize::Medium) ? 900
		                                                                  : 720;
		/* the nearest multiple of 4: even, as every server needs it, and some round to 4 */
		const uint64_t width = ((height * across + down * 2) / (down * 4)) * 4;
		return { static_cast<uint32_t>(width), height };
	}

	std::string screensNote(CLIENT_SCREENS_ANSWER answer, const Asked& asked, Pixels got,
	                        size_t screens, Lang lang)
	{
		const bool forced = asked.screens != ServerScreens::Auto;
		switch (answer)
		{
			case CLIENT_SCREENS_OTHER_DEVICE:
				return pick(
				    lang,
				    "Another device is using these screens, so they were not changed. To make new "
				    "ones, disconnect it and connect again.",
				    { "另一台设备正在使用这些屏幕，所以没有改动。要新建屏幕，请先断开那台设备，再重"
				      "新"
				      "连接。",
				      "別の端末がこれらの画面を使用中のため、変更していません。新しく作るには、その"
				      "端末"
				      "を切断してから接続し直してください。",
				      "Un autre appareil utilise ces écrans ; ils n'ont pas été modifiés. Pour en "
				      "créer de nouveaux, déconnectez-le, puis reconnectez-vous." });
			case CLIENT_SCREENS_REAL:
				return pick(lang,
				            "This computer shows its real monitors, so new screens can't be made.",
				            { "这台电脑显示的是真实显示器，无法新建屏幕。",
				              "このコンピューターは実際のモニターを表示しているため、新しい画面は作"
				              "れません。",
				              "Cet ordinateur affiche ses vrais écrans ; impossible d'en créer de "
				              "nouveaux." });
			case CLIENT_SCREENS_VIEW_ONLY:
				return pick(lang, "This connection is view only, so it can't change the screens.",
				            { "此连接仅供查看，不能更改屏幕。",
				              "この接続は表示専用のため、画面を変更できません。",
				              "Cette connexion est en lecture seule ; elle ne peut pas modifier "
				              "les écrans." });
			case CLIENT_SCREENS_TOO_OLD:
				if (!forced)
					return "";
				return pick(
				    lang,
				    "This server is too old for this choice and used its own rule. The screens may "
				    "have changed.",
				    { "服务器版本太旧，不支持此选项，已按自己的规则处理，屏幕可能已改变。",
				      "このサーバーは古く、この設定に対応していません。サーバー側の規則で処理したた"
				      "め、"
				      "画面が変わった可能性があります。",
				      "Ce serveur est trop ancien pour ce choix et a suivi sa propre règle. Les "
				      "écrans ont peut-être changé." });
			case CLIENT_SCREENS_UNKNOWN_SERVER:
				if (forced)
					return pick(
					    lang,
					    "This server doesn't know this choice and decides about the screens "
					    "itself.",
					    { "此服务器不支持此选项，屏幕由它自己决定。",
					      "このサーバーはこの設定に対応していません。画面はサーバーが決めます。",
					      "Ce serveur ne connaît pas ce choix ; il gère lui-même les écrans." });
				break;
			case CLIENT_SCREENS_NOTHING:
				if (forced)
					return "";
				break;
			case CLIENT_SCREENS_MADE:
				break;
			case CLIENT_SCREENS_KEPT: /* as asked: another size is no surprise */
			case CLIENT_SCREENS_WAITING:
			case CLIENT_SCREENS_UNKNOWN_ANSWER:
			default:
				return "";
		}
		if (!forced && (asked.size == Size::Phone))
			return "";
		/* a server may round a side: that is the size asked for */
		const auto alike = [](uint32_t a, uint32_t b)
		{ return (std::max(a, b) - std::min(a, b)) < 8; };
		if ((screens > 1) || (got.width == 0) || (got.height == 0) ||
		    (alike(asked.pixels.width, got.width) && alike(asked.pixels.height, got.height)))
			return "";
		const std::string form =
		    pick(lang, "This server can't make that size. You see {w} × {h}.",
		         { "此服务器无法使用该大小，当前为 {w} × {h}。",
		           "このサーバーではそのサイズにできません。現在は {w} × {h} です。",
		           "Ce serveur ne peut pas utiliser cette taille. Taille actuelle : {w} × {h}." });
		return replaced(replaced(form, "{w}", std::to_string(got.width)), "{h}",
		                std::to_string(got.height));
	}

	std::string word(const std::string& english, Lang lang)
	{
		const auto& words = table();
		const auto it = words.find(english);
		if (it == words.end())
			return english;
		return pick(lang, english.c_str(), it->second);
	}

	/* The transport words are the desktop app's (rdp-kit-client 20261213.1.post1, from its
	 * commit 2a59c9f), word for word, so every client says the same. */
	std::string label(Transport mode, Lang lang)
	{
		switch (mode)
		{
			case Transport::Quic:
				return pick(lang, "QUIC only", { "仅 QUIC", "QUICのみ", "QUIC seulement" });
			case Transport::TcpUdp:
				return pick(lang, "TCP + UDP", { "TCP + UDP", "TCP + UDP", "TCP + UDP" });
			case Transport::Tcp:
				return pick(lang, "TCP only", { "仅 TCP", "TCPのみ", "TCP seulement" });
			case Transport::Auto:
			default:
				return pick(lang, "Auto", { "自动", "自動", "Auto" });
		}
	}

	std::string help(Transport mode, Lang lang)
	{
		switch (mode)
		{
			case Transport::Quic:
				return pick(
				    lang,
				    "QUIC only, never TCP: when QUIC can't connect, the connection ends and says "
				    "why. Only our Linux server installed with --enable-quic offers it. It needs a "
				    "direct connection, not SSH or a proxy.",
				    { "只用 QUIC，绝不用 TCP：QUIC 连不上时，连接结束并说明原因。只有用 "
				      "--enable-quic 安装的我们的 Linux 服务器提供它。它需要直接连接，不能经过 SSH "
				      "或代理。",
				      "QUICのみで、TCPは使いません。QUICで接続できないときは、理由を示して接続を終"
				      "えます。対応しているのは、--enable-quic付きでインストールした私たちのLinuxサ"
				      "ーバーだけです。SSHやプロキシ経由ではなく、直接の接続が必要です。",
				      "QUIC seulement, jamais le TCP : si QUIC ne peut pas se connecter, la "
				      "connexion s'arrête et dit pourquoi. Seul notre serveur Linux installé avec "
				      "--enable-quic le propose. Il faut une connexion directe, ni SSH ni "
				      "proxy." });
			case Transport::TcpUdp:
				return pick(
				    lang,
				    "TCP with RDP's UDP channel, never QUIC: when the server offers no UDP, the "
				    "connection ends and says why. Windows' own Remote Desktop offers it, and so "
				    "does our Linux server installed with --udp. If UDP drops, the client "
				    "reconnects.",
				    { "TCP 加上 RDP 的 UDP 通道，绝不用 QUIC：服务器不提供 UDP "
				      "时，连接结束并说明原因。Windows 自带的远程桌面提供它，用 --udp 安装的我们的 "
				      "Linux 服务器也提供。UDP 断了时，客户端会重新连接。",
				      "TCPとRDPのUDPチャネルを使い、QUICは使いません。サーバーがUDPに対応していな"
				      "いときは、理由を示して接続を終えます。対応しているのは、Windows自身のリモー"
				      "ト"
				      "デスクトップと、--"
				      "udp付きでインストールした私たちのLinuxサーバーです。UDPが切"
				      "れると、クライアントは再接続します。",
				      "Le TCP avec le canal UDP de RDP, jamais QUIC : si le serveur ne propose pas "
				      "l'UDP, la connexion s'arrête et dit pourquoi. Le Bureau à distance de "
				      "Windows "
				      "le propose, ainsi que notre serveur Linux installé avec --udp. Si l'UDP "
				      "tombe, "
				      "le client se reconnecte." });
			case Transport::Tcp:
				return pick(
				    lang,
				    "TCP only: no QUIC, no UDP. It works everywhere, also through SSH or a "
				    "proxy.",
				    { "只用 TCP：不用 QUIC，也不用 UDP。在任何地方都能用，经过 SSH "
				      "或代理也可以。",
				      "TCPのみで、QUICもUDPも使いません。どこでも使え、SSHやプロキシ経由で"
				      "も使えます。",
				      "Le TCP seulement : ni QUIC, ni UDP. Il marche partout, aussi par SSH "
				      "ou par un proxy." });
			case Transport::Auto:
			default:
				return pick(
				    lang,
				    "QUIC first; when it gives no answer in 5 s, TCP, with UDP when the "
				    "server offers it. Running says which one it got, and why.",
				    { "先用 QUIC；5 秒内没有回应时改用 TCP，服务器提供 UDP "
				      "时一并使用。运行列表会显示用的是哪一种，以及原因。",
				      "まずQUICを使い、5秒以内に応答がなければTCPにします(サーバーが対応して"
				      "いればUDPも)。どれを使ったか、その理由は実行中の一覧に表示されます。",
				      "QUIC d'abord ; sans réponse en 5 s, le TCP, avec l'UDP si le serveur le "
				      "propose. La liste des sessions dit lequel a été pris, et pourquoi." });
		}
	}

	Build thisBuild()
	{
		Build build;
#if defined(WITH_QUIC)
		build.quic = true;
#endif
#if defined(WITH_RDPEUDP)
		build.udp = true;
#endif
#if defined(WITH_GFX_AZURE)
		build.hevc = true;
#endif
#if defined(WITH_GFX_AV1) && defined(__APPLE__) && TARGET_OS_IPHONE
		/* only in hardware, which the older phones lack: not listed there */
		static const bool hardware =
		    freerdp_codec_supported(nullptr, FREERDP_CODEC_AV1_I420, FALSE) != FALSE;
		build.av1 = hardware;
#elif defined(WITH_GFX_AV1)
		build.av1 = true;
#endif
#if defined(WITH_GFX_AV2) && defined(__APPLE__) && TARGET_OS_IPHONE
		/* the list's one AV2 form is 4:4:4, which not every AV2 decoder has (dav2d) */
		static const bool av2 =
		    freerdp_codec_supported(nullptr, FREERDP_CODEC_AV2_I444, FALSE) != FALSE;
		build.av2 = av2;
#elif defined(WITH_GFX_AV2)
		build.av2 = true;
#endif
#if defined(CHANNEL_RDPECAM_CLIENT)
		build.camera = true;
#endif
		build.h264 = true; /* the GFX channel leaves AVC out where nothing decodes it */
		return build;
	}

	namespace
	{
		struct CodecInfo
		{
			Codec codec;
			const char* id;   /* the desktop's codec_list.py ids */
			const char* name; /* and its NAMES */
		};
		constexpr std::array<CodecInfo, 6> kCodecs = { {
			{ Codec::Hevc, "hevc", "HEVC" },
			{ Codec::Av1, "av1", "AV1" },
			{ Codec::Av2, "av2", "AV2" },
			{ Codec::H264, "h264", "H.264" },
			{ Codec::Progressive, "progressive", "RemoteFX progressive" },
			{ Codec::Rfx, "rfx", "RemoteFX" },
		} };

		const CodecInfo& infoOf(Codec codec)
		{
			for (const auto& info : kCodecs)
				if (info.codec == codec)
					return info;
			return kCodecs[0];
		}

		bool built(Codec codec, const Build& build)
		{
			switch (codec)
			{
				case Codec::Hevc:
					return build.hevc;
				case Codec::Av1:
					return build.av1;
				case Codec::Av2:
					return build.av2;
				case Codec::H264:
					return build.h264;
				default:
					return true;
			}
		}
	} // namespace

	bool hasColour(Codec codec)
	{
		return (codec == Codec::Hevc) || (codec == Codec::Av1) || (codec == Codec::Av2) ||
		       (codec == Codec::H264);
	}

	bool hasBits(Codec codec)
	{
		return codec == Codec::Hevc;
	}

	std::vector<Graphics> forms(const Build& build)
	{
		std::vector<Graphics> out;
		for (const auto& info : kCodecs)
		{
			if (!built(info.codec, build))
				continue;
			out.push_back({ info.codec, true, Bits::Auto });
			if (hasColour(info.codec))
				out.push_back({ info.codec, false, Bits::Auto });
		}
		return out;
	}

	std::string formName(const Graphics& graphics)
	{
		std::string name = infoOf(graphics.codec).name;
		if (hasColour(graphics.codec))
			name += graphics.i444 ? " 4:4:4" : " 4:2:0";
		return name;
	}

	std::string bitsName(Bits bits, Lang lang)
	{
		switch (bits)
		{
			case Bits::Ten:
				return word("10-bit", lang);
			case Bits::Eight:
				return word("8-bit", lang);
			default:
				return word("Automatic", lang);
		}
	}

	std::string gfxValue(const Graphics& graphics)
	{
		const std::string chroma = graphics.i444 ? "i444" : "i420";
		switch (graphics.codec)
		{
			case Codec::Hevc:
				return "HEVC:" + chroma +
				       ((graphics.bits == Bits::Ten)     ? ":10"
				        : (graphics.bits == Bits::Eight) ? ":8"
				                                         : "");
			case Codec::Av1:
				return "AV1:" + chroma;
			case Codec::Av2:
				return "AV2:" + chroma;
			case Codec::H264:
				return graphics.i444 ? "AVC444,AVC420" : "AVC420";
			case Codec::Progressive:
				return "progressive";
			case Codec::Rfx:
			default:
				return "RFX";
		}
	}

	std::string formWord(const Graphics& graphics)
	{
		const char* bits = (graphics.bits == Bits::Ten)     ? "10"
		                   : (graphics.bits == Bits::Eight) ? "8"
		                                                    : "auto";
		return std::string(infoOf(graphics.codec).id) + (graphics.i444 ? ":i444:" : ":i420:") +
		       bits;
	}

	bool formOf(const std::string& word, Graphics& graphics)
	{
		const auto a = word.find(':');
		const auto b = (a == std::string::npos) ? a : word.find(':', a + 1);
		if (b == std::string::npos)
			return false;
		const std::string id = word.substr(0, a);
		const std::string chroma = word.substr(a + 1, b - a - 1);
		const std::string bits = word.substr(b + 1);
		Graphics out;
		bool found = false;
		for (const auto& info : kCodecs)
			if (id == info.id)
			{
				out.codec = info.codec;
				found = true;
			}
		if (!found || ((chroma != "i444") && (chroma != "i420")))
			return false;
		if (bits == "auto")
			out.bits = Bits::Auto;
		else if (bits == "10")
			out.bits = Bits::Ten;
		else if (bits == "8")
			out.bits = Bits::Eight;
		else
			return false;
		/* a form without colour or depth is kept in its one shape */
		out.i444 = !hasColour(out.codec) || (chroma == "i444");
		if (!hasBits(out.codec))
			out.bits = Bits::Auto;
		graphics = out;
		return true;
	}

	namespace
	{
		bool sameForm(const Graphics& a, const Graphics& b)
		{
			return (a.codec == b.codec) && (a.i444 == b.i444) && (a.bits == b.bits);
		}
	} // namespace

	std::vector<CodecRow> defaultCodecs(const Build& build)
	{
		std::vector<CodecRow> out;
		if (build.hevc)
			out.push_back({ { Codec::Hevc, false, Bits::Ten }, true });
		if (build.av1)
			out.push_back({ { Codec::Av1, false, Bits::Auto }, true });
		if (build.h264)
			out.push_back({ { Codec::H264, false, Bits::Auto }, true });
		if (build.hevc)
			out.push_back({ { Codec::Hevc, true, Bits::Ten }, true });
		/* in software: only for who ticks it */
		if (build.av2)
			out.push_back({ { Codec::Av2, true, Bits::Auto }, false });
		return out;
	}

	std::vector<CodecRow> codecsOf(const Bookmark& bookmark, const Build& build)
	{
		return bookmark.codecs.empty() ? defaultCodecs(build) : bookmark.codecs;
	}

	std::string rowName(const Graphics& graphics, Lang lang)
	{
		std::string name = formName(graphics);
		if (hasBits(graphics.codec) && (graphics.bits != Bits::Auto))
			name += " " + bitsName(graphics.bits, lang);
		return name;
	}

	/* The ticked rows the server is told of: each codec once, its first form (gfxList()) */
	static std::vector<Graphics> asked(const std::vector<CodecRow>& rows)
	{
		std::vector<Graphics> out;
		for (const auto& row : rows)
		{
			const bool have = std::any_of(out.begin(), out.end(), [&](const Graphics& form)
			                              { return form.codec == row.form.codec; });
			if (row.on && !have)
				out.push_back(row.form);
		}
		return out;
	}

	std::string gfxList(const std::vector<CodecRow>& rows)
	{
		std::string out;
		std::set<std::string> named;
		for (const auto& row : rows)
		{
			if (!row.on)
				continue;
			std::istringstream values(gfxValue(row.form));
			for (std::string value; std::getline(values, value, ',');)
			{
				/* the client keeps one form per codec, and refuses a codec named twice: the
				 * first one the user put */
				if (!named.insert(value.substr(0, value.find(':'))).second)
					continue;
				if (!out.empty())
					out += ",";
				out += value;
			}
		}
		return out;
	}

	std::string orderWord(const std::vector<CodecRow>& rows)
	{
		std::string out;
		for (const auto& row : rows)
		{
			const std::string form = formWord(row.form);
			const auto colon = form.find(':');
			if (!out.empty())
				out += ",";
			out += form.substr(0, colon) + (row.on ? ":on" : ":off") + form.substr(colon);
		}
		return out;
	}

	std::vector<CodecRow> orderOf(const std::string& word, const Build& build)
	{
		const auto listed = defaultCodecs(build);
		std::vector<CodecRow> out;
		size_t start = 0;
		while (start < word.size())
		{
			auto end = word.find(',', start);
			if (end == std::string::npos)
				end = word.size();
			const std::string item = word.substr(start, end - start);
			start = end + 1;
			/* <id>:<on|off>:<chroma>:<bits> */
			const auto a = item.find(':');
			const auto b = (a == std::string::npos) ? a : item.find(':', a + 1);
			if (b == std::string::npos)
				continue;
			const std::string state = item.substr(a + 1, b - a - 1);
			Graphics form;
			if (((state != "on") && (state != "off")) ||
			    !formOf(item.substr(0, a) + item.substr(b), form))
				continue;
			const bool isListed = std::any_of(listed.begin(), listed.end(), [&](const CodecRow& row)
			                                  { return sameForm(row.form, form); });
			const bool seen = std::any_of(out.begin(), out.end(), [&](const CodecRow& row)
			                              { return sameForm(row.form, form); });
			if (isListed && !seen)
				out.push_back({ form, state == "on" });
		}
		if (out.empty())
			return listed;
		for (const auto& row : listed)
			if (std::none_of(out.begin(), out.end(),
			                 [&](const CodecRow& have) { return sameForm(have.form, row.form); }))
				out.push_back({ row.form, false });
		return out;
	}

	const std::vector<std::string>& logLevels()
	{
		static const std::vector<std::string> levels = { "(default)", "OFF",  "FATAL", "ERROR",
			                                             "WARN",      "INFO", "DEBUG", "TRACE" };
		return levels;
	}

	std::string refusal(Transport mode, const Build& build, Lang lang)
	{
		if ((mode == Transport::Quic) && !build.quic)
			return pick(lang,
			            "This client was built without QUIC, so QUIC only can't connect. Choose "
			            "another transport, or another client.",
			            { "这个客户端构建时没有包含 QUIC，所以“仅 QUIC”无法连接。请选择其他传输方"
			              "式，或其他客户端。",
			              "このクライアントはQUICなしでビルドされているため、「QUICのみ」では接続で"
			              "きません。別の転送方式か、別のクライアントを選んでください。",
			              "Ce client a été compilé sans QUIC : QUIC seulement ne peut pas se "
			              "connecter. Choisissez un autre transport, ou un autre client." });
		if ((mode == Transport::TcpUdp) && !build.udp)
			return pick(lang,
			            "This client was built without UDP, so TCP + UDP can't connect. Choose "
			            "another transport, or another client.",
			            { "这个客户端构建时没有包含 UDP，所以“TCP + UDP”无法连接。请选择其他传输方"
			              "式，或其他客户端。",
			              "このクライアントはUDPなしでビルドされているため、「TCP + "
			              "UDP」では接続できません。別の転送方式か、別のクライアントを選んでくださ"
			              "い。",
			              "Ce client a été compilé sans UDP : TCP + UDP ne peut pas se connecter. "
			              "Choisissez un autre transport, ou un autre client." });
		return {};
	}

	std::string didNotConnect(const std::string& name, const std::string& why, Lang lang)
	{
		const std::string form =
		    pick(lang, "{name}: it did not connect: {why}",
		         { "{name}：没有连接：{why}", "{name}: 接続しませんでした: {why}",
		           "{name} : pas de connexion : {why}" });
		return replaced(replaced(form, "{name}", name), "{why}", why);
	}

	/* "HEVC 4:2:0 10-bit or H.264 4:2:0", the names as the list shows them */
	static std::string namesOf(const std::vector<Graphics>& forms, Lang lang)
	{
		const std::string comma = pick(lang, ", ", { "、", "、", ", " });
		const std::string last = pick(lang, " or ", { " 或 ", "、", " ni " });
		std::string out;
		for (size_t i = 0; i < forms.size(); i++)
		{
			if (i > 0)
				out += (i + 1 == forms.size()) ? last : comma;
			out += rowName(forms.at(i), lang);
		}
		return out;
	}

	/* The codec of the engine's words ("HEVC 4:2:0", "AVC420", "AV1", "progressive") */
	static std::optional<Codec> codecIn(const std::string& words)
	{
		const std::array<std::pair<const char*, Codec>, 6> names = { { { "HEVC", Codec::Hevc },
			                                                           { "AV1", Codec::Av1 },
			                                                           { "AV2", Codec::Av2 },
			                                                           { "AVC4", Codec::H264 },
			                                                           { "RemoteFX", Codec::Rfx },
			                                                           { "progressive",
			                                                             Codec::Progressive } } };
		for (const auto& [name, codec] : names)
		{
			if (words.rfind(name, 0) == 0)
				return codec;
		}
		return std::nullopt;
	}

	/* Why a codec ended the session, with what to do; "" for any other end. The sentences are
	 * the ones of libfreerdp/gdi/gfx.c (gdi_strict_end()) */
	static std::string codecEnd(const std::string& why, const std::vector<CodecRow>& rows,
	                            Lang lang)
	{
		const auto forms = asked(rows);
		if ((why.find("ERRCONNECT_GFX_CODEC_STRICT") == std::string::npos) || forms.empty())
			return {};

		const std::string switched = "The server switched from ";
		const auto from = why.find(switched);
		if (from != std::string::npos)
		{
			const auto start = from + switched.size();
			const std::string was = why.substr(start, why.find(" to ", start) - start);
			const auto codec = codecIn(was);
			const auto it = std::find_if(forms.begin(), forms.end(), [&](const Graphics& form)
			                             { return codec && (form.codec == *codec); });
			/* several joined: no picture came in any of them, as below */
			if ((it != forms.end()) && (was.find(" or ") == std::string::npos))
				return replaced(
				    pick(lang,
				         "The server stopped sending {codec}, so the app disconnected. Connect "
				         "again, or tick another codec in Edit.",
				         { "服务器不再发送 {codec}，应用已断开连接。请重新连接，或在“编辑”中勾选其"
				           "他编解码器。",
				           "サーバーが {codec} の送信をやめたため、アプリは接続を切断しました。"
				           "もう一度接続するか、「編集」で別のコーデックをチェックしてください。",
				           "Le serveur a cessé d'envoyer {codec} : l'app s'est déconnectée. "
				           "Reconnectez-vous, ou cochez un autre codec dans Modifier." }),
				    "{codec}", rowName(*it, lang));
		}
		else if ((why.find("This server can't send ") == std::string::npos) &&
		         (why.find("This server doesn't send ") == std::string::npos))
			return {}; /* this phone can't decode it: not the server's doing */

		if (orderWord(rows) == orderWord(defaultCodecs(thisBuild())))
			return pick(lang, "This server can't send any codec in the Default order.",
			            { "这台服务器无法发送“默认顺序”中的任何编解码器。",
			              "このサーバーは「既定の順序」のコーデックをどれも送信できません。",
			              "Ce serveur ne peut envoyer aucun des codecs de l'Ordre par défaut." });
		return replaced(
		    pick(lang,
		         "This server can't send {codecs}. In Edit, tick another codec or choose Default "
		         "order.",
		         { "这台服务器无法发送 "
		           "{codecs}。请在“编辑”中勾选其他编解码器，或选择“默认顺序”。",
		           "このサーバーは {codecs} を送信できません。"
		           "「編集」で別のコーデックをチェックするか、「既定の順序」を選んでください。",
		           "Ce serveur ne peut pas envoyer {codecs}. Dans Modifier, cochez un autre codec "
		           "ou choisissez Ordre par défaut." }),
		    "{codecs}", namesOf(forms, lang));
	}

	std::string endedNote(const std::string& name, const std::string& why,
	                      const std::vector<CodecRow>& rows, Lang lang)
	{
		const auto codec = codecEnd(why, rows, lang);
		if (codec.empty())
			return didNotConnect(name, why, lang);
		return name + pick(lang, ": ", { "：", ": ", " : " }) + codec;
	}

	std::string certNotPinned(const std::string& sha256, Lang lang)
	{
		const std::string form = pick(
		    lang,
		    "The server showed a certificate other than the one pinned for it (its SHA-256: "
		    "{sha}). Your password was not sent. If its certificate changed on purpose, paste "
		    "its new ready link.",
		    { "服务器出示的证书不是为它固定的那个（其 SHA-256："
		      "{sha}）。密码没有发送。如果它的证书是有意更换的，请粘贴它新的就绪链接。",
		      "サーバーが示した証明書は、固定された証明書ではありません(そのSHA-256: "
		      "{sha})。パスワードは送信されていません。"
		      "証明書を意図して変えた場合は、新しい準備済みリンクを貼り付けてください。",
		      "Le serveur a présenté un autre certificat que celui épinglé pour lui (son SHA-256 : "
		      "{sha}). Votre mot de passe n'a pas été envoyé. Si son certificat a changé "
		      "volontairement, collez son nouveau lien prêt." });
		return replaced(form, "{sha}", sha256);
	}

	std::string certChanged(const std::string& was, const std::string& now, Lang lang)
	{
		const std::string form = pick(
		    lang,
		    "The server's certificate changed since it was first trusted (SHA-256 then: {was}; "
		    "now: {now}). Your password was not sent. If it changed on purpose, paste its ready "
		    "link, "
		    "which carries the new one.",
		    { "服务器的证书自首次信任以来已经改变（当时的 SHA-256：{was}；现在："
		      "{now}）。密码没有发送。如果是有意更换的，请粘贴它的就绪链接，其中带有新的"
		      "证书。",
		      "サーバーの証明書が、最初に信頼したときから変わっています(当時のSHA-256: "
		      "{was}、現在: "
		      "{now})"
		      "。パスワードは送信されていません。意図して変えた場合は、新しい証明書を含む準備済みリ"
		      "ン"
		      "クを貼り付けてください。",
		      "Le certificat du serveur a changé depuis la première confiance (SHA-256 alors : "
		      "{was} ; maintenant : {now}). Votre mot de passe n'a pas été envoyé. S'il a changé "
		      "volontairement, collez son lien prêt, qui porte le nouveau." });
		return replaced(replaced(form, "{was}", was), "{now}", now);
	}

	std::string title(const Bookmark& bookmark)
	{
		return bookmark.name.empty() ? bookmark.host : bookmark.name;
	}

	bool normalPin(const std::string& text, std::string& pin)
	{
		std::string hex;
		for (const char c : trimmed(text))
		{
			if (c == ':')
				continue;
			if (hexValue(c) < 0)
				return false;
			hex += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		}
		if (!hex.empty() && (hex.size() != 64))
			return false;
		pin = hex;
		return true;
	}

	bool parseLink(const std::string& text, Bookmark& bookmark, std::string& why)
	{
		const auto link = trimmed(text);
		std::string fragment;
		const auto hash = link.find('#');
		if (hash != std::string::npos)
			fragment = link.substr(hash + 1);
		else if (link.compare(0, 3, "wt=") == 0)
			fragment = link;
		else
		{
			why = "The clipboard holds no ready link (…#wt=…)";
			return false;
		}

		Bookmark out;
		bool address = false;
		std::string pinText;
		size_t start = 0;
		while (start <= fragment.size())
		{
			const auto end = std::min(fragment.find('&', start), fragment.size());
			const auto part = fragment.substr(start, end - start);
			start = end + 1;
			const auto eq = part.find('=');
			if (eq == std::string::npos)
				continue;
			const auto key = part.substr(0, eq);
			const auto value = unquoted(part.substr(eq + 1));
			if (key == "wt")
			{
				if (!addressOf(value, out.host, out.port))
				{
					why = "The link has no address (wt=host:port)";
					return false;
				}
				address = true;
			}
			else if (key == "pin")
				pinText = value;
			else if (key == "user")
				out.user = value;
			/* hashes: the WebTransport certificates, a browser's business */
		}
		/* the address first: without it nothing else helps */
		if (!address)
		{
			why = "The link has no address (wt=host:port)";
			return false;
		}
		if (!normalPin(pinText, out.pin))
		{
			why = "Not a SHA-256: it takes 64 hex digits";
			return false;
		}
		out.name = out.host;
		bookmark = out;
		return true;
	}

	std::vector<std::string> args(const Bookmark& bookmark, const std::string& password,
	                              Pixels device)
	{
		std::vector<std::string> out;
		const bool v6 = bookmark.host.find(':') != std::string::npos;
		out.push_back("/v:" + (v6 ? "[" + bookmark.host + "]" : bookmark.host));
		out.push_back("/port:" + std::to_string(bookmark.port));
		if (!bookmark.user.empty())
			out.push_back("/u:" + bookmark.user);
		if (!bookmark.domain.empty())
			out.push_back("/d:" + bookmark.domain);
		if (!password.empty())
			out.push_back("/p:" + password);
		if (!bookmark.pin.empty())
			out.push_back("/cert:fingerprint:sha256:" + bookmark.pin);
		out.push_back(std::string("/transport:") + modeWord(bookmark.transport));
		/* the ticked codecs and nothing else: the list is kept, never swapped for another
		 * codec (the desktop's +gfx-codec-strict) */
		out.push_back("/gfx:" + gfxList(codecsOf(bookmark, thisBuild())));
		out.emplace_back("+gfx-codec-strict");
		/* the server makes a screen of that size, unless a session is there and keeps its own */
		const auto size = desktopSize(bookmark, device);
		out.push_back("/size:" + std::to_string(size.width) + "x" + std::to_string(size.height));
		if (bookmark.serverScreens != ServerScreens::Auto)
			out.push_back(std::string("/screens-on-server:") +
			              serverScreensWord(bookmark.serverScreens));
		/* the screen it showed last, on this phone only */
		out.push_back("/sdl-screen:" + sdl::view::screenWord(bookmark.screen));
		out.push_back("/sdl-finger:" +
		              sdl::view::fingerWord(bookmark.pointer ? Finger::Pointer : Finger::Touch));
		if (bookmark.stats)
		{
			out.emplace_back("+sdl-info");
			out.emplace_back("+astats");
		}
		out.emplace_back(bookmark.clipboard ? "+clipboard" : "-clipboard");
		if (bookmark.sound)
			out.emplace_back("/sound");
		if (bookmark.microphone)
			out.emplace_back("/microphone");
		if (bookmark.camera && thisBuild().camera)
			out.push_back("/dvc:rdpecam" + (bookmark.lens.empty()
			                                    ? std::string()
			                                    : "," RDPECAM_LENS_ARG + bookmark.lens));
		if (bookmark.logLevel != "(default)")
			out.push_back("/log-level:" + bookmark.logLevel);
		return out;
	}

	bool lensIsGood(const std::string& id)
	{
		return std::none_of(
		    id.begin(), id.end(), [](char c)
		    { return (static_cast<unsigned char>(c) < 0x20) || (c == ',') || (c == '"'); });
	}

	Fields fieldsOf(const Bookmark& bookmark)
	{
		const auto yes = [](bool on) { return std::string(on ? "true" : "false"); };
		const auto rows = codecsOf(bookmark, thisBuild());
		return { { "name", bookmark.name },
			     { "host", bookmark.host },
			     { "port", std::to_string(bookmark.port) },
			     { "user", bookmark.user },
			     { "domain", bookmark.domain },
			     { "pin", bookmark.pin },
			     { "transport", modeWord(bookmark.transport) },
			     { "gfx", gfxList(rows) },
			     { "gfx_order", orderWord(rows) },
			     { "stats", yes(bookmark.stats) },
			     { "clipboard", yes(bookmark.clipboard) },
			     { "sound", yes(bookmark.sound) },
			     { "microphone", yes(bookmark.microphone) },
			     { "camera", yes(bookmark.camera) },
			     { "camera_lens", bookmark.lens },
			     { "log_level", bookmark.logLevel },
			     { "remember_password", yes(bookmark.rememberPassword) },
			     { "screen", sdl::view::screenWord(bookmark.screen) },
			     { "finger",
			       sdl::view::fingerWord(bookmark.pointer ? Finger::Pointer : Finger::Touch) },
			     { "screens_on_server", serverScreensWord(bookmark.serverScreens) },
			     { "size", sizeWord(bookmark.size) },
			     { "text_size", textSizeWord(bookmark.textSize) } };
	}

	bool fromFields(const Fields& fields, Bookmark& bookmark)
	{
		const auto get = [&](const char* key)
		{
			const auto it = fields.find(key);
			return (it == fields.end()) ? std::string() : it->second;
		};
		/* a switch keeps its default unless the field says otherwise */
		const auto flag = [&](const char* key, bool& value)
		{
			const auto text = get(key);
			if (text == "true")
				value = true;
			else if (text == "false")
				value = false;
		};
		Bookmark out;
		out.name = get("name");
		out.host = trimmed(get("host"));
		out.user = get("user");
		out.domain = trimmed(get("domain"));
		if (!normalPin(get("pin"), out.pin))
			out.pin.clear();
		if (!modeOf(get("transport"), out.transport))
			out.transport = Transport::Auto;
		out.codecs = orderOf(get("gfx_order"), thisBuild());
		flag("stats", out.stats);
		flag("clipboard", out.clipboard);
		flag("sound", out.sound);
		flag("microphone", out.microphone);
		flag("camera", out.camera);
		if (lensIsGood(get("camera_lens")))
			out.lens = get("camera_lens");
		flag("remember_password", out.rememberPassword);
		const auto level = get("log_level");
		const auto& levels = logLevels();
		if (std::find(levels.begin(), levels.end(), level) != levels.end())
			out.logLevel = level;
		out.screen = sdl::view::parseScreen(get("screen")).value_or(0);
		out.pointer = sdl::view::parseFinger(get("finger")) == Finger::Pointer;
		/* a connection saved before these, or a damaged one, keeps the defaults */
		std::ignore = serverScreensOf(get("screens_on_server"), out.serverScreens);
		std::ignore = sizeOf(get("size"), out.size);
		std::ignore = textSizeOf(get("text_size"), out.textSize);
		uint16_t port = 0;
		if (portOf(get("port"), port))
			out.port = port;
		if (out.host.empty())
			return false;
		bookmark = out;
		return true;
	}
} // namespace sdl::shell
