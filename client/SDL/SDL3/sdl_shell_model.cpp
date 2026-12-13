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

#include <array>
#include <cctype>
#include <map>

namespace sdl::shell
{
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
		return build;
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

	std::string certNotPinned(const std::string& sha256, Lang lang)
	{
		const std::string form = pick(
		    lang,
		    "The server showed a certificate other than the one pinned for it (its SHA-256: "
		    "{sha}). Nothing was sent to it. If its certificate changed on purpose, paste its new "
		    "ready link.",
		    { "服务器出示的证书不是为它固定的那个（其 SHA-256："
		      "{sha}）。没有向它发送任何内容。如果它的证书是有意更换的，请粘贴它新的就绪链接。",
		      "サーバーが示した証明書は、固定された証明書ではありません(そのSHA-256: "
		      "{sha})。何も送信していません。証明書を意図して変えた場合は、新しい準備済みリンクを"
		      "貼り付けてください。",
		      "Le serveur a présenté un autre certificat que celui épinglé pour lui (son SHA-256 : "
		      "{sha}). Rien ne lui a été envoyé. Si son certificat a changé volontairement, collez "
		      "son nouveau lien prêt." });
		return replaced(form, "{sha}", sha256);
	}

	std::string certChanged(const std::string& was, const std::string& now, Lang lang)
	{
		const std::string form = pick(
		    lang,
		    "The server's certificate changed since it was first trusted (SHA-256 then: {was}; "
		    "now: {now}). Nothing was sent to it. If it changed on purpose, paste its ready link, "
		    "which carries the new one.",
		    { "服务器的证书自首次信任以来已经改变（当时的 SHA-256：{was}；现在："
		      "{now}）。没有向它发送任何内容。如果是有意更换的，请粘贴它的就绪链接，其中带有新的"
		      "证书。",
		      "サーバーの証明書が、最初に信頼したときから変わっています(当時のSHA-256: "
		      "{was}、現在: "
		      "{now})。何も送信していません。意図して変えた場合は、新しい証明書を含む準備済みリン"
		      "クを貼り付けてください。",
		      "Le certificat du serveur a changé depuis la première confiance (SHA-256 alors : "
		      "{was} ; maintenant : {now}). Rien ne lui a été envoyé. S'il a changé "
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

	std::vector<std::string> args(const Bookmark& bookmark, const std::string& password)
	{
		std::vector<std::string> out;
		const bool v6 = bookmark.host.find(':') != std::string::npos;
		out.push_back("/v:" + (v6 ? "[" + bookmark.host + "]" : bookmark.host));
		out.push_back("/port:" + std::to_string(bookmark.port));
		if (!bookmark.user.empty())
			out.push_back("/u:" + bookmark.user);
		if (!password.empty())
			out.push_back("/p:" + password);
		out.push_back(std::string("/transport:") + modeWord(bookmark.transport));
		if (!bookmark.pin.empty())
			out.push_back("/cert:fingerprint:sha256:" + bookmark.pin);
		else
			out.emplace_back("/cert:tofu");
		return out;
	}

	Fields fieldsOf(const Bookmark& bookmark)
	{
		return { { "name", bookmark.name },
			     { "host", bookmark.host },
			     { "port", std::to_string(bookmark.port) },
			     { "user", bookmark.user },
			     { "pin", bookmark.pin },
			     { "transport", modeWord(bookmark.transport) } };
	}

	bool fromFields(const Fields& fields, Bookmark& bookmark)
	{
		const auto get = [&](const char* key)
		{
			const auto it = fields.find(key);
			return (it == fields.end()) ? std::string() : it->second;
		};
		Bookmark out;
		out.name = get("name");
		out.host = trimmed(get("host"));
		out.user = get("user");
		if (!normalPin(get("pin"), out.pin))
			out.pin.clear();
		if (!modeOf(get("transport"), out.transport))
			out.transport = Transport::Auto;
		uint16_t port = 0;
		if (portOf(get("port"), port))
			out.port = port;
		if (out.host.empty())
			return false;
		bookmark = out;
		return true;
	}
} // namespace sdl::shell
