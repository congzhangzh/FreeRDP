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
	/* a codec's end, in the words the product owner read; the engine's sentence decides which */
	const std::string code = "  (ERRCONNECT_GFX_CODEC_STRICT, exit code 162)";
	const std::string cannot =
	    "This server can't send HEVC 4:2:0 10-bit (it offers RemoteFX, progressive), so the "
	    "session did not start: a codec you name is never swapped for another." +
	    code;
	const std::string stopped =
	    "The server switched from HEVC 4:2:0 to AVC420 (for example after a resize), so the "
	    "session ended: you named HEVC 4:2:0 10-bit with /gfx." +
	    code;
	const std::vector<CodecRow> picked = { { { Codec::Hevc, false, Bits::Ten }, true },
		                                   { { Codec::H264, false, Bits::Auto }, true },
		                                   { { Codec::Hevc, true, Bits::Ten }, true } };
	const std::vector<CodecRow> one = { { { Codec::H264, false, Bits::Auto }, false },
		                                { { Codec::Hevc, false, Bits::Ten }, true } };
	CHECK(endedNote("home", cannot, one, Lang::En) ==
	      "home: This server can't send HEVC 4:2:0 10-bit. In Edit, tick another codec or choose "
	      "Default order.");
	/* the second HEVC form was never offered: it is not named */
	CHECK(endedNote("home", cannot, picked, Lang::En).find("HEVC 4:2:0 10-bit or H.264 4:2:0.") !=
	      std::string::npos);
	CHECK(endedNote("家", cannot, picked, Lang::Zh).rfind("家：这台服务器无法发送 HEVC 4:2:0", 0) ==
	      0);
	CHECK(endedNote("home", "This server doesn't send AVC420 (it sends RemoteFX)" + code, one,
	                Lang::Fr)
	          .rfind("home : Ce serveur ne peut pas envoyer HEVC 4:2:0 ", 0) == 0);
	if (!defaultCodecs(thisBuild()).empty())
		CHECK(endedNote("home", cannot, defaultCodecs(thisBuild()), Lang::En) ==
		      "home: This server can't send any codec in the Default order.");
	CHECK(endedNote("home", stopped, picked, Lang::En) ==
	      "home: The server stopped sending HEVC 4:2:0 10-bit, so the app disconnected. Connect "
	      "again, or tick another codec in Edit.");
	/* QUIC's own word first: still the codec's end */
	CHECK(
	    endedNote("home", "QUIC: closed: " + stopped, picked, Lang::Ja).find("送信をやめたため") !=
	    std::string::npos);
	/* nothing came in any of the named ones */
	CHECK(endedNote("home",
	                "The server switched from HEVC or AVC420 to uncompressed or lossless pictures" +
	                    code,
	                picked, Lang::En)
	          .find("This server can't send ") != std::string::npos);
	/* a real network loss, and a codec this phone can't decode, are not the server's doing */
	CHECK(endedNote("home", "ERRCONNECT_CONNECT_TRANSPORT_FAILED", picked, Lang::En) ==
	      "home: it did not connect: ERRCONNECT_CONNECT_TRANSPORT_FAILED");
	const std::string here = "This computer can't decode HEVC 4:4:4 10-bit" + code;
	CHECK(endedNote("home", here, picked, Lang::En) == "home: it did not connect: " + here);
	const auto notPinned = certNotPinned(kPin, Lang::En);
	CHECK(notPinned.find(kPin) != std::string::npos);
	/* the words the product owner read: over TCP the user name is in RDP's first packet, so
	 * never "nothing was sent" */
	const std::pair<Lang, const char*> unsent[] = {
		{ Lang::En, "Your password was not sent." },
		{ Lang::Zh, "密码没有发送。" },
		{ Lang::Ja, "パスワードは送信されていません。" },
		{ Lang::Fr, "Votre mot de passe n'a pas été envoyé." }
	};
	for (const auto& [lang, text] : unsent)
	{
		for (const auto& note : { certNotPinned(kPin, lang), certChanged("aa", "bb", lang) })
		{
			CHECK(note.find(text) != std::string::npos);
			for (const char* wrong :
			     { "Nothing was sent", "没有向它发送任何内容", "何も送信", "Rien ne lui" })
				CHECK(note.find(wrong) == std::string::npos);
		}
	}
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
	auto a = args(b, "secret", { 852, 393 });
	CHECK(has(a, "/v:192.0.2.5"));
	CHECK(has(a, "/port:3388"));
	CHECK(has(a, "/u:cong"));
	CHECK(has(a, "/p:secret"));
	CHECK(has(a, "/transport:tcp"));
	/* no pin: no /cert at all. tofu, deny and ignore answer before the client's own callbacks,
	 * which ask on the first connection and refuse a changed certificate with why */
	CHECK(!hasPrefix(a, "/cert"));

	b.pin = kPin;
	b.user.clear();
	b.host = "2001:db8::5";
	a = args(b, "", { 852, 393 });
	CHECK(has(a, "/v:[2001:db8::5]"));
	CHECK(!hasPrefix(a, "/u:"));
	CHECK(!hasPrefix(a, "/p:"));
	/* a pin: only that certificate, anything else refused before the login */
	CHECK(has(a, std::string("/cert:fingerprint:sha256:") + kPin));
	CHECK(!hasPrefix(a, "/cert:tofu"));
	/* the codec list: the ticked rows in order, by name, kept (strict), nothing else */
	CHECK(hasPrefix(a, "/gfx:"));
	CHECK(has(a, "+gfx-codec-strict"));
	b.codecs = { { { Codec::Hevc, false, Bits::Ten }, true },
		         { { Codec::H264, false, Bits::Auto }, false },
		         { { Codec::Hevc, true, Bits::Ten }, true } };
	a = args(b, "", { 852, 393 });
	CHECK(has(a, "/gfx:HEVC:i420:10"));
	/* the desktop's other fields, as its build_args() passes them */
	CHECK(!hasPrefix(a, "/d:"));
	CHECK(!has(a, "+sdl-info"));
	CHECK(has(a, "+clipboard"));
	CHECK(has(a, "/sound"));
	CHECK(!has(a, "/microphone"));
	CHECK(!hasPrefix(a, "/dvc:rdpecam"));
	CHECK(!hasPrefix(a, "/log-level:"));
	/* the Screens menu is this phone's own view, and starts with the last pick */
	CHECK(has(a, "/sdl-screen:all"));
	CHECK(!hasPrefix(a, "/server-screens"));
	CHECK(has(a, "/sdl-finger:touch"));
	/* a screen in this phone's shape, large text; Auto sends no wish */
	CHECK(has(a, "/size:1560x720"));
	CHECK(!hasPrefix(a, "/screens-on-server"));
	b.serverScreens = ServerScreens::Make;
	b.size = Size::W1600;
	b.pointer = true;
	b.screen = 2;
	b.domain = "LAB";
	b.stats = true;
	b.clipboard = false;
	b.sound = false;
	b.microphone = true;
	b.camera = true;
	b.logLevel = "DEBUG";
	a = args(b, "", { 852, 393 });
	CHECK(has(a, "/sdl-finger:pointer") && !has(a, "/sdl-finger:touch"));
	CHECK(has(a, "/d:LAB"));
	CHECK(has(a, "+sdl-info") && has(a, "+astats"));
	CHECK(has(a, "-clipboard"));
	CHECK(!has(a, "/sound"));
	CHECK(has(a, "/microphone"));
	CHECK(has(a, "/dvc:rdpecam") == thisBuild().camera);
	b.lens = "built-in_video:1";
	CHECK(has(args(b, "pw", { 852, 393 }), "/dvc:rdpecam,lens:built-in_video:1") ==
	      thisBuild().camera);
	CHECK(has(a, "/log-level:DEBUG"));
	CHECK(has(a, "/sdl-screen:2") && !has(a, "/sdl-screen:all"));
	CHECK(has(a, "/size:1600x900") && !has(a, "/size:1560x720"));
	CHECK(has(a, "/screens-on-server:make"));
	return 0;
}

