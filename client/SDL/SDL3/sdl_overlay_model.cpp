/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: what the stats and info overlay shows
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

#include <algorithm>
#include <array>
#include <cctype>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <sstream>

#include <freerdp/channels/rdpgfx.h>
#include <freerdp/client.h>
#include <freerdp/codec/audio.h>

#include "sdl_overlay_model.hpp"
#include "sdl_slow_link.hpp"

namespace sdl::overlay
{
	namespace
	{
		struct Label
		{
			const char* id;
			const char* label;
		};

		/* by codec ID, as the web client's Info card names them (codec-stats.js) */
		constexpr std::array<Label, 13> codecs = { {
			{ "UNCOMPRESSED", "Uncompressed" },
			{ "AV1", "AV1" },
			{ "CAVIDEO", "RemoteFX" },
			{ "CLEARCODEC", "ClearCodec" },
			{ "CAPROGRESSIVE", "Progressive" },
			{ "PLANAR", "Planar" },
			{ "AVC420", "H.264 4:2:0 (AVC420)" },
			{ "ALPHA", "Alpha" },
			{ "AVC444", "H.264 4:4:4 (AVC444)" },
			{ "AVC444v2", "H.264 4:4:4 (AVC444v2)" },
			{ "CAPROGRESSIVE_V2", "Progressive v2" },
			{ "HEVC420", "HEVC 4:2:0" },
			{ "HEVC444", "HEVC 4:4:4" },
		} };

		/* paints that carry no codec */
		constexpr std::array<Label, 3> paints = { {
			{ "RDPGFX_CMDID_SOLIDFILL", "SolidFill" },
			{ "RDPGFX_CMDID_SURFACETOSURFACE", "SurfaceToSurface" },
			{ "RDPGFX_CMDID_CACHETOSURFACE", "CacheToSurface" },
		} };

		/* the decoders that report results, as the Info card names them (HEVC's codec IDs
		 * exist in a build with WITH_GFX_AZURE only: without, their names never come) */
		constexpr std::array<Label, 6> decoders = { {
			{ "AV1", "AV1" },
			{ "AVC420", "H.264 4:2:0" },
			{ "AVC444", "H.264 4:4:4" },
			{ "AVC444v2", "H.264 4:4:4 v2" },
			{ "HEVC420", "HEVC 4:2:0" },
			{ "HEVC444", "HEVC 4:4:4" },
		} };

		constexpr const char* codecPrefix = "RDPGFX_CODECID_";
	} // namespace

	static bool startsWith(const std::string& s, const char* prefix)
	{
		return s.compare(0, strlen(prefix), prefix) == 0;
	}

	/* a name function's text, "" where it has none */
	static std::string text(const char* s)
	{
		return s ? s : "";
	}

	static std::string fixed(double v, int precision)
	{
		std::array<char, 64> buffer{};
		(void)snprintf(buffer.data(), buffer.size(), "%.*f", precision, v);
		return buffer.data();
	}

	/* per second since prev; nothing without prev, or for a counter that went down (a new
	 * channel after a reconnect) */
	static std::optional<double> rate(const Names& names, const Reading& now, const Reading* prev,
	                                  const std::string& name)
	{
		if (!prev || (now.ns <= prev->ns))
			return std::nullopt;
		const auto a = names.get(now, name);
		const auto b = names.get(*prev, name);
		if (!a || !b || (*a < *b))
			return std::nullopt;
		const double dt = static_cast<double>(now.ns - prev->ns) / 1e9;
		return static_cast<double>(*a - *b) / dt;
	}

	static std::string per(const std::optional<double>& v, int precision = 1)
	{
		return v ? fixed(*v, precision) : "–";
	}

	/* AV1's counters count AV2 when the server confirmed RDPGFX_CAPVERSION_FRDP_2; without
	 * the caps version the label says both */
	static const char* av1Label(const Names& names, const Reading& now)
	{
#if defined(WITH_GFX_AV2)
		const auto caps = names.get(now, "GFX_CAPS_VERSION").value_or(0);
		if (caps == 0)
			return "AV1/AV2";
		return (caps == RDPGFX_CAPVERSION_FRDP_2) ? "AV2" : "AV1";
#else
		/* a build without AV2 never confirms it */
		WINPR_UNUSED(names);
		WINPR_UNUSED(now);
		return "AV1";
#endif
	}

	/* " 4:4:4" from what the AV decoder last learnt of the stream (RDPGFX_CODECID_AV1_CHROMA:
	 * 420, 422, 444), nothing before it knows */
	static const char* av1Chroma(const Names& names, const Reading& now)
	{
		switch (names.get(now, std::string(codecPrefix) + "AV1_CHROMA").value_or(0))
		{
			case 420:
				return " 4:2:0";
			case 422:
				return " 4:2:2";
			case 444:
				return " 4:4:4";
			default:
				return "";
		}
	}

	/* " 10-bit" when the decoder's last picture had more than 8 bits per sample */
	static std::string bitDepth(uint64_t bits)
	{
		return (bits > 8) ? " " + std::to_string(bits) + "-bit" : "";
	}

	static std::string decoderLabel(const Names& names, const Reading& now, const Label& d)
	{
		const std::string depth =
		    bitDepth(names.get(now, std::string(codecPrefix) + d.id + "_BIT_DEPTH").value_or(0));
		if (strcmp(d.id, "AV1") == 0)
			return std::string(av1Label(names, now)) + av1Chroma(names, now) + depth;
		return d.label + depth;
	}

	/* a decoder's _HARDWARE counter: 0 unknown, 1 no, 2 yes */
	static const char* hardwareText(uint64_t hardware)
	{
		switch (hardware)
		{
			case 1:
				return "software";
			case 2:
				return "hardware";
			default:
				return "";
		}
	}

	static std::string audioFormat(uint64_t tag)
	{
		if (tag == 0)
			return "no audio yet";
		const std::string name = text(audio_format_get_tag_string(static_cast<UINT16>(tag)));
		if (name.empty())
			return "unknown";
		constexpr const char* prefix = "WAVE_FORMAT_";
		return startsWith(name, prefix) ? name.substr(strlen(prefix)) : name;
	}

