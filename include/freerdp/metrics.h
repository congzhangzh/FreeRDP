/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Protocol Metrics
 *
 * Copyright 2014 Marc-Andre Moreau <marcandre.moreau@gmail.com>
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

#ifndef FREERDP_METRICS_H
#define FREERDP_METRICS_H

#include <winpr/wtypes.h>

#include <freerdp/api.h>
#include <freerdp/types.h>

#ifdef __cplusplus
extern "C"
{
#endif

/** the values of rdpMetrics::ServerStats, by ASTATS_ID_* (freerdp/channels/astats.h) */
#define FREERDP_METRICS_SERVER_STATS 32

	struct rdp_metrics
	{
		rdpContext* context;

		UINT64 TotalCompressedBytes;
		UINT64 TotalUncompressedBytes;
		double TotalCompressionRatio;

		/* What the rdpsnd client channel saw over the life of the context. Here, as a channel
		 * comes and goes with a connection and a reader must not depend on it. */
		UINT64 AudioWaves;            /**< waves received @since version 3.34.0 */
		UINT64 AudioWaveBytes;        /**< their encoded bytes @since version 3.34.0 */
		UINT64 AudioWavesOverrun;     /**< not played, too much queued @since version 3.34.0 */
		UINT64 AudioWavesUndecodable; /**< not played, no decode @since version 3.34.0 */
		UINT64 AudioDeviceOpens;      /**< a format change opens it @since version 3.34.0 */
		UINT64 AudioFormatTag;        /**< WAVE_FORMAT_* of the last open @since version 3.34.0 */
		UINT64 AudioDelayMs; /**< last delay told to the server, arrival to the end of the play
		                        call plus what the backend reports @since version 3.34.0 */

		/* What the server told over FreeRDP::Advanced::Stats (/astats), the newest period, by
		 * ASTATS_ID_* (0 where the server left a value out); ServerStatsReports counts the
		 * reports, 0 while the server sent none. */
		UINT64 ServerStats[FREERDP_METRICS_SERVER_STATS]; /**< @since version 3.34.0 */
		UINT64 ServerStatsReports;                        /**< @since version 3.34.0 */
		/** the server's id of this connection, 16 lowercase hex digits, "" while unknown
		 *  @since version 3.34.0 */
		char ServerConnectionId[17];
		/** the encoder of the server's frames (ASTATS_PDU_ENCODER), "" and 0 while unknown:
		 *  the codec's name ("HEVC"), the backend's ("Kvazaar"), 420 or 444, 8 or 10 bits,
		 *  FREERDP_DECODE_HARDWARE @since version 3.34.0 */
		char ServerEncoderCodec[64];
		char ServerEncoderBackend[64];
		UINT32 ServerEncoderChroma;
		UINT32 ServerEncoderBitDepth;
		UINT32 ServerEncoderHardware;
		/** what the server can encode (ASTATS_PDU_ABILITIES), one entry per codec x chroma x
		 *  bit depth, joined by "; ": "HEVC 4:4:4 10-bit: Kvazaar (software); AV1 4:2:0 8-bit:
		 *  libaom (software, off)" (", off": the server's settings do not offer it); names
		 *  have no ';', '(' or ')'. ServerAbilitiesUpdates counts the lists received, written
		 *  last: 0 while the server told none (an older server, or none yet), and an empty
		 *  string with Updates above 0 is a server that can encode no video codec. Holds any
		 *  list a server may send: ASTATS_MAX_ABILITIES entries of 160 characters at most
		 *  (names of ASTATS_NAME_MAX), at most 5121 with the NUL. @since version 3.34.0 */
		char ServerAbilities[8192];
		UINT32 ServerAbilitiesCount;
		UINT32 ServerAbilitiesUpdates;
		/** the server's screens (ASTATS_PDU_SCREENS), all of them, joined by "; ", numbered
		 *  from 1 as /server-screens counts them: "1: 2560x1440 at 0,0 (primary, shared); 2:
		 *  1920x1080 at 2560,0". ServerScreensUpdates counts the lists received, written last:
		 *  0 while the server told none. Holds any list a server may send: ASTATS_MAX_SCREENS
		 *  entries of 72 characters at most, at most 1153 with the NUL. @since version 3.34.0 */
		char ServerScreens[2048];
		UINT32 ServerScreensCount;
		UINT32 ServerScreensUpdates;
		/** the SCREENS list's number (from 1): an ASTATS_PDU_PICK names it. @since 3.34.0 */
		UINT32 ServerScreensList;
		/** the server's answer to the last pick: the pick's list number and its result
		 *  (ASTATS_PICK_*); ServerPickAnswers counts the answers, written last. @since 3.34.0 */
		UINT32 ServerPickList;
		UINT32 ServerPickResult;
		UINT32 ServerPickAnswers;
		/** how this connection reaches the server, "" before it connected: "QUIC (UDP
		 *  192.0.2.5:3387, BBRv3)", "TCP", "TCP (QUIC got no answer at 192.0.2.5:3387 in 5.0 s)",
		 *  "TCP through a proxy", "RD Gateway". With a transport mode (/transport,
		 *  FreeRDP_TransportMode) the mode comes last, in its own brackets: "QUIC (UDP
		 *  192.0.2.5:3389, BBRv3) (forced)", "TCP + RDP-UDP (UDP 192.0.2.5:3389) (forced)",
		 *  "TCP (auto: QUIC got no answer at 192.0.2.5:3389 in 5.0 s, remembered)", and then
		 *  "TCP (auto: QUIC skipped, no answer last time at 192.0.2.5:3389)". Written while
		 *  connecting, before the channels run. @since version 3.34.0 */
		char Transport[128];
		/** the server's last notice for the user (ASTATS_PDU_NOTICE): its area
		 *  (ASTATS_NOTICE_*) and text; ServerNotices counts them, written last.
		 *  @since version 3.34.0 */
		UINT32 ServerNoticeArea;
		char ServerNotice[256];
		UINT32 ServerNotices;
		/** where a browser reaches this server over WebTransport (ASTATS_PDU_WEBTRANSPORT), for
		 *  a web client to save: "port=3389 host=- sha256=<hex>,<hex>" (host "-": the name it
		 *  reached the server by). ServerWebTransportUpdates counts the PDUs received, written
		 *  last: 0 while the server told none. @since version 3.35.0 */
		char ServerWebTransport[3072];
		UINT32 ServerWebTransportUpdates;
		/** why the connection ended when the transport mode the user named (/transport,
		 *  FreeRDP_TransportMode) could not be kept, never changed quietly: "QUIC only: no
		 *  answer from 192.0.2.5:3389 over UDP in 5.0 s (is UDP 3389 open/forwarded?)". ""
		 *  otherwise, and again at the next connect. @since version 3.35.0 */
		char TransportRefusal[256];
		/** what the server did with its screens (ASTATS_PDU_SCREENS_DID): this client's wish
		 *  (ASTATS_SCREENS_*), the result (ASTATS_DID_*), the number of screens before and now;
		 *  ServerScreensDidAnswers counts the answers, written last.
		 *  client_common_screens_answer() reads them. @since version 3.35.0 */
		UINT32 ServerScreensDidWish;
		UINT32 ServerScreensDidResult;
		UINT32 ServerScreensDidBefore;
		UINT32 ServerScreensDidNow;
		UINT32 ServerScreensDidAnswers;
		/** ASTATS_PDU_CODEC_ANSWER: whether this server changes the codec in the running session
		 *  (ServerCodecReady), and its last answer to a wish: the wish's number, the result
		 *  (ASTATS_CODEC_*), how many capability confirms it sent for it, why not.
		 *  ServerCodecAnswers counts the answers, written last. @since version 3.36.0 */
		BOOL ServerCodecReady;
		UINT32 ServerCodecNumber;
		UINT32 ServerCodecResult;
		UINT32 ServerCodecConfirms;
		char ServerCodecText[256];
		UINT32 ServerCodecAnswers;
	};
	typedef struct rdp_metrics rdpMetrics;

	WINPR_ATTR_NODISCARD
	FREERDP_API double metrics_write_bytes(rdpMetrics* metrics, UINT32 UncompressedBytes,
	                                       UINT32 CompressedBytes);

	FREERDP_API void metrics_free(rdpMetrics* metrics);

	WINPR_ATTR_MALLOC(metrics_free, 1)
	WINPR_ATTR_NODISCARD
	FREERDP_API rdpMetrics* metrics_new(rdpContext* context);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_METRICS_H */
