#include "../../SDL3/sdl_shell_model.hpp"

#include <iostream>

#define CHECK(cond)                                                               \
	do                                                                            \
	{                                                                             \
		if (!(cond))                                                              \
		{                                                                         \
			std::cerr << "[TestSDLShellModel] check failed: " #cond << std::endl; \
			return -1;                                                            \
		}                                                                         \
	} while (0)

using namespace sdl::shell;

static const char* const kPin = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

static bool has(const std::vector<std::string>& args, const std::string& arg)
{
	for (const auto& a : args)
	{
		if (a == arg)
			return true;
	}
	return false;
}

static bool hasPrefix(const std::vector<std::string>& args, const std::string& prefix)
{
	for (const auto& a : args)
	{
		if (a.compare(0, prefix.size(), prefix) == 0)
			return true;
	}
	return false;
}

static int checkLang()
{
	CHECK(langOf("zh-Hans-CN") == Lang::Zh);
	CHECK(langOf("zh_TW") == Lang::Zh);
	CHECK(langOf("ja-JP") == Lang::Ja);
	CHECK(langOf("fr") == Lang::Fr);
	CHECK(langOf("FR-ca") == Lang::Fr);
	CHECK(langOf("en-US") == Lang::En);
	CHECK(langOf("de-DE") == Lang::En);
	CHECK(langOf("frr") == Lang::En); /* North Frisian is not French */
	CHECK(langOf("") == Lang::En);
	return 0;
}

static int checkWords()
{
	/* the desktop app's words, word for word */
	CHECK(word("Transport", Lang::Zh) == "传输方式");
	CHECK(word("Transport", Lang::Ja) == "転送方式");
	CHECK(word("Host", Lang::Fr) == "Hôte");
	CHECK(word("Saved connections", Lang::Ja) == "保存済みの接続");
	CHECK(word("Host", Lang::En) == "Host");
	CHECK(word("not in the table", Lang::Zh) == "not in the table");

	CHECK(label(Transport::Auto, Lang::En) == "Auto");
	CHECK(label(Transport::Quic, Lang::Zh) == "仅 QUIC");
	CHECK(label(Transport::TcpUdp, Lang::Ja) == "TCP + UDP");
	CHECK(label(Transport::Tcp, Lang::Fr) == "TCP seulement");
	CHECK(help(Transport::Tcp, Lang::En) ==
	      "TCP only: no QUIC, no UDP. It works everywhere, also through SSH or a proxy.");
	for (const auto lang : { Lang::En, Lang::Zh, Lang::Ja, Lang::Fr })
	{
		for (const auto m : { Transport::Auto, Transport::Quic, Transport::TcpUdp, Transport::Tcp })
		{
			CHECK(!label(m, lang).empty());
			CHECK(!help(m, lang).empty());
		}
	}

	Transport mode = Transport::Tcp;
	CHECK(modeOf("tcp+udp", mode) && (mode == Transport::TcpUdp));
	CHECK(modeOf("auto", mode) && (mode == Transport::Auto));
	CHECK(!modeOf("udp", mode));
	CHECK(std::string(modeWord(Transport::Quic)) == "quic");
	return 0;
}

static int checkRefusal()
{
	const Build none{ false, false };
	const Build all{ true, true };
	CHECK(refusal(Transport::Auto, none, Lang::En).empty());
	CHECK(refusal(Transport::Tcp, none, Lang::En).empty());
	CHECK(refusal(Transport::Quic, none, Lang::En) ==
	      "This client was built without QUIC, so QUIC only can't connect. Choose another "
	      "transport, or another client.");
	CHECK(refusal(Transport::TcpUdp, none, Lang::Zh).find("UDP") != std::string::npos);
	CHECK(refusal(Transport::Quic, all, Lang::En).empty());
	CHECK(refusal(Transport::TcpUdp, all, Lang::En).empty());
	CHECK(didNotConnect("home", "ERRCONNECT_CONNECT_FAILED", Lang::En) ==
	      "home: it did not connect: ERRCONNECT_CONNECT_FAILED");
	CHECK(didNotConnect("home", "x", Lang::Zh) == "home：没有连接：x");
	const auto notPinned = certNotPinned(kPin, Lang::En);
	CHECK(notPinned.find(kPin) != std::string::npos);
	CHECK(notPinned.find("Nothing was sent") != std::string::npos);
	CHECK(certNotPinned(kPin, Lang::Ja).find(kPin) != std::string::npos);
	const auto changed = certChanged("aa", "bb", Lang::Fr);
	CHECK(changed.find("aa") < changed.find("bb"));
	CHECK(certChanged("aa", "bb", Lang::Zh).find("bb") != std::string::npos);
	return 0;
}

