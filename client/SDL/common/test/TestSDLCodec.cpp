/* The codec part of the panel (sdl_codec_model): what both ends can, and what became of a choice.
 */

#include <cstdio>
#include <string>
#include <tuple>
#include <vector>

#include "../../SDL3/sdl_codec_model.hpp"

using sdl::codec::both;
using sdl::codec::formOf;
using sdl::codec::InUse;
using sdl::codec::inUseText;
using sdl::codec::Watch;
using sdl::panel::Form;
using sdl::shell::Lang;

#define CHECK(cond)                                              \
	if (!(cond))                                                 \
	{                                                            \
		(void)fprintf(stderr, "line %d: %s\n", __LINE__, #cond); \
		return __LINE__;                                         \
	}

static int checkBoth()
{
	CHECK(formOf("H.264", 420, 8) == (Form{ 1, 420, 8 }));
	CHECK(formOf("HEVC", 444, 10) == (Form{ 2, 444, 10 }));
	CHECK((formOf("AV1", 420, 8).codec == 3) && (formOf("AV2", 420, 8).codec == 4));
	CHECK((formOf("RemoteFX", 444, 8) == Form{}) && (formOf("", 0, 0) == Form{}));

	/* off in the server's settings, without an encoder, or not decoded here: not offered */
	const auto server = sdl::overlay::parseAbilities(
	    "HEVC 4:2:0 8-bit: VA-API (hardware, GPU); HEVC 4:2:0 8-bit: Kvazaar (software); "
	    "HEVC 4:4:4 8-bit: Kvazaar (software); AV1 4:2:0 8-bit: libaom (software, off); "
	    "AV2 4:2:0 8-bit: hardware: no \xE2\x80\x94 none; "
	    "AV2 4:2:0 8-bit: software: no \xE2\x80\x94 none; H.264 4:2:0 8-bit: OpenH264 (software)");
	/* each of them was read, the one without an encoder too */
	CHECK(server.size() == 5);
	std::vector<sdl::overlay::Ability> client;
	for (const char* codec : { "HEVC", "AV1", "AV2", "H.264" })
	{
		sdl::overlay::Ability a;
		a.codec = codec;
		a.chroma = 420;
		a.depth = 8;
		client.push_back(a);
	}
	CHECK(both(server, client) == (std::vector<Form>{ { 2, 420, 8 }, { 1, 420, 8 } }));
	CHECK(both(server, {}).empty() && both({}, client).empty());
	return 0;
}

static int checkInUse()
{
	InUse now;
	now.there = 2;
	CHECK(inUseText(now, Lang::En).empty());
	now.form = Form{ 2, 444, 10 };
	/* the decoder has no picture yet */
	CHECK(inUseText(now, Lang::En) == "HEVC 4:4:4 10-bit \xC2\xB7 there: graphics card");
	now.here = 1;
	CHECK(inUseText(now, Lang::En) ==
	      "HEVC 4:4:4 10-bit \xC2\xB7 there: graphics card \xC2\xB7 here: processor");
	CHECK(inUseText(now, Lang::Zh) ==
	      "HEVC 4:4:4 10-bit \xC2\xB7 远程：显卡 \xC2\xB7 本机：处理器");
	return 0;
}

static int checkWatch()
{
	const Form automatic;
	const Form av1{ 3, 420, 8 };
	const Form hevc{ 2, 420, 8 };
	const Form named{ 2, 0, 0 };
	Watch watch;
	Watch::Now now;
	now.sent = av1;
	CHECK(watch.look(now, Lang::En).empty() && (watch.shown() == automatic));

	/* the rows show the choice at once, then go back to the old one with the line, said once */
	now.wished = named;
	now.waiting = true;
	CHECK(watch.look(now, Lang::En).empty() && (watch.shown() == named));
	now.waiting = false;
	now.answers = 1;
	CHECK(watch.look(now, Lang::En) == "The server can't send HEVC. Still AV1 4:2:0 8-bit.");
	CHECK(watch.shown() == automatic);
	CHECK(watch.look(now, Lang::En).empty());

	/* done, and the server names its new encoder a moment later: nothing to say */
	now.waiting = true;
	std::ignore = watch.look(now, Lang::En);
	now.waiting = false;
	now.answers = 2;
	now.done = true;
	now.chosen = named;
	CHECK(watch.look(now, Lang::En).empty() && (watch.shown() == named));
	CHECK(watch.look(now, Lang::En).empty());
	now.sent = hevc;
	CHECK(watch.look(now, Lang::En).empty() && (watch.shown() == named));

	/* its encoder breaks later: the rows show what is in use, the line comes once */
	now.sent = av1;
	CHECK(watch.look(now, Lang::En) == "The server stopped sending HEVC. Now AV1 4:2:0 8-bit.");
	CHECK(watch.shown() == av1);
	CHECK(watch.look(now, Lang::En).empty() && (watch.shown() == av1));
	/* and it may come back by itself */
	now.sent = hevc;
	CHECK(watch.look(now, Lang::En).empty() && (watch.shown() == named));

	/* Automatic takes whatever comes */
	now.answers = 3;
	now.chosen = now.wished = automatic;
	CHECK(watch.look(now, Lang::En).empty());
	now.sent = av1;
	CHECK(watch.look(now, Lang::En).empty() && (watch.shown() == automatic));
	return 0;
}

int TestSDLCodec(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	for (const auto check : { checkBoth, checkInUse, checkWatch })
	{
		if (const int rc = check())
			return rc;
	}
	return 0;
}