	static void videoRows(std::vector<Row>& rows, const Names& names, const Reading& now,
	                      const Reading* prev)
	{
		/* without the graphics channel's statistics the row hides */
		if (!names.has(std::string(codecPrefix) + "AVC420"))
			return;

		std::vector<std::string> parts;
		for (const auto& c : codecs)
		{
			const std::string name = std::string(codecPrefix) + c.id;
			if (names.get(now, name).value_or(0) == 0)
				continue;
			const std::string label =
			    (strcmp(c.id, "AV1") == 0)
			        ? std::string(av1Label(names, now)) + av1Chroma(names, now)
			        : c.label;
			const auto bytes = rate(names, now, prev, name + "_BYTES");
			const auto kbit = bytes ? std::optional<double>(*bytes * 8.0 / 1000.0) : std::nullopt;
			parts.push_back(label + " " + per(rate(names, now, prev, name), 0) + "/s " +
			                per(kbit, 0) + " kbit/s");
		}
		for (const auto& p : paints)
		{
			if (names.get(now, p.id).value_or(0) == 0)
				continue;
			parts.push_back(std::string(p.label) + " " + per(rate(names, now, prev, p.id), 0) +
			                "/s");
		}

		if (parts.empty())
		{
			rows.push_back({ "Video codecs", "no updates yet" });
			return;
		}
		for (size_t x = 0; x < parts.size(); x++)
			rows.push_back({ (x == 0) ? "Video codecs" : "", parts.at(x) });
	}

	static void decoderResultRows(std::vector<Row>& rows, const Names& names, const Reading& now,
	                              const Reading* prev)
	{
		for (const auto& d : decoders)
		{
			const std::string p = std::string(codecPrefix) + d.id;
			if (!names.has(p + "_PICTURES"))
				continue;
			const auto get = [&](const char* stat) { return names.get(now, p + stat).value_or(0); };
			const auto pictures = get("_PICTURES");
			const auto failed = get("_FAILED");
			const auto noPicture = get("_NO_PICTURE");
			const auto tries = pictures + failed + noPicture;
			if (tries == 0)
				continue;

			const double avgMs =
			    static_cast<double>(get("_DECODE_NS_SUM")) / static_cast<double>(tries) / 1e6;
			const double maxMs = static_cast<double>(get("_DECODE_NS_MAX")) / 1e6;

			std::string second =
			    fixed(avgMs, 1) + " ms per attempt, " + fixed(maxMs, 1) + " ms max";
			if (const auto key = names.get(now, p + "_KEY_FRAMES"))
				second += ", key frames: " + std::to_string(*key);
			const std::string hw = hardwareText(get("_HARDWARE"));
			if (!hw.empty())
				second += ", " + hw;
			if (const auto fallbacks = get("_FALLBACKS"); fallbacks != 0)
				second += ", " + std::to_string(fallbacks) + " fallbacks";

			rows.push_back({ decoderLabel(names, now, d) + " results",
			                 "pictures: " + std::to_string(pictures) + " (" +
			                     per(rate(names, now, prev, p + "_PICTURES")) +
			                     " /s), failed: " + std::to_string(failed) +
			                     ", no picture: " + std::to_string(noPicture) });
			rows.push_back({ "", second });
		}
	}

	static void audioRows(std::vector<Row>& rows, const Names& names, const Reading& now,
	                      const Reading* prev)
	{
		if (const auto tag = names.get(now, "AUDIO_FORMAT_TAG"))
			rows.push_back({ "Audio codec", audioFormat(*tag) });

		const auto waves = names.get(now, "AUDIO_WAVES").value_or(0);
		if (waves == 0)
			return;
		const auto dropped = names.get(now, "AUDIO_WAVES_OVERRUN").value_or(0) +
		                     names.get(now, "AUDIO_WAVES_UNDECODABLE").value_or(0);
		const auto delay = names.get(now, "AUDIO_DELAY_MS").value_or(0);
		rows.push_back({ "Audio received", per(rate(names, now, prev, "AUDIO_WAVES")) + " /s, " +
		                                       std::to_string(waves) + " total, " +
		                                       std::to_string(dropped) + " dropped, " +
		                                       std::to_string(delay) + " ms delay" });
	}

	static void networkRows(std::vector<Row>& rows, const Names& names, const Reading& now,
	                        const Reading* prev)
	{
		const auto bytesRow = [&](const char* label, const char* name)
		{
			const auto total = names.get(now, name);
			if (!total)
				return;
			const auto bytes = rate(names, now, prev, name);
			const auto kbit = bytes ? std::optional<double>(*bytes * 8.0 / 1000.0) : std::nullopt;
			rows.push_back({ label, per(kbit, 0) + " kbit/s, " +
			                            fixed(static_cast<double>(*total) / 1e6, 1) +
			                            " MB this connection" });
		};
		bytesRow("Network in (RDP)", "NETWORK_BYTES_RECEIVED");
		bytesRow("Network out (RDP)", "NETWORK_BYTES_SENT");

		/* the server's own measurements, 0 until it makes them: not every server does */
		if (const auto rtt = names.get(now, "NETWORK_RTT_AVERAGE_MS"))
		{
			const auto base = names.get(now, "NETWORK_RTT_BASE_MS").value_or(0);
			rows.push_back({ "Round trip (measured by the server)",
			                 (*rtt != 0) ? std::to_string(*rtt) + " ms (lowest " +
			                                   std::to_string(base) + ")" +
			                                   (slowlink::slow(*rtt, base)
			                                        ? ", slow: picture, typing and sound may lag"
			                                        : "")
			                             : "not measured" });
		}
		if (const auto kbps = names.get(now, "NETWORK_BANDWIDTH_KBPS"))
			rows.push_back({ "Bandwidth (measured by the server)",
			                 (*kbps != 0) ? std::to_string(*kbps) + " kbit/s" : "not measured" });
	}
	void History::add(Reading reading)
	{
		if (!_readings.empty() && (reading.ns <= _readings.back().ns))
			_readings.clear();
		_readings.push_back(std::move(reading));

		/* keep the newest reading that is at least five minutes old: the 5 min window's base */
		const uint64_t newest = _readings.back().ns;
		while ((_readings.size() > 1) && (newest - _readings.at(1).ns >= longestNs))
			_readings.pop_front();
	}

