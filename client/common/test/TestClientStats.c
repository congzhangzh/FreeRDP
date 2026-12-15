/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Unit test for the runtime statistics of a client session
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

#include <freerdp/metrics.h>
#include <freerdp/channels/astats.h>
#include <freerdp/config.h>

#include <stdio.h>
#include <string.h>

#include <winpr/crt.h>
#include <winpr/stream.h>
#include <winpr/thread.h>

#include <freerdp/addin.h>
#include <freerdp/autodetect.h>
#include <freerdp/client.h>
#include <freerdp/channels/astats.h>
#include <freerdp/channels/rdpgfx.h>
#include <freerdp/client/channels.h>
#include <freerdp/constants.h>
#include <freerdp/freerdp.h>
#include <freerdp/metrics.h>

#if defined(CHANNEL_RDPGFX_CLIENT) || defined(CHANNEL_RDPSND_CLIENT)
#include <freerdp/dvc.h>
#endif

#if defined(CHANNEL_RDPGFX_CLIENT)
#include <freerdp/channels/rdpgfx.h>
#include <freerdp/client/rdpgfx.h>
#include <freerdp/codec/zgfx.h>
#include <freerdp/gdi/gdi.h>
#include <freerdp/gdi/gfx.h>

#include <freerdp/client/astats.h>

#include "../client_stats.h"
#endif

#if defined(CHANNEL_RDPSND_CLIENT)
#include <winpr/synch.h>

#include <freerdp/channels/rdpsnd.h>
#include <freerdp/client/rdpsnd.h>
#include <freerdp/codec/audio.h>
#endif

#if !defined(_WIN32)
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

#define SESSION_STATS 69

/* The default settings need rdpdr, which brings rdpsnd along: without it no connection starts.
 * Emscripten has no plain TCP server sockets (setsockopt is not implemented, listen is a
 * WebSocket server), so the loopback server cannot run there. */
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__) && defined(CHANNEL_RDPSND_CLIENT)
#define TEST_NETWORK
#endif

