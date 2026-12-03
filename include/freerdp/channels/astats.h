/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Advanced Statistics Virtual Channel Extension: the server's numbers for the client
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

#ifndef FREERDP_CHANNEL_ASTATS_H
#define FREERDP_CHANNEL_ASTATS_H

#include <winpr/wtypes.h>

#include <freerdp/api.h>
#include <freerdp/dvc.h>
#include <freerdp/types.h>

/** @defgroup channel_astats FreeRDP::Advanced::Stats
 *
 * The server tells the client what its GFX frames did, period by period (5 s), so a client
 * shows the server's side next to its own: the frames captured, sent and held, the encode
 * time, the acknowledgement delay. One way, server to client; a client opens it with /astats.
 *
 * Every PDU, little endian: UINT16 pduType, UINT16 version (ASTATS_VERSION).
 *  - ASTATS_PDU_HELLO, once when the channel opens: UINT64 connectionId, a random number the
 *    server also writes in its statistics socket (/stats-ipc), to join the two.
 *  - ASTATS_PDU_REPORT, at the end of each period: UINT16 count, then count times
 *    (UINT16 id, UINT64 value) with the ASTATS_ID_* ids; a value the server does not know is
 *    left out.
 *  - ASTATS_PDU_ENCODER, when the encoder of the connection's frames is first known and when it
 *    changes (a fallback): UINT16 chroma (420, 444), UINT8 bitDepth, UINT8 hardware
 *    (0 unknown, 1 software, 2 hardware), UINT8 length + the codec's name ("H.264", "HEVC",
 *    "AV1", "AV2"), UINT8 length + the backend's name ("Kvazaar", "libaom", ...), both UTF-8
 *    without a terminator. Since 2026-12 (FreeRDP 3.34.0).
 *  - ASTATS_PDU_ABILITIES, after the HELLO and again when it changes: what the server can
 *    encode now, one entry per codec x chroma x bit depth an encoder opened for. UINT8 count
 *    (at most ASTATS_MAX_ABILITIES), then count entries, each UINT8 length (the bytes after
 *    it), UINT16 chroma, UINT8 bitDepth, UINT8 hardware, UINT8 flags (ASTATS_ABILITY_*), and
 *    the codec's and the backend's names as in ASTATS_PDU_ENCODER. A newer server appends
 *    fields to an entry; a reader skips what it does not know by the length. Since 2026-12.
 * A reader skips PDU types and ids it does not know, so new ones are added without a new
 * version.
 * @{ */

#define ASTATS_CHANNEL_NAME "astats"
#define ASTATS_DVC_CHANNEL_NAME "FreeRDP::Advanced::Stats"

#define ASTATS_VERSION 1u

#define ASTATS_PDU_HELLO 1u
#define ASTATS_PDU_REPORT 2u
#define ASTATS_PDU_ENCODER 3u
#define ASTATS_PDU_ABILITIES 4u

/* the value ids of a report: never renumbered, new ones appended */
typedef enum
{
	ASTATS_ID_PERIOD_MS = 1,
	ASTATS_ID_CAPTURED = 2,
	ASTATS_ID_SENT = 3,
	ASTATS_ID_HELD = 4,
	ASTATS_ID_MERGED = 5,
	ASTATS_ID_ACKS = 6,
	ASTATS_ID_ACK_DELAY_AVG_MS = 7,
	ASTATS_ID_ACK_DELAY_MAX_MS = 8,
	ASTATS_ID_ACK_DELAY_MIN_MS = 9,
	ASTATS_ID_ENCODE_AVG_US = 10,
	ASTATS_ID_ENCODE_MAX_US = 11,
	ASTATS_ID_IN_FLIGHT_MAX = 12,
	ASTATS_ID_IN_FLIGHT_LIMIT = 13,
	ASTATS_ID_FRAME_ID_FIRST = 14,
	ASTATS_ID_FRAME_ID_LAST = 15,
	ASTATS_ID_FRAME_ID_ACKED_LAST = 16,
	ASTATS_ID_CAPTURE_AVG_US = 17,
	ASTATS_ID_CAPTURE_MAX_US = 18,
	ASTATS_ID_ROUND_AVG_US = 19,
	ASTATS_ID_ROUND_MAX_US = 20,
	ASTATS_ID_PERIOD_NUMBER = 21,  /* the server's count of this connection's periods */
	ASTATS_ID_PROCESS_CPU_MS = 22, /* the server process's CPU time in the period, all threads */
	ASTATS_ID_HOST_LOAD_X100 = 23, /* the host's 1-minute load average x 100 (Linux only) */
	ASTATS_ID_LAST = ASTATS_ID_HOST_LOAD_X100
} ASTATS_ID;

/* the most values one report carries */
#define ASTATS_MAX_VALUES 64u

typedef struct
{
	UINT16 id;
	UINT64 value;
} ASTATS_VALUE;

/* the longest name an ASTATS_PDU_ENCODER carries; a longer one is cut */
#define ASTATS_NAME_MAX 63u

/** what ASTATS_PDU_ENCODER says: the encoder of the connection's frames */
typedef struct
{
	UINT16 chroma;  /**< 420 or 444, 0 unknown */
	BYTE bitDepth;  /**< 8 or 10, 0 unknown */
	BYTE hardware;  /**< 0 unknown, 1 software, 2 hardware (FREERDP_DECODE_HARDWARE) */
	char codec[ASTATS_NAME_MAX + 1];   /**< "HEVC", NUL-terminated */
	char backend[ASTATS_NAME_MAX + 1]; /**< "Kvazaar", NUL-terminated */
} ASTATS_ENCODER;

/* the most entries an ASTATS_PDU_ABILITIES carries */
#define ASTATS_MAX_ABILITIES 32u

/* ASTATS_ABILITY::flags: the server's settings offer it to clients (else it can, but is off) */
#define ASTATS_ABILITY_ON 0x01u

/** one entry of ASTATS_PDU_ABILITIES: the server can encode codec at chroma and bitDepth, with
 *  backend; the fields as in ASTATS_ENCODER */
typedef struct
{
	ASTATS_ENCODER encoder;
	BYTE flags; /**< ASTATS_ABILITY_* */
} ASTATS_ABILITY;

/** @} */

#endif /* FREERDP_CHANNEL_ASTATS_H */