	void History::clear()
	{
		_readings.clear();
	}

	const Reading* History::latest() const
	{
		return _readings.empty() ? nullptr : &_readings.back();
	}

	const Reading* History::before(uint64_t ageNs) const
	{
		if (_readings.empty())
			return nullptr;
		const uint64_t newest = _readings.back().ns;
		for (auto it = _readings.rbegin(); it != _readings.rend(); ++it)
		{
			if (newest - it->ns >= ageNs)
				return &*it;
		}
		return nullptr;
	}

	size_t History::size() const
	{
		return _readings.size();
	}

	std::vector<Row> averageRows(const Names& names, const History& history)
	{
		std::vector<Row> rows;
		const Reading* now = history.latest();
		if (!now)
			return rows;

		struct Window
		{
			const char* label;
			uint64_t ns;
		};
		constexpr std::array<Window, 4> windows = { {
			{ "1 s", 1 }, /* the reading before, about a second earlier */
			{ "5 s", 5000000000ull },
			{ "1 min", 60000000000ull },
			{ "5 min", History::longestNs },
		} };

		const auto averaged =
		    [&](const char* label, const char* name, double scale, int precision, const char* unit)
		{
			if (!names.has(name))
				return;
			std::string value;
			for (const auto& w : windows)
			{
				auto r = rate(names, *now, history.before(w.ns), name);
				if (r)
					*r *= scale;
				value +=
				    (value.empty() ? "" : " · ") + std::string(w.label) + " " + per(r, precision);
			}
			rows.push_back({ label, value + " " + unit });
		};
		averaged("Frames", "RDPGFX_FRAMES_DECODED", 1.0, 1, "/s");
		averaged("Network in", "NETWORK_BYTES_RECEIVED", 8.0 / 1000.0, 0, "kbit/s");
		averaged("Network out", "NETWORK_BYTES_SENT", 8.0 / 1000.0, 0, "kbit/s");
		return rows;
	}

	Names::Names(const std::vector<std::string>& names)
	{
		for (size_t x = 0; x < names.size(); x++)
		{
			const auto& name = names.at(x);
			if (!used(name))
				continue;
			_index.emplace(name, x);
		}
	}

	bool Names::used(const std::string& name)
	{
		return !name.empty() && (name != "FREERDP_CLIENT_STATS_UNUSED") &&
		       !startsWith(name, "RDPGFX_CODECID_UNKNOWN") &&
		       !startsWith(name, "RDPGFX_STATS_UNUSED");
	}

	std::optional<uint64_t> Names::get(const Reading& r, const std::string& name) const
	{
		const auto it = _index.find(name);
		if ((it == _index.end()) || (it->second >= r.values.size()))
			return std::nullopt;
		return r.values.at(it->second);
	}

	bool Names::has(const std::string& name) const
	{
		return _index.find(name) != _index.end();
	}

	std::vector<Row> realtimeRows(const Names& names, const Reading& now, const Reading* prev,
	                              const View& view)
	{
		std::vector<Row> rows;
		rows.push_back({ "Resolution", std::to_string(now.desktopWidth) + " × " +
		                                   std::to_string(now.desktopHeight) + ", window " +
		                                   std::to_string(view.windowWidth) + " × " +
		                                   std::to_string(view.windowHeight) });
		videoRows(rows, names, now, prev);
		decoderResultRows(rows, names, now, prev);
		audioRows(rows, names, now, prev);
		networkRows(rows, names, now, prev);

		std::array<char, 32> session{};
		(void)snprintf(session.data(), session.size(), "%" PRIu64 ":%02" PRIu64,
		               view.sessionSeconds / 60, view.sessionSeconds % 60);
		rows.push_back({ "Session", session.data() });
		return rows;
	}