#define TEST_CHECK(cond)                                                             \
	do                                                                               \
	{                                                                                \
		if (!(cond))                                                                 \
		{                                                                            \
			(void)fprintf(stderr, "%s:%d: failed: %s\n", __func__, __LINE__, #cond); \
			return FALSE;                                                            \
		}                                                                            \
	} while (0)

static BOOL find_stat(const char* name, size_t* index)
{
	for (size_t x = 0; x < freerdp_client_stats_max_index(); x++)
	{
		if (strcmp(freerdp_client_stats_name_for_index(x), name) == 0)
		{
			*index = x;
			return TRUE;
		}
	}
	(void)fprintf(stderr, "no stat named %s\n", name);
	return FALSE;
}

static uint64_t stat_value(const rdpContext* context, const char* name)
{
	size_t index = 0;
	if (!find_stat(name, &index))
		return UINT64_MAX;
	return freerdp_client_stats_value_for_index(context, index);
}

static BOOL check_names(void)
{
	static const char* const session[SESSION_STATS] = {
		"NETWORK_BYTES_RECEIVED",
		"NETWORK_BYTES_SENT",
		"NETWORK_PACKETS_RECEIVED",
		"NETWORK_PACKETS_SENT",
		"NETWORK_BANDWIDTH_KBPS",
		"NETWORK_RTT_BASE_MS",
		"NETWORK_RTT_AVERAGE_MS",
		"AUDIO_WAVES",
		"AUDIO_WAVE_BYTES",
		"AUDIO_WAVES_OVERRUN",
		"AUDIO_WAVES_UNDECODABLE",
		"AUDIO_DEVICE_OPENS",
		"AUDIO_FORMAT_TAG",
		"AUDIO_DELAY_MS",
		"GFX_CAPS_VERSION",
		"RDP_VERSION",
		"SERVER_RDP_VERSION",
		"SERVER_OS_MAJOR_TYPE",
		"SERVER_OS_MINOR_TYPE",
		"SERVER_PORT",
		"GFX_CAPS_FLAGS",
		"RDPGFX_SURFACES",
		"RDPGFX_SURFACE1_CODECID",
		"RDPGFX_SURFACE1_WIDTH",
		"RDPGFX_SURFACE1_HEIGHT",
		"RDPGFX_SURFACE2_CODECID",
		"RDPGFX_SURFACE2_WIDTH",
		"RDPGFX_SURFACE2_HEIGHT",
		"RDPGFX_SURFACE3_CODECID",
		"RDPGFX_SURFACE3_WIDTH",
		"RDPGFX_SURFACE3_HEIGHT",
		"RDPGFX_SURFACE4_CODECID",
		"RDPGFX_SURFACE4_WIDTH",
		"RDPGFX_SURFACE4_HEIGHT",
		"SERVER_GFX_PERIODS",
		"SERVER_GFX_PERIOD_MS",
		"SERVER_GFX_CAPTURED",
		"SERVER_GFX_SENT",
		"SERVER_GFX_HELD",
		"SERVER_GFX_MERGED",
		"SERVER_GFX_ACKS",
		"SERVER_GFX_ACK_DELAY_AVG_MS",
		"SERVER_GFX_ACK_DELAY_MAX_MS",
		"SERVER_GFX_ACK_DELAY_MIN_MS",
		"SERVER_GFX_ENCODE_AVG_US",
		"SERVER_GFX_ENCODE_MAX_US",
		"SERVER_GFX_IN_FLIGHT_MAX",
		"SERVER_GFX_IN_FLIGHT_LIMIT",
		"SERVER_GFX_FRAME_ID_FIRST",
		"SERVER_GFX_FRAME_ID_LAST",
		"SERVER_GFX_FRAME_ID_ACKED_LAST",
		"SERVER_GFX_CAPTURE_AVG_US",
		"SERVER_GFX_CAPTURE_MAX_US",
		"SERVER_GFX_ROUND_AVG_US",
		"SERVER_GFX_ROUND_MAX_US",
		"SERVER_GFX_PERIOD_NUMBER",
		"SERVER_GFX_PROCESS_CPU_MS",
		"SERVER_GFX_HOST_LOAD_X100",
		"SERVER_ENCODER_CHROMA",
		"SERVER_ENCODER_BIT_DEPTH",
		"SERVER_ENCODER_HARDWARE",
		"SERVER_ABILITIES_COUNT",
		"SERVER_ABILITIES_UPDATES",
		"SERVER_SCREENS_COUNT",
		"SERVER_SCREENS_UPDATES",
		"SERVER_SCREENS_LIST",
		"SERVER_PICK_LIST",
		"SERVER_PICK_RESULT",
		"SERVER_PICK_ANSWERS",
	};

	const size_t max = freerdp_client_stats_max_index();
#if defined(CHANNEL_RDPGFX_CLIENT)
	TEST_CHECK(max == SESSION_STATS + rdpgfx_stats_max_index());
#else
	TEST_CHECK(max == SESSION_STATS);
#endif

	for (size_t x = 0; x < max; x++)
	{
		const char* name = freerdp_client_stats_name_for_index(x);
		TEST_CHECK(name);
		TEST_CHECK(strlen(name) > 0);
		TEST_CHECK(strcmp(name, "FREERDP_CLIENT_STATS_UNUSED") != 0);
	}
	TEST_CHECK(strcmp(freerdp_client_stats_name_for_index(max), "FREERDP_CLIENT_STATS_UNUSED") ==
	           0);

	/* each exactly once, in all the statistics */
	for (size_t x = 0; x < ARRAYSIZE(session); x++)
	{
		size_t found = 0;
		for (size_t y = 0; y < max; y++)
		{
			if (strcmp(freerdp_client_stats_name_for_index(y), session[x]) == 0)
				found++;
		}
		TEST_CHECK(found == 1);
	}
	return TRUE;
}

static BOOL check_all_zero(const rdpContext* context);

static const char* string_value(const rdpContext* context, const char* name)
{
	for (size_t x = 0; x < freerdp_client_stats_string_max_index(); x++)
	{
		if (strcmp(freerdp_client_stats_string_name_for_index(x), name) == 0)
			return freerdp_client_stats_string_value_for_index(context, x);
	}
	return "no such string";
}

static BOOL check_string_names(void)
{
	TEST_CHECK(freerdp_client_stats_string_max_index() == 9);
	TEST_CHECK(strcmp(freerdp_client_stats_string_name_for_index(0), "SERVER_HOSTNAME") == 0);
	TEST_CHECK(strcmp(freerdp_client_stats_string_name_for_index(1), "SERVER_CERT_CN") == 0);
	TEST_CHECK(strcmp(freerdp_client_stats_string_name_for_index(2), "SERVER_CONNECTION_ID") == 0);
	TEST_CHECK(strcmp(freerdp_client_stats_string_name_for_index(3), "SERVER_ENCODER_CODEC") == 0);
	TEST_CHECK(strcmp(freerdp_client_stats_string_name_for_index(4), "SERVER_ENCODER") == 0);
	TEST_CHECK(strcmp(freerdp_client_stats_string_name_for_index(5), "SERVER_ABILITIES") == 0);
	TEST_CHECK(strcmp(freerdp_client_stats_string_name_for_index(6), "SERVER_SCREENS") == 0);
	TEST_CHECK(strcmp(freerdp_client_stats_string_name_for_index(7), "TRANSPORT") == 0);
	TEST_CHECK(strcmp(freerdp_client_stats_string_name_for_index(8), "SERVER_WEBTRANSPORT") == 0);
	TEST_CHECK(
	    strcmp(freerdp_client_stats_string_name_for_index(9), "FREERDP_CLIENT_STATS_UNUSED") == 0);
	TEST_CHECK(!freerdp_client_stats_string_value_for_index(nullptr, 0));
	return TRUE;
}

static BOOL check_name_helpers(void)
{
	char buffer[128] = WINPR_C_ARRAY_INIT;

	TEST_CHECK(strcmp(freerdp_client_stats_rdp_version_name(RDP_VERSION_10_12), "10.12") == 0);
	TEST_CHECK(strcmp(freerdp_client_stats_rdp_version_name(RDP_VERSION_5_PLUS), "5+") == 0);
	TEST_CHECK(strcmp(freerdp_client_stats_rdp_version_name(0), "unknown") == 0);

	TEST_CHECK(strcmp(freerdp_client_stats_os_name(OSMAJORTYPE_UNIX, OSMINORTYPE_NATIVE_XSERVER,
	                                               buffer, sizeof(buffer)),
	                  "Unix / native X server") == 0);
	TEST_CHECK(strcmp(freerdp_client_stats_os_name(OSMAJORTYPE_WINDOWS, OSMINORTYPE_UNSPECIFIED,
	                                               buffer, sizeof(buffer)),
	                  "Windows") == 0);
	TEST_CHECK(!freerdp_client_stats_os_name(1, 1, nullptr, 0));

	TEST_CHECK(strcmp(freerdp_client_stats_caps_version_name(RDPGFX_CAPVERSION_107), "10.7") == 0);
	TEST_CHECK(strcmp(freerdp_client_stats_caps_version_name(0), "unknown") == 0);
#if defined(WITH_GFX_AV2)
	TEST_CHECK(strcmp(freerdp_client_stats_caps_version_name(RDPGFX_CAPVERSION_FRDP_2),
	                  "FRDP_2 (AV2)") == 0);
#endif

	TEST_CHECK(strcmp(freerdp_client_stats_caps_flags_name(0, buffer, sizeof(buffer)), "none") ==
	           0);
	TEST_CHECK(strcmp(freerdp_client_stats_caps_flags_name(
	                      RDPGFX_CAPS_FLAG_SMALL_CACHE | RDPGFX_CAPS_FLAG_AVC_DISABLED | 0x00004000,
	                      buffer, sizeof(buffer)),
	                  "small cache, AVC disabled, 0x00004000") == 0);
	/* too small: cut, still a string */
	char small[8] = WINPR_C_ARRAY_INIT;
	(void)freerdp_client_stats_caps_flags_name(RDPGFX_CAPS_FLAG_SMALL_CACHE, small, sizeof(small));
	TEST_CHECK(strlen(small) < sizeof(small));

	TEST_CHECK(strcmp(freerdp_client_stats_codec_name(RDPGFX_CODECID_PLANAR, 0), "Planar") == 0);
	TEST_CHECK(strcmp(freerdp_client_stats_codec_name(RDPGFX_CODECID_AVC420, 0),
	                  "H.264 4:2:0 (AVC420)") == 0);
	TEST_CHECK(strcmp(freerdp_client_stats_codec_name(UINT32_MAX, 0), "no picture yet") == 0);
#if defined(WITH_GFX_AV1)
	TEST_CHECK(strcmp(freerdp_client_stats_codec_name(RDPGFX_CODECID_AV1, RDPGFX_CAPVERSION_FRDP_1),
	                  "AV1") == 0);
#endif
#if defined(WITH_GFX_AV2)
	TEST_CHECK(strcmp(freerdp_client_stats_codec_name(RDPGFX_CODECID_AV1, RDPGFX_CAPVERSION_FRDP_2),
	                  "AV2") == 0);
#endif
	return TRUE;
}

/* what the server announced, as the connection keeps it in the remote settings */
static BOOL check_server(rdpContext* context)
{
	rdpSettings* remote = (rdpSettings*)freerdp_get_remote_settings(context);
	TEST_CHECK(remote);
	TEST_CHECK(
	    freerdp_settings_set_string(context->settings, FreeRDP_ServerHostname, "server.test"));
	TEST_CHECK(freerdp_settings_set_uint32(context->settings, FreeRDP_ServerPort, 3390));
	TEST_CHECK(
	    freerdp_settings_set_uint32(context->settings, FreeRDP_RdpVersion, RDP_VERSION_10_7));

	/* before the server's core data: nothing, though the local settings have values */
	TEST_CHECK(check_all_zero(context));
	TEST_CHECK(strcmp(string_value(context, "SERVER_HOSTNAME"), "server.test") == 0);
	TEST_CHECK(!string_value(context, "SERVER_CERT_CN"));

	TEST_CHECK(freerdp_settings_set_uint32(remote, FreeRDP_RdpVersion, RDP_VERSION_10_12));
	TEST_CHECK(freerdp_settings_set_uint32(remote, FreeRDP_OsMajorType, OSMAJORTYPE_UNIX));
	TEST_CHECK(
	    freerdp_settings_set_uint32(remote, FreeRDP_OsMinorType, OSMINORTYPE_NATIVE_XSERVER));
	TEST_CHECK(freerdp_settings_set_string(remote, FreeRDP_CertificateName, "cn.test"));
	TEST_CHECK(stat_value(context, "RDP_VERSION") == RDP_VERSION_10_7);
	TEST_CHECK(stat_value(context, "SERVER_RDP_VERSION") == RDP_VERSION_10_12);
	TEST_CHECK(stat_value(context, "SERVER_OS_MAJOR_TYPE") == OSMAJORTYPE_UNIX);
	TEST_CHECK(stat_value(context, "SERVER_OS_MINOR_TYPE") == OSMINORTYPE_NATIVE_XSERVER);
	TEST_CHECK(stat_value(context, "SERVER_PORT") == 3390);
	TEST_CHECK(strcmp(string_value(context, "SERVER_CERT_CN"), "cn.test") == 0);

	TEST_CHECK(freerdp_settings_set_uint32(remote, FreeRDP_RdpVersion, 0));
	TEST_CHECK(freerdp_settings_set_uint32(remote, FreeRDP_OsMajorType, 0));
	TEST_CHECK(freerdp_settings_set_uint32(remote, FreeRDP_OsMinorType, 0));
	TEST_CHECK(freerdp_settings_set_string(remote, FreeRDP_CertificateName, nullptr));
	TEST_CHECK(check_all_zero(context));
	return TRUE;
}

static BOOL check_all_zero(const rdpContext* context)
{
	for (size_t x = 0; x <= freerdp_client_stats_max_index(); x++)
		TEST_CHECK(freerdp_client_stats_value_for_index(context, x) == 0);
	return TRUE;
}

/* what the server tells over FreeRDP::Advanced::Stats lands in rdpMetrics, read by name */
static BOOL check_server_gfx(rdpContext* context)
{
	TEST_CHECK(context->metrics);
	TEST_CHECK(check_all_zero(context));
	TEST_CHECK(!string_value(context, "SERVER_CONNECTION_ID"));

	context->metrics->ServerStats[ASTATS_ID_PERIOD_MS] = 5003;
	context->metrics->ServerStats[ASTATS_ID_SENT] = 290;
	context->metrics->ServerStats[ASTATS_ID_ROUND_MAX_US] = 50001;
	context->metrics->ServerStats[ASTATS_ID_PERIOD_NUMBER] = 3;
	context->metrics->ServerStatsReports = 2;
	(void)strcpy(context->metrics->ServerConnectionId, "00ab00cd00ef0012");
	TEST_CHECK(stat_value(context, "SERVER_GFX_PERIODS") == 2);
	TEST_CHECK(stat_value(context, "SERVER_GFX_PERIOD_MS") == 5003);
	TEST_CHECK(stat_value(context, "SERVER_GFX_SENT") == 290);
	TEST_CHECK(stat_value(context, "SERVER_GFX_ROUND_MAX_US") == 50001);
	TEST_CHECK(stat_value(context, "SERVER_GFX_PERIOD_NUMBER") == 3);
	TEST_CHECK(stat_value(context, "SERVER_GFX_CAPTURED") == 0);
	TEST_CHECK(strcmp(string_value(context, "SERVER_CONNECTION_ID"), "00ab00cd00ef0012") == 0);

	/* the server's encoder (ASTATS_PDU_ENCODER): nothing until it said */
	TEST_CHECK(!string_value(context, "SERVER_ENCODER_CODEC"));
	TEST_CHECK(!string_value(context, "SERVER_ENCODER"));
	(void)strcpy(context->metrics->ServerEncoderCodec, "HEVC");
	(void)strcpy(context->metrics->ServerEncoderBackend, "Kvazaar");
	context->metrics->ServerEncoderChroma = 444;
	context->metrics->ServerEncoderBitDepth = 10;
	context->metrics->ServerEncoderHardware = 1;
	TEST_CHECK(strcmp(string_value(context, "SERVER_ENCODER_CODEC"), "HEVC") == 0);
	TEST_CHECK(strcmp(string_value(context, "SERVER_ENCODER"), "Kvazaar") == 0);
	TEST_CHECK(stat_value(context, "SERVER_ENCODER_CHROMA") == 444);
	TEST_CHECK(stat_value(context, "SERVER_ENCODER_BIT_DEPTH") == 10);
	TEST_CHECK(stat_value(context, "SERVER_ENCODER_HARDWARE") == 1);

	/* the server's abilities (ASTATS_PDU_ABILITIES): nothing until it told, and an empty list
	 * told is "" (it can encode no video codec), not nothing */
	TEST_CHECK(!string_value(context, "SERVER_ABILITIES"));
	context->metrics->ServerAbilitiesUpdates = 1;
	TEST_CHECK(strcmp(string_value(context, "SERVER_ABILITIES"), "") == 0);
	(void)strcpy(context->metrics->ServerAbilities, "HEVC 4:4:4 10-bit: Kvazaar (software)");
	context->metrics->ServerAbilitiesCount = 1;
	context->metrics->ServerAbilitiesUpdates = 2;
	TEST_CHECK(strcmp(string_value(context, "SERVER_ABILITIES"),
	                  "HEVC 4:4:4 10-bit: Kvazaar (software)") == 0);
	TEST_CHECK(stat_value(context, "SERVER_ABILITIES_COUNT") == 1);
	TEST_CHECK(stat_value(context, "SERVER_ABILITIES_UPDATES") == 2);

	/* how the connection reaches the server: nothing before it connected */
	TEST_CHECK(!string_value(context, "TRANSPORT"));
	(void)strcpy(context->metrics->Transport, "QUIC (UDP 192.0.2.5:3387, BBRv3)");
	TEST_CHECK(strcmp(string_value(context, "TRANSPORT"), "QUIC (UDP 192.0.2.5:3387, BBRv3)") == 0);
	/* TCP with an RDP-UDP tunnel beside it (libfreerdp/core/multitransport.c names it): the
	 * tunnel once it is up, then the dynamic channels Soft-Sync moved onto it */
	(void)strcpy(context->metrics->Transport, "TCP + RDP-UDP (UDP 192.0.2.5:3389)");
	TEST_CHECK(strcmp(string_value(context, "TRANSPORT"), "TCP + RDP-UDP (UDP 192.0.2.5:3389)") ==
	           0);
	(void)strcpy(context->metrics->Transport,
	             "TCP + RDP-UDP (UDP 192.0.2.5:3389, dynamic channels)");
	TEST_CHECK(strcmp(string_value(context, "TRANSPORT"),
	                  "TCP + RDP-UDP (UDP 192.0.2.5:3389, dynamic channels)") == 0);

	/* where a browser reaches the server over WebTransport: nothing until the server told */
	TEST_CHECK(!string_value(context, "SERVER_WEBTRANSPORT"));
	(void)strcpy(context->metrics->ServerWebTransport, "port=3389 host=- sha256=ab");
	TEST_CHECK(!string_value(context, "SERVER_WEBTRANSPORT"));
	context->metrics->ServerWebTransportUpdates = 1;
	TEST_CHECK(strcmp(string_value(context, "SERVER_WEBTRANSPORT"), "port=3389 host=- sha256=ab") ==
	           0);

	/* the server's screens (ASTATS_PDU_SCREENS): nothing until it told */
	TEST_CHECK(!string_value(context, "SERVER_SCREENS"));
	(void)strcpy(context->metrics->ServerScreens, "1: 1920x1080 at 0,0 (primary, shared)");
	context->metrics->ServerScreensCount = 1;
	context->metrics->ServerScreensUpdates = 1;
	TEST_CHECK(strcmp(string_value(context, "SERVER_SCREENS"),
	                  "1: 1920x1080 at 0,0 (primary, shared)") == 0);
	TEST_CHECK(stat_value(context, "SERVER_SCREENS_COUNT") == 1);
	TEST_CHECK(stat_value(context, "SERVER_SCREENS_UPDATES") == 1);
	context->metrics->ServerScreensList = 3;
	TEST_CHECK(stat_value(context, "SERVER_SCREENS_LIST") == 3);

	/* the server's answer to a pick (ASTATS_PDU_PICKED) */
	context->metrics->ServerPickList = 3;
	context->metrics->ServerPickResult = ASTATS_PICK_OTHER_CLIENT;
	context->metrics->ServerPickAnswers = 1;
	TEST_CHECK(stat_value(context, "SERVER_PICK_LIST") == 3);
	TEST_CHECK(stat_value(context, "SERVER_PICK_RESULT") == ASTATS_PICK_OTHER_CLIENT);
	TEST_CHECK(stat_value(context, "SERVER_PICK_ANSWERS") == 1);

	memset(context->metrics->ServerStats, 0, sizeof(context->metrics->ServerStats));
	context->metrics->ServerStatsReports = 0;
	context->metrics->ServerConnectionId[0] = '\0';
	context->metrics->ServerEncoderCodec[0] = '\0';
	context->metrics->ServerEncoderBackend[0] = '\0';
	context->metrics->ServerEncoderChroma = 0;
	context->metrics->ServerEncoderBitDepth = 0;
	context->metrics->ServerEncoderHardware = 0;
	context->metrics->ServerAbilities[0] = '\0';
	context->metrics->ServerAbilitiesCount = 0;
	context->metrics->ServerAbilitiesUpdates = 0;
	context->metrics->ServerScreens[0] = '\0';
	context->metrics->ServerScreensCount = 0;
	context->metrics->ServerScreensUpdates = 0;
	context->metrics->ServerScreensList = 0;
	context->metrics->ServerPickList = 0;
	context->metrics->ServerPickResult = 0;
	context->metrics->ServerPickAnswers = 0;
	TEST_CHECK(check_all_zero(context));
	return TRUE;
}

static BOOL check_autodetect(rdpContext* context)
{
	/* a fresh session, nothing received or sent, no gdi and no graphics channel */
	TEST_CHECK(!context->gdi);
	TEST_CHECK(check_all_zero(context));

	context->autodetect->netCharBandwidth = 1001;
	context->autodetect->netCharBaseRTT = 1002;
	context->autodetect->netCharAverageRTT = 1003;
	TEST_CHECK(stat_value(context, "NETWORK_BANDWIDTH_KBPS") == 1001);
	TEST_CHECK(stat_value(context, "NETWORK_RTT_BASE_MS") == 1002);
	TEST_CHECK(stat_value(context, "NETWORK_RTT_AVERAGE_MS") == 1003);

	context->autodetect->netCharBandwidth = 0;
	context->autodetect->netCharBaseRTT = 0;
	context->autodetect->netCharAverageRTT = 0;
	TEST_CHECK(check_all_zero(context));

	/* a context on its way down has neither */
	context->autodetect->netCharBandwidth = 1001;
	rdpAutoDetect* autodetect = context->autodetect;
	rdpRdp* rdp = context->rdp;
	context->autodetect = nullptr;
	context->rdp = nullptr;
	const BOOL rc = check_all_zero(context);
	context->autodetect = autodetect;
	context->rdp = rdp;
	context->autodetect->netCharBandwidth = 0;
	return rc;
}

#if defined(TEST_NETWORK)
#define SERVER_BYTES 16

typedef struct
{
	int listener;
	int rc;
} test_server;

/* Takes the client's first packet and answers with something that is no RDP at all: enough for
 * bytes to pass both ways through the real transport. */
static DWORD WINAPI test_server_thread(LPVOID arg)
{
	test_server* server = (test_server*)arg;
	BYTE buffer[256] = WINPR_C_ARRAY_INIT;

	const int client = accept(server->listener, nullptr, nullptr);

	/* the client tries again with the next protocol: refuse it, or it waits here for an answer */
	(void)close(server->listener);
	server->listener = -1;
	if (client < 0)
		return 1;

	if (recv(client, buffer, sizeof(buffer), 0) > 0)
	{
		memset(buffer, 0xff, SERVER_BYTES);
		if (send(client, buffer, SERVER_BYTES, 0) == SERVER_BYTES)
			server->rc = 0;
	}
	(void)close(client);
	return 0;
}

static BOOL check_network(rdpContext* context)
{
	BOOL rc = FALSE;
	test_server server = { .listener = -1, .rc = -1 };
	struct sockaddr_in addr = WINPR_C_ARRAY_INIT;
	socklen_t len = sizeof(addr);
	HANDLE thread = nullptr;

	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

	/* accept() gives up as well, should the client never come */
	const struct timeval timeout = { .tv_sec = 30, .tv_usec = 0 };

	server.listener = socket(AF_INET, SOCK_STREAM, 0);
	if ((server.listener < 0) ||
	    (setsockopt(server.listener, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) != 0) ||
	    (bind(server.listener, (struct sockaddr*)&addr, sizeof(addr)) != 0) ||
	    (listen(server.listener, 1) != 0) ||
	    (getsockname(server.listener, (struct sockaddr*)&addr, &len) != 0))
		goto fail;

	if (!freerdp_settings_set_string(context->settings, FreeRDP_ServerHostname, "127.0.0.1") ||
	    !freerdp_settings_set_uint32(context->settings, FreeRDP_ServerPort, ntohs(addr.sin_port)) ||
	    !freerdp_settings_set_string(context->settings, FreeRDP_Username, "stats") ||
	    !freerdp_settings_set_bool(context->settings, FreeRDP_AutoReconnectionEnabled, FALSE))
		goto fail;

	thread = CreateThread(nullptr, 0, test_server_thread, &server, 0, nullptr);
	if (!thread)
		goto fail;

	/* fails: the other side is no RDP server, what passed until then is what counts */
	(void)freerdp_connect(context->instance);
	(void)WaitForSingleObject(thread, INFINITE);
	(void)CloseHandle(thread);

	if (server.rc != 0)
		goto fail;
	/* the server sent 16 bytes, the client's connection request is longer than that */
	{
		const uint64_t received = stat_value(context, "NETWORK_BYTES_RECEIVED");
		const uint64_t sent = stat_value(context, "NETWORK_BYTES_SENT");
		(void)printf("network: received %" PRIu64 ", sent %" PRIu64 "\n", received, sent);
		TEST_CHECK((received > 0) && (received <= SERVER_BYTES));
		TEST_CHECK(sent > SERVER_BYTES);
	}
	rc = TRUE;
fail:
	if (server.listener >= 0)
		(void)close(server.listener);
	if (!rc)
		(void)fprintf(stderr, "[%s] failed\n", __func__);
	return rc;
}
#endif

#if defined(CHANNEL_RDPGFX_CLIENT) || defined(CHANNEL_RDPSND_CLIENT)
typedef struct
{
	IDRDYNVC_ENTRY_POINTS iface;
	rdpContext* context;
	IWTSPlugin* plugin;
	const ADDIN_ARGV* args;
} test_entry_points;

typedef struct
{
	IWTSVirtualChannelManager iface;
	IWTSListener listener;
	IWTSListenerCallback* listenerCallback;
} test_channel_manager;

static UINT test_register_plugin(IDRDYNVC_ENTRY_POINTS* pEntryPoints,
                                 WINPR_ATTR_UNUSED const char* name, IWTSPlugin* pPlugin)
{
	((test_entry_points*)pEntryPoints)->plugin = pPlugin;
	return CHANNEL_RC_OK;
}

static IWTSPlugin* test_get_plugin(WINPR_ATTR_UNUSED IDRDYNVC_ENTRY_POINTS* pEntryPoints,
                                   WINPR_ATTR_UNUSED const char* name)
{
	return nullptr;
}

static const ADDIN_ARGV* test_get_plugin_data(IDRDYNVC_ENTRY_POINTS* pEntryPoints)
{
	return ((test_entry_points*)pEntryPoints)->args;
}

static rdpSettings* test_get_rdp_settings(IDRDYNVC_ENTRY_POINTS* pEntryPoints)
{
	return ((test_entry_points*)pEntryPoints)->context->settings;
}

static rdpContext* test_get_rdp_context(IDRDYNVC_ENTRY_POINTS* pEntryPoints)
{
	return ((test_entry_points*)pEntryPoints)->context;
}

static UINT test_create_listener(IWTSVirtualChannelManager* pChannelMgr,
                                 WINPR_ATTR_UNUSED const char* pszChannelName,
                                 WINPR_ATTR_UNUSED ULONG ulFlags,
                                 IWTSListenerCallback* pListenerCallback, IWTSListener** ppListener)
{
	test_channel_manager* mgr = (test_channel_manager*)pChannelMgr;
	mgr->listenerCallback = pListenerCallback;
	if (ppListener)
		*ppListener = &mgr->listener;
	return CHANNEL_RC_OK;
}

static UINT test_destroy_listener(IWTSVirtualChannelManager* pChannelMgr,
                                  WINPR_ATTR_UNUSED IWTSListener* pListener)
{
	((test_channel_manager*)pChannelMgr)->listenerCallback = nullptr;
	return CHANNEL_RC_OK;
}

static UINT32 test_get_channel_id(WINPR_ATTR_UNUSED IWTSVirtualChannel* channel)
{
	return 1;
}

static const char* test_get_channel_name(WINPR_ATTR_UNUSED IWTSVirtualChannel* channel)
{
	return RDPGFX_DVC_CHANNEL_NAME;
}

static IWTSVirtualChannel* test_find_channel_by_id(WINPR_ATTR_UNUSED IWTSVirtualChannelManager* mgr,
                                                   WINPR_ATTR_UNUSED UINT32 ChannelId)
{
	return nullptr;
}

static UINT test_channel_write(WINPR_ATTR_UNUSED IWTSVirtualChannel* pChannel,
                               WINPR_ATTR_UNUSED ULONG cbSize,
                               WINPR_ATTR_UNUSED const BYTE* pBuffer,
                               WINPR_ATTR_UNUSED void* pReserved)
{
	return CHANNEL_RC_OK;
}

static UINT test_channel_close(WINPR_ATTR_UNUSED IWTSVirtualChannel* pChannel)
{
	return CHANNEL_RC_OK;
}

static BOOL load_plugin(const char* name, rdpContext* context, const ADDIN_ARGV* args,
                        test_entry_points* ep, test_channel_manager* mgr)
{
	PDVC_PLUGIN_ENTRY pluginEntry =
	    WINPR_FUNC_PTR_CAST(freerdp_channels_load_static_addin_entry(name, nullptr, nullptr,
	                                                                 FREERDP_ADDIN_CHANNEL_DYNAMIC),
	                        PDVC_PLUGIN_ENTRY);
	TEST_CHECK(pluginEntry);

	ep->iface.RegisterPlugin = test_register_plugin;
	ep->iface.GetPlugin = test_get_plugin;
	ep->iface.GetPluginData = test_get_plugin_data;
	ep->iface.GetRdpSettings = test_get_rdp_settings;
	ep->iface.GetRdpContext = test_get_rdp_context;
	ep->context = context;
	ep->args = args;

	TEST_CHECK(pluginEntry(&ep->iface) == CHANNEL_RC_OK);
	TEST_CHECK(ep->plugin);

	mgr->iface.CreateListener = test_create_listener;
	mgr->iface.DestroyListener = test_destroy_listener;
	mgr->iface.GetChannelId = test_get_channel_id;
	mgr->iface.GetChannelName = test_get_channel_name;
	mgr->iface.FindChannelById = test_find_channel_by_id;
	return TRUE;
}
#endif

#if defined(CHANNEL_RDPGFX_CLIENT)
static UINT send_start_frame(IWTSVirtualChannelCallback* callback)
{
	wStream* s = Stream_New(nullptr, 2 + RDPGFX_HEADER_SIZE + RDPGFX_START_FRAME_PDU_SIZE);
	if (!s)
		return CHANNEL_RC_NO_MEMORY;
	Stream_Write_UINT8(s, ZGFX_SEGMENTED_SINGLE);
	Stream_Write_UINT8(s, ZGFX_PACKET_COMPR_TYPE_RDP8);
	Stream_Write_UINT16(s, RDPGFX_CMDID_STARTFRAME);
	Stream_Write_UINT16(s, 0); /* flags */
	Stream_Write_UINT32(s, RDPGFX_HEADER_SIZE + RDPGFX_START_FRAME_PDU_SIZE);
	Stream_Write_UINT32(s, 0); /* timestamp */
	Stream_Write_UINT32(s, 1); /* frameId */
	Stream_SealLength(s);
	Stream_ResetPosition(s);
	const UINT rc = callback->OnDataReceived(callback, s);
	Stream_Free(s, TRUE);
	return rc;
}

static UINT send_end_frame(IWTSVirtualChannelCallback* callback, UINT32 frameId)
{
	wStream* s = Stream_New(nullptr, 2 + RDPGFX_HEADER_SIZE + RDPGFX_END_FRAME_PDU_SIZE);
	if (!s)
		return CHANNEL_RC_NO_MEMORY;
	Stream_Write_UINT8(s, ZGFX_SEGMENTED_SINGLE);
	Stream_Write_UINT8(s, ZGFX_PACKET_COMPR_TYPE_RDP8);
	Stream_Write_UINT16(s, RDPGFX_CMDID_ENDFRAME);
	Stream_Write_UINT16(s, 0); /* flags */
	Stream_Write_UINT32(s, RDPGFX_HEADER_SIZE + RDPGFX_END_FRAME_PDU_SIZE);
	Stream_Write_UINT32(s, frameId);
	Stream_SealLength(s);
	Stream_ResetPosition(s);
	const UINT rc = callback->OnDataReceived(callback, s);
	Stream_Free(s, TRUE);
	return rc;
}

/* the frame ids, the clock client and server share: the last one received and the last acked */
static BOOL check_frame_ids(const rdpContext* context, IWTSVirtualChannelCallback* callback)
{
	TEST_CHECK(stat_value(context, "RDPGFX_FRAMES_ACKED") == 0);
	TEST_CHECK(stat_value(context, "RDPGFX_FRAME_ID_LAST") == 0);
	TEST_CHECK(send_end_frame(callback, 1) == CHANNEL_RC_OK);
	TEST_CHECK(send_start_frame(callback) == CHANNEL_RC_OK);
	TEST_CHECK(send_end_frame(callback, 0x80000007) == CHANNEL_RC_OK);
	return (stat_value(context, "RDPGFX_FRAME_ID_LAST") == 0x80000007) &&
	       (stat_value(context, "RDPGFX_FRAME_ID_ACKED_LAST") == 0x80000007) &&
	       (stat_value(context, "RDPGFX_FRAMES_ACKED") == 2) &&
	       (stat_value(context, "RDPGFX_FRAMES_DECODED") == 2);
}

/* surfaces by surface ID in the slots, whatever order they came in */
static BOOL check_surfaces(const rdpContext* context, RdpgfxClientContext* gfx)
{
	gdiGfxSurface a = WINPR_C_ARRAY_INIT;
	a.codecId = RDPGFX_CODECID_PLANAR;
	a.mappedWidth = 1280;
	a.mappedHeight = 720;
	gdiGfxSurface b = WINPR_C_ARRAY_INIT;
	b.codecId = UINT32_MAX;
	b.mappedWidth = 640;
	b.mappedHeight = 480;

	TEST_CHECK(stat_value(context, "RDPGFX_SURFACES") == 0);
	TEST_CHECK(stat_value(context, "RDPGFX_SURFACE1_WIDTH") == 0);
	TEST_CHECK(gfx->SetSurfaceData(gfx, 7, &a) == CHANNEL_RC_OK);
	TEST_CHECK(gfx->SetSurfaceData(gfx, 3, &b) == CHANNEL_RC_OK);

	const BOOL rc = (stat_value(context, "RDPGFX_SURFACES") == 2) &&
	                (stat_value(context, "RDPGFX_SURFACE1_CODECID") == UINT32_MAX) &&
	                (stat_value(context, "RDPGFX_SURFACE1_WIDTH") == 640) &&
	                (stat_value(context, "RDPGFX_SURFACE1_HEIGHT") == 480) &&
	                (stat_value(context, "RDPGFX_SURFACE2_CODECID") == RDPGFX_CODECID_PLANAR) &&
	                (stat_value(context, "RDPGFX_SURFACE2_WIDTH") == 1280) &&
	                (stat_value(context, "RDPGFX_SURFACE2_HEIGHT") == 720) &&
	                (stat_value(context, "RDPGFX_SURFACE3_CODECID") == 0) &&
	                (stat_value(context, "RDPGFX_SURFACE3_WIDTH") == 0);

	TEST_CHECK(gfx->SetSurfaceData(gfx, 7, nullptr) == CHANNEL_RC_OK);
	TEST_CHECK(gfx->SetSurfaceData(gfx, 3, nullptr) == CHANNEL_RC_OK);
	TEST_CHECK(stat_value(context, "RDPGFX_SURFACES") == 0);
	return rc;
}

#if !defined(_WIN32) && defined(EXPORT_ALL_SYMBOLS)
/* The web client's reader (client_stats_web_*): the page reads on the browser's main thread,
 * which must never wait for the graphics context's lock, so the surfaces come from a copy the
 * graphics channel's thread makes after a frame. No timer: the web build has none. */
static BOOL check_web_surfaces(rdpContext* context, RdpgfxClientContext* gfx)
{
	size_t surfaces = 0;
	size_t width = 0;
	size_t caps = 0;
	TEST_CHECK(find_stat("RDPGFX_SURFACES", &surfaces));
	TEST_CHECK(find_stat("RDPGFX_SURFACE1_WIDTH", &width));
	TEST_CHECK(find_stat("GFX_CAPS_VERSION", &caps));

	gdiGfxSurface a = WINPR_C_ARRAY_INIT;
	a.codecId = RDPGFX_CODECID_PLANAR;
	a.mappedWidth = 1280;
	a.mappedHeight = 720;
	gdiGfxSurface b = WINPR_C_ARRAY_INIT;
	b.codecId = UINT32_MAX;
	b.mappedWidth = 640;
	b.mappedHeight = 480;
	TEST_CHECK(gfx->SetSurfaceData(gfx, 7, &a) == CHANNEL_RC_OK);
	TEST_CHECK(gfx->SetSurfaceData(gfx, 3, &b) == CHANNEL_RC_OK);

	size_t serverVersion = 0;
	size_t port = 0;
	size_t cnIndex = 0;
	TEST_CHECK(find_stat("SERVER_RDP_VERSION", &serverVersion));
	TEST_CHECK(find_stat("SERVER_PORT", &port));
	for (size_t x = 0; x < freerdp_client_stats_string_max_index(); x++)
	{
		if (strcmp(freerdp_client_stats_string_name_for_index(x), "SERVER_CERT_CN") == 0)
			cnIndex = x;
	}
	char text[64] = WINPR_C_ARRAY_INIT;

	rdpSettings* remote = (rdpSettings*)freerdp_get_remote_settings(context);
	TEST_CHECK(remote);
	TEST_CHECK(freerdp_settings_set_uint32(context->settings, FreeRDP_ServerPort, 3390));
	TEST_CHECK(freerdp_settings_set_uint32(remote, FreeRDP_RdpVersion, RDP_VERSION_10_12));
	TEST_CHECK(freerdp_settings_set_string(remote, FreeRDP_CertificateName, "cn.test"));

	client_stats_web_attach(context);
	client_stats_web_gfx_connected(gfx);

	/* no frame yet: no copy, though the surfaces and the settings are there; other values read
	 * through */
	BOOL rc = (client_stats_web_value(surfaces) == 0) &&
	          (client_stats_web_value(serverVersion) == 0) &&
	          (strcmp(client_stats_web_string(cnIndex, text, sizeof(text)), "") == 0) &&
	          (client_stats_web_value(caps) == RDPGFX_CAPVERSION_107);

	/* a frame ends on the graphics channel's thread: the copies are made there */
	const RDPGFX_END_FRAME_PDU end = WINPR_C_ARRAY_INIT;
	rc = rc && (gfx->EndFrame(gfx, &end) == CHANNEL_RC_OK) &&
	     (client_stats_web_value(surfaces) == 2) && (client_stats_web_value(width) == 640) &&
	     (client_stats_web_value(serverVersion) == RDP_VERSION_10_12) &&
	     (client_stats_web_value(port) == 3390) &&
	     (strcmp(client_stats_web_string(cnIndex, text, sizeof(text)), "cn.test") == 0);

	/* within a second a frame's end copies nothing more; after a surface was made or deleted (a
	 * pick of the server's screens: on a still desktop no later frame comes) the next one copies */
	TEST_CHECK(gfx->CreateSurface && gfx->DeleteSurface); /* the web reader's, here */
	b.mappedWidth = 1024;
	rc =
	    rc && (gfx->EndFrame(gfx, &end) == CHANNEL_RC_OK) && (client_stats_web_value(width) == 640);
	const RDPGFX_CREATE_SURFACE_PDU create = WINPR_C_ARRAY_INIT;
	rc = rc && (gfx->CreateSurface(gfx, &create) == CHANNEL_RC_OK) &&
	     (gfx->EndFrame(gfx, &end) == CHANNEL_RC_OK) && (client_stats_web_value(width) == 1024);
	b.mappedWidth = 800;
	const RDPGFX_DELETE_SURFACE_PDU remove = WINPR_C_ARRAY_INIT;
	rc = rc && (gfx->DeleteSurface(gfx, &remove) == CHANNEL_RC_OK) &&
	     (gfx->EndFrame(gfx, &end) == CHANNEL_RC_OK) && (client_stats_web_value(width) == 800);

	/* the page reads only the copies: what the session changes, or frees and replaces when it
	 * connects again (an auto-reconnect, a redirection), shows after the next frame */
	TEST_CHECK(freerdp_settings_set_uint32(remote, FreeRDP_RdpVersion, RDP_VERSION_10_11));
	TEST_CHECK(freerdp_settings_set_string(remote, FreeRDP_CertificateName, "other.test"));
	rc = rc && (client_stats_web_value(serverVersion) == RDP_VERSION_10_12) &&
	     (strcmp(client_stats_web_string(cnIndex, text, sizeof(text)), "cn.test") == 0);
	TEST_CHECK(freerdp_context_reset(context->instance));
	rc = rc && (client_stats_web_value(serverVersion) == RDP_VERSION_10_12) &&
	     (client_stats_web_value(port) == 3390) &&
	     (strcmp(client_stats_web_string(cnIndex, text, sizeof(text)), "cn.test") == 0);

	/* the channel closes: its copies go with it; then the session goes */
	client_stats_web_barrier();
	rc = rc && (client_stats_web_value(surfaces) == 0) &&
	     (client_stats_web_value(serverVersion) == 0) &&
	     (strcmp(client_stats_web_string(cnIndex, text, sizeof(text)), "") == 0);
	client_stats_web_detach(context);
	rc = rc && (client_stats_web_value(caps) == 0);

	TEST_CHECK(gfx->SetSurfaceData(gfx, 7, nullptr) == CHANNEL_RC_OK);
	TEST_CHECK(gfx->SetSurfaceData(gfx, 3, nullptr) == CHANNEL_RC_OK);
	return rc;
}

/* What the server tells over the statistics channel (its abilities, its screens, its encoder)
 * comes when it changes, often with no frame after it (a still desktop): the channel's thread
 * copies the strings after such a PDU (AstatsClientContext::Received), not only a frame */
static BOOL check_web_astats(rdpContext* context)
{
	size_t abilities = 0;
	size_t codec = 0;
	for (size_t x = 0; x < freerdp_client_stats_string_max_index(); x++)
	{
		if (strcmp(freerdp_client_stats_string_name_for_index(x), "SERVER_ABILITIES") == 0)
			abilities = x;
		if (strcmp(freerdp_client_stats_string_name_for_index(x), "SERVER_ENCODER_CODEC") == 0)
			codec = x;
	}
	TEST_CHECK((abilities > 0) && (codec > 0));
	rdpMetrics* metrics = context->metrics;
	TEST_CHECK(metrics);
	char text[128] = WINPR_C_ARRAY_INIT;

	AstatsClientContext astats = WINPR_C_ARRAY_INIT;
	client_stats_web_attach(context);
	client_stats_web_astats_connected(&astats);
	TEST_CHECK(astats.Received);

	(void)strcpy(metrics->ServerAbilities, "AV1 4:4:4 8-bit: libaom (software)");
	metrics->ServerAbilitiesCount = 1;
	metrics->ServerAbilitiesUpdates = 1;
	(void)strcpy(metrics->ServerEncoderCodec, "AV1");
	/* read: not before the channel says so */
	BOOL rc = (strcmp(client_stats_web_string(abilities, text, sizeof(text)), "") == 0);
	astats.Received(&astats, ASTATS_PDU_ABILITIES);
	rc = rc &&
	     (strcmp(client_stats_web_string(abilities, text, sizeof(text)),
	             "AV1 4:4:4 8-bit: libaom (software)") == 0) &&
	     (strcmp(client_stats_web_string(codec, text, sizeof(text)), "AV1") == 0);

	/* a report is numbers, read live: no copy for it */
	(void)strcpy(metrics->ServerEncoderCodec, "AV2");
	astats.Received(&astats, ASTATS_PDU_REPORT);
	rc = rc && (strcmp(client_stats_web_string(codec, text, sizeof(text)), "AV1") == 0);
	astats.Received(&astats, ASTATS_PDU_ENCODER);
	rc = rc && (strcmp(client_stats_web_string(codec, text, sizeof(text)), "AV2") == 0);

	/* the session goes: so do its copies, and a late PDU brings none back */
	client_stats_web_detach(context);
	astats.Received(&astats, ASTATS_PDU_SCREENS);
	rc = rc && (strcmp(client_stats_web_string(abilities, text, sizeof(text)), "") == 0);

	metrics->ServerAbilities[0] = '\0';
	metrics->ServerAbilitiesCount = 0;
	metrics->ServerAbilitiesUpdates = 0;
	metrics->ServerEncoderCodec[0] = '\0';
	return rc;
}
#endif

#if defined(WITH_GFX_AV1) || defined(WITH_GFX_AV2)
/* the chroma an AV decoder learnt reaches RDPGFX_CODECID_AV1_CHROMA, and stays while a
 * decode without one (a frame with no sequence header) goes by */
static BOOL check_decoder_chroma(const rdpContext* context, RdpgfxClientContext* gfx)
{
	TEST_CHECK(gfx->DecodeResult);
	TEST_CHECK(stat_value(context, "RDPGFX_CODECID_AV1_CHROMA") == 0);

	FREERDP_DECODE_RESULT result = WINPR_C_ARRAY_INIT;
	result.status = FREERDP_DECODE_PICTURE;
	result.chroma = 444;
	gfx->DecodeResult(gfx, RDPGFX_CODECID_AV1, &result, 1000);
	TEST_CHECK(stat_value(context, "RDPGFX_CODECID_AV1_CHROMA") == 444);

	result.chroma = 0;
	gfx->DecodeResult(gfx, RDPGFX_CODECID_AV1, &result, 1000);
	TEST_CHECK(stat_value(context, "RDPGFX_CODECID_AV1_CHROMA") == 444);

	result.chroma = 420;
	gfx->DecodeResult(gfx, RDPGFX_CODECID_AV1, &result, 1000);
	TEST_CHECK(stat_value(context, "RDPGFX_CODECID_AV1_CHROMA") == 420);
	TEST_CHECK(stat_value(context, "RDPGFX_CODECID_AVC420_CHROMA") == 0);

	/* the bit depth the same way: kept while a decode does not say */
	TEST_CHECK(stat_value(context, "RDPGFX_CODECID_AVC420_BIT_DEPTH") == 0);
	result.bitDepth = 10;
	gfx->DecodeResult(gfx, RDPGFX_CODECID_AVC420, &result, 1000);
	TEST_CHECK(stat_value(context, "RDPGFX_CODECID_AVC420_BIT_DEPTH") == 10);
	result.bitDepth = 0;
	gfx->DecodeResult(gfx, RDPGFX_CODECID_AVC420, &result, 1000);
	TEST_CHECK(stat_value(context, "RDPGFX_CODECID_AVC420_BIT_DEPTH") == 10);
	return TRUE;
}
#endif

/* a graphics channel, reached the way a session reaches it: context->gdi->gfx */
static BOOL check_gfx_channel(rdpContext* context, IWTSPlugin* plugin, test_channel_manager* mgr)
{
	IWTSVirtualChannel channel = WINPR_C_ARRAY_INIT;
	channel.Write = test_channel_write;
	channel.Close = test_channel_close;

	TEST_CHECK(plugin->Initialize(plugin, &mgr->iface) == CHANNEL_RC_OK);
	TEST_CHECK(mgr->listenerCallback);

	IWTSVirtualChannelCallback* callback = nullptr;
	BOOL accept = TRUE;
	TEST_CHECK(mgr->listenerCallback->OnNewChannelConnection(
	               mgr->listenerCallback, &channel, nullptr, &accept, &callback) == CHANNEL_RC_OK);
	TEST_CHECK(callback);
	TEST_CHECK(callback->OnOpen(callback) == CHANNEL_RC_OK);

	rdpGdi gdi = WINPR_C_ARRAY_INIT;
	context->gdi = &gdi;

	/* no gfx yet, as on a session whose graphics channel closed */
	RdpgfxClientContext* gfx = (RdpgfxClientContext*)plugin->pInterface;
	InitializeCriticalSection(&gfx->mux); /* as gdi_graphics_pipeline_init does */
	gfx->ConfirmedCaps.version = RDPGFX_CAPVERSION_107;
	gfx->ConfirmedCaps.flags = RDPGFX_CAPS_FLAG_SMALL_CACHE;
	BOOL rc = (stat_value(context, "RDPGFX_CMDID_STARTFRAME") == 0) &&
	          (stat_value(context, "GFX_CAPS_VERSION") == 0) &&
	          (stat_value(context, "GFX_CAPS_FLAGS") == 0);

	if (rc)
	{
		gdi.gfx = gfx;
		rc = (stat_value(context, "GFX_CAPS_VERSION") == RDPGFX_CAPVERSION_107) &&
		     (stat_value(context, "GFX_CAPS_FLAGS") == RDPGFX_CAPS_FLAG_SMALL_CACHE) &&
		     check_surfaces(context, gfx) &&
#if defined(WITH_GFX_AV1) || defined(WITH_GFX_AV2)
		     check_decoder_chroma(context, gfx) &&
#endif
#if !defined(_WIN32) && defined(EXPORT_ALL_SYMBOLS)
		     check_web_surfaces(context, gfx) && check_web_astats(context) &&
#endif
		     (stat_value(context, "RDPGFX_CMDID_STARTFRAME") == 0) &&
		     (send_start_frame(callback) == CHANNEL_RC_OK) &&
		     (stat_value(context, "RDPGFX_CMDID_STARTFRAME") == 1) &&
		     (stat_value(context, "RDPGFX_CMDID_ENDFRAME") == 0) &&
		     check_frame_ids(context, callback);
		gdi.gfx = nullptr;
		rc = rc && (stat_value(context, "RDPGFX_CMDID_STARTFRAME") == 0) &&
		     (stat_value(context, "GFX_CAPS_VERSION") == 0);
	}

	context->gdi = nullptr;
	DeleteCriticalSection(&gfx->mux);
	(void)callback->OnClose(callback);
	TEST_CHECK(rc);
	return TRUE;
}

static BOOL check_gfx(rdpContext* context)
{
	test_entry_points ep = WINPR_C_ARRAY_INIT;
	test_channel_manager mgr = WINPR_C_ARRAY_INIT;
	TEST_CHECK(load_plugin(RDPGFX_CHANNEL_NAME, context, nullptr, &ep, &mgr));

	const BOOL rc = check_gfx_channel(context, ep.plugin, &mgr);

	/* frees the plugin */
	(void)ep.plugin->Terminated(ep.plugin);
	return rc;
}
#endif

#if defined(CHANNEL_RDPSND_CLIENT)
#define TEST_RATE 8000u

static void write_audio_format(wStream* s, UINT16 tag)
{
	Stream_Write_UINT16(s, tag);
	Stream_Write_UINT16(s, 1);         /* nChannels */
	Stream_Write_UINT32(s, TEST_RATE); /* nSamplesPerSec */
	Stream_Write_UINT32(s, TEST_RATE); /* nAvgBytesPerSec */
	Stream_Write_UINT16(s, 1);         /* nBlockAlign */
	Stream_Write_UINT16(s, 8);         /* wBitsPerSample */
	Stream_Write_UINT16(s, 0);         /* cbSize */
}

static UINT send_rdpsnd_pdu(IWTSVirtualChannelCallback* callback, wStream* s)
{
	Stream_SealLength(s);
	Stream_ResetPosition(s);
	const UINT rc = callback->OnDataReceived(callback, s);
	Stream_Free(s, TRUE);
	return rc;
}

static wStream* new_rdpsnd_pdu(BYTE msgType, UINT16 bodySize)
{
	wStream* s = Stream_New(nullptr, 4ull + bodySize);
	if (s)
	{
		Stream_Write_UINT8(s, msgType);
		Stream_Write_UINT8(s, 0); /* bPad */
		Stream_Write_UINT16(s, bodySize);
	}
	return s;
}

static UINT send_formats(IWTSVirtualChannelCallback* callback)
{
	const UINT16 formats = 2;
	const UINT16 body = 20 + formats * 18;
	wStream* s = new_rdpsnd_pdu(SNDC_FORMATS, body);
	if (!s)
		return CHANNEL_RC_NO_MEMORY;
	Stream_Zero(s, 14); /* dwFlags, dwVolume, dwPitch, wDGramPort */
	Stream_Write_UINT16(s, formats);
	Stream_Write_UINT8(s, 0);  /* cLastBlockConfirmed */
	Stream_Write_UINT16(s, 6); /* wVersion */
	Stream_Write_UINT8(s, 0);  /* bPad */
	write_audio_format(s, WAVE_FORMAT_PCM);
	write_audio_format(s, WAVE_FORMAT_ALAW);
	return send_rdpsnd_pdu(callback, s);
}

static UINT send_wave2(IWTSVirtualChannelCallback* callback, UINT16 formatNo, UINT16 size)
{
	wStream* s = new_rdpsnd_pdu(SNDC_WAVE2, 12 + size);
	if (!s)
		return CHANNEL_RC_NO_MEMORY;
	Stream_Write_UINT16(s, 0); /* wTimeStamp */
	Stream_Write_UINT16(s, formatNo);
	Stream_Zero(s, 8); /* cBlockNo, bPad, dwAudioTimeStamp */
	Stream_Zero(s, size);
	return send_rdpsnd_pdu(callback, s);
}

/* The old pair of PDUs: the wave's arrival is the first one, so the time between shows */
static BOOL send_wave_pair(IWTSVirtualChannelCallback* callback, UINT16 formatNo, UINT16 size,
                           DWORD delayMs)
{
	wStream* s = new_rdpsnd_pdu(SNDC_WAVE, 8 + size);
	TEST_CHECK(s);
	Stream_Write_UINT16(s, 0); /* wTimeStamp */
	Stream_Write_UINT16(s, formatNo);
	Stream_Zero(s, 8); /* cBlockNo, bPad, Data */
	TEST_CHECK(send_rdpsnd_pdu(callback, s) == CHANNEL_RC_OK);

	Sleep(delayMs);

	s = Stream_New(nullptr, size);
	TEST_CHECK(s);
	Stream_Zero(s, size);
	TEST_CHECK(send_rdpsnd_pdu(callback, s) == CHANNEL_RC_OK);
	return TRUE;
}

static BOOL check_audio_session(const rdpContext* context, IWTSVirtualChannelCallback* callback)
{
	const UINT16 longWave = 60000; /* 7.5 s at this rate */
	const UINT16 shortWave = 800;  /* 100 ms */

	TEST_CHECK(send_formats(callback) == CHANNEL_RC_OK);
	TEST_CHECK(stat_value(context, "AUDIO_WAVES") == 0);
	TEST_CHECK(stat_value(context, "AUDIO_DEVICE_OPENS") == 0);

	TEST_CHECK(send_wave2(callback, 0, longWave) == CHANNEL_RC_OK);
	TEST_CHECK(stat_value(context, "AUDIO_WAVES") == 1);
	TEST_CHECK(stat_value(context, "AUDIO_WAVE_BYTES") == longWave);
	TEST_CHECK(stat_value(context, "AUDIO_DEVICE_OPENS") == 1);
	TEST_CHECK(stat_value(context, "AUDIO_FORMAT_TAG") == WAVE_FORMAT_PCM);
	TEST_CHECK(stat_value(context, "AUDIO_WAVES_OVERRUN") == 0);

	/* seconds are queued now, so this one has no place: counted, and not played */
	TEST_CHECK(send_wave2(callback, 0, shortWave) == CHANNEL_RC_OK);
	TEST_CHECK(stat_value(context, "AUDIO_WAVES") == 2);
	TEST_CHECK(stat_value(context, "AUDIO_WAVE_BYTES") == 1ull * longWave + shortWave);
	TEST_CHECK(stat_value(context, "AUDIO_WAVES_OVERRUN") == 1);
	TEST_CHECK(stat_value(context, "AUDIO_DEVICE_OPENS") == 1);

	/* another format opens the device again */
	TEST_CHECK(send_wave2(callback, 1, shortWave) == CHANNEL_RC_OK);
	TEST_CHECK(stat_value(context, "AUDIO_DEVICE_OPENS") == 2);
	TEST_CHECK(stat_value(context, "AUDIO_FORMAT_TAG") == WAVE_FORMAT_ALAW);

	TEST_CHECK(send_wave_pair(callback, 1, shortWave, 50));
	TEST_CHECK(stat_value(context, "AUDIO_WAVES") == 4);
	TEST_CHECK(stat_value(context, "AUDIO_DEVICE_OPENS") == 2);
	TEST_CHECK(stat_value(context, "AUDIO_DELAY_MS") >= 40);
	return TRUE;
}

typedef BOOL (*audio_session_fn)(const rdpContext* context, IWTSVirtualChannelCallback* callback);

static BOOL check_audio_channel(const rdpContext* context, IWTSPlugin* plugin,
                                test_channel_manager* mgr, audio_session_fn session)
{
	IWTSVirtualChannel channel = WINPR_C_ARRAY_INIT;
	channel.Write = test_channel_write;
	channel.Close = test_channel_close;

	TEST_CHECK(plugin->Initialize(plugin, &mgr->iface) == CHANNEL_RC_OK);
	TEST_CHECK(mgr->listenerCallback);

	BOOL accept = TRUE;
	IWTSVirtualChannelCallback* callback = nullptr;
	TEST_CHECK(mgr->listenerCallback->OnNewChannelConnection(
	               mgr->listenerCallback, &channel, nullptr, &accept, &callback) == CHANNEL_RC_OK);
	TEST_CHECK(callback);
	TEST_CHECK(callback->OnOpen(callback) == CHANNEL_RC_OK);

	const BOOL rc = session(context, callback);

	/* frees the channel callback */
	(void)callback->OnClose(callback);
	return rc;
}

static BOOL run_audio(rdpContext* context, const char* backend, audio_session_fn session)
{
	char name[] = RDPSND_CHANNEL_NAME;
	char subsystem[32] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(subsystem, sizeof(subsystem), "sys:%s", backend);
	char* argv[] = { name, subsystem };
	const ADDIN_ARGV args = { ARRAYSIZE(argv), argv };

	test_entry_points ep = WINPR_C_ARRAY_INIT;
	test_channel_manager mgr = WINPR_C_ARRAY_INIT;
	TEST_CHECK(load_plugin(RDPSND_CHANNEL_NAME, context, &args, &ep, &mgr));

	const BOOL rc = check_audio_channel(context, ep.plugin, &mgr, session);

	/* frees the plugin */
	(void)ep.plugin->Terminated(ep.plugin);
	return rc;
}

#if !defined(WITH_DSP_FFMPEG)
#define TEST_UNDECODABLE

/* A backend that takes every format when they are announced and none when a wave comes, so the
 * wave goes to the decoder. The built-in one has no A-law, so it refuses it. The fake backend
 * takes every format at any time, and no other backend is sure to be there. */
#define STUB_BACKEND "stub"

static BOOL stubTakesFormats = TRUE;

static BOOL stub_format_supported(WINPR_ATTR_UNUSED rdpsndDevicePlugin* device,
                                  WINPR_ATTR_UNUSED const AUDIO_FORMAT* format)
{
	return stubTakesFormats;
}

static BOOL stub_open(WINPR_ATTR_UNUSED rdpsndDevicePlugin* device,
                      WINPR_ATTR_UNUSED const AUDIO_FORMAT* format,
                      WINPR_ATTR_UNUSED UINT32 latency)
{
	return TRUE;
}

static BOOL stub_set_volume(WINPR_ATTR_UNUSED rdpsndDevicePlugin* device,
                            WINPR_ATTR_UNUSED UINT32 value)
{
	return TRUE;
}

static UINT stub_play(WINPR_ATTR_UNUSED rdpsndDevicePlugin* device,
                      WINPR_ATTR_UNUSED const BYTE* data, WINPR_ATTR_UNUSED size_t size)
{
	return 0;
}

static void stub_free(rdpsndDevicePlugin* device)
{
	free(device);
}

static UINT VCAPITYPE stub_entry(PFREERDP_RDPSND_DEVICE_ENTRY_POINTS entryPoints)
{
	rdpsndDevicePlugin* device = calloc(1, sizeof(rdpsndDevicePlugin));
	if (!device)
		return CHANNEL_RC_NO_MEMORY;

	device->FormatSupported = stub_format_supported;
	device->Open = stub_open;
	device->SetVolume = stub_set_volume;
	device->Play = stub_play;
	device->Free = stub_free;
	entryPoints->pRegisterRdpsndDevice(entryPoints->rdpsnd, device);
	return CHANNEL_RC_OK;
}

static PVIRTUALCHANNELENTRY stub_provider(LPCSTR name, LPCSTR subsystem, LPCSTR type, DWORD flags)
{
	if (subsystem && (strcmp(subsystem, STUB_BACKEND) == 0))
	{
		PFREERDP_RDPSND_DEVICE_ENTRY entry = stub_entry;
		return WINPR_FUNC_PTR_CAST(entry, PVIRTUALCHANNELENTRY);
	}
	return freerdp_channels_load_static_addin_entry(name, subsystem, type, flags);
}

static BOOL check_undecodable_session(const rdpContext* context,
                                      IWTSVirtualChannelCallback* callback)
{
	const UINT16 size = 800;
	const uint64_t waves = stat_value(context, "AUDIO_WAVES");
	const uint64_t overrun = stat_value(context, "AUDIO_WAVES_OVERRUN");

	TEST_CHECK(send_formats(callback) == CHANNEL_RC_OK);
	TEST_CHECK(stat_value(context, "AUDIO_WAVES_UNDECODABLE") == 0);

	stubTakesFormats = FALSE;
	const UINT rc = send_wave2(callback, 1, size);
	stubTakesFormats = TRUE;

	/* dropped and confirmed like the others: the channel goes on */
	TEST_CHECK(rc == CHANNEL_RC_OK);
	TEST_CHECK(stat_value(context, "AUDIO_WAVES") == waves + 1);
	TEST_CHECK(stat_value(context, "AUDIO_WAVES_UNDECODABLE") == 1);
	TEST_CHECK(stat_value(context, "AUDIO_WAVES_OVERRUN") == overrun);
	return TRUE;
}

static BOOL check_undecodable(rdpContext* context)
{
	const FREERDP_LOAD_CHANNEL_ADDIN_ENTRY_FN provider = freerdp_get_current_addin_provider();
	TEST_CHECK(freerdp_register_addin_provider(stub_provider, 0) == CHANNEL_RC_OK);
	const BOOL rc = run_audio(context, STUB_BACKEND, check_undecodable_session);
	TEST_CHECK(freerdp_register_addin_provider(provider, 0) == CHANNEL_RC_OK);
	return rc;
}
#endif

static BOOL check_audio(rdpContext* context)
{
	TEST_CHECK(
	    freerdp_settings_set_bool(context->settings, FreeRDP_SynchronousDynamicChannels, TRUE));

	/* the fake backend: a test makes no sound */
	TEST_CHECK(run_audio(context, "fake", check_audio_session));

	/* a reader needs no channel: the figures stay with the context */
	TEST_CHECK(stat_value(context, "AUDIO_WAVES") == 4);

#if defined(TEST_UNDECODABLE)
	TEST_CHECK(check_undecodable(context));
#endif

	TEST_CHECK(
	    freerdp_settings_set_bool(context->settings, FreeRDP_SynchronousDynamicChannels, FALSE));
	return TRUE;
}
#endif

static rdpContext* new_context(void)
{
	RDP_CLIENT_ENTRY_POINTS entry = WINPR_C_ARRAY_INIT;
	entry.Version = RDP_CLIENT_INTERFACE_VERSION;
	entry.Size = sizeof(RDP_CLIENT_ENTRY_POINTS_V1);
	entry.ContextSize = sizeof(rdpClientContext);
	return freerdp_client_context_new(&entry);
}

WINPR_ATTR_NODISCARD
static BOOL is_answer(const rdpContext* context, UINT64 connectedMs, CLIENT_SCREENS_ANSWER want,
                      const char* what)
{
	const CLIENT_SCREENS_ANSWER got = client_common_screens_answer(context, connectedMs);
	if (got == want)
		return TRUE;
	(void)fprintf(stderr, "screens on the server, %s: answer %d, want %d\n", what, (int)got,
	              (int)want);
	return FALSE;
}

/* what a client says about "Screens on the server": one connection after the other */
WINPR_ATTR_NODISCARD
static BOOL check_screens_answer(rdpContext* context)
{
	static const struct
	{
		UINT32 result;
		CLIENT_SCREENS_ANSWER want;
	} results[] = { { ASTATS_DID_MADE, CLIENT_SCREENS_MADE },
		            { ASTATS_DID_KEPT, CLIENT_SCREENS_KEPT },
		            { ASTATS_DID_OTHER_DEVICE, CLIENT_SCREENS_OTHER_DEVICE },
		            { ASTATS_DID_REAL, CLIENT_SCREENS_REAL },
		            { ASTATS_DID_VIEW_ONLY, CLIENT_SCREENS_VIEW_ONLY },
		            { 77, CLIENT_SCREENS_UNKNOWN_ANSWER } };
	rdpMetrics* metrics = context->metrics;
	rdpSettings* settings = context->settings;
	const UINT32 lists = metrics->ServerScreensUpdates;
	metrics->ServerScreensUpdates = 0;

	/* no wish: nothing to say, however long and whatever the server lists */
	BOOL rc = is_answer(context, 60000, CLIENT_SCREENS_NOTHING, "no wish");
	metrics->ServerScreensUpdates = 1;
	rc = is_answer(context, 60000, CLIENT_SCREENS_NOTHING, "no wish, a list") && rc;
	metrics->ServerScreensUpdates = 0;

	/* a wish and no answer: wait, then it is a server that does not know the channel */
	if (!freerdp_settings_set_uint32(settings, FreeRDP_ScreensOnServer, ASTATS_SCREENS_MAKE))
		return FALSE;
	rc = is_answer(context, 0, CLIENT_SCREENS_WAITING, "just connected") && rc;
	rc = is_answer(context, 9999, CLIENT_SCREENS_WAITING, "9.999 s") && rc;
	rc = is_answer(context, 10000, CLIENT_SCREENS_UNKNOWN_SERVER, "10 s") && rc;
	/* a list without an answer before it: an older server of ours, known at once */
	metrics->ServerScreensUpdates = 1;
	rc = is_answer(context, 0, CLIENT_SCREENS_TOO_OLD, "a list, no answer") && rc;

	/* an answer wins over the list that follows it, and needs no wish (a refusal) */
	metrics->ServerScreensDidAnswers = 1;
	for (size_t x = 0; x < ARRAYSIZE(results); x++)
	{
		metrics->ServerScreensDidResult = results[x].result;
		rc = is_answer(context, 0, results[x].want, "answered") && rc;
	}
	if (!freerdp_settings_set_uint32(settings, FreeRDP_ScreensOnServer, ASTATS_SCREENS_UNSET))
		return FALSE;
	metrics->ServerScreensDidResult = ASTATS_DID_OTHER_DEVICE;
	rc = is_answer(context, 0, CLIENT_SCREENS_OTHER_DEVICE, "refused without a wish") && rc;

	metrics->ServerScreensDidAnswers = 0;
	metrics->ServerScreensDidResult = 0;
	metrics->ServerScreensUpdates = lists;
	return rc;
}

int TestClientStats(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	if (!check_names() || !check_string_names() || !check_name_helpers())
		return -1;
	if (!check_all_zero(nullptr))
		return -1;

	rdpContext* context = new_context();
	if (!context)
		return -1;

	BOOL rc = check_screens_answer(context) && check_autodetect(context) && check_server(context) &&
	          check_server_gfx(context);
#if defined(CHANNEL_RDPGFX_CLIENT)
	rc = rc && check_gfx(context);
#endif
#if defined(CHANNEL_RDPSND_CLIENT)
	rc = rc && check_audio(context);
#endif
#if defined(TEST_NETWORK)
	rc = rc && check_network(context);
#endif

	freerdp_client_context_free(context);
	return rc ? 0 : -1;
}