static bool is(Pixels size, uint32_t width, uint32_t height)
{
	return (size.width == width) && (size.height == height);
}

static int checkSize()
{
	Bookmark b;
	/* an iPhone 16, either way up: the size is the one lying down */
	CHECK(is(desktopSize(b, { 393, 852 }), 1560, 720));
	CHECK(is(desktopSize(b, { 852, 393 }), 1560, 720));
	b.textSize = TextSize::Medium;
	CHECK(is(desktopSize(b, { 393, 852 }), 1952, 900));
	b.textSize = TextSize::Small;
	CHECK(is(desktopSize(b, { 393, 852 }), 2340, 1080));
	/* an iPad */
	b.textSize = TextSize::Large;
	CHECK(is(desktopSize(b, { 820, 1180 }), 1036, 720));
	/* no screen told, or an impossible one */
	CHECK(is(desktopSize(b, {}), 1280, 720));
	CHECK(is(desktopSize(b, { 852, 0 }), 1280, 720));
	CHECK(is(desktopSize(b, { 4000, 10 }), 1280, 720));
	/* every shape: whole blocks of 4, the shape kept within them */
	for (uint32_t across = 300; across < 1400; across += 7)
	{
		for (const auto text : { TextSize::Large, TextSize::Medium, TextSize::Small })
		{
			b.textSize = text;
			const auto size = desktopSize(b, { 390, across });
			CHECK((size.width % 4 == 0) && (size.height % 4 == 0));
			const auto shortSide = std::min<uint32_t>(390, across);
			const auto longSide = std::max<uint32_t>(390, across);
			const double exact = static_cast<double>(size.height) * longSide / shortSide;
			CHECK((size.width >= exact - 2.01) && (size.width <= exact + 2.01));
		}
	}
	/* the text size is the phone's shape's only */
	b.size = Size::W1280;
	CHECK(is(desktopSize(b, { 852, 393 }), 1280, 720));
	b.size = Size::W1920;
	CHECK(is(desktopSize(b, { 852, 393 }), 1920, 1080));
	return 0;
}