	std::vector<Row> serverRows(const Names& names, const Reading& now)
	{
		std::vector<Row> rows;
		const auto value = [&](const std::string& name)
		{ return names.get(now, name).value_or(0); };
		const auto info = [&](const char* name) -> std::string
		{
			for (const auto& [key, v] : now.strings)
			{
				if (key == name)
					return v;
			}
			return "";
		};

		if (const auto rdp = value("RDP_VERSION"); rdp != 0)
		{
			std::string v = text(freerdp_client_stats_rdp_version_name(rdp));
			const auto server = value("SERVER_RDP_VERSION");
			if ((server != 0) && (server != rdp))
				v += " (server " + text(freerdp_client_stats_rdp_version_name(server)) + ")";
			rows.push_back({ "RDP version", v });
		}

		if (const auto major = value("SERVER_OS_MAJOR_TYPE"); major != 0)
		{
			std::array<char, 128> buffer{};
			rows.push_back({ "Server OS",
			                 text(freerdp_client_stats_os_name(major, value("SERVER_OS_MINOR_TYPE"),
			                                                   buffer.data(), buffer.size())) });
		}

		const auto caps = value("GFX_CAPS_VERSION");
		if (caps != 0)
		{
			std::array<char, 256> buffer{};
			rows.push_back({ "Graphics caps",
			                 text(freerdp_client_stats_caps_version_name(caps)) + ", flags: " +
			                     text(freerdp_client_stats_caps_flags_name(
			                         value("GFX_CAPS_FLAGS"), buffer.data(), buffer.size())) });
		}

		constexpr uint64_t slots = 4;
		for (uint64_t slot = 1; slot <= slots; slot++)
		{
			const std::string prefix = "RDPGFX_SURFACE" + std::to_string(slot) + "_";
			const auto width = value(prefix + "WIDTH");
			if (width == 0)
				continue;
			rows.push_back(
			    { "Surface " + std::to_string(slot),
			      std::to_string(width) + " × " + std::to_string(value(prefix + "HEIGHT")) + ", " +
			          text(freerdp_client_stats_codec_name(value(prefix + "CODECID"), caps)) });
		}
		if (const auto count = value("RDPGFX_SURFACES"); count > slots)
			rows.push_back({ "Surfaces", "+" + std::to_string(count - slots) + " more" });

		const auto host = info("SERVER_HOSTNAME");
		const auto port = value("SERVER_PORT");
		if (!host.empty() && (port != 0))
			rows.push_back({ "Host", host + ":" + std::to_string(port) });
		/* QUIC or TCP (and why TCP when QUIC was asked): never a silent fallback */
		if (const auto transport = info("TRANSPORT"); !transport.empty())
			rows.push_back({ "Transport", transport });
		if (const auto cn = info("SERVER_CERT_CN"); !cn.empty())
			rows.push_back({ "Certificate", cn });

		/* what a FreeRDP server encodes with is the left side of the live pair (liveRows) */

		/* What a FreeRDP server measured in its last period and sent over its statistics channel
		 * (/astats): nothing before its first report, and nothing from servers that send none. A
		 * time it does not measure reads 0 and is left out. */
		if (value("SERVER_GFX_PERIODS") > 0)
		{
			const auto periodMs = value("SERVER_GFX_PERIOD_MS");
			const auto perSecond = [&](const char* name)
			{
				return (periodMs > 0) ? fixed(1000.0 * static_cast<double>(value(name)) /
				                                  static_cast<double>(periodMs),
				                              1)
				                      : std::string("–");
			};
			const auto ms = [&](const char* name)
			{ return fixed(static_cast<double>(value(name)) / 1000.0, 1) + " ms"; };

			rows.push_back(
			    { "Server frames (" + fixed(static_cast<double>(periodMs) / 1000.0, 1) + " s)",
			      perSecond("SERVER_GFX_CAPTURED") + " captured, " + perSecond("SERVER_GFX_SENT") +
			          " sent /s, " + std::to_string(value("SERVER_GFX_HELD")) + " held, " +
			          std::to_string(value("SERVER_GFX_MERGED")) + " merged" });

			std::string times;
			if (value("SERVER_GFX_CAPTURE_AVG_US") > 0)
				times += "capture " + ms("SERVER_GFX_CAPTURE_AVG_US") + ", ";
			times += "encode " + ms("SERVER_GFX_ENCODE_AVG_US") + " (max " +
			         ms("SERVER_GFX_ENCODE_MAX_US") + ")";
			if (value("SERVER_GFX_ROUND_AVG_US") > 0)
				times += ", round " + ms("SERVER_GFX_ROUND_AVG_US");
			rows.push_back({ "Server times", times });

			rows.push_back(
			    { "Server acks", std::to_string(value("SERVER_GFX_ACK_DELAY_AVG_MS")) + " ms (" +
			                         std::to_string(value("SERVER_GFX_ACK_DELAY_MIN_MS")) + "–" +
			                         std::to_string(value("SERVER_GFX_ACK_DELAY_MAX_MS")) +
			                         "), in flight " +
			                         std::to_string(value("SERVER_GFX_IN_FLIGHT_MAX")) + " of " +
			                         std::to_string(value("SERVER_GFX_IN_FLIGHT_LIMIT")) });
		}
		return rows;
	}

	/* an information string of now, "" when the session has none */
	static std::string infoOf(const Reading& now, const char* name)
	{
		for (const auto& [key, v] : now.strings)
		{
			if (key == name)
				return v;
		}
		return "";
	}

	static std::string trim(const std::string& s)
	{
		const auto first = s.find_first_not_of(' ');
		if (first == std::string::npos)
			return "";
		return s.substr(first, s.find_last_not_of(' ') - first + 1);
	}

	/* "HEVC 4:4:4 8-bit" → codec, chroma, depth; false for anything else */
	static bool parseFormat(const std::string& s, Ability& a)
	{
		std::istringstream in(s);
		std::string chroma;
		std::string depth;
		std::string rest;
		if (!(in >> a.codec >> chroma >> depth) || (in >> rest))
			return false;
		if (chroma == "4:2:0")
			a.chroma = 420;
		else if (chroma == "4:4:4")
			a.chroma = 444;
		else
			return false;
		if (depth == "8-bit")
			a.depth = 8;
		else if (depth == "10-bit")
			a.depth = 10;
		else
			return false;
		return true;
	}

	bool hasRounds(const Ability& a)
	{
		return a.hardwareRound.told && a.softwareRound.told;
	}

	bool canDo(const Ability& a)
	{
		if (!hasRounds(a))
			return true;
		return !a.hardwareRound.backend.empty() || !a.softwareRound.backend.empty();
	}

	/* U+2014 between a round's "no" and its reason (the overlay's font has it) */
	static constexpr const char* emDash = "\xE2\x80\x94";

	/* one entry after its format: "<backend> (<hardware>[, <detail>][, off])" or a round with
	 * no backend, "<hardware|software>: no[ — <why>]" */
	static bool parseEntry(const std::string& rest, Ability& a)
	{
		for (const char* kind : { "hardware", "software" })
		{
			const std::string no = std::string(kind) + ": no";
			if (rest.compare(0, no.size(), no) != 0)
				continue;
			Round r;
			r.told = true;
			const std::string dash = std::string(" ") + emDash + " ";
			if (rest.size() > no.size())
			{
				if (rest.compare(no.size(), dash.size(), dash) != 0)
					return false;
				r.detail = trim(rest.substr(no.size() + dash.size()));
			}
			a.hardware = kind;
			(std::string(kind) == "hardware" ? a.hardwareRound : a.softwareRound) = r;
			return true;
		}

		/* the backend is what is before the first " (": the names carry no ';', '(' or ')'
		 * (client_stats replaces them); a GPU's name may, so its end is the entry's last ')' */
		const auto open = rest.find(" (");
		if ((open == std::string::npos) || rest.empty() || (rest.back() != ')'))
			return false;
		a.backend = trim(rest.substr(0, open));
		std::string paren = rest.substr(open + 2, rest.size() - open - 3);
		constexpr const char* offText = ", off";
		const auto offAt = paren.rfind(offText);
		if ((offAt != std::string::npos) && (offAt + strlen(offText) == paren.size()))
		{
			a.off = true;
			paren.resize(offAt);
		}
		const auto comma = paren.find(", ");
		a.hardware = paren.substr(0, comma);
		Round r;
		r.told = true;
		r.backend = a.backend;
		if (comma != std::string::npos)
			r.detail = paren.substr(comma + 2);
		if (a.hardware == "hardware")
			a.hardwareRound = r;
		else if (a.hardware == "software")
			a.softwareRound = r;
		else
			a.hardware = paren; /* "unknown": no round */
		return true;
	}

