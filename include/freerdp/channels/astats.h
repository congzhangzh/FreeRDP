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
 * time, the acknowledgement delay. Since 2026-12 it also carries what the server is, not only
 * statistics: what it can encode (ASTATS_PDU_ABILITIES) and its screens (ASTATS_PDU_SCREENS),
 * and is meant to carry the client's choice of screens back (the client's first PDU to the
 * server). A client opens it with /astats.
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
 *    Since 2026-12-06 (FreeRDP 3.36.0) an entry is one round of a form (docs/codec-system.md:
 *    every form, the hardware round then the software round, the same answer as the server's
 *    /codec-list): hardware is the round (2 hardware, 1 software), the backend is the one a
 *    session would use in that round, "" when none takes the form, and one field is appended:
 *    UINT8 length + a detail (UTF-8): with a backend, what it runs on (a GPU, may be empty),
 *    without one, why none takes the form. An entry stays at most 255 bytes: the detail is cut
 *    to fit. An older server sends one entry per form an encoder opened for, no detail.
 *  - ASTATS_PDU_SCREENS, after the HELLO and again when they change: the server's screens,
 *    all of them, shared with this session or not. UINT32 list (this connection's number of
 *    the list, from 1, one more at each new list: a choice of screens names the list it was
 *    made from), UINT8 count (at most ASTATS_MAX_SCREENS),
 *    then count entries, each UINT8 length (the bytes after it), UINT8 id (the server's index,
 *    0 first), INT32 left, INT32 top, UINT32 width, UINT32 height (pixels, on the server's
 *    desktop), UINT8 flags (ASTATS_SCREEN_*), UINT8 length + a name (UTF-8, may be empty). A
 *    newer server appends fields to an entry. Since 2026-12.
 *    Units: the pixels of the picture the server sends, which its subsystem builds from the
 *    same list (GNOME in its logical layout lists a screen at scale 2 at half its mode, and
 *    sends it so), on the server's own desktop, so left and top may be negative. The
 *    session's picture is the bounding box of the entries flagged ASTATS_SCREEN_SHARED: its
 *    top left is their smallest left and top. A server that ever pads or scales the picture says so
 * in a new field, never by leaving this rule silently untrue. Entries come by id; an id is the
 *    server's index of the screen in this list: a new list (a screen plugged or unplugged) may
 *    number them again, so a reader matches by id within the newest list only.
 *  - ASTATS_PDU_PICK, client to server, the screens the client
 *    wants in its picture. UINT32 list (the SCREENS list the ids are from), UINT8 count (1 to
 *    ASTATS_MAX_SCREENS), count UINT8 ids. The picture becomes their bounding box, for the
 *    whole server (every client sees one picture), without a reconnect. With two or more
 *    screens shared each one is its own GFX surface, of its size: the surfaces sit at their
 *    screen's place (MapSurfaceToOutput origin = the screen's left/top minus the picture's,
 *    the smallest left/top of the shared screens), and Reset Graphics lists the shared screens
 *    as its monitors in SCREENS order. A screen inside the bounding box but not picked is
 *    covered by no surface, so GFX sends nothing of it (a client without GFX gets the whole
 *    box; the admin's /monitors still bounds what any client sees). An older server ignores
 *    the type and never answers.
 *  - ASTATS_PDU_PICKED, server to client, the answer to a PICK: UINT32 list (the PICK's),
 *    UINT8 result (ASTATS_PICK_*). On ASTATS_PICK_DONE the picture's new size comes as a Reset
 *    Graphics and a new SCREENS list follows with the shared screens flagged; on
 *    ASTATS_PICK_STALE the current SCREENS list follows. Since 2026-12.
 *  - ASTATS_PDU_NOTICE, server to client: something the user should know that the session
 *    itself does not show, once per cause and connection: UINT8 area (ASTATS_NOTICE_*), UINT8
 *    length, that many bytes of UTF-8 text, a whole sentence for the user ("USB: alice may not
 *    attach devices on this server (group freerdp-usb)"). A client shows it once and logs it;
 *    an older one skips it. Since 2026-12.
 *  - ASTATS_PDU_WEBTRANSPORT, server to client, after login: where a browser reaches this
 *    server over WebTransport (QUIC with /quic-web), so a web client saves it and connects so
 *    next time without a gateway: UINT16 port (UDP), UINT8 count (at most
 *    ASTATS_MAX_WT_HASHES), count SHA-256 hashes of 32 bytes (the certificates a page pins,
 *    oldest first), then a name: UINT8 length, that many bytes of the host name browsers use
 *    (length 0: the name the client already reached the server by). Since 2026-12.
 *  - ASTATS_PDU_SCREENS_DID, server to client: what the server did with the screens this client
 *    asked for when it connected ("Screens on the server"). The wish itself is not a PDU: the
 *    server sets its screens before any dynamic channel opens, so a client names it in its
 *    connect request, as the name of one more static channel that carries nothing
 *    (ASTATS_SCREENS_CHANNEL_*; without one the server's own rules apply, and a server that
 *    does not know the name ignores it). UINT8 wish (ASTATS_SCREENS_*), UINT8 result
 *    (ASTATS_DID_*), UINT8 screens before, UINT8 screens now. It comes before the first SCREENS
 *    list: a client that named a wish and gets a list without it knows the server is too old.
 *    A client without a wish gets it only when another device's screens were kept
 *    (ASTATS_DID_OTHER_DEVICE); so may any client later, once, when its own screens changed and
 *    the server did not follow. Since 2026-12.
 *  - ASTATS_PDU_CODEC_WISH, client to server: the codec, colour and depth the client wants from
 *    now on, in this connection. UINT32 number (from 1, one more at each wish), UINT8 codec
 *    (ASTATS_CODEC_*), UINT16 chroma (420, 444, 0 open), UINT8 bitDepth (8, 10, 0 open), UINT8
 *    count (1 to ASTATS_MAX_CAPSETS), then count entries, each UINT8 length (the bytes after
 *    it), UINT32 version, UINT32 flags: the RDPGFX capability sets the client would advertise
 *    if it connected with that choice. One wish at a time: the next one after the answer. A
 *    client sends it only to a server that said it takes them (ASTATS_CODEC_READY). Since
 *    2026-12 (FreeRDP 3.36.0).
 *  - ASTATS_PDU_CODEC_ANSWER, server to client: UINT32 number (the wish's; 0 with
 *    ASTATS_CODEC_READY, once after the HELLO), UINT8 result (ASTATS_CODEC_*_RESULT), UINT8
 *    confirms, UINT8 length + that many bytes of UTF-8 text, why not (may be empty). The change
 *    itself comes on the graphics channel, after the last picture in the old form: a
 *    capability confirm, the surfaces deleted and created again without a Reset Graphics, then
 *    a whole picture. confirms says how many of them this wish has had there: 1 when done, 0
 *    when refused before anything was sent, 2 when the first picture failed and the old form
 *    was confirmed again. The two channels have no common order, so the client counts them.
 *    Since 2026-12 (FreeRDP 3.36.0).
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
#define ASTATS_PDU_SCREENS 5u
#define ASTATS_PDU_PICK 6u
#define ASTATS_PDU_PICKED 7u
#define ASTATS_PDU_NOTICE 8u

/* ASTATS_PDU_NOTICE's area: never renumbered, new ones appended */
typedef enum
{
	ASTATS_NOTICE_OTHER = 0,
	ASTATS_NOTICE_USB = 1,   /**< a client's USB device was not plugged in */
	ASTATS_NOTICE_SERVER = 2 /**< the server itself, e.g. an earlier one ended by a crash */
} ASTATS_NOTICE_AREA;

/* the longest text an ASTATS_PDU_NOTICE carries; a longer one is cut */
#define ASTATS_NOTICE_MAX 255u
#define ASTATS_PDU_WEBTRANSPORT 9u
#define ASTATS_PDU_SCREENS_DID 10u
#define ASTATS_PDU_CODEC_WISH 11u
#define ASTATS_PDU_CODEC_ANSWER 12u

/* ASTATS_PDU_CODEC_WISH's codec: never renumbered, new ones appended */
typedef enum
{
	ASTATS_CODEC_AUTO = 0, /**< what the connection itself would choose */
	ASTATS_CODEC_H264 = 1,
	ASTATS_CODEC_HEVC = 2,
	ASTATS_CODEC_AV1 = 3,
	ASTATS_CODEC_AV2 = 4
} ASTATS_CODEC;

/* ASTATS_PDU_CODEC_ANSWER's result: never renumbered, new ones appended */
typedef enum
{
	ASTATS_CODEC_READY = 0, /**< no answer: this server takes wishes */
	ASTATS_CODEC_DONE = 1,  /**< the pictures are in the new form */
	ASTATS_CODEC_CANT = 2,  /**< this server does not send that form; nothing changed */
	ASTATS_CODEC_FAILED = 3 /**< the encoder failed; the old form is used */
} ASTATS_CODEC_RESULT;

/* "Screens on the server", what a client wishes (FreeRDP_ScreensOnServer): never renumbered */
typedef enum
{
	ASTATS_SCREENS_UNSET = 0, /**< the server's own rules */
	ASTATS_SCREENS_AUTO = 1,  /**< a session is there: its screens stay; none: the client's */
	ASTATS_SCREENS_MAKE = 2,  /**< the client's screens, the session's others go */
	ASTATS_SCREENS_KEEP = 3   /**< the session's screens, nothing made or removed */
} ASTATS_SCREENS_WISH;

/* the static channel (at most 7 characters) that says it in the connect request */
#define ASTATS_SCREENS_CHANNEL_AUTO "SCRAUTO"
#define ASTATS_SCREENS_CHANNEL_MAKE "SCRMAKE"
#define ASTATS_SCREENS_CHANNEL_KEEP "SCRKEEP"

/* ASTATS_PDU_SCREENS_DID's result: never renumbered, new ones appended */
typedef enum
{
	ASTATS_DID_MADE = 0,         /**< the session has the client's screens */
	ASTATS_DID_KEPT = 1,         /**< the session's screens stayed, as wished or unchanged */
	ASTATS_DID_OTHER_DEVICE = 2, /**< not changed: they are another connected device's */
	ASTATS_DID_REAL = 3,         /**< not changed: the server shows its real screens */
	ASTATS_DID_VIEW_ONLY = 4     /**< not changed: this client may only look */
} ASTATS_DID_RESULT;

/* ASTATS_PDU_PICKED's result: never renumbered, new ones appended */
typedef enum
{
	ASTATS_PICK_DONE = 0,        /**< the picture is the picked screens now */
	ASTATS_PICK_STALE = 1,       /**< the list changed since; the new one follows */
	ASTATS_PICK_UNKNOWN_ID = 2,  /**< an id that list does not have */
	ASTATS_PICK_OVER_LIMIT = 3,  /**< a screen the server's /monitors leaves out */
	ASTATS_PICK_NOT_LIVE = 4,    /**< this server cannot change its screens while connected */
	ASTATS_PICK_OTHER_CLIENT = 5 /**< another client is connected: the picture is shared */
} ASTATS_PICK_RESULT;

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

/* the longest detail an ASTATS_ABILITY carries; a longer one is cut */
#define ASTATS_DETAIL_MAX 127u
/** one entry of ASTATS_PDU_ABILITIES: the server can encode codec at chroma and bitDepth, with
 *  backend (one round of a form: encoder.hardware is the round, backend "" when none takes it);
 *  the fields as in ASTATS_ENCODER */
typedef struct
{
	ASTATS_ENCODER encoder;
	BYTE flags;                         /**< ASTATS_ABILITY_* */
	char detail[ASTATS_DETAIL_MAX + 1]; /**< the GPU, or why the round has no backend; "" */
} ASTATS_ABILITY;

/* the most entries an ASTATS_PDU_SCREENS carries */
#define ASTATS_MAX_SCREENS 16u

/* ASTATS_SCREEN::flags */
#define ASTATS_SCREEN_PRIMARY 0x01u /**< the server's primary screen */
#define ASTATS_SCREEN_SHARED 0x02u  /**< in this session's picture */

/** one entry of ASTATS_PDU_SCREENS */
typedef struct
{
	BYTE id;    /**< the server's index of the screen, 0 first */
	INT32 left; /**< its place on the server's desktop */
	INT32 top;
	UINT32 width; /**< its size in pixels */
	UINT32 height;
	BYTE flags;                     /**< ASTATS_SCREEN_* */
	char name[ASTATS_NAME_MAX + 1]; /**< "DP-1", NUL-terminated, "" when unknown */
} ASTATS_SCREEN;

/** ASTATS_PDU_PICK: the screens a client wants, ids of SCREENS list number list */
typedef struct
{
	UINT32 list;
	BYTE count; /**< 1 to ASTATS_MAX_SCREENS */
	BYTE ids[ASTATS_MAX_SCREENS];
} ASTATS_PICK;

/** ASTATS_PDU_SCREENS_DID: what the server did with the screens */
typedef struct
{
	BYTE wish;   /**< ASTATS_SCREENS_* */
	BYTE result; /**< ASTATS_DID_* */
	BYTE before; /**< screens the session had */
	BYTE now;    /**< and has */
} ASTATS_SCREENS_DID;

/* the most capability sets an ASTATS_PDU_CODEC_WISH carries */
#define ASTATS_MAX_CAPSETS 32u

/** one capability set of an ASTATS_PDU_CODEC_WISH, as in an RDPGFX_CAPSET */
typedef struct
{
	UINT32 version;
	UINT32 flags;
} ASTATS_CAPSET;

/** ASTATS_PDU_CODEC_WISH: the form a client wants its pictures in */
typedef struct
{
	UINT32 number;
	BYTE codec;    /**< ASTATS_CODEC_* */
	UINT16 chroma; /**< 420, 444, 0 open */
	BYTE bitDepth; /**< 8, 10, 0 open */
	BYTE count;    /**< 1 to ASTATS_MAX_CAPSETS */
	ASTATS_CAPSET sets[ASTATS_MAX_CAPSETS];
} ASTATS_CODEC_WISH;

/* the longest text an ASTATS_PDU_CODEC_ANSWER carries; a longer one is cut */
#define ASTATS_CODEC_TEXT_MAX 255u

/* the most hashes an ASTATS_PDU_WEBTRANSPORT carries (a year of 13-day certificates) */
#define ASTATS_MAX_WT_HASHES 40u

/** ASTATS_PDU_WEBTRANSPORT: where a browser reaches this server over WebTransport */
typedef struct
{
	UINT16 port;                           /**< UDP */
	BYTE count;                            /**< hashes, 1 to ASTATS_MAX_WT_HASHES */
	BYTE hashes[ASTATS_MAX_WT_HASHES][32]; /**< SHA-256, oldest certificate first */
	char host[ASTATS_NAME_MAX + 1];        /**< "" : the name the client reached the server by */
} ASTATS_WEBTRANSPORT;

/** @} */

#endif /* FREERDP_CHANNEL_ASTATS_H */