static int checkScreensNote()
{
	const Pixels asked = { 1600, 900 };
	const Pixels other = { 1024, 768 };
	const auto say = [&](CLIENT_SCREENS_ANSWER answer, ServerScreens wish, Pixels got)
	{ return screensNote(answer, { wish, Size::W1600, asked }, got, 1, Lang::En); };

	/* as asked: nothing. A side rounded by the server is as asked too. */
	CHECK(say(CLIENT_SCREENS_MADE, ServerScreens::Auto, asked).empty());
	CHECK(say(CLIENT_SCREENS_MADE, ServerScreens::Make, { 1596, 900 }).empty());
	CHECK(say(CLIENT_SCREENS_MADE, ServerScreens::Auto, {}).empty());
	CHECK(say(CLIENT_SCREENS_KEPT, ServerScreens::Auto, other).empty());
	CHECK(say(CLIENT_SCREENS_KEPT, ServerScreens::Keep, other).empty());
	CHECK(say(CLIENT_SCREENS_WAITING, ServerScreens::Make, other).empty());
	CHECK(say(CLIENT_SCREENS_UNKNOWN_ANSWER, ServerScreens::Make, other).empty());

	/* another size: what it is */
	const std::string size = "This server can't make that size. You see 1024 × 768.";
	CHECK(say(CLIENT_SCREENS_MADE, ServerScreens::Make, other) == size);
	CHECK(say(CLIENT_SCREENS_UNKNOWN_SERVER, ServerScreens::Auto, other) == size);
	CHECK(say(CLIENT_SCREENS_UNKNOWN_SERVER, ServerScreens::Auto, asked).empty());

	/* Auto: no answer. One screen of another size is news, a session's several are not. */
	CHECK(say(CLIENT_SCREENS_NOTHING, ServerScreens::Auto, other) == size);
	CHECK(say(CLIENT_SCREENS_NOTHING, ServerScreens::Auto, asked).empty());
	CHECK(say(CLIENT_SCREENS_NOTHING, ServerScreens::Make, other).empty());
	CHECK(screensNote(CLIENT_SCREENS_NOTHING, { ServerScreens::Auto, Size::W1600, asked },
	                  { 5120, 1600 }, 2, Lang::En)
	          .empty());

	/* Auto and the phone's shape: a real monitor's own size is normal, a refusal is still told */
	const Asked phone = { ServerScreens::Auto, Size::Phone, { 1560, 720 } };
	for (const auto answer : { CLIENT_SCREENS_NOTHING, CLIENT_SCREENS_UNKNOWN_SERVER,
	                           CLIENT_SCREENS_MADE, CLIENT_SCREENS_KEPT, CLIENT_SCREENS_TOO_OLD })
		CHECK(screensNote(answer, phone, other, 1, Lang::En).empty());
	CHECK(!screensNote(CLIENT_SCREENS_OTHER_DEVICE, phone, other, 1, Lang::En).empty());

	/* a forced choice that was not followed; Auto keeps quiet about a server's own rules */
	CHECK(say(CLIENT_SCREENS_OTHER_DEVICE, ServerScreens::Make, other)
	          .find("Another device is using these screens") == 0);
	CHECK(say(CLIENT_SCREENS_REAL, ServerScreens::Make, other).find("This computer shows") == 0);
	CHECK(say(CLIENT_SCREENS_VIEW_ONLY, ServerScreens::Make, other).find("This connection") == 0);
	CHECK(say(CLIENT_SCREENS_TOO_OLD, ServerScreens::Keep, other).find("This server is too") == 0);
	CHECK(say(CLIENT_SCREENS_TOO_OLD, ServerScreens::Auto, other).empty());
	CHECK(say(CLIENT_SCREENS_UNKNOWN_SERVER, ServerScreens::Keep, asked)
	          .find("This server doesn't know") == 0);
	CHECK(screensNote(CLIENT_SCREENS_MADE, { ServerScreens::Make, Size::Phone, asked }, other, 0,
	                  Lang::Zh) == "此服务器无法使用该大小，当前为 1024 × 768。");
	return 0;
}

