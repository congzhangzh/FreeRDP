#include <algorithm>
#include <array>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

#include <freerdp/channels/rdpgfx.h>
#include <freerdp/constants.h>
#include <freerdp/settings_types.h>

#include "../../SDL3/sdl_overlay_model.hpp"

using sdl::overlay::Ability;
using sdl::overlay::Names;
using sdl::overlay::Reading;
using sdl::overlay::Row;

/* what AV1's counters are called before the caps version is known */
#if defined(WITH_GFX_AV2)
constexpr const char* av1Unknown = "AV1/AV2";
#else
constexpr const char* av1Unknown = "AV1";
#endif

/* the server's own measurements */
constexpr const char* rttLabel = "Round trip (measured by the server)";
constexpr const char* bandwidthLabel = "Bandwidth (measured by the server)";

static std::vector<std::string> statNames()
{
	return {
		"NETWORK_BYTES_RECEIVED",
		"NETWORK_BYTES_SENT",
		"NETWORK_BANDWIDTH_KBPS",
		"NETWORK_RTT_BASE_MS",
		"NETWORK_RTT_AVERAGE_MS",
		"AUDIO_WAVES",
		"AUDIO_WAVES_OVERRUN",
		"AUDIO_WAVES_UNDECODABLE",
		"AUDIO_FORMAT_TAG",
		"AUDIO_DELAY_MS",
		"GFX_CAPS_VERSION",
		"RDPGFX_CODECID_UNKNOWN",
		"RDPGFX_CODECID_AVC420",
		"RDPGFX_CODECID_AVC420_BYTES",
		"RDPGFX_CMDID_CACHETOSURFACE",
		"RDPGFX_CODECID_AV1_PICTURES",
		"RDPGFX_CODECID_AV1_FAILED",
		"RDPGFX_CODECID_AV1_NO_PICTURE",
		"RDPGFX_CODECID_AV1_DECODE_NS_SUM",
		"RDPGFX_CODECID_AV1_DECODE_NS_MAX",
		"RDPGFX_CODECID_AV1_HARDWARE",
		"RDPGFX_CODECID_AV1_CHROMA",
		"RDPGFX_CODECID_AV1",
		"RDPGFX_CODECID_UNKNOWN_PICTURES",
		"FREERDP_CLIENT_STATS_UNUSED",
		"NETWORK_BYTES_RECEIVED", /* a repeated name: the first one counts */
	};
}

enum
{
	RX,
	TX,
	KBPS,
	RTT_BASE,
	RTT,
	WAVES,
	OVERRUN,
	UNDECODABLE,
	TAG,
	DELAY,
	CAPS,
	UNKNOWN,
	AVC420,
	AVC420_BYTES,
	CACHE,
	AV1_PICTURES,
	AV1_FAILED,
	AV1_NO_PICTURE,
	AV1_NS_SUM,
	AV1_NS_MAX,
	AV1_HARDWARE,
	AV1_CHROMA,
	AV1_COMMANDS,
	UNKNOWN_PICTURES,
	UNUSED,
	RX_AGAIN,
	COUNT
};

static Reading reading(uint64_t seconds)
{
	Reading r;
	r.ns = seconds * 1000000000ull;
	r.values.resize(COUNT);
	r.desktopWidth = 1920;
	r.desktopHeight = 1080;
	return r;
}

static const Row* find(const std::vector<Row>& rows, const std::string& label)
{
	for (const auto& row : rows)
	{
		if (row.label == label)
			return &row;
	}
	return nullptr;
}

/* the row after the one labelled label */
static const Row* next(const std::vector<Row>& rows, const std::string& label)
{
	for (size_t x = 0; x + 1 < rows.size(); x++)
	{
		if (rows.at(x).label == label)
			return &rows.at(x + 1);
	}
	return nullptr;
}

static bool expect(const Row* row, const std::string& value, int line)
{
	if (!row)
	{
		(void)fprintf(stderr, "line %d: no row, expected '%s'\n", line, value.c_str());
		return false;
	}
	if (row->value != value)
	{
		(void)fprintf(stderr, "line %d: '%s' is '%s', expected '%s'\n", line, row->label.c_str(),
		              row->value.c_str(), value.c_str());
		return false;
	}
	return true;
}

#define EXPECT(row, value)                 \
	if (!expect((row), (value), __LINE__)) \
	return __LINE__