	std::vector<Ability> parseAbilities(const std::string& list)
	{
		std::vector<Ability> abilities;
		size_t start = 0;
		while (start <= list.size())
		{
			auto end = list.find(';', start);
			if (end == std::string::npos)
				end = list.size();
			const std::string entry = trim(list.substr(start, end - start));
			start = end + 1;

			const auto colon = entry.find(": ");
			if (colon == std::string::npos)
				continue;
			Ability a;
			if (!parseFormat(entry.substr(0, colon), a) || !parseEntry(entry.substr(colon + 2), a))
				continue;

			/* a form's other round joins its first entry */
			auto same = std::find_if(
			    abilities.begin(), abilities.end(), [&](const Ability& b)
			    { return (b.codec == a.codec) && (b.chroma == a.chroma) && (b.depth == a.depth); });
			if (same != abilities.end())
			{
				if (a.hardwareRound.told && !same->hardwareRound.told)
				{
					same->hardwareRound = a.hardwareRound;
					same->off = same->off || a.off;
					continue;
				}
				if (a.softwareRound.told && !same->softwareRound.told)
				{
					same->softwareRound = a.softwareRound;
					same->off = same->off || a.off;
					continue;
				}
			}
			abilities.push_back(std::move(a));
		}
		return abilities;
	}

	static std::string formatText(const std::string& codec, uint64_t chroma, uint64_t depth)
	{
		std::string v = codec;
		if (chroma == 444)
			v += " 4:4:4";
		else if (chroma == 420)
			v += " 4:2:0";
		if (depth != 0)
			v += " " + std::to_string(depth) + "-bit";
		return v;
	}

	/* "Kvazaar (software)", "Kvazaar" when where it runs is not known, "unknown" with no name */
	static std::string backendText(const std::string& backend, const std::string& hardware,
	                               bool off)
	{
		std::string v = backend.empty() ? std::string("unknown") : backend;
		std::string paren = hardware;
		if (off)
			paren += paren.empty() ? "off" : ", off";
		if (!paren.empty())
			v += " (" + paren + ")";
		return v;
	}

	/* "VA-API (hardware, Intel UHD Graphics 770)", "Kvazaar (software)", "hardware: no — why" */
	static std::string roundText(const Round& r, bool hardware)
	{
		const char* kind = hardware ? "hardware" : "software";
		if (r.backend.empty())
		{
			std::string v = std::string(kind) + ": no";
			if (!r.detail.empty())
				v += std::string(" ") + emDash + " " + r.detail;
			return v;
		}
		std::string v = r.backend + " (" + kind;
		if (hardware && !r.detail.empty())
			v += ", " + r.detail;
		return v + ")";
	}

	std::string abilityText(const Ability& a)
	{
		std::string v = formatText(a.codec, a.chroma, a.depth);
		if (hasRounds(a))
		{
			v +=
			    ": " + roundText(a.hardwareRound, true) + " · " + roundText(a.softwareRound, false);
			if (a.off)
				v += " · off";
			return v;
		}
		if (!a.backend.empty() || !a.hardware.empty() || a.off)
			v += ": " + backendText(a.backend, a.hardware, a.off);
		return v;
	}

	bool canDecode(const std::vector<Ability>& client, const Ability& server)
	{
		return std::any_of(client.begin(), client.end(),
		                   [&](const Ability& c)
		                   {
			                   return (c.codec == server.codec) && (c.chroma == server.chroma) &&
			                          ((c.depth == 0) || (c.depth == server.depth)) && canDo(c);
		                   });
	}

	/* the decoder statistics' id ("HEVC444") of a codec as the server names it, "" for none.
	 * H.264 4:4:4 is AVC444 or AVC444v2, whichever decoded more; AV2 counts as AV1. */
	static std::string decoderId(const Names& names, const Reading& now, const std::string& codec,
	                             uint64_t chroma)
	{
		const auto tries = [&](const char* id)
		{
			const std::string p = std::string(codecPrefix) + id;
			return names.get(now, p + "_PICTURES").value_or(0) +
			       names.get(now, p + "_FAILED").value_or(0) +
			       names.get(now, p + "_NO_PICTURE").value_or(0);
		};
		if (codec == "H.264")
		{
			if (chroma == 420)
				return "AVC420";
			return (tries("AVC444v2") > tries("AVC444")) ? "AVC444v2" : "AVC444";
		}
		if (codec == "HEVC")
			return (chroma == 444) ? "HEVC444" : "HEVC420";
		if ((codec == "AV1") || (codec == "AV2"))
			return "AV1";
		return "";
	}

	/* what the client decoded id with: "VideoToolbox (hardware)", nothing before a try; with
	 * withNote, why it is not on the GPU: "dav1d (software), no GPU decoder takes this profile"
	 * (said once: in the client's own row, not in the live pair) */
	static std::optional<std::string> decodedWith(const Names& names, const Reading& now,
	                                              const std::string& id, bool withNote)
	{
		if (id.empty())
			return std::nullopt;
		const std::string p = std::string(codecPrefix) + id;
		const auto tries = names.get(now, p + "_PICTURES").value_or(0) +
		                   names.get(now, p + "_FAILED").value_or(0) +
		                   names.get(now, p + "_NO_PICTURE").value_or(0);
		if (tries == 0)
			return std::nullopt;
		std::string backend;
		for (const auto& [codec, b] : now.backends)
		{
			if (codec == id)
				backend = b;
		}
		std::string text =
		    backendText(backend, hardwareText(names.get(now, p + "_HARDWARE").value_or(0)), false);
		if (withNote)
		{
			for (const auto& [codec, note] : now.notes)
			{
				if ((codec == id) && !note.empty())
					text += ", " + note;
			}
		}
		return text;
	}