/* The phone's codec list: hardware forms only, 4:2:0 first and 4:4:4 later (Boss Cong) */
static int checkCodecList()
{
	Build build;
	build.h264 = true;
	build.hevc = true;
	auto rows = defaultCodecs(build);
	CHECK(rows.size() == 3);
	/* HEVC once: the client refuses a codec named twice, and the default connection with it */
	CHECK(gfxList(rows) == "HEVC:i420:10,AVC420");
	CHECK(gfxList({ { { Codec::H264, true, Bits::Auto }, true },
	                { { Codec::H264, false, Bits::Auto }, true } }) == "AVC444,AVC420");
	CHECK(rowName(rows[0].form, Lang::En) == "HEVC 4:2:0 10-bit");
	CHECK(rowName(rows[1].form, Lang::En) == "H.264 4:2:0");
	CHECK(rowName(rows[2].form, Lang::Fr) == "HEVC 4:4:4 10 bits");
	build.av1 = true;
	rows = defaultCodecs(build);
	CHECK(rows.size() == 4);
	CHECK(gfxList(rows) == "HEVC:i420:10,AV1:i420,AVC420");
	/* never listed on the phone: AV1 4:4:4, H.264 4:4:4. AV2 4:4:4 is last and unticked: in
	 * software, so only who ticks it offers it */
	build.av2 = true;
	rows = defaultCodecs(build);
	CHECK(rows.size() == 5);
	CHECK(gfxList(rows) == "HEVC:i420:10,AV1:i420,AVC420");
	CHECK(rowName(rows[4].form, Lang::En) == "AV2 4:4:4");
	CHECK(!rows[4].on);
	/* a connection saved before AV2 gets the row at its end, unticked */
	auto kept = orderOf("hevc:on:i420:10,av1:off:i420:auto,h264:on:i420:auto", build);
	CHECK(kept.size() == 5);
	CHECK(gfxList(kept) == "HEVC:i420:10,AVC420");
	CHECK((kept[4].form.codec == Codec::Av2) && !kept[4].on);
	/* ticked and put first: offered first, and kept so; or alone */
	kept.insert(kept.begin(), { { Codec::Av2, true, Bits::Auto }, true });
	kept.pop_back();
	CHECK(gfxList(orderOf(orderWord(kept), build)) == "AV2:i444,HEVC:i420:10,AVC420");
	CHECK(orderOf(orderWord(kept), build)[0].form.i444);
	CHECK(gfxList({ { { Codec::Av2, true, Bits::Auto }, true } }) == "AV2:i444");

	/* kept as the desktop's gfx_order, both ways; the order and the ticks survive */
	build = Build{};
	build.h264 = true;
	build.hevc = true;
	rows = { { { Codec::Hevc, true, Bits::Ten }, true },
		     { { Codec::H264, false, Bits::Auto }, false },
		     { { Codec::Hevc, false, Bits::Ten }, true } };
	CHECK(orderWord(rows) == "hevc:on:i444:10,h264:off:i420:auto,hevc:on:i420:10");
	auto back = orderOf(orderWord(rows), build);
	CHECK(back.size() == 3);
	CHECK(gfxList(back) == "HEVC:i444:10");
	CHECK(!back[1].on);
	/* unknown, damaged, doubled or not listed on the phone: dropped; the missing rows come
	 * back at the end, unticked */
	back = orderOf("av2:on:i420:auto,hevc:on:i444:10,x,hevc:maybe:i420:10,hevc:on:i444:10", build);
	CHECK(back.size() == 3);
	CHECK(gfxList(back) == "HEVC:i444:10");
	CHECK((back[1].form.codec == Codec::Hevc) && !back[1].form.i444 && !back[1].on);
	CHECK((back[2].form.codec == Codec::H264) && !back[2].on);
	/* nothing readable: the Default order */
	CHECK(gfxList(orderOf("", build)) == gfxList(defaultCodecs(build)));
	CHECK(gfxList(orderOf("garbage", build)) == gfxList(defaultCodecs(build)));
	/* none ticked: no list at all (Connect refuses) */
	for (auto& row : rows)
		row.on = false;
	CHECK(gfxList(rows).empty());
	return 0;
}