#define CHECK(cond)                                              \
	if (!(cond))                                                 \
	{                                                            \
		(void)fprintf(stderr, "line %d: %s\n", __LINE__, #cond); \
		return __LINE__;                                         \
	}

static int checkNames()
{
	const Names n(statNames());
	auto r = reading(1);
	r.values.at(RX) = 7;
	r.values.at(RX_AGAIN) = 99;
	r.values.at(UNKNOWN) = 5;
	CHECK(n.get(r, "NETWORK_BYTES_RECEIVED").value_or(0) == 7);
	CHECK(!n.has("RDPGFX_CODECID_UNKNOWN"));
	CHECK(!n.has("RDPGFX_CODECID_UNKNOWN_PICTURES"));
	CHECK(!n.has("FREERDP_CLIENT_STATS_UNUSED"));
	CHECK(!n.get(r, "NO_SUCH_NAME"));

	/* a reading shorter than the names, as from another client */
	Reading shorter;
	shorter.values.resize(2);
	CHECK(!n.get(shorter, "AUDIO_WAVES"));
	return 0;
}

static int checkRates()
{
	const Names n(statNames());
	auto prev = reading(10);
	auto now = reading(12);
	prev.values.at(RX) = 1000000;
	now.values.at(RX) = 1500000; /* 250000 bytes a second: 2000 kbit/s */
	now.values.at(TX) = 2500000;
	prev.values.at(AVC420) = 100;
	now.values.at(AVC420) = 160;
	prev.values.at(AVC420_BYTES) = 0;
	now.values.at(AVC420_BYTES) = 200000;
	now.values.at(CACHE) = 8;
	prev.values.at(CACHE) = 0;
	now.values.at(AV1_PICTURES) = 90;
	now.values.at(AV1_FAILED) = 2;
	now.values.at(AV1_NO_PICTURE) = 8;
	now.values.at(AV1_NS_SUM) = 400000000; /* 100 tries: 4 ms each */
	now.values.at(AV1_NS_MAX) = 12500000;
	now.values.at(AV1_HARDWARE) = 1;
	prev.values.at(AV1_PICTURES) = 30;

	const sdl::overlay::View view{ 1280, 720, 125 };
	const auto rows = sdl::overlay::realtimeRows(n, now, &prev, view);
	EXPECT(find(rows, "Resolution"), "1920 × 1080, window 1280 × 720");
	EXPECT(find(rows, "Network in (RDP)"), "2000 kbit/s, 1.5 MB this connection");
	/* without TX in prev: a counter that went up from 0 */
	EXPECT(find(rows, "Network out (RDP)"), "10000 kbit/s, 2.5 MB this connection");
	EXPECT(find(rows, "Video codecs"), "H.264 4:2:0 (AVC420) 30/s 800 kbit/s");
	EXPECT(next(rows, "Video codecs"), "CacheToSurface 4/s");
	/* no caps version yet: AV1's counters can be AV2's */
	const std::string results = std::string(av1Unknown) + " results";
	EXPECT(find(rows, results), "pictures: 90 (30.0 /s), failed: 2, no picture: 8");
	EXPECT(next(rows, results), "4.0 ms per attempt, 12.5 ms max, software");
	EXPECT(find(rows, "Session"), "2:05");

	/* no earlier reading: no rate */
	const auto first = sdl::overlay::realtimeRows(n, now, nullptr, view);
	EXPECT(find(first, "Network in (RDP)"), "– kbit/s, 1.5 MB this connection");
	EXPECT(find(first, "Video codecs"), "H.264 4:2:0 (AVC420) –/s – kbit/s");
	EXPECT(find(first, results), "pictures: 90 (– /s), failed: 2, no picture: 8");

	/* a counter that went down is a new channel, never a negative rate */
	prev.values.at(AVC420) = 500;
	prev.values.at(AV1_PICTURES) = 500;
	const auto reset = sdl::overlay::realtimeRows(n, now, &prev, view);
	EXPECT(find(reset, "Video codecs"), "H.264 4:2:0 (AVC420) –/s 800 kbit/s");
	EXPECT(find(reset, results), "pictures: 90 (– /s), failed: 2, no picture: 8");
	return 0;
}

static int checkLabels()
{
	const Names n(statNames());
	auto now = reading(1);
	now.values.at(AV1_COMMANDS) = 1;
	now.values.at(AV1_PICTURES) = 1;
	now.values.at(AV1_HARDWARE) = 2;

	/* no caps version yet: AV1's counters can be AV2's */
	auto rows = sdl::overlay::realtimeRows(n, now, nullptr, {});
	EXPECT(find(rows, "Video codecs"), std::string(av1Unknown) + " –/s – kbit/s");

#if defined(WITH_GFX_AV2)
	now.values.at(CAPS) = RDPGFX_CAPVERSION_FRDP_2;
	rows = sdl::overlay::realtimeRows(n, now, nullptr, {});
	EXPECT(find(rows, "Video codecs"), "AV2 –/s – kbit/s");
	CHECK(find(rows, "AV2 results"));
	EXPECT(next(rows, "AV2 results"), "0.0 ms per attempt, 0.0 ms max, hardware");
#endif

	/* any other caps version: AV1 */
	now.values.at(CAPS) = RDPGFX_CAPVERSION_107;
	rows = sdl::overlay::realtimeRows(n, now, nullptr, {});
	EXPECT(find(rows, "Video codecs"), "AV1 –/s – kbit/s");
	CHECK(find(rows, "AV1 results"));
	EXPECT(next(rows, "AV1 results"), "0.0 ms per attempt, 0.0 ms max, hardware");

	/* the hardware is not known: nothing said */
	now.values.at(AV1_HARDWARE) = 0;
	const auto unknownHw = sdl::overlay::realtimeRows(n, now, nullptr, {});
	EXPECT(next(unknownHw, "AV1 results"), "0.0 ms per attempt, 0.0 ms max");

	/* the chroma the decoder learnt from the stream: after the codec's name in its codec row
	 * and its decoder rows, nothing while it is not known */
	now.values.at(AV1_CHROMA) = 444;
	const auto i444 = sdl::overlay::realtimeRows(n, now, nullptr, {});
	CHECK(find(i444, "AV1 4:4:4 results"));
	EXPECT(find(i444, "Video codecs"), "AV1 4:4:4 –/s – kbit/s");
	now.values.at(AV1_CHROMA) = 420;
	const auto i420 = sdl::overlay::realtimeRows(n, now, nullptr, {});
	CHECK(find(i420, "AV1 4:2:0 results"));
	EXPECT(find(i420, "Video codecs"), "AV1 4:2:0 –/s – kbit/s");
	now.values.at(AV1_CHROMA) = 0;
	const auto noChroma = sdl::overlay::realtimeRows(n, now, nullptr, {});
	CHECK(find(noChroma, "AV1 results"));
	CHECK(!find(noChroma, "AV1 4:4:4 results"));

	/* nothing decoded: no codec and no decoder rows */
	const auto empty = sdl::overlay::realtimeRows(n, reading(1), nullptr, {});
	EXPECT(find(empty, "Video codecs"), "no updates yet");
	CHECK(!find(empty, std::string(av1Unknown) + " results"));
	return 0;
}

static int checkNetworkAndAudio()
{
	const Names n(statNames());
	auto now = reading(1);
	auto rows = sdl::overlay::realtimeRows(n, now, nullptr, {});
	EXPECT(find(rows, rttLabel), "not measured");
	EXPECT(find(rows, bandwidthLabel), "not measured");
	EXPECT(find(rows, "Audio codec"), "no audio yet");
	CHECK(!find(rows, "Audio received"));

	now.values.at(RTT) = 23;
	now.values.at(RTT_BASE) = 11;
	now.values.at(KBPS) = 54000;
	now.values.at(TAG) = 0x704F; /* Opus */
	now.values.at(WAVES) = 500;
	now.values.at(OVERRUN) = 3;
	now.values.at(UNDECODABLE) = 1;
	now.values.at(DELAY) = 42;
	auto prev = reading(0);
	prev.values.at(WAVES) = 450;
	rows = sdl::overlay::realtimeRows(n, now, &prev, {});
	EXPECT(find(rows, rttLabel), "23 ms (lowest 11)");
	EXPECT(find(rows, bandwidthLabel), "54000 kbit/s");
	EXPECT(find(rows, "Audio codec"), "OPUS");
	EXPECT(find(rows, "Audio received"), "50.0 /s, 500 total, 4 dropped, 42 ms delay");

	now.values.at(RTT) = 800;
	now.values.at(RTT_BASE) = 231;
	rows = sdl::overlay::realtimeRows(n, now, &prev, {});
	EXPECT(find(rows, rttLabel), "800 ms (lowest 231), slow: picture, typing and sound may lag");

	/* a client without the graphics channel's statistics: no codec row at all */
	const Names few({ "NETWORK_BYTES_RECEIVED" });
	rows = sdl::overlay::realtimeRows(few, reading(1), nullptr, {});
	CHECK(!find(rows, "Video codecs"));
	CHECK(!find(rows, rttLabel));
	return 0;
}

static int checkClient()
{
	const Names n(statNames());
	auto now = reading(1);
	const std::vector<Ability> can = { { "H.264", 420, 8, "", "", false },
		                               { "AV1", 420, 8, "", "", false },
		                               { "AV1", 444, 8, "", "", false } };
	/* nothing decoded yet: what it can, no backend */
	auto rows = sdl::overlay::clientAbilityRows(n, now, can);
	CHECK(rows.size() == 3);
	EXPECT(find(rows, "This client can"), "H.264 4:2:0 8-bit");
	CHECK(rows.at(1).label.empty() && (rows.at(1).value == "AV1 4:2:0 8-bit"));

	/* AV1 4:2:0 decoded by dav1d: named on 4:2:0 only, not on 4:4:4 (one codec ID for both) */
	now.values.at(AV1_PICTURES) = 3;
	now.values.at(AV1_HARDWARE) = 1;
	now.values.at(AV1_CHROMA) = 420;
	now.values.at(CAPS) = RDPGFX_CAPVERSION_107;
	now.backends.emplace_back("AV1", "dav1d");
	rows = sdl::overlay::clientAbilityRows(n, now, can);
	CHECK(rows.at(1).value == "AV1 4:2:0 8-bit: dav1d (software)");
	CHECK(rows.at(2).value == "AV1 4:4:4 8-bit");

	/* AV1 4:4:4 on a GPU without AV1 Profile 1: dav1d, and why, in this row only */
	now.values.at(AV1_CHROMA) = 444;
	now.notes.emplace_back("AV1", "no GPU decoder takes this profile");
	rows = sdl::overlay::clientAbilityRows(n, now, can);
	CHECK(rows.at(1).value == "AV1 4:2:0 8-bit");
	CHECK(rows.at(2).value ==
	      "AV1 4:4:4 8-bit: dav1d (software), no GPU decoder takes this profile");
	now.strings = { { "SERVER_ENCODER_CODEC", "AV1" }, { "SERVER_ENCODER", "libaom" } };
	const auto pair = sdl::overlay::livePair(n, now);
	CHECK(pair.find("dav1d (software)") != std::string::npos);
	CHECK(pair.find("no GPU decoder") == std::string::npos); /* said once */
	now.strings.clear();
	now.notes.clear();
	now.values.at(AV1_CHROMA) = 420;

	/* no backend name, no word on hardware */
	now.backends.clear();
	now.values.at(AV1_HARDWARE) = 0;
	rows = sdl::overlay::clientAbilityRows(n, now, can);
	CHECK(rows.at(1).value == "AV1 4:2:0 8-bit: unknown");

	/* a build without video decoders */
	rows = sdl::overlay::clientAbilityRows(n, now, std::vector<Ability>{});
	EXPECT(find(rows, "This client can"), "no video codec");

	/* not known yet is not "can't" */
	rows = sdl::overlay::clientAbilityRows(n, now, std::nullopt);
	CHECK(rows.size() == 1);
	EXPECT(find(rows, "This client can"), "being checked");

	const char* config = "Build configuration: WITH_A=ON WITH_B=OFF\n"
	                     "Build type:          Release\n"
	                     "CFLAGS:              -O2\n"
	                     "Compiler:            GNU, 16.2.0\n"
	                     "Target architecture: x86_64\n";
	CHECK(sdl::overlay::buildSummary(config) == "Release, GNU, 16.2.0, x86_64");
	CHECK(sdl::overlay::buildSummary(nullptr).empty());

	/* the FreeRDP row: a release's name alone, else the version and the revision */
	CHECK(sdl::overlay::versionText("3.33.2-dev0", "release-20261123.9") == "release-20261123.9");
	CHECK(sdl::overlay::versionText("3.33.2-dev0", "release-20261123.9\n") == "release-20261123.9");
	CHECK(sdl::overlay::versionText("3.33.2-dev0", "8e629d271") == "3.33.2-dev0 (8e629d271)");
	CHECK(sdl::overlay::versionText("3.33.2-dev0", "n/a") == "3.33.2-dev0");
	CHECK(sdl::overlay::versionText("3.33.2-dev0", "") == "3.33.2-dev0");
	CHECK(sdl::overlay::versionText("3.33.2-dev0", nullptr) == "3.33.2-dev0");
	CHECK(sdl::overlay::versionText("3.33.2", "release-") == "3.33.2 (release-)");
	CHECK(sdl::overlay::versionText(nullptr, "8e629d271") == "8e629d271");
	return 0;
}
static bool overlap(const sdl::overlay::Box& a, const sdl::overlay::Box& b)
{
	return (a.x < b.x + b.w) && (b.x < a.x + a.w) && (a.y < b.y + b.h) && (b.y < a.y + a.h);
}

static sdl::overlay::Box box(float w, float h)
{
	return { 0, 0, w, h };
}

/* frames, bytes in, bytes out: 30 frames and 125000 bytes (1000 kbit/s) in a second */
static Reading counters(uint64_t seconds, uint64_t frames, uint64_t rx)
{
	Reading r;
	r.ns = seconds * 1000000000ull;
	r.values = { frames, rx, 0 };
	return r;
}

static int checkAverages()
{
	const Names n({ "RDPGFX_FRAMES_DECODED", "NETWORK_BYTES_RECEIVED", "NETWORK_BYTES_SENT" });
	sdl::overlay::History h;
	CHECK(sdl::overlay::averageRows(n, h).empty());

	h.add(counters(0, 0, 0));
	auto rows = sdl::overlay::averageRows(n, h);
	EXPECT(find(rows, "Frames"), "1 s – · 5 s – · 1 min – · 5 min – /s");

	uint64_t frames = 0;
	uint64_t rx = 0;
	for (uint64_t t = 1; t <= 6; t++)
		h.add(counters(t, frames += 30, rx += 125000));
	rows = sdl::overlay::averageRows(n, h);
	EXPECT(find(rows, "Frames"), "1 s 30.0 · 5 s 30.0 · 1 min – · 5 min – /s");
	EXPECT(find(rows, "Network in"), "1 s 1000 · 5 s 1000 · 1 min – · 5 min – kbit/s");
	EXPECT(find(rows, "Network out"), "1 s 0 · 5 s 0 · 1 min – · 5 min – kbit/s");

	/* five minutes at 30 frames a second, then five seconds at 60 */
	for (uint64_t t = 7; t <= 300; t++)
		h.add(counters(t, frames += 30, rx += 125000));
	for (uint64_t t = 301; t <= 305; t++)
		h.add(counters(t, frames += 60, rx += 125000));
	rows = sdl::overlay::averageRows(n, h);
	/* 1 min: (55 * 30 + 5 * 60) / 60, 5 min: (295 * 30 + 5 * 60) / 300 */
	EXPECT(find(rows, "Frames"), "1 s 60.0 · 5 s 60.0 · 1 min 32.5 · 5 min 30.5 /s");
	/* five minutes and the base reading before them, no more */
	CHECK(h.size() == 301);

	/* a counter that went down is a new connection: no window reaches over it */
	h.add(counters(306, 10, 0));
	rows = sdl::overlay::averageRows(n, h);
	EXPECT(find(rows, "Frames"), "1 s – · 5 s – · 1 min – · 5 min – /s");

	/* a reading that is not newer starts over */
	h.add(counters(306, 20, 0));
	CHECK(h.size() == 1);
	h.clear();
	CHECK(!h.latest());
	return 0;
}

static int checkLayout()
{
	const sdl::overlay::Box none{};

	/* all fit side by side: the server part under the client part, the right one at the top
	 * right */
	auto l = sdl::overlay::layout(box(400, 100), box(300, 80), box(300, 200), 1280, 12);
	CHECK(l.left.x == 12);
	CHECK(l.left.y == 12);
	CHECK(l.server.x == 12);
	CHECK(l.server.y == 12 + 100 + 12);
	CHECK(l.right.x == 1280 - 12 - 300);
	CHECK(l.right.y == 12);

	/* the 1000 px window of the rig: the right part goes under the left column */
	l = sdl::overlay::layout(box(590, 110), none, box(480, 200), 1000, 12);
	CHECK(l.right.y == 12 + 110 + 12);
	CHECK(l.right.x == 1000 - 12 - 480);
	l = sdl::overlay::layout(box(590, 110), box(300, 80), box(480, 200), 1000, 12);
	CHECK(l.right.y == 12 + 110 + 12 + 80 + 12);
	CHECK(l.right.x == 1000 - 12 - 480);

	/* a wide server part decides the column too: the client part alone would fit beside */
	l = sdl::overlay::layout(box(300, 110), box(700, 80), box(480, 200), 1100, 12);
	CHECK(l.right.y == 12 + 110 + 12 + 80 + 12);

	/* narrower than the right part: it starts at the left edge, still under the column */
	l = sdl::overlay::layout(box(590, 110), none, box(480, 200), 400, 12);
	CHECK(l.right.x == 0);
	CHECK(l.right.y == 134);

	/* no client part: the server part at the top; no part at all: the right one stays at the
	 * top */
	l = sdl::overlay::layout(none, box(300, 80), box(480, 200), 1280, 12);
	CHECK(l.server.y == 12);
	CHECK(l.right.y == 12);
	l = sdl::overlay::layout(none, none, box(480, 200), 400, 12);
	CHECK(l.right.y == 12);

	/* at any width no part covers another */
	for (int w = 50; w <= 3000; w += 7)
	{
		const auto width = static_cast<float>(w);
		for (const auto& sizes : { std::array<float, 6>{ 590, 110, 300, 80, 480, 200 },
		                           std::array<float, 6>{ 100, 300, 600, 120, 900, 50 },
		                           std::array<float, 6>{ 700, 90, 0, 0, 700, 400 },
		                           std::array<float, 6>{ 0, 0, 500, 160, 700, 400 } })
		{
			l = sdl::overlay::layout(box(sizes.at(0), sizes.at(1)), box(sizes.at(2), sizes.at(3)),
			                         box(sizes.at(4), sizes.at(5)), width, 12);
			const bool server = (sizes.at(2) > 0);
			if (overlap(l.left, l.right) || (server && overlap(l.server, l.right)) ||
			    (server && overlap(l.left, l.server)))
			{
				(void)fprintf(stderr, "overlap at width %.0f\n", static_cast<double>(width));
				return __LINE__;
			}
		}
	}
	return 0;
}

static int checkServer()
{
	const std::vector<std::string> serverNames = {
		"RDP_VERSION",
		"SERVER_RDP_VERSION",
		"SERVER_OS_MAJOR_TYPE",
		"SERVER_OS_MINOR_TYPE",
		"SERVER_PORT",
		"GFX_CAPS_VERSION",
		"GFX_CAPS_FLAGS",
		"RDPGFX_SURFACES",
		"RDPGFX_SURFACE1_CODECID",
		"RDPGFX_SURFACE1_WIDTH",
		"RDPGFX_SURFACE1_HEIGHT",
		"RDPGFX_SURFACE2_CODECID",
		"RDPGFX_SURFACE2_WIDTH",
		"RDPGFX_SURFACE2_HEIGHT",
	};
	const Names n(serverNames);
	Reading r;
	r.values.resize(serverNames.size());

	/* before the server announced anything: no row */
	CHECK(sdl::overlay::serverRows(n, r).empty());

	r.values = { RDP_VERSION_10_7,
		         RDP_VERSION_10_12,
		         OSMAJORTYPE_UNIX,
		         OSMINORTYPE_NATIVE_XSERVER,
		         3390,
		         RDPGFX_CAPVERSION_107,
		         RDPGFX_CAPS_FLAG_SMALL_CACHE,
		         6,
		         RDPGFX_CODECID_PLANAR,
		         1280,
		         720,
		         UINT32_MAX,
		         640,
		         480 };
	r.strings = { { "SERVER_HOSTNAME", "server.test" }, { "SERVER_CERT_CN", "cn.test" } };
	const auto rows = sdl::overlay::serverRows(n, r);
	CHECK(rows.size() == 8);
	CHECK(rows.front().label == "RDP version");
	EXPECT(find(rows, "RDP version"), "10.7 (server 10.12)");
	EXPECT(find(rows, "Server OS"), "Unix / native X server");
	EXPECT(find(rows, "Graphics caps"), "10.7, flags: small cache");
	EXPECT(find(rows, "Surface 1"), "1280 × 720, Planar");
	EXPECT(find(rows, "Surface 2"), "640 × 480, no picture yet");
	EXPECT(find(rows, "Surfaces"), "+2 more");
	EXPECT(find(rows, "Host"), "server.test:3390");
	EXPECT(find(rows, "Certificate"), "cn.test");
	CHECK(!find(rows, "Transport")); /* not connected yet: no row */

	/* how the connection reaches the server, right under where */
	r.strings.emplace_back("TRANSPORT", "TCP (QUIC got no answer at server.test:3387 in 5.0 s)");
	const auto over = sdl::overlay::serverRows(n, r);
	EXPECT(find(over, "Transport"), "TCP (QUIC got no answer at server.test:3387 in 5.0 s)");
	EXPECT(next(over, "Host"), "TCP (QUIC got no answer at server.test:3387 in 5.0 s)");

	/* the same version on both sides is named once; no certificate yet, no row */
	r.values.at(1) = RDP_VERSION_10_7;
	r.strings = { { "SERVER_HOSTNAME", "server.test" } };
	const auto same = sdl::overlay::serverRows(n, r);
	EXPECT(find(same, "RDP version"), "10.7");
	CHECK(!find(same, "Certificate"));
	CHECK(!find(same, "Server times"));
	return 0;
}

/* the server's own measurements over its statistics channel */
static int checkServerStats()
{
	const std::vector<std::string> names = {
		"SERVER_GFX_PERIODS",
		"SERVER_GFX_PERIOD_MS",
		"SERVER_GFX_CAPTURED",
		"SERVER_GFX_SENT",
		"SERVER_GFX_HELD",
		"SERVER_GFX_MERGED",
		"SERVER_GFX_ACK_DELAY_AVG_MS",
		"SERVER_GFX_ACK_DELAY_MIN_MS",
		"SERVER_GFX_ACK_DELAY_MAX_MS",
		"SERVER_GFX_ENCODE_AVG_US",
		"SERVER_GFX_ENCODE_MAX_US",
		"SERVER_GFX_IN_FLIGHT_MAX",
		"SERVER_GFX_IN_FLIGHT_LIMIT",
		"SERVER_GFX_CAPTURE_AVG_US",
		"SERVER_GFX_ROUND_AVG_US",
	};
	const Names n(names);
	Reading r;
	r.values.assign(names.size(), 0);

	/* no report yet (or a server that sends none): no row, whatever else reads */
	r.values.at(2) = 300;
	CHECK(sdl::overlay::serverRows(n, r).empty());

	r.values = { 3, 5000, 104, 103, 2, 1, 27, 8, 66, 29880, 41000, 1, 8, 15610, 46420 };
	auto rows = sdl::overlay::serverRows(n, r);
	CHECK(rows.size() == 3);
	EXPECT(find(rows, "Server frames (5.0 s)"), "20.8 captured, 20.6 sent /s, 2 held, 1 merged");
	EXPECT(find(rows, "Server times"),
	       "capture 15.6 ms, encode 29.9 ms (max 41.0 ms), round 46.4 ms");
	EXPECT(find(rows, "Server acks"), "27 ms (8–66), in flight 1 of 8");

	/* a server that does not measure capture and round (Windows, macOS): left out */
	r.values.at(13) = 0;
	r.values.at(14) = 0;
	rows = sdl::overlay::serverRows(n, r);
	EXPECT(find(rows, "Server times"), "encode 29.9 ms (max 41.0 ms)");

	/* no period length: no rate */
	r.values.at(1) = 0;
	rows = sdl::overlay::serverRows(n, r);
	EXPECT(find(rows, "Server frames (0.0 s)"), "– captured, – sent /s, 2 held, 1 merged");
	return 0;
}

/* The server's SERVER_ABILITIES string (client_stats, from ASTATS_PDU_ABILITIES) */
static int checkParseAbilities()
{
	const auto list = sdl::overlay::parseAbilities(
	    "HEVC 4:4:4 10-bit: Kvazaar (software); AV1 4:2:0 8-bit: libaom (software, off); "
	    "H.264 4:2:0 8-bit: Media Foundation (hardware); AV2 4:4:4 8-bit: libavm (unknown)");
	CHECK(list.size() == 4);
	CHECK((list.at(0).codec == "HEVC") && (list.at(0).chroma == 444) && (list.at(0).depth == 10) &&
	      (list.at(0).backend == "Kvazaar") && (list.at(0).hardware == "software") &&
	      !list.at(0).off);
	CHECK((list.at(1).codec == "AV1") && (list.at(1).chroma == 420) && (list.at(1).depth == 8) &&
	      (list.at(1).backend == "libaom") && (list.at(1).hardware == "software") &&
	      list.at(1).off);
	CHECK((list.at(2).backend == "Media Foundation") && (list.at(2).hardware == "hardware"));
	CHECK(list.at(3).hardware == "unknown");

	/* written back the same way */
	CHECK(sdl::overlay::abilityText(list.at(0)) == "HEVC 4:4:4 10-bit: Kvazaar (software)");
	CHECK(sdl::overlay::abilityText(list.at(1)) == "AV1 4:2:0 8-bit: libaom (software, off)");

	/* what does not read as an entry is left out, the rest kept */
	const auto odd = sdl::overlay::parseAbilities(
	    "; HEVC 4:2:2 8-bit: x (software); HEVC 4:2:0 12-bit: x (software); garbage; "
	    "HEVC 4:2:0 8-bit x (software); HEVC 4:2:0 8-bit: x; H.264 4:4:4 8-bit: OpenH264 "
	    "(software);");
	CHECK(odd.size() == 1);
	CHECK((odd.at(0).codec == "H.264") && (odd.at(0).backend == "OpenH264"));
	CHECK(sdl::overlay::parseAbilities("").empty());
	return 0;
}

/* Boss Cong's RTX 5070, AV1 4:4:4 (2026-12-05): the overlay must name the decoder of every AV1
 * form, where it runs, and off the GPU why (decode order v32, decisions v5 #1): never an empty
 * decoder, never one that says neither software nor hardware */
static int checkAv1LiveEveryForm()
{
	const std::vector<std::string> names = {
		"RDPGFX_CODECID_AV1_PICTURES",  "RDPGFX_CODECID_AV1_FAILED",
		"RDPGFX_CODECID_AV1_NO_PICTURE", "RDPGFX_CODECID_AV1_HARDWARE",
		"RDPGFX_CODECID_AV1_BIT_DEPTH", "RDPGFX_CODECID_AV1_CHROMA",
		"SERVER_ENCODER_CHROMA",        "SERVER_ENCODER_BIT_DEPTH",
		"SERVER_ENCODER_HARDWARE",
	};
	enum
	{
		PICTURES,
		FAILED,
		NO_PICTURE,
		HARDWARE,
		DEPTH,
		CHROMA,
		E_CHROMA,
		E_DEPTH,
		E_HARDWARE
	};
	const Names n(names);
	struct Form
	{
		uint64_t chroma;
		uint64_t depth;
		bool hardware;
		const char* backend;
		const char* note;
	};
	const Form forms[] = {
		{ 420, 8, true, "D3D11VA", nullptr },
		{ 420, 10, false, "dav1d", "D3D11VA: this path decodes AV1 8-bit 4:2:0 only" },
		{ 444, 8, false, "dav1d",
		  "D3D11VA: NVIDIA GeForce RTX 5070 Laptop GPU has no AV1 Profile 1 (4:4:4) decoder" },
		{ 444, 10, false, "dav1d",
		  "D3D11VA: NVIDIA GeForce RTX 5070 Laptop GPU has no AV1 Profile 1 (4:4:4) decoder" },
		/* a decoder that did not say its name */
		{ 444, 8, false, "", nullptr },
	};
	for (const auto& f : forms)
	{
		Reading r;
		r.values.assign(names.size(), 0);
		r.values.at(PICTURES) = 30;
		r.values.at(HARDWARE) = f.hardware ? 2 : 1;
		r.values.at(DEPTH) = f.depth;
		r.values.at(CHROMA) = f.chroma;
		r.values.at(E_CHROMA) = f.chroma;
		r.values.at(E_DEPTH) = f.depth;
		r.values.at(E_HARDWARE) = 1;
		r.backends = { { "AV1", f.backend } };
		if (f.note)
			r.notes = { { "AV1", f.note } };
		r.strings = { { "SERVER_ENCODER_CODEC", "AV1" }, { "SERVER_ENCODER", "libaom" } };

		const std::string where = f.hardware ? " (hardware)" : " (software)";
		const std::string decoder = std::string(*f.backend ? f.backend : "unknown") + where;
		const std::string form = std::string("AV1 ") + ((f.chroma == 444) ? "4:4:4 " : "4:2:0 ") +
		                         std::to_string(f.depth) + "-bit";
		/* the log's line (the bar's short form: TestSDLTopBar checkShortPair) */
		const auto pair = sdl::overlay::livePair(n, r);
		CHECK(pair == form + ": libaom (software) \xE2\x86\x92 " + decoder);
		/* the overlay's Live part: the pair, and why when it is not on the GPU */
		const auto rows = sdl::overlay::liveRows(n, r);
		EXPECT(find(rows, "Encoder \xC2\xBB decoder"),
		       form + ": libaom (software) \xC2\xBB " + decoder);
		/* braces: EXPECT is an if without one, an else would bind to it */
		if (f.note)
		{
			EXPECT(find(rows, "Not on the GPU"), f.note);
		}
		else
		{
			CHECK(!find(rows, "Not on the GPU"));
		}
		if (f.depth > 8)
		{
			EXPECT(find(rows, "10-bit"), "smoother gradients, not HDR");
		}
		else
		{
			CHECK(!find(rows, "10-bit"));
		}
	}
	return 0;
}

/* Boss's ask: the codec and where it runs, on both ends, and both ends' abilities: the live pair
 * from the server's encoder (ASTATS_PDU_ENCODER) and the client's decoder, the server's list
 * (ASTATS_PDU_ABILITIES) with what this client cannot decode marked, and a line for a server that
 * does not tell */
static int checkAbilities()
{
	const std::vector<std::string> names = {
		"RDPGFX_CODECID_HEVC444_PICTURES",   "RDPGFX_CODECID_HEVC444_FAILED",
		"RDPGFX_CODECID_HEVC444_NO_PICTURE", "RDPGFX_CODECID_HEVC444_HARDWARE",
		"RDPGFX_CODECID_HEVC444_BIT_DEPTH",  "SERVER_ENCODER_CHROMA",
		"SERVER_ENCODER_BIT_DEPTH",          "SERVER_ENCODER_HARDWARE",
		"SERVER_ABILITIES_UPDATES",          "SERVER_GFX_PERIODS",
	};
	enum
	{
		PICTURES,
		FAILED,
		NO_PICTURE,
		HARDWARE,
		DEPTH,
		E_CHROMA,
		E_DEPTH,
		E_HARDWARE,
		UPDATES,
		PERIODS
	};
	const Names n(names);
	Reading r;
	r.values.assign(names.size(), 0);
	const std::vector<Ability> can = { { "H.264", 420, 8, "", "", false },
		                               { "HEVC", 444, 8, "", "", false },
		                               { "HEVC", 444, 10, "", "", false } };

	/* an old server, early: nothing yet, it may still tell */
	CHECK(sdl::overlay::abilityRows(n, r, can, 0).empty());
	CHECK(sdl::overlay::serverRows(n, r).empty());
	/* no statistics channel after the wait (xrdp, GRD, Windows, or no /astats) */
	auto rows = sdl::overlay::abilityRows(n, r, can, sdl::overlay::abilitiesWaitSeconds);
	EXPECT(find(rows, "This server can"),
	       "this server doesn't tell its abilities (no statistics channel, /astats)");
	/* an older FreeRDP server: its channel is up (HELLO), it may still tell until its first
	 * report, then it is clear */
	r.strings = { { "SERVER_CONNECTION_ID", "00ab00cd00ef0012" } };
	CHECK(sdl::overlay::abilityRows(n, r, can, 30).empty());
	r.values.at(PERIODS) = 1;
	rows = sdl::overlay::abilityRows(n, r, can, 30);
	EXPECT(find(rows, "This server can"), "this server doesn't tell its abilities");
	CHECK(!find(rows, "Live"));
	CHECK(sdl::overlay::liveRows(n, r).empty());

	/* his host's session: HEVC 4:4:4 10-bit, software at both ends */
	r.values = { 120, 0, 0, 1, 10, 444, 10, 1, 0, 1 };
	r.backends = { { "HEVC444", "libavcodec" } };
	r.strings = { { "SERVER_ENCODER_CODEC", "HEVC" }, { "SERVER_ENCODER", "Kvazaar" } };
	/* the pair in use heads the Live part, no longer the server's */
	rows = sdl::overlay::abilityRows(n, r, can, 30);
	CHECK(!find(rows, "Live") && !find(rows, "Encoder » decoder"));
	rows = sdl::overlay::liveRows(n, r);
	CHECK(rows.size() == 2);
	EXPECT(find(rows, "Encoder » decoder"),
	       "HEVC 4:4:4 10-bit: Kvazaar (software) » libavcodec (software)");
	EXPECT(find(rows, "10-bit"), "smoother gradients, not HDR");
	CHECK(sdl::overlay::livePair(n, r) ==
	      "HEVC 4:4:4 10-bit: Kvazaar (software) → libavcodec (software)");
	rows = sdl::overlay::clientAbilityRows(n, r, can);
	CHECK(rows.at(1).value == "HEVC 4:4:4 8-bit");
	CHECK(rows.at(2).value == "HEVC 4:4:4 10-bit: libavcodec (software)");

	/* the brief's pair: 8 bits, Kvazaar on the server, VideoToolbox in hardware here */
	r.values = { 120, 0, 0, 2, 8, 444, 8, 1, 0, 1 };
	r.backends = { { "HEVC444", "VideoToolbox" } };
	CHECK(sdl::overlay::livePair(n, r) ==
	      "HEVC 4:4:4 8-bit: Kvazaar (software) → VideoToolbox (hardware)");

	/* a server that does not know where its encoder runs; no picture decoded yet */
	r.values.at(E_HARDWARE) = 0;
	r.values.at(PICTURES) = 0;
	CHECK(sdl::overlay::livePair(n, r) == "HEVC 4:4:4 8-bit: Kvazaar → no picture yet");

	/* the server told its list: one row each, what this client cannot decode marked, "off"
	 * kept */
	r.values.at(UPDATES) = 1;
	r.strings.emplace_back("SERVER_ABILITIES", "HEVC 4:4:4 8-bit: Kvazaar (software); "
	                                           "AV1 4:2:0 8-bit: libaom (software, off); "
	                                           "H.264 4:2:0 8-bit: OpenH264 (software)");
	rows = sdl::overlay::abilityRows(n, r, can, 30);
	CHECK(rows.size() == 3);
	CHECK(rows.at(0).label == "This server can");
	EXPECT(find(rows, "This server can"), "HEVC 4:4:4 8-bit: Kvazaar (software)");
	CHECK(rows.at(1).label.empty() &&
	      (rows.at(1).value == "AV1 4:2:0 8-bit: libaom (software, off) · not this client"));
	CHECK(rows.at(2).value == "H.264 4:2:0 8-bit: OpenH264 (software)");
	/* this client's decoders not known yet: nothing is marked */
	rows = sdl::overlay::abilityRows(n, r, std::nullopt, 30);
	CHECK(rows.size() == 3);
	CHECK(std::none_of(rows.begin(), rows.end(), [](const auto& row)
	                   { return row.value.find("not this client") != std::string::npos; }));
	CHECK(sdl::overlay::liveRows(n, r).size() == 1);

	/* the three parts' titles, the same words as the web page's */
	CHECK(std::string(sdl::overlay::liveTitle) == "Live: this session now");
	CHECK(std::string(sdl::overlay::serverTitle) == "Server: what it is and can");
	CHECK(std::string(sdl::overlay::clientTitle) == "This client: what it is and can");

	/* a list told empty is a list: it can encode no video codec */
	r.strings.back().second = "";
	rows = sdl::overlay::abilityRows(n, r, can, 30);
	EXPECT(find(rows, "This server can"), "no video codec");

	/* canDecode: codec, chroma and depth */
	CHECK(sdl::overlay::canDecode(can, { "HEVC", 444, 10, "", "", false }));
	CHECK(!sdl::overlay::canDecode(can, { "HEVC", 420, 8, "", "", false }));
	CHECK(!sdl::overlay::canDecode(can, { "H.264", 420, 10, "", "", false }));
	CHECK(sdl::overlay::canDecode({ { "AV1", 420, 0, "", "", false } },
	                              { "AV1", 420, 10, "", "", false }));
	return 0;
}

/* The client log: each line once, the pair again when it changes */
static int checkAbilityLog()
{
	const std::vector<std::string> names = {
		"RDPGFX_CODECID_HEVC444_PICTURES",
		"RDPGFX_CODECID_HEVC444_HARDWARE",
		"SERVER_ENCODER_CHROMA",
		"SERVER_ENCODER_BIT_DEPTH",
		"SERVER_ENCODER_HARDWARE",
		"SERVER_ABILITIES_UPDATES",
		"SERVER_GFX_PERIODS",
	};
	const Names n(names);
	Reading r;
	r.values.assign(names.size(), 0);
	const std::vector<Ability> can = { { "H.264", 420, 8, "", "", false },
		                               { "HEVC", 444, 8, "", "", false } };

	sdl::overlay::AbilityLog log;
	auto lines = log.lines(n, r, can, 0);
	CHECK(lines.size() == 1);
	CHECK(lines.at(0) == "this client can: H.264 4:2:0 8-bit; HEVC 4:4:4 8-bit");
	CHECK(log.lines(n, r, can, 1).empty());

	/* an old server: said once */
	lines = log.lines(n, r, can, sdl::overlay::abilitiesWaitSeconds);
	CHECK(lines.size() == 1);
	CHECK(lines.at(0) == "this server doesn't tell its abilities (no statistics channel, /astats)");
	CHECK(log.lines(n, r, can, 60).empty());

	/* the pair: not before the client decoded a picture, then once, then on a change */
	r.strings = { { "SERVER_ENCODER_CODEC", "HEVC" }, { "SERVER_ENCODER", "Kvazaar" } };
	r.values = { 0, 0, 444, 8, 1, 0, 0 };
	CHECK(log.lines(n, r, can, 61).empty());
	r.values.at(0) = 1;
	r.values.at(1) = 2;
	r.backends = { { "HEVC444", "VideoToolbox" } };
	lines = log.lines(n, r, can, 62);
	CHECK(lines.size() == 1);
	CHECK(lines.at(0) == "live: HEVC 4:4:4 8-bit: Kvazaar (software) → VideoToolbox (hardware)");
	r.values.at(0) = 100;
	CHECK(log.lines(n, r, can, 63).empty());
	r.backends = { { "HEVC444", "libavcodec" } };
	r.values.at(1) = 1;
	lines = log.lines(n, r, can, 64);
	CHECK(lines.size() == 1);
	CHECK(lines.at(0) == "live: HEVC 4:4:4 8-bit: Kvazaar (software) → libavcodec (software)");

	/* a server that tells: no "doesn't tell" line */
	sdl::overlay::AbilityLog told;
	r.values.at(5) = 1;
	r.values.at(6) = 3;
	lines = told.lines(n, r, can, 60);
	CHECK(lines.size() == 2);
	CHECK(lines.at(1).rfind("live: ", 0) == 0);
	return 0;
}

/* the PO's must-fix (codec-system design v5 §2c, §3.3): every form of both lists shows the
 * hardware round (its backend and GPU, or "no" and why) and the software round, the same answer
 * /codec-list prints; a GPU-less host says why it has no hardware */
static int checkRounds()
{
	const std::string dash = " \xE2\x80\x94 ";
	/* the server's line, as astats_abilities_text writes it: two entries per form */
	const auto server = sdl::overlay::parseAbilities(
	    "HEVC 4:2:0 8-bit: VA-API (hardware, Intel(R) UHD Graphics 770); "
	    "HEVC 4:2:0 8-bit: Kvazaar (software); "
	    "AV2 4:2:0 8-bit: hardware: no" +
	    dash +
	    "no hardware encoder for AV2 on this system; "
	    "AV2 4:2:0 8-bit: libavm (software, off); "
	    "AV1 4:4:4 10-bit: hardware: no" +
	    dash +
	    "VA-API: no render node, NVENC: not in this build; "
	    "AV1 4:4:4 10-bit: software: no" +
	    dash + "this libaom does not encode AV1 4:4:4 10-bit");
	CHECK(server.size() == 3);
	CHECK(sdl::overlay::hasRounds(server.at(0)) && sdl::overlay::hasRounds(server.at(1)));
	CHECK(server.at(0).hardwareRound.backend == "VA-API");
	CHECK(server.at(0).hardwareRound.detail == "Intel(R) UHD Graphics 770");
	CHECK(server.at(0).softwareRound.backend == "Kvazaar");
	CHECK(sdl::overlay::abilityText(server.at(0)) ==
	      "HEVC 4:2:0 8-bit: VA-API (hardware, Intel(R) UHD Graphics 770) · Kvazaar (software)");
	CHECK(server.at(1).off);
	CHECK(sdl::overlay::abilityText(server.at(1)) ==
	      "AV2 4:2:0 8-bit: hardware: no" + dash +
	          "no hardware encoder for AV2 on this system · libavm (software) · off");
	CHECK(!sdl::overlay::canDo(server.at(2)));
	CHECK(sdl::overlay::abilityText(server.at(2)) ==
	      "AV1 4:4:4 10-bit: hardware: no" + dash +
	          "VA-API: no render node, NVENC: not in this build · software: no" + dash +
	          "this libaom does not encode AV1 4:4:4 10-bit");

	/* this client's forms from its probe: both rounds each, a GPU-less client says why */
	Ability hevc{ "HEVC", 420, 8, "", "", false };
	hevc.hardwareRound = { true, "", "VA-API: no render node (/dev/dri/renderD*)" };
	hevc.softwareRound = { true, "libavcodec", "" };
	Ability av1{ "AV1", 444, 10, "", "", false };
	av1.hardwareRound = { true, "D3D11VA", "NVIDIA GeForce RTX 5070 Laptop GPU" };
	av1.softwareRound = { true, "dav1d", "" };
	Ability av2{ "AV2", 420, 8, "", "", false };
	av2.hardwareRound = { true, "", "no hardware decoder for AV2 on this system" };
	av2.softwareRound = { true, "", "not in this build" };
	const std::vector<Ability> client = { hevc, av1, av2 };

	const std::vector<std::string> names = { "RDPGFX_CODECID_HEVC420_PICTURES",
		                                     "RDPGFX_CODECID_HEVC420_HARDWARE",
		                                     "SERVER_ABILITIES_UPDATES" };
	const Names n(names);
	Reading r;
	r.values.assign(names.size(), 0);
	auto rows = sdl::overlay::clientAbilityRows(n, r, client);
	CHECK(rows.size() == 3);
	EXPECT(find(rows, "This client can"), "HEVC 4:2:0 8-bit: hardware: no" + dash +
	                                          "VA-API: no render node (/dev/dri/renderD*) · "
	                                          "libavcodec (software)");
	CHECK(rows.at(1).label.empty() &&
	      (rows.at(1).value == "AV1 4:4:4 10-bit: D3D11VA (hardware, NVIDIA GeForce RTX 5070 "
	                           "Laptop GPU) · dav1d (software)"));
	CHECK(rows.at(2).value == "AV2 4:2:0 8-bit: hardware: no" + dash +
	                              "no hardware decoder for AV2 on this system · software: no" +
	                              dash + "not in this build");
	/* every row names both rounds */
	for (const auto& row : rows)
	{
		CHECK((row.value.find("(hardware") != std::string::npos) ||
		      (row.value.find("hardware: no") != std::string::npos));
		CHECK((row.value.find("(software)") != std::string::npos) ||
		      (row.value.find("software: no") != std::string::npos));
	}
	/* the stream decoded now does not change a row: the Live part says it */
	r.values.at(0) = 10;
	r.values.at(1) = 1;
	r.backends = { { "HEVC420", "libavcodec" } };
	CHECK(sdl::overlay::clientAbilityRows(n, r, client).at(0).value == rows.at(0).value);

	/* the server's rows: a form neither round of this client takes is "not this client"; a form
	 * the server cannot encode is not asked about */
	r.values.at(2) = 1;
	r.strings = { { "SERVER_ABILITIES",
		            "HEVC 4:2:0 8-bit: VA-API (hardware, Intel(R) UHD Graphics 770); "
		            "HEVC 4:2:0 8-bit: Kvazaar (software); "
		            "AV2 4:2:0 8-bit: hardware: no" +
		                dash +
		                "no hardware encoder for AV2 on this system; "
		                "AV2 4:2:0 8-bit: libavm (software); "
		                "AV1 4:4:4 10-bit: hardware: no; AV1 4:4:4 10-bit: software: no" } };
	rows = sdl::overlay::abilityRows(n, r, client, 30);
	CHECK(rows.size() == 3);
	CHECK(rows.at(0).value.find("not this client") == std::string::npos);
	CHECK(rows.at(1).value == "AV2 4:2:0 8-bit: hardware: no" + dash +
	                              "no hardware encoder for AV2 on this system · libavm "
	                              "(software) · not this client");
	CHECK(rows.at(2).value == "AV1 4:4:4 10-bit: hardware: no · software: no");

	/* a GPU-less server: every form's hardware round says why */
	std::string line;
	for (const char* form : { "H.264 4:2:0 8-bit", "HEVC 4:2:0 8-bit", "AV1 4:2:0 8-bit" })
		line += std::string(line.empty() ? "" : "; ") + form + ": hardware: no" + dash +
		        "VA-API: no render node; " + form + ": OpenH264 (software)";
	for (const auto& a : sdl::overlay::parseAbilities(line))
	{
		CHECK(sdl::overlay::hasRounds(a) && a.hardwareRound.backend.empty());
		CHECK(a.hardwareRound.detail == "VA-API: no render node");
		CHECK(sdl::overlay::abilityText(a).find("hardware: no" + dash + "VA-API: no render node") !=
		      std::string::npos);
	}

	/* an older server: one entry per form, as before */
	const auto old = sdl::overlay::parseAbilities("HEVC 4:4:4 8-bit: Kvazaar (software)");
	CHECK((old.size() == 1) && !sdl::overlay::hasRounds(old.at(0)));
	CHECK(sdl::overlay::abilityText(old.at(0)) == "HEVC 4:4:4 8-bit: Kvazaar (software)");

	/* the log: the flags first, the rounds once the probe ended */
	sdl::overlay::AbilityLog log;
	const std::vector<Ability> flags = { { "HEVC", 420, 8, "", "", false } };
	auto lines = log.lines(n, r, flags, 0);
	CHECK((lines.size() == 1) && (lines.at(0) == "this client can: HEVC 4:2:0 8-bit"));
	lines = log.lines(n, r, client, 1);
	CHECK(lines.size() == 1);
	CHECK(lines.at(0).rfind("this client can: HEVC 4:2:0 8-bit: hardware: no", 0) == 0);
	CHECK(log.lines(n, r, client, 2).empty());
	return 0;
}

/* The server's SERVER_SCREENS string (client_stats, from ASTATS_PDU_SCREENS) and the overlay's
 * rows for it */
static int checkScreens()
{
	const auto list = sdl::overlay::parseScreens(
	    "1: 2560x1440 at 0,0 (primary, shared); 2: 1920x1080 at 2560,0 (shared); "
	    "3: 1024x768 at -1024,0; 4: 800x600 at 0,1440 (primary)");
	CHECK(list.size() == 4);
	CHECK((list.at(0).number == 1) && (list.at(0).width == 2560) && (list.at(0).height == 1440) &&
	      list.at(0).primary && list.at(0).shared);
	CHECK((list.at(1).left == 2560) && !list.at(1).primary && list.at(1).shared);
	CHECK((list.at(2).left == -1024) && !list.at(2).primary && !list.at(2).shared);
	CHECK((list.at(3).top == 1440) && list.at(3).primary && !list.at(3).shared);

	/* what does not read as an entry is left out */
	const auto odd = sdl::overlay::parseScreens(
	    "0: 1x1 at 0,0; 17: 1x1 at 0,0; 1: 1x1; 2: 640x480 at 0,0 (big); 3: 640x480 at 0,0 x; "
	    "5: 640x480 at 0,0 (shared)");
	CHECK(odd.size() == 1);
	CHECK((odd.at(0).number == 5) && odd.at(0).shared);
	CHECK(sdl::overlay::parseScreens("").empty());

	/* /server-screens' value */
	CHECK(sdl::overlay::parseScreenNumbers("1,2") == std::vector<uint32_t>({ 1, 2 }));
	CHECK(sdl::overlay::parseScreenNumbers("2") == std::vector<uint32_t>({ 2 }));
	CHECK(sdl::overlay::parseScreenNumbers("16,1") == std::vector<uint32_t>({ 16, 1 }));
	for (const char* bad : { "", "0", "17", "1,,2", "1,1", "a", "1 ,2", "-1", "1,", "100" })
		CHECK(!sdl::overlay::parseScreenNumbers(bad));

	/* 4c: "windows", once, anywhere; alone: a window per shared screen, no pick */
	auto choice = sdl::overlay::parseServerScreens("1,3,windows");
	CHECK(choice && choice->windows && (choice->numbers == std::vector<uint32_t>({ 1, 3 })));
	choice = sdl::overlay::parseServerScreens("windows,2");
	CHECK(choice && choice->windows && (choice->numbers == std::vector<uint32_t>({ 2 })));
	choice = sdl::overlay::parseServerScreens("windows");
	CHECK(choice && choice->windows && choice->numbers.empty());
	choice = sdl::overlay::parseServerScreens("1,2");
	CHECK(choice && !choice->windows && (choice->numbers == std::vector<uint32_t>({ 1, 2 })));
	for (const char* bad : { "", "windows,windows", ",windows", "windows,", "1,,windows", "window",
	                         "Windows", "0,windows", "1,1,windows" })
		CHECK(!sdl::overlay::parseServerScreens(bad));

	/* rows: nothing before the server told, then one per screen */
	const Names n({ "SERVER_SCREENS_UPDATES" });
	Reading r;
	r.values = { 0 };
	CHECK(sdl::overlay::screenRows(n, r).empty());
	r.values = { 1 };
	r.strings = { { "SERVER_SCREENS", "1: 2560x1440 at 0,0 (primary, shared); 2: 1920x1080 at "
		                              "2560,0" } };
	auto rows = sdl::overlay::screenRows(n, r);
	CHECK(rows.size() == 2);
	EXPECT(find(rows, "Server screens"), "1: 2560 × 1440 at 0,0 · primary · shown");
	CHECK(rows.at(1).label.empty() && (rows.at(1).value == "2: 1920 × 1080 at 2560,0 · not shown"));
	r.strings.clear();
	rows = sdl::overlay::screenRows(n, r);
	EXPECT(find(rows, "Server screens"), "none told");
	return 0;
}

/* /server-screens, list by list: ask once per list, by the ids of that list, say why not */
static int checkScreenPicker()
{
	const auto screens = [](const char* s) { return sdl::overlay::parseScreens(s); };
	const auto two =
	    screens("1: 1280x800 at 0,0 (primary, shared); 2: 1024x768 at 1280,0 (shared)");

	/* no /server-screens: never a pick */
	sdl::overlay::ScreenPicker none;
	auto step = none.onList(1, two);
	CHECK(step.ids.empty() && step.lines.empty());

	/* screen 2 of 2: asked with id 1, once per list */
	sdl::overlay::ScreenPicker picker({ 2 });
	CHECK(picker.onList(0, two).ids.empty());
	step = picker.onList(1, two);
	CHECK(step.ids == std::vector<uint8_t>({ 1 }));
	CHECK(step.lines.size() == 1);
	CHECK(step.lines.at(0) ==
	      "/server-screens: asking for the server's screens 2 of list 1 (it shows 1,2)");
	step = picker.onList(1, two);
	CHECK(step.ids.empty() && step.lines.empty());

	/* the server's next list shows it: said once */
	const auto picked = screens("1: 1280x800 at 0,0 (primary); 2: 1024x768 at 1280,0 (shared)");
	step = picker.onList(2, picked);
	CHECK(step.ids.empty());
	CHECK(step.lines ==
	      std::vector<std::string>({ "/server-screens: showing the server's screens 2" }));
	CHECK(picker.onList(3, picked).lines.empty());

	/* a screen unplugged and plugged again renumbers: the new list is asked again by number */
	const auto replugged = screens("1: 1024x768 at 0,0 (shared); 2: 1280x800 at 1024,0 (primary)");
	step = picker.onList(4, replugged);
	CHECK(step.ids == std::vector<uint8_t>({ 1 }));

	/* a screen that does not exist: said, the others asked for */
	sdl::overlay::ScreenPicker some({ 3, 1 });
	step = some.onList(1, two);
	CHECK(step.ids == std::vector<uint8_t>({ 0 }));
	CHECK(step.lines.at(0) == "/server-screens: the server has no screen 3 (it has 2)");
	sdl::overlay::ScreenPicker gone({ 5 });
	step = gone.onList(1, two);
	CHECK(step.ids.empty() && (step.lines.size() == 2));
	CHECK(step.lines.at(1) == "/server-screens: nothing to show, the server's screens stay");

	/* a server that never shows the pick: asked maxTries times, then said once and left */
	sdl::overlay::ScreenPicker stubborn({ 2 });
	uint64_t list = 1;
	for (unsigned x = 0; x < sdl::overlay::ScreenPicker::maxTries; x++)
		CHECK(!stubborn.onList(list++, two).ids.empty());
	step = stubborn.onList(list++, two);
	CHECK(step.ids.empty() && (step.lines.size() == 1));
	CHECK(step.lines.at(0) == "/server-screens: the server did not show 2 after 3 asks, it shows "
	                          "1,2; not asking again");
	step = stubborn.onList(list++, two);
	CHECK(step.ids.empty() && step.lines.empty());

	/* the server's answers (the channel logs them): one that cannot change stops the asking,
	 * said once */
	sdl::overlay::ScreenPicker answered({ 2 });
	CHECK(!answered.onList(1, two).ids.empty());
	CHECK(answered.onResult(1, 5).empty());
	CHECK(answered.onResult(1, 4).empty());      /* one answer per pick */
	CHECK(!answered.onList(2, two).ids.empty()); /* another session: asked again on a new list */
	auto lines = answered.onResult(2, 4);
	CHECK(lines == std::vector<std::string>({ "/server-screens: not asking again: this server "
	                                          "can't change its screens live" }));
	step = answered.onList(3, two);
	CHECK(step.ids.empty() && step.lines.empty());

	/* no answer at all (an older server): said once, after the wait */
	sdl::overlay::ScreenPicker silent({ 2 });
	CHECK(!silent.onList(1, two).ids.empty());
	silent.noteSent(20, 0);
	CHECK(silent.onTick(25, 0).empty());
	lines = silent.onTick(30, 0);
	CHECK(lines == std::vector<std::string>({ "/server-screens: the server did not answer the "
	                                          "pick of list 1 in 10 s (a server that does not "
	                                          "take picks)" }));
	CHECK(silent.onTick(60, 0).empty());
	/* an old server: no list ever; said once, when it is clear */
	sdl::overlay::ScreenPicker old({ 2 });
	CHECK(old.onNoList(false).empty());
	CHECK(old.onNoList(true) == std::vector<std::string>({ "/server-screens: this server doesn't "
	                                                       "tell its screens, they stay as they "
	                                                       "are" }));
	CHECK(old.onNoList(true).empty());
	CHECK(sdl::overlay::ScreenPicker().onNoList(true).empty());
	sdl::overlay::ScreenPicker hasList({ 2 });
	CHECK(!hasList.onList(1, two).ids.empty());
	CHECK(hasList.onNoList(true).empty());
	/* an answer in time: nothing */
	sdl::overlay::ScreenPicker quick({ 2 });
	CHECK(!quick.onList(1, two).ids.empty());
	quick.noteSent(20, 3);
	CHECK(quick.onTick(21, 4).empty());
	CHECK(quick.onTick(40, 4).empty());
	CHECK(sdl::overlay::ScreenPicker().onResult(1, 0).empty()); /* no /server-screens */
	CHECK(sdl::overlay::pickResultText(1) == "the list changed, asking again");
	CHECK(sdl::overlay::pickResultText(9) == "refused (9)");

	/* the overlay's row for the last answer */
	const Names n({ "SERVER_SCREENS_UPDATES", "SERVER_PICK_LIST", "SERVER_PICK_RESULT" });
	Reading r;
	r.values = { 2, 1, 3 };
	r.strings = { { "SERVER_SCREENS", "1: 1280x800 at 0,0 (primary, shared)" } };
	const auto rows = sdl::overlay::screenRows(n, r);
	EXPECT(find(rows, "Screen pick"), "list 1: over the server's /monitors limit");
	return 0;
}

int TestSDLOverlayModel([[maybe_unused]] int argc, [[maybe_unused]] char* argv[])
{
	for (auto* check :
	     { checkNames, checkRates, checkLabels, checkNetworkAndAudio, checkClient, checkAverages,
	       checkLayout, checkServer, checkServerStats, checkParseAbilities, checkAbilities,
	       checkAbilityLog, checkRounds, checkScreens, checkScreenPicker, checkAv1LiveEveryForm })
	{
		const int rc = check();
		if (rc != 0)
			return rc;
	}
	return 0;
}