	/* whether the counters of decoder id are of what a decodes: they are per codec ID, so the
	 * backend is named on the depth the decoder last saw (8 when it does not say), and AV1's
	 * on the chroma and the codec (AV1 or AV2, by the caps version) it last saw, when known */
	static bool sameStream(const Names& names, const Reading& now, const std::string& id,
	                       const Ability& a)
	{
		const std::string p = std::string(codecPrefix) + id;
		const auto depth = names.get(now, p + "_BIT_DEPTH").value_or(0);
		if ((a.depth != 0) && (a.depth != ((depth == 0) ? 8 : depth)))
			return false;
		if (id != "AV1")
			return true;
		const auto chroma = names.get(now, p + "_CHROMA").value_or(0);
		if ((chroma != 0) && (chroma != a.chroma))
			return false;
		const std::string codec = av1Label(names, now);
		return (codec == "AV1/AV2") || (codec == a.codec);
	}

	std::vector<Row> clientAbilityRows(const Names& names, const Reading& now,
	                                   const std::optional<std::vector<Ability>>& client)
	{
		std::vector<Row> rows;
		if (!client)
			return std::vector<Row>{ Row{ "This client can", beingChecked } };
		for (const auto& a : *client)
		{
			/* the whole answer: which decoder decodes now is the Live part's */
			if (hasRounds(a))
			{
				rows.push_back({ rows.empty() ? "This client can" : "", abilityText(a) });
				continue;
			}
			std::string v = formatText(a.codec, a.chroma, a.depth);
			const std::string id = decoderId(names, now, a.codec, a.chroma);
			if (sameStream(names, now, id, a))
			{
				if (const auto with = decodedWith(names, now, id, true))
					v += ": " + *with;
			}
			rows.push_back({ rows.empty() ? "This client can" : "", v });
		}
		if (rows.empty())
			rows.push_back({ "This client can", "no video codec" });
		return rows;
	}

	std::string livePair(const Names& names, const Reading& now, const char* arrow)
	{
		const std::string codec = infoOf(now, "SERVER_ENCODER_CODEC");
		if (codec.empty())
			return "";
		const auto chroma = names.get(now, "SERVER_ENCODER_CHROMA").value_or(0);
		std::string v =
		    formatText(codec, chroma, names.get(now, "SERVER_ENCODER_BIT_DEPTH").value_or(0)) +
		    ": " +
		    backendText(infoOf(now, "SERVER_ENCODER"),
		                hardwareText(names.get(now, "SERVER_ENCODER_HARDWARE").value_or(0)),
		                false) +
		    " " + arrow + " ";
		const auto with = decodedWith(names, now, decoderId(names, now, codec, chroma), false);
		return v + with.value_or("no picture yet");
	}

	uint64_t decoderHardware(const Names& names, const Reading& now)
	{
		const std::string id = decoderId(names, now, infoOf(now, "SERVER_ENCODER_CODEC"),
		                                 names.get(now, "SERVER_ENCODER_CHROMA").value_or(0));
		return id.empty() ? 0
		                  : names.get(now, std::string(codecPrefix) + id + "_HARDWARE").value_or(0);
	}

	/* the server told its list (an empty one too) */
	static bool abilitiesTold(const Names& names, const Reading& now)
	{
		return names.get(now, "SERVER_ABILITIES_UPDATES").value_or(0) > 0;
	}

	/* "" while it may still tell, else why it is clear that it does not */
	static std::string silentServer(const Names& names, const Reading& now, uint64_t sessionSeconds)
	{
		if (abilitiesTold(names, now))
			return "";
		/* its statistics channel is up and reported: its list would have come first (or with a
		 * server that probes in the background, before the first report, 5 s later) */
		if (names.get(now, "SERVER_GFX_PERIODS").value_or(0) > 0)
			return "this server doesn't tell its abilities";
		if (infoOf(now, "SERVER_CONNECTION_ID").empty() && (sessionSeconds >= abilitiesWaitSeconds))
			return "this server doesn't tell its abilities (no statistics channel, /astats)";
		return "";
	}

	/* why the decoder of the stream now is not on the GPU ("D3D11VA: <GPU> has no AV1 Profile
	 * 1 (4:4:4) decoder"), "" when it is or the decoder does not say */
	static std::string liveNote(const Names& names, const Reading& now)
	{
		const std::string codec = infoOf(now, "SERVER_ENCODER_CODEC");
		if (codec.empty())
			return "";
		const auto chroma = names.get(now, "SERVER_ENCODER_CHROMA").value_or(0);
		const std::string id = decoderId(names, now, codec, chroma);
		if (id.empty() || !decodedWith(names, now, id, false))
			return "";
		for (const auto& [c, note] : now.notes)
		{
			if ((c == id) && !note.empty())
				return note;
		}
		return "";
	}

	std::vector<Row> liveRows(const Names& names, const Reading& now)
	{
		std::vector<Row> rows;
		if (const auto live = livePair(names, now, "»"); !live.empty())
		{
			rows.push_back({ "Encoder » decoder", live });
			/* the owner's decision (decode order v32, decisions v5 #1): the Live part says
			 * where the decoder runs and, off the GPU, why */
			if (const auto note = liveNote(names, now); !note.empty())
				rows.push_back({ "Not on the GPU", note });
			/* the PO's words: what 10 bits give, no overclaim (the surface stays 8-bit RGB) */
			if (live.find(" 10-bit:") != std::string::npos)
				rows.push_back({ "10-bit", "smoother gradients, not HDR" });
		}
		return rows;
	}

	std::vector<Row> abilityRows(const Names& names, const Reading& now,
	                             const std::optional<std::vector<Ability>>& client,
	                             uint64_t sessionSeconds)
	{
		std::vector<Row> rows;
		if (!abilitiesTold(names, now))
		{
			if (const auto silent = silentServer(names, now, sessionSeconds); !silent.empty())
				rows.push_back({ "This server can", silent });
			return rows;
		}
		const auto server = parseAbilities(infoOf(now, "SERVER_ABILITIES"));
		if (server.empty())
			rows.push_back({ "This server can", "no video codec" });
		bool first = true;
		for (const auto& a : server)
		{
			std::string v = abilityText(a);
			/* a form the server cannot encode is no question for this client */
			if (client && canDo(a) && !canDecode(*client, a))
				v += " · not this client";
			rows.push_back({ first ? "This server can" : "", v });
			first = false;
		}
		return rows;
	}