/* One explicit graphics form, written as the desktop list's gfx_value() writes a row */
static int checkGraphics()
{
	const Graphics def;
	CHECK(def.codec == Codec::Hevc);
	CHECK(def.i444);
	CHECK(def.bits == Bits::Auto);
	CHECK(formName(def) == "HEVC 4:4:4");
	CHECK(gfxValue(def) == "HEVC:i444");
	CHECK(gfxValue({ Codec::Av1, false, Bits::Auto }) == "AV1:i420");
	CHECK(gfxValue({ Codec::Av2, true, Bits::Auto }) == "AV2:i444");
	CHECK(gfxValue({ Codec::H264, true, Bits::Auto }) == "AVC444,AVC420");
	CHECK(gfxValue({ Codec::H264, false, Bits::Auto }) == "AVC420");
	CHECK(gfxValue({ Codec::Progressive, true, Bits::Auto }) == "progressive");
	CHECK(gfxValue({ Codec::Rfx, true, Bits::Auto }) == "RFX");
	CHECK(formName({ Codec::H264, false, Bits::Auto }) == "H.264 4:2:0");
	CHECK(formName({ Codec::Rfx, true, Bits::Auto }) == "RemoteFX");
	CHECK(bitsName(Bits::Auto, Lang::Zh) == "自动");
	CHECK(bitsName(Bits::Ten, Lang::Fr) == "10 bits");
	CHECK(bitsName(Bits::Eight, Lang::Ja) == "8 ビット");

	/* only what the build decodes, HEVC 4:4:4 first when it is there */
	Build build;
	build.h264 = true;
	auto f = forms(build);
	CHECK(f.size() == 4); /* H.264 4:4:4, 4:2:0, progressive, RemoteFX */
	CHECK(f.front().codec == Codec::H264);
	build.hevc = true;
	f = forms(build);
	CHECK(f.size() == 6);
	CHECK((f.front().codec == Codec::Hevc) && f.front().i444);
	CHECK((f[1].codec == Codec::Hevc) && !f[1].i444);

	/* the store's word, both ways; a damaged one is refused */
	for (const Graphics& g :
	     { def, Graphics{ Codec::Hevc, false, Bits::Eight },
	       Graphics{ Codec::Av1, true, Bits::Auto }, Graphics{ Codec::Rfx, true, Bits::Auto } })
	{
		Graphics back{ Codec::Av2, false, Bits::Ten };
		CHECK(formOf(formWord(g), back));
		CHECK((back.codec == g.codec) && (back.i444 == g.i444) && (back.bits == g.bits));
	}
	CHECK(formWord(def) == "hevc:i444:auto");
	Graphics g;
	CHECK(!formOf("", g));
	CHECK(!formOf("vp9:i444:auto", g));
	CHECK(!formOf("hevc:i422:auto", g));
	CHECK(!formOf("hevc:i444:12", g));
	CHECK(!formOf("hevc", g));
	/* a depth only HEVC has: another codec keeps Automatic */
	CHECK(formOf("av1:i420:10", g) && (g.bits == Bits::Auto));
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
	a.domain = "LAB";
	a.stats = true;
	a.clipboard = false;
	a.microphone = true;
	a.camera = true;
	a.lens = "com.apple.avfoundation.avcapturedevice.built-in_video:1";
	a.logLevel = "WARN";
	a.rememberPassword = false;
	a.screen = 2;
	a.pointer = true;
	a.serverScreens = ServerScreens::Keep;
	a.size = Size::W1920;
	a.textSize = TextSize::Medium;
	a.codecs = defaultCodecs(thisBuild());
	if (!a.codecs.empty())
		a.codecs.front().on = false;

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
	CHECK(back.domain == "LAB");
	CHECK(back.stats && !back.clipboard && back.sound && back.microphone && back.camera);
	CHECK((back.lens == a.lens) && (fields.at("camera_lens") == a.lens));
	CHECK(back.logLevel == "WARN");
	CHECK(!back.rememberPassword);
	CHECK((back.screen == 2) && (fields.at("screen") == "2"));
	CHECK(back.pointer && (fields.at("finger") == "pointer"));
	CHECK(back.serverScreens == ServerScreens::Keep);
	CHECK(fields.at("screens_on_server") == "keep");
	CHECK((back.size == Size::W1920) && (fields.at("size") == "1920x1080"));
	CHECK((back.textSize == TextSize::Medium) && (fields.at("text_size") == "medium"));
	CHECK(orderWord(back.codecs) == orderWord(a.codecs));
	CHECK(fields.at("gfx") == gfxList(a.codecs));
	CHECK(fields.at("stats") == "true");
	CHECK(title(back) == a.name);

	/* damaged fields: put right, never a crash; no host: not a bookmark */
	CHECK(fromFields(
	    { { "host", " h " }, { "port", "70000" }, { "transport", "x" }, { "pin", "zz" } }, back));
	CHECK(back.host == "h");
	CHECK(back.port == 3388);
	CHECK(back.transport == Transport::Auto);
	CHECK(back.pin.empty());
	/* saved before the codec list: the Default order; the switches keep their defaults */
	CHECK(orderWord(back.codecs) == orderWord(defaultCodecs(thisBuild())));
	CHECK(!back.stats && back.clipboard && back.sound && !back.microphone && !back.camera);
	CHECK(back.logLevel == "(default)");
	CHECK(back.rememberPassword);
	CHECK(back.screen == 0);
	CHECK(back.lens.empty());
	/* saved before the section Screen: its defaults; a word it does not know too */
	CHECK((back.serverScreens == ServerScreens::Auto) && (back.size == Size::Phone) &&
	      (back.textSize == TextSize::Large));
	CHECK(fromFields({ { "host", "h" },
	                   { "screens_on_server", "MAKE" },
	                   { "size", "80%" },
	                   { "text_size", "huge" } },
	                 back));
	CHECK((back.serverScreens == ServerScreens::Auto) && (back.size == Size::Phone) &&
	      (back.textSize == TextSize::Large));
	for (const char* bad : { "a,b", "a\"b", "a\nb" })
	{
		CHECK(fromFields({ { "host", "h" }, { "camera_lens", bad } }, back));
		CHECK(back.lens.empty());
	}
	CHECK(!back.pointer);
	for (const char* bad : { "0", "17", "two", "1,2" })
	{
		CHECK(fromFields({ { "host", "h" }, { "screen", bad } }, back));
		CHECK(back.screen == 0);
	}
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
	if (checkSize() != 0)
		return -1;
	if (checkScreensNote() != 0)
		return -1;
	if (checkCodecList() != 0)
		return -1;
	if (checkGraphics() != 0)
		return -1;
	if (checkFields() != 0)
		return -1;
	std::cout << "[TestSDLShellModel] all checks passed" << std::endl;
	return 0;
}