static int checkPin()
{
	std::string pin;
	CHECK(normalPin(kPin, pin) && (pin == kPin));
	CHECK(normalPin("01:23:45:67:89:AB:CD:EF:01:23:45:67:89:ab:cd:ef:01:23:45:67:89:ab:cd:ef:01:23:"
	                "45:67:89:ab:cd:ef",
	                pin) &&
	      (pin == kPin));
	CHECK(normalPin("  ", pin) && pin.empty()); /* no pin */
	CHECK(!normalPin("0123", pin));
	CHECK(!normalPin(std::string(kPin).replace(0, 1, "g"), pin));
	return 0;
}

static int checkLink()
{
	Bookmark b;
	std::string why;
	/* as `rdp-kit-server link` prints it (urlencode, safe ":,[]") */
	const std::string link =
	    std::string("https://web.example/index.html#wt=host.example:3388&hashes="
	                "aa,bb&pin=") +
	    kPin + "&user=cong+zhang%40home";
	CHECK(parseLink(link, b, why));
	CHECK(b.host == "host.example");
	CHECK(b.port == 3388);
	CHECK(b.pin == kPin);
	CHECK(b.user == "cong zhang@home");
	CHECK(b.name == "host.example");
	CHECK(b.transport == Transport::Auto);

	/* the part after '#' alone, IPv6, no user */
	CHECK(parseLink(std::string("wt=[2001:db8::5]:43389&pin=") + kPin, b, why));
	CHECK(b.host == "2001:db8::5");
	CHECK(b.port == 43389);
	CHECK(b.user.empty());

	/* no port: the kit's one port */
	CHECK(parseLink("x#wt=192.0.2.5", b, why) && (b.port == 3388) && b.pin.empty());

	CHECK(!parseLink("https://example.com/", b, why));
	CHECK(why == "The clipboard holds no ready link (…#wt=…)");
	CHECK(!parseLink("x#hashes=aa&pin=bb", b, why));
	CHECK(why == "The link has no address (wt=host:port)");
	CHECK(!parseLink("x#wt=host:99999", b, why));
	CHECK(!parseLink("x#wt=host:3388&pin=abc", b, why));
	CHECK(why == "Not a SHA-256: it takes 64 hex digits");
	return 0;
}

static int checkArgs()
{
	Bookmark b;
	b.host = "192.0.2.5";
	b.port = 3388;
	b.user = "cong";
	b.transport = Transport::Tcp;
	auto a = args(b, "secret");
	CHECK(has(a, "/v:192.0.2.5"));
	CHECK(has(a, "/port:3388"));
	CHECK(has(a, "/u:cong"));
	CHECK(has(a, "/p:secret"));
	CHECK(has(a, "/transport:tcp"));
	/* no pin: the first certificate is trusted; a changed one is refused by the client's own
	 * callbacks (they say why; deny would refuse without a word) */
	CHECK(has(a, "/cert:tofu"));
	CHECK(!hasPrefix(a, "/cert:fingerprint"));

	b.pin = kPin;
	b.user.clear();
	b.host = "2001:db8::5";
	a = args(b, "");
	CHECK(has(a, "/v:[2001:db8::5]"));
	CHECK(!hasPrefix(a, "/u:"));
	CHECK(!hasPrefix(a, "/p:"));
	/* a pin: only that certificate, anything else refused before the login */
	CHECK(has(a, std::string("/cert:fingerprint:sha256:") + kPin));
	CHECK(!hasPrefix(a, "/cert:tofu"));
	return 0;
}

static int checkFields()
{
	Bookmark a;
	a.name = "家里 (home)";
	a.host = "192.0.2.5";
	a.port = 43389;
	a.user = "cong";
	a.pin = kPin;
	a.transport = Transport::TcpUdp;

	const auto fields = fieldsOf(a);
	CHECK(fields.count("password") == 0);
	Bookmark back;
	CHECK(fromFields(fields, back));
	CHECK(back.name == a.name);
	CHECK(back.host == a.host);
	CHECK(back.port == 43389);
	CHECK(back.user == "cong");
	CHECK(back.pin == kPin);
	CHECK(back.transport == Transport::TcpUdp);
	CHECK(title(back) == a.name);

	/* damaged fields: put right, never a crash; no host: not a bookmark */
	CHECK(fromFields(
	    { { "host", " h " }, { "port", "70000" }, { "transport", "x" }, { "pin", "zz" } }, back));
	CHECK(back.host == "h");
	CHECK(back.port == 3388);
	CHECK(back.transport == Transport::Auto);
	CHECK(back.pin.empty());
	CHECK(title(back) == "h");
	CHECK(!fromFields({ { "host", "  " } }, back));
	CHECK(!fromFields({}, back));
	return 0;
}

int TestSDLShellModel(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	if (checkLang() != 0)
		return -1;
	if (checkWords() != 0)
		return -1;
	if (checkRefusal() != 0)
		return -1;
	if (checkPin() != 0)
		return -1;
	if (checkLink() != 0)
		return -1;
	if (checkArgs() != 0)
		return -1;
	if (checkFields() != 0)
		return -1;
	std::cout << "[TestSDLShellModel] all checks passed" << std::endl;
	return 0;
}