	std::vector<std::string> AbilityLog::lines(const Names& names, const Reading& now,
	                                           const std::vector<Ability>& client,
	                                           uint64_t sessionSeconds)
	{
		std::vector<std::string> out;
		/* once, and again when its probe ended (the rounds replace the first list) */
		{
			std::string list;
			for (const auto& a : client)
				list += (list.empty() ? "" : "; ") + abilityText(a);
			if (list.empty())
				list = "no video codec";
			if (list != _client)
			{
				out.push_back("this client can: " + list);
				_client = list;
			}
		}
		if (!_silent)
		{
			if (const auto silent = silentServer(names, now, sessionSeconds); !silent.empty())
			{
				out.push_back(silent);
				_silent = true;
			}
		}
		/* the pair once the client decoded a picture with it, and again on a change (a fallback
		 * on either side) */
		const auto live = livePair(names, now);
		if (!live.empty() && (live != _live) && (live.find("no picture yet") == std::string::npos))
		{
			out.push_back("live: " + live);
			_live = live;
		}
		return out;
	}

	/* the highest screen number a list holds (ASTATS_PDU_SCREENS carries at most 16) */
	static constexpr uint32_t maxScreens = 16;

	std::vector<ServerScreen> parseScreens(const std::string& list)
	{
		std::vector<ServerScreen> screens;
		size_t start = 0;
		while (start <= list.size())
		{
			auto end = list.find(';', start);
			if (end == std::string::npos)
				end = list.size();
			const std::string entry = trim(list.substr(start, end - start));
			start = end + 1;
			if (entry.empty())
				continue;

			ServerScreen s;
			int used = 0;
			if ((sscanf(entry.c_str(),
			            "%" SCNu32 ": %" SCNu32 "x%" SCNu32 " at %" SCNd32 ",%" SCNd32 "%n",
			            &s.number, &s.width, &s.height, &s.left, &s.top, &used) != 5) ||
			    (used <= 0) || (s.number == 0) || (s.number > maxScreens))
				continue;
			const std::string flags = entry.substr(static_cast<size_t>(used));
			if (flags == " (primary, shared)")
				s.primary = s.shared = true;
			else if (flags == " (primary)")
				s.primary = true;
			else if (flags == " (shared)")
				s.shared = true;
			else if (!flags.empty())
				continue;
			screens.push_back(s);
		}
		return screens;
	}

	std::optional<std::vector<uint32_t>> parseScreenNumbers(const std::string& value)
	{
		std::vector<uint32_t> numbers;
		size_t start = 0;
		while (start <= value.size())
		{
			auto end = value.find(',', start);
			if (end == std::string::npos)
				end = value.size();
			const std::string item = value.substr(start, end - start);
			start = end + 1;
			if (item.empty() || (item.size() > 2) ||
			    !std::all_of(item.begin(), item.end(),
			                 [](char c) { return std::isdigit(static_cast<unsigned char>(c)); }))
				return std::nullopt;
			const auto n = static_cast<uint32_t>(std::stoul(item));
			if ((n == 0) || (n > maxScreens) ||
			    (std::find(numbers.begin(), numbers.end(), n) != numbers.end()))
				return std::nullopt;
			numbers.push_back(n);
		}
		return numbers;
	}

	std::optional<ScreenChoice> parseServerScreens(const std::string& value)
	{
		ScreenChoice choice;
		std::string numbers;
		size_t start = 0;
		while (start <= value.size())
		{
			auto end = value.find(',', start);
			if (end == std::string::npos)
				end = value.size();
			const std::string item = value.substr(start, end - start);
			start = end + 1;
			if (item.empty())
				return std::nullopt;
			if (item == "windows")
			{
				if (choice.windows)
					return std::nullopt;
				choice.windows = true;
				continue;
			}
			numbers += (numbers.empty() ? "" : ",") + item;
		}
		if (numbers.empty())
		{
			if (!choice.windows)
				return std::nullopt;
			return choice;
		}
		auto parsed = parseScreenNumbers(numbers);
		if (!parsed)
			return std::nullopt;
		choice.numbers = std::move(*parsed);
		return choice;
	}

	std::vector<Row> screenRows(const Names& names, const Reading& now)
	{
		std::vector<Row> rows;
		if (names.get(now, "SERVER_SCREENS_UPDATES").value_or(0) == 0)
			return rows;
		for (const auto& s : parseScreens(infoOf(now, "SERVER_SCREENS")))
		{
			std::string v = std::to_string(s.number) + ": " + std::to_string(s.width) + " × " +
			                std::to_string(s.height) + " at " + std::to_string(s.left) + "," +
			                std::to_string(s.top);
			if (s.primary)
				v += " · primary";
			v += s.shared ? " · shown" : " · not shown";
			rows.push_back({ rows.empty() ? "Server screens" : "", v });
		}
		if (rows.empty())
			rows.push_back({ "Server screens", "none told" });
		if (const auto list = names.get(now, "SERVER_PICK_LIST").value_or(0); list != 0)
			rows.push_back(
			    { "Screen pick",
			      "list " + std::to_string(list) + ": " +
			          pickResultText(names.get(now, "SERVER_PICK_RESULT").value_or(0)) });
		return rows;
	}

	std::string pickResultText(uint64_t result)
	{
		switch (result)
		{
			case 0:
				return "done";
			case 1:
				return "the list changed, asking again";
			case 2:
				return "no such screen";
			case 3:
				return "over the server's /monitors limit";
			case 4:
				return "this server can't change its screens live";
			case 5:
				return "another session shares this picture";
			default:
				return "refused (" + std::to_string(result) + ")";
		}
	}

	static std::string numbersText(const std::vector<uint32_t>& numbers)
	{
		std::string v;
		for (const auto n : numbers)
			v += (v.empty() ? "" : ",") + std::to_string(n);
		return v;
	}

	ScreenPicker::ScreenPicker(std::vector<uint32_t> wanted) : _wanted(std::move(wanted))
	{
	}

	ScreenPicker::Step ScreenPicker::onList(uint64_t list, const std::vector<ServerScreen>& screens)
	{
		Step step;
		if (_wanted.empty() || (list == 0) || (list == _list))
			return step;
		_list = list;
		if (_stopped)
			return step;

		std::vector<uint32_t> present;
		std::vector<uint32_t> missing;
		for (const auto n : _wanted)
		{
			const bool there = std::any_of(screens.begin(), screens.end(),
			                               [&](const ServerScreen& s) { return s.number == n; });
			(there ? present : missing).push_back(n);
		}
		if (!missing.empty())
			step.lines.push_back("/server-screens: the server has no screen " +
			                     numbersText(missing) + " (it has " +
			                     std::to_string(screens.size()) + ")");
		if (present.empty())
		{
			step.lines.push_back("/server-screens: nothing to show, the server's screens stay");
			return step;
		}

		std::vector<uint32_t> shared;
		for (const auto& s : screens)
		{
			if (s.shared)
				shared.push_back(s.number);
		}
		std::vector<uint32_t> asked = present;
		std::sort(asked.begin(), asked.end());
		if (shared == asked)
		{
			if (!_done)
				step.lines.push_back("/server-screens: showing the server's screens " +
				                     numbersText(asked));
			_done = true;
			_tries = 0;
			return step;
		}

		_done = false;
		if (_tries >= maxTries)
		{
			if (_tries++ == maxTries)
				step.lines.push_back("/server-screens: the server did not show " +
				                     numbersText(asked) + " after " + std::to_string(maxTries) +
				                     " asks, it shows " +
				                     (shared.empty() ? std::string("none") : numbersText(shared)) +
				                     "; not asking again");
			return step;
		}
		_tries++;
		for (const auto n : asked)
			step.ids.push_back(static_cast<uint8_t>(n - 1));
		step.lines.push_back("/server-screens: asking for the server's screens " +
		                     numbersText(asked) + " of list " + std::to_string(list) +
		                     " (it shows " +
		                     (shared.empty() ? std::string("none") : numbersText(shared)) + ")");
		return step;
	}

	std::vector<std::string> ScreenPicker::onResult(uint64_t list, uint64_t result)
	{
		std::vector<std::string> lines;
		if (_wanted.empty() || (list == 0) || (list == _answered))
			return lines;
		_answered = list;
		_waiting = false;
		switch (result)
		{
			case 0: /* done: the next list shows it */
			case 1: /* the new list comes, asked again */
			case 5: /* may change with the next list */
				break;
			default:
				_stopped = true;
				lines.push_back("/server-screens: not asking again: " + pickResultText(result));
				break;
		}
		return lines;
	}

	std::vector<std::string> ScreenPicker::onNoList(bool silent)
	{
		std::vector<std::string> lines;
		if (_wanted.empty() || !silent || _noList || (_list != 0))
			return lines;
		_noList = true;
		lines.push_back("/server-screens: this server doesn't tell its screens, they stay as "
		                "they are");
		return lines;
	}

	bool serverSilent(const Names& names, const Reading& now, uint64_t sessionSeconds)
	{
		return !silentServer(names, now, sessionSeconds).empty();
	}

	void ScreenPicker::noteSent(uint64_t seconds, uint64_t answers)
	{
		_waiting = true;
		_sentAt = seconds;
		_answersAtSend = answers;
	}

	std::vector<std::string> ScreenPicker::onTick(uint64_t seconds, uint64_t answers)
	{
		std::vector<std::string> lines;
		if (!_waiting)
			return lines;
		if (answers != _answersAtSend)
		{
			_waiting = false;
			return lines;
		}
		if (seconds >= _sentAt + answerWaitSeconds)
		{
			_waiting = false;
			lines.push_back("/server-screens: the server did not answer the pick of list " +
			                std::to_string(_list) + " in " + std::to_string(answerWaitSeconds) +
			                " s (a server that does not take picks)");
		}
		return lines;
	}

	Layout layout(const Box& left, const Box& server, const Box& right, float width, float margin)
	{
		const auto empty = [](const Box& b) { return (b.w <= 0) || (b.h <= 0); };

		Layout l;
		l.left = { margin, margin, left.w, left.h };
		const float serverY = empty(left) ? margin : margin + left.h + margin;
		l.server = { margin, serverY, server.w, server.h };
		l.right = { std::max(0.0F, width - margin - right.w), margin, right.w, right.h };

		/* the left column: the client part and the server part under it */
		const float columnWidth =
		    std::max(empty(left) ? 0.0F : left.w, empty(server) ? 0.0F : server.w);
		const float columnBottom =
		    empty(server) ? (empty(left) ? 0.0F : margin + left.h) : serverY + server.h;
		if ((columnWidth > 0) && (margin + columnWidth + margin + right.w + margin > width))
			l.right.y = columnBottom + margin;
		return l;
	}

	std::string versionText(const char* version, const char* revision)
	{
		const std::string v = version ? version : "";
		std::string r = revision ? revision : "";
		/* .source_version may end with a newline */
		while (!r.empty() && std::isspace(static_cast<unsigned char>(r.back())))
			r.pop_back();
		if (r.empty() || (r == "n/a"))
			return v;
		const std::string prefix = "release-";
		if ((r.size() > prefix.size()) && (r.compare(0, prefix.size(), prefix) == 0))
			return r;
		return v.empty() ? r : v + " (" + r + ")";
	}

	std::string buildSummary(const char* config)
	{
		if (!config)
			return "";

		const std::array<const char*, 3> keys = { "Build type:", "Compiler:",
			                                      "Target architecture:" };
		std::vector<std::string> parts;
		std::istringstream lines(config);
		std::string line;
		while (std::getline(lines, line))
		{
			for (const auto* key : keys)
			{
				if (!startsWith(line, key))
					continue;
				auto value = line.substr(strlen(key));
				const auto start = value.find_first_not_of(' ');
				if (start != std::string::npos)
					parts.push_back(value.substr(start));
			}
		}

		std::string summary;
		for (const auto& part : parts)
			summary += summary.empty() ? part : ", " + part;
		return summary;
	}
} // namespace sdl::overlay
