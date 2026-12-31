/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * RDP over QUIC on UDP (our own transport, not part of MS-RDP*)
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

#include <errno.h>
#include <string.h>
#include <time.h>

#include <winpr/assert.h>
#include <winpr/cast.h>
#include <winpr/crt.h>
#include <winpr/environment.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>
#include <winpr/thread.h>
#include <winpr/winsock.h>

#if !defined(_WIN32)
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif
#if defined(__APPLE__)
#include <mach/mach_time.h>
#endif

#include <ngtcp2/ngtcp2.h>
#include <ngtcp2/ngtcp2_crypto.h>
#include <ngtcp2/ngtcp2_crypto_ossl.h>

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include <freerdp/log.h>

#include "../crypto/certificate.h"
#include "../crypto/privatekey.h"
#include "transport.h"
#include "udpother.h"
#include "quic.h"
#include "quic_cid.h"
#include "quicticket.h"
#include "h3wt.h"
#include "wtcerts.h"

#define TAG FREERDP_TAG("core.quic")

#if !defined(MSG_NOSIGNAL)
#define MSG_NOSIGNAL 0
#endif
#if !defined(MSG_DONTWAIT)
#define MSG_DONTWAIT 0
#endif

#define QUIC_MAX_CONNS 64         /* per listener */
#define QUIC_CHUNK (64u * 1024u)  /* send buffer unit: never moved while ngtcp2 points into it */
#define QUIC_TX_LIMIT (16u << 20) /* unacknowledged bytes before Write() says EAGAIN */
#define QUIC_STREAM_WINDOW (4u << 20)
#define QUIC_CONN_WINDOW (16u << 20)
#define QUIC_PKT 1500
#define QUIC_IDLE_TIMEOUT (30ULL * NGTCP2_SECONDS)
/* client: RDP wrote its first request on stream 0 and not one byte came back in this long: the
 * handshake passed but the way after it is broken (a path that drops the short-header packets,
 * a relay with nobody behind it). The server answers RDP's first request at once (milliseconds);
 * waiting for the idle timeout costs 30-60 s with no word to the user (the server's resends
 * restart our idle timer). Closed then, transport_connect() goes on over TCP. */
#define QUIC_ANSWER_TIMEOUT (5ULL * NGTCP2_SECONDS)
/* the I/O thread waits 1 s at most: more between two of its marks (quic_client_mark) and the
 * process stood still */
#define QUIC_STOOD_STILL (3ULL * NGTCP2_SECONDS)
#define QUIC_KEEP_ALIVE (10ULL * NGTCP2_SECONDS)  /* RDP sessions sit idle; keep NAT bindings */
#define QUIC_RETRY_VALID (10ULL * NGTCP2_SECONDS) /* a client comes back with the token by then */
#define QUIC_CLOSE_LINGER_MS 2000 /* after Close(): wait this long for the last bytes' ACKs */
/* but not when what was sent before has had no answer for this long: no ACK will come */
#define QUIC_UNANSWERED (3ULL * NGTCP2_SECONDS)
#define QUIC_TICKETS 2 /* for each login: one for the next connection, one in reserve */
#define QUIC_WT_SIDE 4 /* WebTransport: our small streams (control, QPACK x2, the answer) */
#define H3_STREAM_CREATION_ERROR 0x0103

static const uint8_t quic_alpn[] = "\x0a" QUIC_ALPN_NAME;

typedef struct quic_chunk
{
	struct quic_chunk* next;
	size_t len;
	BYTE data[QUIC_CHUNK];
} quicChunk;

typedef struct quic_engine quicEngine;

typedef struct
{
	BYTE code;        /* QUIC_CC_* */
	const char* from; /* the level that decided it, for the log */
	BOOL named;       /* level 1: the client's /quic-cc, which the server must honour */
} quicCc;

struct rdp_quic_conn
{
	volatile LONG refs;
	quicEngine* engine; /* nullptr once the engine let go of it */

	/* the I/O thread only */
	ngtcp2_conn* conn;
	ngtcp2_crypto_ossl_ctx* octx;
	ngtcp2_crypto_conn_ref ref;
	SSL* ssl;
	ngtcp2_cid odcid; /* server: the DCID of the client's first Initial */
	quicCids scids;   /* server: the IDs we issued, until they are retired */
	quicCc cc;        /* what this end sends with */
	BOOL blocked;
	BOOL resetReceived; /* client: the server does not know the connection */
	BOOL closeSent;
	UINT64 closeDeadline;
	UINT64 lastRx; /* client: the last mark before the last good packet was read, 0: none */

	/* WebTransport (a browser, ALPN h3; h3wt.h), the I/O thread only. The CONNECT request opens
	 * the session; the one bidi stream the browser opens for it becomes sid below. */
	BOOL h3Known;
	int64_t wtConnect; /* the CONNECT request's stream, -1 */
	int64_t wtCand;    /* the browser's stream whose header (0x41 + session) is not all here, -1 */
	BOOL wtAnswered;
	BOOL wtAccepted;
	BOOL wtEnd; /* the browser ended the session (or broke it): RDP gets its end at once */
	BYTE wtHead[16];
	size_t wtHeadLen;
	BYTE* wtReq; /* the CONNECT stream's bytes not parsed yet */
	size_t wtReqLen;
	struct
	{
		int64_t sid;
		BYTE data[96]; /* ngtcp2 points into it until it is acknowledged: never reused */
		size_t len;
		size_t sent;
		BOOL fin;
		BOOL finSent;
		BOOL skip; /* blocked for this flush */
	} side[QUIC_WT_SIDE];
	size_t nside;

	CRITICAL_SECTION lock; /* everything below */
	struct sockaddr_storage remote;
	int remoteLen;
	HANDLE readEvent;  /* manual reset: stream data, EOF or an error to report */
	HANDLE writeEvent; /* manual reset: room in the send buffer */
	HANDLE doneEvent;  /* manual reset: client handshake finished or failed */
	int64_t sid;       /* stream 0 once opened, else -1 */
	BOOL handshakeDone;
	int peerCc;  /* client: what the server sends with (its first SCID), -1: it does not say */
	BOOL queued; /* server: handed to the accept queue */
	BOOL closed;
	BOOL appClosed;
	BOOL dropUnsent;       /* appClosed: at once, without the last bytes */
	BOOL relayed;          /* server: came through a session manager, any user's (udpother.h) */
	UINT64 closeError;     /* the application error code our CONNECTION_CLOSE carries, 0 none */
	UINT64 peerCloseError; /* the application error code the peer closed with, 0 none */
	BOOL peerClosed;       /* the peer ended it; rxFin is set for a timeout or a restart too */
	BOOL h3;               /* server: a browser over WebTransport, set before sid */
	char why[160];         /* why it closed, for people; the first reason stays */
	UINT64 firstTx;        /* client: when RDP first wrote on stream 0 (ns), 0: not yet */
	BOOL rxAny;            /* a byte, or the end, came on stream 0 */
	BOOL noAnswer;         /* client: closed as nothing came back (QUIC_ANSWER_TIMEOUT) */

	BYTE* rx;
	size_t rxCap;
	size_t rxStart;
	size_t rxEnd;
	BOOL rxFin;
	size_t credit; /* bytes read by RDP, not yet given back to flow control */

	quicChunk* txHead;
	quicChunk* txTail;
	UINT64 txHeadOffset; /* stream offset of txHead->data[0] */
	UINT64 txAcked;
	UINT64 txSent;
	UINT64 txEnd;
	UINT64 rxPackets; /* from the peer, without those that ngtcp2 discarded */
	BOOL ask;         /* a PING is wanted (quic_conn_ask) */
	/* the I/O thread's: since when (ns) something sent waits for an answer and nothing has come
	 * from the peer, 0: nothing waits. An idle connection is silent too, and nothing waits there */
	UINT64 unanswered;
	BOOL txFin;     /* our side of stream 0 ends after txEnd (quic_conn_linger) */
	BOOL txFinSent; /* written on the I/O thread only */

	/* quicticket.h. Server: how many to ask the session manager for, and (the I/O thread only) how
	 * many are to come. Client: where the server was dialled, those that came before the login was
	 * known, and the file they go to from then on */
	UINT32 ticketsWanted;
	UINT32 ticketsAsked;
	char* dialled;
	UINT16 dialledPort;
	BYTE tickets[QUICTICKET_KEEP][QUICTICKET_LEN];
	size_t nTickets;
	char* ticketFile;

	X509* cert;
	STACK_OF(X509) * chain;
};

struct quic_engine
{
	BOOL server;
	DWORD endLevel; /* of the log line when a connection times out */
	/* server: datagrams come and go through a relay socket (udpother.h), not a UDP socket of
	 * its own; relayClosed (written under lock) once its other end closed */
	BOOL relay;
	BOOL manager; /* the relay is a session manager's, not this server's own UDP listener */
	BOOL relayClosed;
	LONG* gate; /* server, a relay's: QUIC_GATE_*, whom it takes (quic_listener_new_relay) */
	uint8_t retrySecret[32]; /* server: what a Retry's token is made with; this engine only */
	UINT32 softErrors;       /* client: socket errors carried through once the connection was up */
	quicCc cc;               /* server: for the clients that name none; client: its own */
	UINT64 lastMark; /* client: when the I/O thread was last seen running (quic_client_mark) */
	BOOL overslept;  /* client: it stood still for longer than the session lives */
	SOCKET sock;
	HANDLE sockEvent;
	HANDLE wakeEvent;
	HANDLE stopEvent;
	HANDLE thread;
	SSL_CTX* sslCtx;
	struct sockaddr_storage local;
	int localLen;
	/* what our connection IDs' stateless reset tokens are made from (quic_cid.h). Random, for this
	 * engine only, unless resetKeyed: a key that the next server of the same user gets too. Only
	 * then are resets worth sending. */
	uint8_t resetSecret[QUIC_RESET_KEY_LEN];
	BOOL resetKeyed;
	BOOL relayKeeps; /* the relay takes a first packet back (UDPOTHER_KEEPS); the I/O thread only */
	quicResetLimit resetLimit; /* the I/O thread only */

	CRITICAL_SECTION lock; /* conns, ready */
	rdpQuicConn* conns[QUIC_MAX_CONNS];
	size_t nconns;
	rdpQuicConn* ready[QUIC_MAX_CONNS];
	size_t nready;
	HANDLE acceptEvent;

	X509* cert; /* server: our certificate and chain */
	STACK_OF(X509) * chain;

	char* wtOrigins; /* server: the pages allowed WebTransport (/quic-web); nullptr: none, no h3 */
};

/* a server that waits for a login without a desktop (freerdp_listener_door_quic) */
static BOOL quic_engine_at_door(const quicEngine* e)
{
	return e->gate && ((InterlockedCompareExchange(e->gate, 0, 0) & QUIC_GATE_DOOR) != 0);
}

struct rdp_quic_listener
{
	quicEngine* engine;
};

/* The congestion controller is the sender's: the server's decides the picture. Who chooses it (the
 * owner's levels: each decides only what the one above left open; a name that is not known is
 * refused at every level, never replaced):
 * 1. the client's /quic-cc (FreeRDP_QuicCongestionControl in the client's settings): its own
 * sending, and a request to the server. The request rides in the client's first DCID (QUIC_CC_MARK
 * below): ngtcp2 fixes the controller when the server creates the connection, before any TLS is
 * read. The server answers in its first SCID with what it sends with, and a client that named one
 *    refuses a server that sends with another or does not say (an older server).
 * 2. the server's /quic-cc (FreeRDP_QuicCongestionControl in the server's settings): for the
 * clients that name none.
 * 3. the build: ngtcp2 always has Reno, CUBIC and BBR, so nothing is left to decide here.
 * 4. FREERDP_QUIC_CC in each end's environment, then the default.
 * BBR by default (Boss Cong: user experience first): it follows the measured bandwidth, not loss.
 * At 50 ms and 1 % / 3 % random loss the picture kept 20.6 frames/s with BBR against 10.9 / 4.9
 * with CUBIC, its frames acknowledged after 138 / 144 ms on average against 562 / 1599 ms; on a
 * clean or capped link the two are even. Its cost: behind a shallow queue (8 Mbit/s, 30 packets)
 * it leaves a CUBIC download beside it 12 % of the link (36 % beside CUBIC); an admin who shares
 * such a link sets /quic-cc:cubic. Reno for comparisons.
 * Which BBR: ngtcp2's own comment says "BBR v2", but its gains are BBRv3's (draft-ietf-ccwg-bbr):
 * startup pacing 2.77 and cwnd 2, drain 0.5, ProbeBW down 0.90 and up 1.25 with cwnd 2.25, beta
 * 0.7, loss threshold 2 %, headroom 15 % (lib/ngtcp2_bbr.c of 1.24.0 and 1.26.0; BBRv2 had 2.885,
 * 2.89 and 0.75). So it is named BBRv3 from 1.24.0 on, plain BBR before (not checked). */
#define QUIC_CC_MARK "RQC" /* the last 4 bytes of those two connection IDs: the mark, a code */
#define QUIC_CC_MARK_LEN 3
enum
{
	QUIC_CC_OPEN = 0, /* the client leaves it to the server */
	QUIC_CC_RENO = 1,
	QUIC_CC_CUBIC = 2,
	QUIC_CC_BBR = 3
};
#define QUIC_CC_DEFAULT QUIC_CC_BBR

static const char* quic_cc_name(int code)
{
	switch (code)
	{
		case QUIC_CC_RENO:
			return "Reno";
		case QUIC_CC_CUBIC:
			return "CUBIC";
		case QUIC_CC_BBR:
			return ngtcp2_version(0x011800) ? "BBRv3" : "BBR"; /* 1.24.0 */
		default:
			return nullptr;
	}
}

static ngtcp2_cc_algo quic_cc_algo(BYTE code)
{
	switch (code)
	{
		case QUIC_CC_RENO:
			return NGTCP2_CC_ALGO_RENO;
		case QUIC_CC_BBR:
			return NGTCP2_CC_ALGO_BBR;
		default:
			return NGTCP2_CC_ALGO_CUBIC;
	}
}

static BYTE quic_cc_parse(const char* name)
{
	if (_stricmp(name, "reno") == 0)
		return QUIC_CC_RENO;
	if (_stricmp(name, "cubic") == 0)
		return QUIC_CC_CUBIC;
	if (_stricmp(name, "bbr") == 0)
		return QUIC_CC_BBR;
	return QUIC_CC_OPEN;
}

/* levels 1 or 2 (settings, may be nullptr: /quic-cc), then 4; FALSE (logged) for a name not known
 */
static BOOL quic_cc_choose(const rdpSettings* settings, quicCc* cc)
{
	const char* named =
	    settings ? freerdp_settings_get_string(settings, FreeRDP_QuicCongestionControl) : nullptr;
	if (named && named[0])
	{
		cc->code = quic_cc_parse(named);
		cc->from = "/quic-cc";
		cc->named = TRUE;
		if (cc->code == QUIC_CC_OPEN)
		{
			WLog_ERR(TAG, "/quic-cc:%s: not a congestion control (bbr, cubic or reno): refused",
			         named);
			return FALSE;
		}
		return TRUE;
	}

	char value[16] = WINPR_C_ARRAY_INIT;
	const DWORD n = GetEnvironmentVariableA("FREERDP_QUIC_CC", value, sizeof(value));
	if (n > 0)
	{
		cc->code = (n < sizeof(value)) ? quic_cc_parse(value) : QUIC_CC_OPEN;
		cc->from = "FREERDP_QUIC_CC";
		cc->named = FALSE;
		if (cc->code == QUIC_CC_OPEN)
		{
			WLog_ERR(TAG,
			         "FREERDP_QUIC_CC=%s: not a congestion control (bbr, cubic or reno): refused",
			         (n < sizeof(value)) ? value : "(too long)");
			return FALSE;
		}
		return TRUE;
	}

	cc->code = QUIC_CC_DEFAULT;
	cc->from = "the default";
	cc->named = FALSE;
	return TRUE;
}

BOOL quic_cc_refused(const char* named, const char* answer, char* why, size_t size)
{
	WINPR_ASSERT(named);
	WINPR_ASSERT(why);
	if (answer && (strcmp(named, answer) == 0))
		return FALSE;
	if (answer)
		(void)_snprintf(why, size,
		                "the server can't use %s (it sends with %s): connect without /quic-cc, or "
		                "ask its admin",
		                named, answer);
	else
		(void)_snprintf(why, size,
		                "the server can't use %s (an older server: it does not say what it sends "
		                "with): connect without /quic-cc, or ask its admin to update it",
		                named);
	return TRUE;
}

/* the code in one of our connection IDs, or -1 without the mark (an older peer) */
static int quic_cid_cc(const uint8_t* data, size_t len)
{
	if ((len != QUIC_SCID_LEN) ||
	    (memcmp(&data[len - QUIC_CC_MARK_LEN - 1], QUIC_CC_MARK, QUIC_CC_MARK_LEN) != 0))
		return -1;
	return data[len - 1];
}

static void quic_cid_set_cc(ngtcp2_cid* cid, BYTE code)
{
	WINPR_ASSERT(cid->datalen == QUIC_SCID_LEN);
	memcpy(&cid->data[QUIC_SCID_LEN - QUIC_CC_MARK_LEN - 1], QUIC_CC_MARK, QUIC_CC_MARK_LEN);
	cid->data[QUIC_SCID_LEN - 1] = code;
}

BOOL quic_conn_get_congestion_control(rdpQuicConn* conn, const char** here, const char** peer)
{
	if (!conn || !here || !peer)
		return FALSE;
	EnterCriticalSection(&conn->lock);
	*here = quic_cc_name(conn->cc.code);
	*peer = quic_cc_name(conn->peerCc);
	LeaveCriticalSection(&conn->lock);
	return TRUE;
}

static double quic_test_loss = 0.0;

void quic_set_test_loss(double percent)
{
	quic_test_loss = percent;
}

static BOOL quic_lose(void)
{
	if (quic_test_loss <= 0.0)
		return FALSE;
	UINT32 r = 0;
	if (RAND_bytes((unsigned char*)&r, sizeof(r)) != 1)
		return FALSE;
	return (r % 10000u) < (UINT32)(quic_test_loss * 100.0);
}

/* tests only: the client's I/O thread stands still once and wakes with the clocks moved on */
static volatile LONG quic_test_freeze_ms = 0; /* asked for, 0: no */
static volatile LONG quic_test_asleep = 0;    /* the whole device sleeps, not only the process */
static volatile LONG quic_test_where = 0;     /* a quicTestFreeze */
static volatile LONG quic_test_ahead_ms = 0;  /* how far both clocks are ahead by now */
static volatile LONG quic_test_slept_ms = 0;  /* how far quic_now_with_sleep() alone is */

void quic_set_test_freeze(UINT32 ms, BOOL deviceAsleep, quicTestFreeze where)
{
	(void)InterlockedExchange(&quic_test_where, (LONG)where);
	(void)InterlockedExchange(&quic_test_asleep, deviceAsleep ? 1 : 0);
	(void)InterlockedExchange(&quic_test_freeze_ms, WINPR_ASSERTING_INT_CAST(LONG, ms));
}

static void quic_client_test_freeze(quicEngine* e, quicTestFreeze where);

static UINT64 quic_test_ahead(volatile LONG* ms)
{
	return (UINT64)InterlockedCompareExchange(ms, 0, 0) * NGTCP2_MILLISECONDS;
}

/* ngtcp2's clock. On iOS and Linux it stands still while the device sleeps. */
static UINT64 quic_now(void)
{
	return winpr_GetTickCount64NS() + quic_test_ahead(&quic_test_ahead_ms);
}

/* the clock for "how long was I away": it counts the device's sleep too. Never mixed with
 * quic_now(). */
static UINT64 quic_now_with_sleep(void)
{
	UINT64 now = 0;
#if defined(__APPLE__)
	mach_timebase_info_data_t tb = WINPR_C_ARRAY_INIT;
	if ((mach_timebase_info(&tb) == KERN_SUCCESS) && (tb.denom != 0))
	{
		/* the quotient and the rest apart: ticks * numer may pass 2^64 */
		const UINT64 ticks = mach_continuous_time();
		now = (ticks / tb.denom) * tb.numer + (ticks % tb.denom) * tb.numer / tb.denom;
	}
#else
	/* Windows: QueryPerformanceCounter counts sleep. Linux: this clock stops in suspend, a laptop
	 * asleep is not noticed here. */
	now = winpr_GetTickCount64NS();
#endif
	return now + quic_test_ahead(&quic_test_ahead_ms) + quic_test_ahead(&quic_test_slept_ms);
}

static void quic_wake(quicEngine* engine)
{
	if (engine)
		(void)SetEvent(engine->wakeEvent);
}

/* c's engine, from the application's threads: a listener that closes frees its engine while they
 * may still be at work, and takes it away under c->lock (quic_engine_free) */
static void quic_conn_wake(rdpQuicConn* c)
{
	EnterCriticalSection(&c->lock);
	quic_wake(c->engine);
	LeaveCriticalSection(&c->lock);
}

/* ------------------------------------------------------------------------------------------ */
/* connections                                                                                 */
/* ------------------------------------------------------------------------------------------ */

static rdpQuicConn* quic_conn_new(quicEngine* engine)
{
	rdpQuicConn* c = calloc(1, sizeof(rdpQuicConn));
	if (!c)
		return nullptr;
	c->refs = 1; /* the engine's */
	c->engine = engine;
	c->relayed = engine ? engine->manager : FALSE;
	c->sid = -1;
	c->peerCc = -1;
	c->wtConnect = -1;
	c->wtCand = -1;
	if (!InitializeCriticalSectionAndSpinCount(&c->lock, 4000))
	{
		free(c);
		return nullptr;
	}
	c->readEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	c->writeEvent = CreateEvent(nullptr, TRUE, TRUE, nullptr);
	c->doneEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	if (!c->readEvent || !c->writeEvent || !c->doneEvent)
	{
		quic_conn_unref(c);
		return nullptr;
	}
	return c;
}

static void quic_conn_free(rdpQuicConn* c)
{
	if (c->ssl)
	{
		/* ngtcp2's OpenSSL glue reaches the connection through the app data */
		SSL_set_app_data(c->ssl, nullptr);
		SSL_free(c->ssl);
	}
	if (c->octx)
		ngtcp2_crypto_ossl_ctx_del(c->octx);
	if (c->conn)
		ngtcp2_conn_del(c->conn);
	while (c->txHead)
	{
		quicChunk* next = c->txHead->next;
		free(c->txHead);
		c->txHead = next;
	}
	free(c->rx);
	free(c->wtReq);
	free(c->dialled);
	free(c->ticketFile);
	X509_free(c->cert);
	sk_X509_pop_free(c->chain, X509_free);
	if (c->readEvent)
		(void)CloseHandle(c->readEvent);
	if (c->writeEvent)
		(void)CloseHandle(c->writeEvent);
	if (c->doneEvent)
		(void)CloseHandle(c->doneEvent);
	DeleteCriticalSection(&c->lock);
	free(c);
}

static void quic_conn_ref(rdpQuicConn* c)
{
	(void)InterlockedIncrement(&c->refs);
}

void quic_conn_hold(rdpQuicConn* conn)
{
	if (conn)
		quic_conn_ref(conn);
}

BOOL quic_conn_get_tx(rdpQuicConn* conn, UINT64* total, UINT64* unacked)
{
	if (!conn || !total || !unacked)
		return FALSE;
	EnterCriticalSection(&conn->lock);
	*total = conn->txEnd;
	*unacked = conn->txEnd - conn->txAcked;
	LeaveCriticalSection(&conn->lock);
	return TRUE;
}

BOOL quic_conn_get_life(rdpQuicConn* conn, UINT64* received, UINT64* acked, BOOL* waiting)
{
	if (!conn || !received || !acked || !waiting)
		return FALSE;
	EnterCriticalSection(&conn->lock);
	*received = conn->rxPackets;
	*acked = conn->txAcked;
	*waiting = conn->txEnd > conn->txAcked;
	LeaveCriticalSection(&conn->lock);
	return TRUE;
}

void quic_conn_ask(rdpQuicConn* conn)
{
	if (!conn)
		return;
	EnterCriticalSection(&conn->lock);
	conn->ask = TRUE;
	LeaveCriticalSection(&conn->lock);
	quic_conn_wake(conn);
}

void quic_conn_give_tickets(rdpQuicConn* conn)
{
	WINPR_ASSERT(conn);
	EnterCriticalSection(&conn->lock);
	/* a browser keeps no tickets for us; without a session manager nobody asks whose server */
	if (conn->relayed && !conn->h3)
		conn->ticketsWanted = QUIC_TICKETS;
	LeaveCriticalSection(&conn->lock);
	quic_conn_wake(conn);
}

/* client, under c->lock: those that came go to their file, once the user is logged on */
static void quic_conn_keep_tickets(rdpQuicConn* c)
{
	if (!c->ticketFile)
		return;
	for (size_t x = 0; x < c->nTickets; x++)
		(void)quicticket_add(c->ticketFile, c->tickets[x], (UINT64)time(nullptr));
	c->nTickets = 0;
}

void quic_conn_logged_on(rdpQuicConn* conn, const rdpSettings* settings)
{
	WINPR_ASSERT(conn);
	EnterCriticalSection(&conn->lock);
	if (!conn->ticketFile && conn->dialled)
		conn->ticketFile = quicticket_path(settings, conn->dialled, conn->dialledPort);
	quic_conn_keep_tickets(conn);
	LeaveCriticalSection(&conn->lock);
}

BOOL quic_conn_get_own_address(rdpQuicConn* conn, struct sockaddr_storage* own)
{
	WINPR_ASSERT(conn);
	WINPR_ASSERT(own);
	EnterCriticalSection(&conn->lock);
	/* a client's engine sets it before its connection is there, and never again */
	const BOOL client = conn->engine && !conn->engine->server;
	if (client)
		*own = conn->engine->local;
	LeaveCriticalSection(&conn->lock);
	return client;
}

void quic_conn_drop_unsent(rdpQuicConn* conn)
{
	WINPR_ASSERT(conn);
	EnterCriticalSection(&conn->lock);
	conn->dropUnsent = TRUE;
	LeaveCriticalSection(&conn->lock);
}

BOOL quic_conn_linger(rdpQuicConn* conn, UINT32 ms, size_t* dropped)
{
	WINPR_ASSERT(conn);
	WINPR_ASSERT(dropped);

	const UINT64 end = GetTickCount64() + ms;
	*dropped = 0;

	EnterCriticalSection(&conn->lock);
	conn->txFin = TRUE;
	LeaveCriticalSection(&conn->lock);
	quic_conn_wake(conn);

	for (;;)
	{
		EnterCriticalSection(&conn->lock);
		const size_t n = conn->rxEnd - conn->rxStart;
		conn->rxStart = conn->rxEnd = 0;
		conn->credit += n;
		const BOOL over = conn->closed || conn->rxFin;
		if (!over)
			(void)ResetEvent(conn->readEvent);
		LeaveCriticalSection(&conn->lock);

		*dropped += n;
		if (n > 0)
			quic_conn_wake(conn); /* the client may wait for room before it can go on */
		if (over)
			return TRUE;

		const UINT64 now = GetTickCount64();
		if (now >= end)
			return FALSE;
		(void)WaitForSingleObject(conn->readEvent, (DWORD)(end - now));
	}
}

void quic_conn_unref(rdpQuicConn* conn)
{
	if (!conn)
		return;
	if (InterlockedDecrement(&conn->refs) == 0)
		quic_conn_free(conn);
}

/* the connection is over: wake everyone who waits on it */
static void quic_conn_set_closed(rdpQuicConn* c)
{
	EnterCriticalSection(&c->lock);
	c->closed = TRUE;
	if (c->why[0] == '\0')
		(void)_snprintf(c->why, sizeof(c->why), "QUIC: the connection closed");
	(void)SetEvent(c->readEvent);
	(void)SetEvent(c->writeEvent);
	(void)SetEvent(c->doneEvent);
	LeaveCriticalSection(&c->lock);
}

/* the same, saying why */
WINPR_ATTR_FORMAT_ARG(2, 3)
static void quic_conn_set_closed_why(rdpQuicConn* c, WINPR_FORMAT_ARG const char* fmt, ...)
{
	EnterCriticalSection(&c->lock);
	if (c->why[0] == '\0')
	{
		va_list ap = WINPR_C_ARRAY_INIT;
		va_start(ap, fmt);
		(void)vsnprintf(c->why, sizeof(c->why), fmt, ap);
		va_end(ap);
	}
	LeaveCriticalSection(&c->lock);
	quic_conn_set_closed(c);
}

BOOL quic_conn_got_no_answer(rdpQuicConn* conn)
{
	WINPR_ASSERT(conn);
	EnterCriticalSection(&conn->lock);
	const BOOL none = conn->noAnswer;
	LeaveCriticalSection(&conn->lock);
	return none;
}

BOOL quic_conn_is_relayed(rdpQuicConn* conn)
{
	WINPR_ASSERT(conn);
	EnterCriticalSection(&conn->lock);
	const BOOL relayed = conn->relayed;
	LeaveCriticalSection(&conn->lock);
	return relayed;
}

void quic_conn_set_close_error(rdpQuicConn* conn, UINT64 code)
{
	WINPR_ASSERT(conn);
	EnterCriticalSection(&conn->lock);
	conn->closeError = code;
	LeaveCriticalSection(&conn->lock);
}

UINT64 quic_conn_get_peer_close_error(rdpQuicConn* conn)
{
	WINPR_ASSERT(conn);
	EnterCriticalSection(&conn->lock);
	const UINT64 code = conn->peerCloseError;
	LeaveCriticalSection(&conn->lock);
	return code;
}

BOOL quic_conn_is_webtransport(rdpQuicConn* conn)
{
	WINPR_ASSERT(conn);
	EnterCriticalSection(&conn->lock);
	const BOOL h3 = conn->h3;
	LeaveCriticalSection(&conn->lock);
	return h3;
}

BOOL quic_conn_get_certificate(rdpQuicConn* conn, X509** cert, STACK_OF(X509) * *chain)
{
	WINPR_ASSERT(conn);
	WINPR_ASSERT(cert);
	WINPR_ASSERT(chain);

	EnterCriticalSection(&conn->lock);
	*cert = nullptr;
	*chain = nullptr;
	if (conn->cert && (X509_up_ref(conn->cert) == 1))
		*cert = conn->cert;
	if (conn->chain)
		*chain = X509_chain_up_ref(conn->chain);
	LeaveCriticalSection(&conn->lock);
	return *cert != nullptr;
}

BOOL quic_conn_get_peer_address(rdpQuicConn* conn, struct sockaddr_storage* address, size_t* length)
{
	WINPR_ASSERT(conn);
	WINPR_ASSERT(address);
	WINPR_ASSERT(length);

	EnterCriticalSection(&conn->lock);
	*address = conn->remote;
	*length = WINPR_ASSERTING_INT_CAST(size_t, conn->remoteLen);
	LeaveCriticalSection(&conn->lock);
	return TRUE;
}

/* ---- stream 0, the RDP side ---- */

typedef struct
{
	rdpQuicConn* conn;
	rdpTransport* transport;
} quicLayer;

static int quic_layer_read(void* userContext, void* data, int bytes)
{
	quicLayer* layer = userContext;
	if (!layer || !layer->conn || (bytes < 0))
		return -1;
	if (!data || !bytes)
		return 0;

	rdpQuicConn* c = layer->conn;
	int rc = 0;
	BOOL wake = FALSE;
	BOOL closed = FALSE;
	char why[sizeof(c->why)] = WINPR_C_ARRAY_INIT;

	EnterCriticalSection(&c->lock);
	const size_t avail = c->rxEnd - c->rxStart;
	if (avail == 0)
	{
		if (c->rxFin || c->closed)
		{
			rc = 0; /* end of the stream */
			closed = c->peerClosed;
			if (c->why[0] != '\0')
				(void)_snprintf(why, sizeof(why), "%s", c->why);
			else
				(void)_snprintf(why, sizeof(why), "QUIC: the %s ended the stream",
				                c->engine && c->engine->server ? "client" : "server");
		}
		else
		{
			(void)ResetEvent(c->readEvent);
			errno = EAGAIN;
			rc = -1;
		}
	}
	else
	{
		const size_t n = MIN(avail, (size_t)bytes);
		memcpy(data, &c->rx[c->rxStart], n);
		c->rxStart += n;
		c->credit += n;
		if (c->rxStart == c->rxEnd)
		{
			c->rxStart = c->rxEnd = 0;
			if (!c->rxFin && !c->closed)
				(void)ResetEvent(c->readEvent);
		}
		/* give the window back in steps, not per read */
		wake = c->credit >= QUIC_STREAM_WINDOW / 8;
		rc = WINPR_ASSERTING_INT_CAST(int, n);
	}
	LeaveCriticalSection(&c->lock);

	if (why[0] != '\0')
	{
		transport_set_closed(layer->transport, closed);
		transport_set_end_reason(layer->transport, why);
	}
	if (wake)
		quic_conn_wake(c);
	return rc;
}

static int quic_layer_write(void* userContext, const void* data, int bytes)
{
	quicLayer* layer = userContext;
	if (!layer || !layer->conn || (bytes < 0))
		return -1;
	if (!data || !bytes)
		return 0;

	rdpQuicConn* c = layer->conn;
	const BYTE* src = data;
	size_t left = (size_t)bytes;
	int rc = bytes;

	EnterCriticalSection(&c->lock);
	if (c->closed || c->appClosed || c->txFin)
	{
		errno = EPIPE;
		rc = -1;
	}
	else if (c->txEnd - c->txAcked >= QUIC_TX_LIMIT)
	{
		(void)ResetEvent(c->writeEvent);
		errno = EAGAIN;
		rc = -1;
	}
	else
	{
		while (left > 0)
		{
			quicChunk* t = c->txTail;
			if (!t || (t->len == QUIC_CHUNK))
			{
				quicChunk* n = calloc(1, sizeof(quicChunk));
				if (!n)
				{
					errno = ENOMEM;
					rc = (left == (size_t)bytes) ? -1 : (int)((size_t)bytes - left);
					break;
				}
				if (t)
					t->next = n;
				else
				{
					c->txHead = n;
					c->txHeadOffset = c->txEnd;
				}
				c->txTail = t = n;
			}
			const size_t k = MIN(left, QUIC_CHUNK - t->len);
			memcpy(&t->data[t->len], src, k);
			t->len += k;
			src += k;
			left -= k;
			c->txEnd += k;
		}
	}
	if ((rc > 0) && (c->firstTx == 0))
		c->firstTx = quic_now();
	LeaveCriticalSection(&c->lock);

	if (rc > 0)
		quic_conn_wake(c);
	return rc;
}

static BOOL quic_layer_wait(void* userContext, BOOL waitWrite, DWORD timeout)
{
	quicLayer* layer = userContext;
	if (!layer || !layer->conn)
		return FALSE;
	HANDLE h = waitWrite ? layer->conn->writeEvent : layer->conn->readEvent;
	return WaitForSingleObject(h, timeout) == WAIT_OBJECT_0;
}

static HANDLE quic_layer_get_event(void* userContext)
{
	quicLayer* layer = userContext;
	if (!layer || !layer->conn)
		return nullptr;
	return layer->conn->readEvent;
}

static void quic_engine_free(quicEngine* engine);
static void quic_conn_app_close(rdpQuicConn* c);

static BOOL quic_layer_close(void* userContext)
{
	quicLayer* layer = userContext;
	if (!layer || !layer->conn)
		return FALSE;

	rdpQuicConn* c = layer->conn;
	layer->conn = nullptr;
	quic_conn_close(c);
	return TRUE;
}

/* the application is done with c: a client engine flushes, closes and stops; a server's is woken */
static void quic_conn_app_close(rdpQuicConn* c)
{
	EnterCriticalSection(&c->lock);
	c->appClosed = TRUE;
	/* a server's engine may be freed as soon as the lock is gone: woken here */
	quicEngine* engine = c->engine;
	const BOOL client = engine && !engine->server;
	if (!client)
		quic_wake(engine);
	LeaveCriticalSection(&c->lock);

	if (client)
	{
		/* a client engine serves this one connection: let it flush and close, then stop it */
		quic_wake(engine);
		const UINT64 end = GetTickCount64() + QUIC_CLOSE_LINGER_MS + 500;
		while (engine->thread && (GetTickCount64() < end))
		{
			if (WaitForSingleObject(engine->thread, 50) == WAIT_OBJECT_0)
				break;
		}
		quic_engine_free(engine);
	}
}

void quic_conn_close(rdpQuicConn* conn)
{
	if (!conn)
		return;
	quic_conn_app_close(conn);
	quic_conn_unref(conn);
}

rdpTransportLayer* quic_conn_new_layer(rdpQuicConn* conn, rdpTransport* transport)
{
	WINPR_ASSERT(conn);
	rdpTransportLayer* layer = transport_layer_new(transport, sizeof(quicLayer));
	if (!layer)
		return nullptr;
	quicLayer* ctx = layer->userContext;
	ctx->conn = conn;
	ctx->transport = transport;
	layer->Read = quic_layer_read;
	layer->Write = quic_layer_write;
	layer->Close = quic_layer_close;
	layer->Wait = quic_layer_wait;
	layer->GetEvent = quic_layer_get_event;
	return layer;
}

/* ---- ngtcp2 callbacks (the I/O thread) ---- */

static ngtcp2_conn* quic_get_conn(ngtcp2_crypto_conn_ref* ref)
{
	rdpQuicConn* c = ref->user_data;
	return c->conn;
}

static void quic_cb_rand(uint8_t* dest, size_t destlen,
                         WINPR_ATTR_UNUSED const ngtcp2_rand_ctx* ctx)
{
	(void)RAND_bytes(dest, WINPR_ASSERTING_INT_CAST(int, destlen));
}

static int quic_cb_new_cid(WINPR_ATTR_UNUSED ngtcp2_conn* conn, ngtcp2_cid* cid,
                           ngtcp2_stateless_reset_token* token, size_t cidlen, void* user_data)
{
	rdpQuicConn* c = user_data;
	quicEngine* e = c->engine;
	if (!e || (RAND_bytes(cid->data, WINPR_ASSERTING_INT_CAST(int, cidlen)) != 1))
		return NGTCP2_ERR_CALLBACK_FAILURE;
	if (e->server && (cidlen > 0))
		cid->data[0] = QUIC_SCID_FIRST;
	cid->datalen = cidlen;
	if (ngtcp2_crypto_generate_stateless_reset_token(token->data, e->resetSecret,
	                                                 sizeof(e->resetSecret), cid) != 0)
		return NGTCP2_ERR_CALLBACK_FAILURE;
	if (e->server)
	{
		EnterCriticalSection(&e->lock);
		const BOOL known = quic_cids_add(&c->scids, cid);
		LeaveCriticalSection(&e->lock);
		/* never in place of one still in use: a packet for that one would get a reset, with the
		 * token of a living connection */
		if (!known)
			return NGTCP2_ERR_CALLBACK_FAILURE;
	}
	return 0;
}

/* the peer retired one of our connection IDs, and no packet for it is under way any more */
static int quic_cb_remove_cid(WINPR_ATTR_UNUSED ngtcp2_conn* conn, const ngtcp2_cid* cid,
                              void* user_data)
{
	rdpQuicConn* c = user_data;
	quicEngine* e = c->engine;
	if (!e || !e->server)
		return 0;
	EnterCriticalSection(&e->lock);
	quic_cids_remove(&c->scids, cid);
	LeaveCriticalSection(&e->lock);
	return 0;
}

/* the token is one we got from the server (ngtcp2 checked it) */
static int quic_cb_reset(WINPR_ATTR_UNUSED ngtcp2_conn* conn,
                         WINPR_ATTR_UNUSED const ngtcp2_pkt_stateless_reset2* sr, void* user_data)
{
	rdpQuicConn* c = user_data;
	c->resetReceived = TRUE;
	return 0;
}

/* WebTransport, below the receive path */
static BOOL quic_conn_h3(rdpQuicConn* c);
static BOOL quic_wt_start(rdpQuicConn* c);
static int quic_wt_stream_open(ngtcp2_conn* conn, rdpQuicConn* c, int64_t stream_id);

/* the server's line for a connection whose handshake completed: who (the peer's address, the
 * client's on a relay), what it speaks (the ALPN: rdp-quic/1 or a browser's h3) and the name it
 * asked for (SNI), so a connection that never goes further can still be told apart */
static void quic_log_handshake(rdpQuicConn* c)
{
	char host[NI_MAXHOST] = WINPR_C_ARRAY_INIT;
	char port[NI_MAXSERV] = WINPR_C_ARRAY_INIT;
	if ((c->remoteLen <= 0) ||
	    (getnameinfo((const struct sockaddr*)&c->remote, (socklen_t)c->remoteLen, host,
	                 sizeof(host), port, sizeof(port), NI_NUMERICHOST | NI_NUMERICSERV) != 0))
	{
		(void)_snprintf(host, sizeof(host), "?");
		(void)_snprintf(port, sizeof(port), "?");
	}

	char alpn[64] = "none";
	const unsigned char* sel = nullptr;
	unsigned int len = 0;
	if (c->ssl)
		SSL_get0_alpn_selected(c->ssl, &sel, &len);
	if (sel && (len > 0))
		(void)_snprintf(alpn, sizeof(alpn), "%.*s", (int)MIN(len, sizeof(alpn) - 1),
		                (const char*)sel);
	const char* sni = c->ssl ? SSL_get_servername(c->ssl, TLSEXT_NAMETYPE_host_name) : nullptr;

	WLog_INFO(TAG,
	          "QUIC connection%s: congestion control %s (%s), from %s port %s, ALPN %s, SNI %s",
	          c->h3 ? " (a browser, WebTransport)" : "", quic_cc_name(c->cc.code), c->cc.from, host,
	          port, alpn, sni ? sni : "none");
}

static int quic_cb_handshake_completed(ngtcp2_conn* conn, void* user_data)
{
	rdpQuicConn* c = user_data;
	quicEngine* e = c->engine;
	if (!e)
		return NGTCP2_ERR_CALLBACK_FAILURE;

	X509* cert = nullptr;
	STACK_OF(X509)* chain = nullptr;
	if (e->server)
	{
		if (e->cert && (X509_up_ref(e->cert) == 1))
			cert = e->cert;
		if (e->chain)
			chain = X509_chain_up_ref(e->chain);
	}
	else
	{
		cert = SSL_get1_peer_certificate(c->ssl);
		STACK_OF(X509)* peerChain = SSL_get_peer_cert_chain(c->ssl);
		if (peerChain)
			chain = X509_chain_up_ref(peerChain);
	}

	int64_t sid = -1;
	if (!e->server)
	{
		/* the client opens stream 0 right away: it is the RDP connection */
		if (ngtcp2_conn_open_bidi_stream(conn, &sid, nullptr) != 0)
		{
			X509_free(cert);
			sk_X509_pop_free(chain, X509_free);
			return NGTCP2_ERR_CALLBACK_FAILURE;
		}
	}

	if (e->server && quic_conn_h3(c) && !quic_wt_start(c))
	{
		X509_free(cert);
		sk_X509_pop_free(chain, X509_free);
		return NGTCP2_ERR_CALLBACK_FAILURE;
	}
	if (e->server)
		quic_log_handshake(c);
	const ngtcp2_cid* dcid = e->server ? nullptr : ngtcp2_conn_get_dcid2(conn);

	EnterCriticalSection(&c->lock);
	if (dcid)
		c->peerCc = quic_cid_cc(dcid->data, dcid->datalen);
	c->cert = cert;
	c->chain = chain;
	c->handshakeDone = TRUE;
	if (sid >= 0)
		c->sid = sid;
	(void)SetEvent(c->doneEvent);
	LeaveCriticalSection(&c->lock);
	return 0;
}

static int quic_cb_stream_open(ngtcp2_conn* conn, int64_t stream_id, void* user_data)
{
	rdpQuicConn* c = user_data;

	if (quic_conn_h3(c))
		return quic_wt_stream_open(conn, c, stream_id);

	EnterCriticalSection(&c->lock);
	const BOOL take = (c->sid < 0) && (stream_id == 0) && (c->engine && c->engine->server);
	if (take)
		c->sid = stream_id;
	LeaveCriticalSection(&c->lock);

	if (!take)
	{
		/* batch 1 has one stream: the client's first */
		WLog_WARN(TAG, "stream %" PRId64 " refused: only stream 0 is used", stream_id);
		(void)ngtcp2_conn_shutdown_stream(conn, 0, stream_id, 0);
	}
	return 0;
}

/* RDP's bytes for quic_layer_read(); c->lock held */
static int quic_conn_rx_append(rdpQuicConn* c, const uint8_t* data, size_t datalen, BOOL fin)
{
	int rc = 0;
	if (datalen > 0)
	{
		if (c->rxStart > 0)
		{
			memmove(c->rx, &c->rx[c->rxStart], c->rxEnd - c->rxStart);
			c->rxEnd -= c->rxStart;
			c->rxStart = 0;
		}
		if (c->rxEnd + datalen > c->rxCap)
		{
			size_t cap = MAX(c->rxCap * 2, 64u * 1024u);
			while (cap < c->rxEnd + datalen)
				cap *= 2;
			BYTE* rx = realloc(c->rx, cap);
			if (!rx)
			{
				rc = NGTCP2_ERR_CALLBACK_FAILURE;
				goto out;
			}
			c->rx = rx;
			c->rxCap = cap;
		}
		memcpy(&c->rx[c->rxEnd], data, datalen);
		c->rxEnd += datalen;
	}
	if (fin)
	{
		c->rxFin = TRUE;
		c->peerClosed = TRUE;
	}
	if ((datalen > 0) || fin)
		c->rxAny = TRUE;
	(void)SetEvent(c->readEvent);
out:
	return rc;
}

/* ------------------------------------------------------------------------------------------ */
/* WebTransport: a browser (ALPN h3). h3wt.c parses, this wires it to the connection.           */
/* ------------------------------------------------------------------------------------------ */

/* the client chose h3 (only offered with /quic-web): decided once ALPN is */
static BOOL quic_conn_h3(rdpQuicConn* c)
{
	if (c->h3Known)
		return c->h3;
	if (!c->engine || !c->engine->server || !c->engine->wtOrigins || !c->ssl)
		return FALSE;
	const unsigned char* alpn = nullptr;
	unsigned int len = 0;
	SSL_get0_alpn_selected(c->ssl, &alpn, &len);
	if (!alpn || (len == 0))
		return FALSE; /* not yet */
	const BOOL h3 = (len == strlen(H3WT_ALPN)) && (memcmp(alpn, H3WT_ALPN, len) == 0);
	EnterCriticalSection(&c->lock);
	c->h3 = h3;
	LeaveCriticalSection(&c->lock);
	c->h3Known = TRUE;
	return h3;
}

/* a few bytes on one of our small streams; data stays until the connection goes */
static BOOL quic_wt_side_add(rdpQuicConn* c, int64_t sid, const BYTE* data, size_t len, BOOL fin)
{
	if ((c->nside >= ARRAYSIZE(c->side)) || (len > sizeof(c->side[0].data)))
		return FALSE;
	const size_t x = c->nside++;
	memset(&c->side[x], 0, sizeof(c->side[x]));
	c->side[x].sid = sid;
	memcpy(c->side[x].data, data, len);
	c->side[x].len = len;
	c->side[x].fin = fin;
	return TRUE;
}

/* the browser ended the session, or broke it: RDP reads the end now, not after an idle timeout */
WINPR_ATTR_FORMAT_ARG(2, 3)
static void quic_wt_end(rdpQuicConn* c, WINPR_FORMAT_ARG const char* fmt, ...)
{
	if (c->wtEnd)
		return;
	c->wtEnd = TRUE;
	EnterCriticalSection(&c->lock);
	if (c->why[0] == '\0')
	{
		va_list ap = WINPR_C_ARRAY_INIT;
		va_start(ap, fmt);
		(void)vsnprintf(c->why, sizeof(c->why), fmt, ap);
		va_end(ap);
	}
	WLog_INFO(TAG, "%s", c->why);
	c->rxFin = TRUE;
	(void)SetEvent(c->readEvent);
	LeaveCriticalSection(&c->lock);
}

/* our control stream and the two QPACK streams, once the handshake is done */
static BOOL quic_wt_start(rdpQuicConn* c)
{
	BYTE b[64] = WINPR_C_ARRAY_INIT;
	const size_t n = h3wt_control_stream(b, sizeof(b));
	static const BYTE enc = 0x02; /* QPACK encoder stream: we never send on it */
	static const BYTE dec = 0x03; /* QPACK decoder stream: nothing to acknowledge, no table */
	int64_t id = -1;
	if ((n == 0) || (ngtcp2_conn_open_uni_stream(c->conn, &id, nullptr) != 0) ||
	    !quic_wt_side_add(c, id, b, n, FALSE))
		return FALSE;
	if ((ngtcp2_conn_open_uni_stream(c->conn, &id, nullptr) != 0) ||
	    !quic_wt_side_add(c, id, &enc, 1, FALSE))
		return FALSE;
	if ((ngtcp2_conn_open_uni_stream(c->conn, &id, nullptr) != 0) ||
	    !quic_wt_side_add(c, id, &dec, 1, FALSE))
		return FALSE;
	return TRUE;
}

static int quic_wt_stream_open(ngtcp2_conn* conn, rdpQuicConn* c, int64_t stream_id)
{
	if ((stream_id & 0x3) == 0x2)
		return 0; /* the browser's control and QPACK streams: read and dropped */
	if ((stream_id & 0x3) != 0x0)
		return 0; /* our own: not announced here */
	if (c->wtConnect < 0)
	{
		c->wtConnect = stream_id; /* the first request stream: the CONNECT */
		return 0;
	}
	if (c->wtAccepted && (c->wtCand < 0) && (c->sid < 0))
	{
		c->wtCand = stream_id;
		c->wtHeadLen = 0;
		return 0;
	}
	/* one session, one stream: RDP needs no more */
	WLog_WARN(TAG, "WebTransport: stream %" PRId64 " refused (one session, one stream)", stream_id);
	(void)ngtcp2_conn_shutdown_stream(conn, 0, stream_id, H3_STREAM_CREATION_ERROR);
	return 0;
}

/* the CONNECT stream: the request, then capsules until the session ends */
static int quic_wt_connect_data(rdpQuicConn* c, const uint8_t* data, size_t len, BOOL fin)
{
	if (len > 0)
	{
		if (c->wtReqLen + len > H3WT_MAX_HEADERS + 64)
		{
			quic_wt_end(c, "WebTransport: the browser sent too much on its request stream");
			return 0;
		}
		BYTE* req = realloc(c->wtReq, c->wtReqLen + len);
		if (!req)
			return NGTCP2_ERR_CALLBACK_FAILURE;
		c->wtReq = req;
		memcpy(&c->wtReq[c->wtReqLen], data, len);
		c->wtReqLen += len;
	}

	size_t off = 0;
	while (!c->wtEnd && (off < c->wtReqLen))
	{
		h3wtRequest req = WINPR_C_ARRAY_INIT;
		size_t used = 0;
		/* one request: after it only DATA may come (RFC 9114, 4.4). Another one is an error, and
		 * not even decoded: that would be work for anybody, before a login */
		const h3wtFrame f = h3wt_connect_stream_next(&c->wtReq[off], c->wtReqLen - off, &used,
		                                             c->wtAnswered ? nullptr : &req);
		if (f == H3WT_NEED_MORE)
			break;
		off += used;
		switch (f)
		{
			case H3WT_REQUEST:
			{
				c->wtAnswered = TRUE;
				char why[96] = WINPR_C_ARRAY_INIT;
				const h3wtAnswer a =
				    h3wt_request_check(&req, c->engine->wtOrigins, why, sizeof(why));
				BYTE b[96] = WINPR_C_ARRAY_INIT;
				const size_t n = h3wt_response(b, sizeof(b), a);
				if ((n == 0) || !quic_wt_side_add(c, c->wtConnect, b, n, a != H3WT_ACCEPT))
					return NGTCP2_ERR_CALLBACK_FAILURE;
				if (a == H3WT_ACCEPT)
				{
					c->wtAccepted = TRUE;
					WLog_INFO(TAG, "WebTransport session from the page %s (%s)", req.origin,
					          req.authority);
				}
				else
					WLog_WARN(TAG,
					          "WebTransport request refused with %d: %s (page %s, path %s, "
					          "allowed: %s)",
					          (int)a, why, req.origin[0] ? req.origin : "none",
					          req.path[0] ? req.path : "none", c->engine->wtOrigins);
				break;
			}
			case H3WT_CLOSE:
				quic_wt_end(c, "WebTransport: the browser closed the session");
				break;
			case H3WT_ERROR:
				quic_wt_end(c,
				            "WebTransport: a malformed request from the browser, or a second one");
				break;
			case H3WT_SKIP:
			default:
				break;
		}
	}
	if (off > 0)
	{
		memmove(c->wtReq, &c->wtReq[off], c->wtReqLen - off);
		c->wtReqLen -= off;
	}
	if (fin)
		quic_wt_end(c, "WebTransport: the browser ended the session");
	return 0;
}

/* the browser's stream for the session: its header, then RDP */
static int quic_wt_candidate_data(ngtcp2_conn* conn, rdpQuicConn* c, int64_t stream_id,
                                  const uint8_t* data, size_t len, BOOL fin)
{
	const size_t take = MIN(len, sizeof(c->wtHead) - c->wtHeadLen);
	memcpy(&c->wtHead[c->wtHeadLen], data, take);
	c->wtHeadLen += take;

	UINT64 signal = 0;
	UINT64 session = 0;
	const size_t hdr = h3wt_stream_header(c->wtHead, c->wtHeadLen, &signal, &session);
	if (hdr == 0)
	{
		if ((c->wtHeadLen < sizeof(c->wtHead)) && !fin)
			return 0;
		WLog_WARN(TAG, "WebTransport: stream %" PRId64 " has no stream header", stream_id);
		(void)ngtcp2_conn_shutdown_stream(conn, 0, stream_id, H3_STREAM_CREATION_ERROR);
		c->wtCand = -1;
		return 0;
	}
	if ((signal != H3WT_BIDI_SIGNAL) || (session != (UINT64)c->wtConnect))
	{
		WLog_WARN(TAG,
		          "WebTransport: stream %" PRId64 " is not for this session (signal 0x%" PRIx64
		          ", session %" PRIu64 ")",
		          stream_id, signal, session);
		(void)ngtcp2_conn_shutdown_stream(conn, 0, stream_id, H3_STREAM_CREATION_ERROR);
		c->wtCand = -1;
		return 0;
	}

	/* the header is ours: its bytes go back to flow control now, RDP's when RDP reads them */
	(void)ngtcp2_conn_extend_max_stream_offset(conn, stream_id, hdr);
	ngtcp2_conn_extend_max_offset(conn, hdr);
	c->wtCand = -1;
	EnterCriticalSection(&c->lock);
	c->sid = stream_id;
	int rc = quic_conn_rx_append(c, &c->wtHead[hdr], c->wtHeadLen - hdr, FALSE);
	if (rc == 0)
		rc = quic_conn_rx_append(c, &data[take], len - take, fin);
	LeaveCriticalSection(&c->lock);
	return rc;
}

static int quic_wt_recv(ngtcp2_conn* conn, rdpQuicConn* c, uint32_t flags, int64_t stream_id,
                        const uint8_t* data, size_t datalen)
{
	const BOOL fin = (flags & NGTCP2_STREAM_DATA_FLAG_FIN) != 0;
	if (stream_id == c->wtCand)
		return quic_wt_candidate_data(conn, c, stream_id, data, datalen, fin);

	/* everything else is read here at once: give its credit back at once */
	(void)ngtcp2_conn_extend_max_stream_offset(conn, stream_id, datalen);
	ngtcp2_conn_extend_max_offset(conn, datalen);
	if (stream_id == c->wtConnect)
		return quic_wt_connect_data(c, data, datalen, fin);
	return 0; /* the browser's control and QPACK streams: nothing we need */
}

static int quic_cb_stream_reset(WINPR_ATTR_UNUSED ngtcp2_conn* conn, int64_t stream_id,
                                WINPR_ATTR_UNUSED uint64_t final_size, uint64_t app_error_code,
                                void* user_data, WINPR_ATTR_UNUSED void* stream_user_data)
{
	rdpQuicConn* c = user_data;
	if (!quic_conn_h3(c))
		return 0;
	if (stream_id == c->wtConnect)
		quic_wt_end(c, "WebTransport: the browser reset the session (error 0x%" PRIx64 ")",
		            app_error_code);
	else if (stream_id == c->sid)
		quic_wt_end(c, "WebTransport: the browser reset the RDP stream (error 0x%" PRIx64 ")",
		            app_error_code);
	return 0;
}

static int quic_cb_recv_stream_data(ngtcp2_conn* conn, uint32_t flags, int64_t stream_id,
                                    WINPR_ATTR_UNUSED uint64_t offset, const uint8_t* data,
                                    size_t datalen, void* user_data,
                                    WINPR_ATTR_UNUSED void* stream_user_data)
{
	rdpQuicConn* c = user_data;

	/* sid is written on this thread only: reading it here needs no lock */
	if ((stream_id != c->sid) && quic_conn_h3(c))
		return quic_wt_recv(conn, c, flags, stream_id, data, datalen);

	int rc = 0;
	EnterCriticalSection(&c->lock);
	if (stream_id == c->sid)
		rc = quic_conn_rx_append(c, data, datalen, (flags & NGTCP2_STREAM_DATA_FLAG_FIN) != 0);
	LeaveCriticalSection(&c->lock);
	/* flow control credit is given back when RDP has read the bytes (quic_layer_read) */
	if ((rc == 0) && (stream_id == c->sid) && (flags & NGTCP2_STREAM_DATA_FLAG_FIN) &&
	    quic_conn_h3(c))
		quic_wt_end(c, "WebTransport: the browser ended the RDP stream");
	return rc;
}

static int quic_cb_acked_stream_data_offset(WINPR_ATTR_UNUSED ngtcp2_conn* conn, int64_t stream_id,
                                            uint64_t offset, uint64_t datalen, void* user_data,
                                            WINPR_ATTR_UNUSED void* stream_user_data)
{
	rdpQuicConn* c = user_data;

	EnterCriticalSection(&c->lock);
	if (stream_id == c->sid)
	{
		const UINT64 end = offset + datalen;
		if (end > c->txAcked)
			c->txAcked = end;
		/* free the chunks ngtcp2 no longer points into */
		while (c->txHead && (c->txHeadOffset + c->txHead->len <= c->txAcked) &&
		       ((c->txHead != c->txTail) || (c->txHead->len == QUIC_CHUNK)))
		{
			quicChunk* next = c->txHead->next;
			c->txHeadOffset += c->txHead->len;
			free(c->txHead);
			c->txHead = next;
			if (!next)
				c->txTail = nullptr;
		}
		if (c->txEnd - c->txAcked < QUIC_TX_LIMIT)
			(void)SetEvent(c->writeEvent);
	}
	LeaveCriticalSection(&c->lock);
	return 0;
}

static int quic_cb_extend_max_stream_data(WINPR_ATTR_UNUSED ngtcp2_conn* conn,
                                          WINPR_ATTR_UNUSED int64_t stream_id,
                                          WINPR_ATTR_UNUSED uint64_t max_data, void* user_data,
                                          WINPR_ATTR_UNUSED void* stream_user_data)
{
	rdpQuicConn* c = user_data;
	c->blocked = FALSE;
	return 0;
}

/* client: a token of the server's for a next connection */
static int quic_cb_new_token(WINPR_ATTR_UNUSED ngtcp2_conn* conn, const uint8_t* token,
                             size_t tokenlen, void* user_data)
{
	rdpQuicConn* c = user_data;
	if (!quicticket_is(token, tokenlen))
		return 0;
	EnterCriticalSection(&c->lock);
	if (c->nTickets < ARRAYSIZE(c->tickets))
		memcpy(c->tickets[c->nTickets++], token, tokenlen);
	quic_conn_keep_tickets(c);
	LeaveCriticalSection(&c->lock);
	return 0;
}

static void quic_callbacks(ngtcp2_callbacks* cb, BOOL server)
{
	memset(cb, 0, sizeof(*cb));
	if (server)
		cb->recv_client_initial = ngtcp2_crypto_recv_client_initial_cb;
	else
	{
		cb->client_initial = ngtcp2_crypto_client_initial_cb;
		cb->recv_retry = ngtcp2_crypto_recv_retry_cb;
		cb->recv_new_token = quic_cb_new_token;
	}
	cb->recv_crypto_data = ngtcp2_crypto_recv_crypto_data_cb;
	cb->encrypt = ngtcp2_crypto_encrypt_cb;
	cb->decrypt = ngtcp2_crypto_decrypt_cb;
	cb->hp_mask = ngtcp2_crypto_hp_mask_cb;
	cb->update_key = ngtcp2_crypto_update_key_cb;
	cb->delete_crypto_aead_ctx = ngtcp2_crypto_delete_crypto_aead_ctx_cb;
	cb->delete_crypto_cipher_ctx = ngtcp2_crypto_delete_crypto_cipher_ctx_cb;
	cb->get_path_challenge_data2 = ngtcp2_crypto_get_path_challenge_data2_cb;
	cb->version_negotiation = ngtcp2_crypto_version_negotiation_cb;
	cb->rand = quic_cb_rand;
	cb->get_new_connection_id2 = quic_cb_new_cid;
	cb->remove_connection_id = quic_cb_remove_cid;
	cb->recv_stateless_reset2 = quic_cb_reset;
	cb->handshake_completed = quic_cb_handshake_completed;
	cb->stream_open = quic_cb_stream_open;
	cb->recv_stream_data = quic_cb_recv_stream_data;
	cb->acked_stream_data_offset = quic_cb_acked_stream_data_offset;
	cb->extend_max_stream_data = quic_cb_extend_max_stream_data;
	cb->stream_reset = quic_cb_stream_reset;
}

static void quic_settings(ngtcp2_settings* st, ngtcp2_transport_params* tp, DWORD handshakeTimeout,
                          BYTE cc)
{
	ngtcp2_settings_default(st);
	st->initial_ts = quic_now();
	st->cc_algo = quic_cc_algo(cc);
	if (handshakeTimeout > 0)
		st->handshake_timeout = (UINT64)handshakeTimeout * NGTCP2_MILLISECONDS;

	ngtcp2_transport_params_default(tp);
	tp->initial_max_streams_bidi = 1; /* batch 1: stream 0 only */
	tp->initial_max_streams_uni = 0;
	tp->initial_max_stream_data_bidi_local = QUIC_STREAM_WINDOW;
	tp->initial_max_stream_data_bidi_remote = QUIC_STREAM_WINDOW;
	tp->initial_max_data = QUIC_CONN_WINDOW;
	tp->max_idle_timeout = QUIC_IDLE_TIMEOUT;
}

/* ------------------------------------------------------------------------------------------ */
/* the engine: one UDP socket, one I/O thread                                                  */
/* ------------------------------------------------------------------------------------------ */

/* ICMP "port unreachable" for an earlier datagram: Linux and macOS say ECONNREFUSED, Windows
 * says WSAECONNRESET (and reports it on a later recvfrom, also on a server socket) */
static BOOL quic_is_refused(int err)
{
	return (err == WSAECONNREFUSED) || (err == WSAECONNRESET);
}

/* A client's socket error, once its connection is up: an ICMP error for an earlier datagram (port,
 * host or network unreachable, a route that flaps on a mesh VPN, a server port closed for a
 * moment) comes back as the error of a later send or receive on a connected socket. Before the
 * handshake it means nothing answers there, and the client gives up at once (TCP fallback). Once
 * the connection is up it costs that one datagram, which QUIC resends: ICMP errors are soft ([RFC
 * 8085] 5.2), TCP carries on through them too, and the idle timeout ends a path that stays
 * broken. Dropping the connection there left the client silent, without a word in its log, until
 * the server's idle timeout closed it 30 s later. TRUE: carry on. */
static BOOL quic_client_error_is_soft(quicEngine* e, int err)
{
	if (e->server || (e->nconns == 0) || !e->conns[0]->handshakeDone)
		return FALSE;
	if (e->softErrors++ == 0)
		WLog_INFO(TAG,
		          "UDP: the network reported error %d for a datagram; the QUIC connection "
		          "carries on (QUIC resends what was lost)",
		          err);
	else
		WLog_DBG(TAG, "UDP: network error %d, carried on (%" PRIu32 " so far)", err, e->softErrors);
	return TRUE;
}

static void quic_engine_send(quicEngine* e, const ngtcp2_path* path, const uint8_t* buf, size_t len)
{
	if (quic_lose())
		return;
	const int n = WINPR_ASSERTING_INT_CAST(int, len);
	int rc = 0;
	if (e->relay)
	{
		BYTE message[UDPOTHER_HEADER + QUIC_PKT];
		if ((len > QUIC_PKT) || !udpother_encode(message, (const struct sockaddr*)path->remote.addr,
		                                         (size_t)path->remote.addrlen))
			return;
		memcpy(&message[UDPOTHER_HEADER], buf, len);
		rc = _send(e->sock, (const char*)message, n + UDPOTHER_HEADER, MSG_NOSIGNAL);
		if (rc != n + UDPOTHER_HEADER)
			WLog_DBG(TAG, "relay send of %d bytes: %d (error %d)", n, rc, WSAGetLastError());
		return;
	}
	if (e->server)
		rc = _sendto(e->sock, (const char*)buf, n, 0, path->remote.addr,
		             WINPR_ASSERTING_INT_CAST(int, path->remote.addrlen));
	else
		rc = _send(e->sock, (const char*)buf, n, 0);
	if (rc == n)
		return;
	const int err = WSAGetLastError();
	/* a connected client socket reports the ICMP "port unreachable" of an earlier datagram on
	 * the next send or receive: nothing listens there, so give up now (the caller falls back to
	 * TCP) instead of after the handshake timeout */
	if (!e->server && (rc < 0) && quic_is_refused(err) && (e->nconns > 0) &&
	    !quic_client_error_is_soft(e, err))
	{
		WLog_DBG(TAG, "UDP: connection refused (ICMP port unreachable)");
		quic_conn_set_closed_why(e->conns[0], "QUIC: nothing listens on the server's UDP port "
		                                      "(ICMP port unreachable)");
		return;
	}
	/* a lost datagram is QUIC's business (it retransmits); only say so when tracing */
	WLog_DBG(TAG, "UDP send of %d bytes: %d (error %d)", n, rc, err);
}

/* send what the connection has: stream 0 data, ACKs, probes. FALSE: the connection is broken */
static BOOL quic_conn_flush(quicEngine* e, rdpQuicConn* c, UINT64 ts)
{
	uint8_t buf[QUIC_PKT];
	ngtcp2_path_storage ps;
	ngtcp2_pkt_info pi = WINPR_C_ARRAY_INIT;
	ngtcp2_path_storage_zero(&ps);

	const size_t quantum = ngtcp2_conn_get_send_quantum2(c->conn);
	size_t sent = 0;
	c->blocked = FALSE;

	for (size_t x = 0; x < c->nside; x++)
		c->side[x].skip = FALSE;

	while (sent < quantum)
	{
		int64_t sid = -1;
		ngtcp2_vec vec = WINPR_C_ARRAY_INIT;
		size_t vcnt = 0;
		uint32_t wflags = NGTCP2_WRITE_STREAM_FLAG_MORE;

		/* WebTransport's small streams (SETTINGS, the answer) before RDP's */
		size_t side = SIZE_MAX;
		for (size_t x = 0; x < c->nside; x++)
		{
			if (!c->side[x].skip &&
			    ((c->side[x].sent < c->side[x].len) || (c->side[x].fin && !c->side[x].finSent)))
			{
				side = x;
				break;
			}
		}
		if (side != SIZE_MAX)
		{
			sid = c->side[side].sid;
			vec.base = &c->side[side].data[c->side[side].sent];
			vec.len = c->side[side].len - c->side[side].sent;
			vcnt = (vec.len > 0) ? 1 : 0;
			if (c->side[side].fin)
				wflags |= NGTCP2_WRITE_STREAM_FLAG_FIN;
		}

		EnterCriticalSection(&c->lock);
		if ((side == SIZE_MAX) && (c->sid >= 0) && !c->blocked && (c->txSent < c->txEnd))
		{
			UINT64 off = c->txHeadOffset;
			for (quicChunk* k = c->txHead; k; k = k->next)
			{
				if (c->txSent < off + k->len)
				{
					vec.base = &k->data[c->txSent - off];
					vec.len = (size_t)(off + k->len - c->txSent);
					vcnt = 1;
					sid = c->sid;
					break;
				}
				off += k->len;
			}
		}
		const BOOL fin = (side == SIZE_MAX) && (c->sid >= 0) && !c->blocked && c->txFin &&
		                 !c->txFinSent && (c->txSent == c->txEnd);
		LeaveCriticalSection(&c->lock);
		if (fin)
		{
			sid = c->sid;
			wflags |= NGTCP2_WRITE_STREAM_FLAG_FIN;
		}

		ngtcp2_ssize ndatalen = -1;
		const ngtcp2_ssize n =
		    ngtcp2_conn_writev_stream(c->conn, &ps.path, &pi, buf, sizeof(buf), &ndatalen, wflags,
		                              sid, vcnt ? &vec : nullptr, vcnt, ts);
		if ((side != SIZE_MAX) && (ndatalen >= 0))
		{
			c->side[side].sent += (size_t)ndatalen;
			if (c->side[side].fin && (c->side[side].sent == c->side[side].len))
				c->side[side].finSent = TRUE;
		}
		else if (fin && (ndatalen >= 0))
			c->txFinSent = TRUE;
		else if ((sid >= 0) && (ndatalen > 0))
		{
			EnterCriticalSection(&c->lock);
			c->txSent += (UINT64)ndatalen;
			LeaveCriticalSection(&c->lock);
		}
		if (n < 0)
		{
			if (n == NGTCP2_ERR_WRITE_MORE)
				continue;
			if (side != SIZE_MAX)
			{
				if (n == NGTCP2_ERR_STREAM_DATA_BLOCKED)
					c->side[side].skip = TRUE; /* the next flush tries again */
				else if ((n == NGTCP2_ERR_STREAM_SHUT_WR) || (n == NGTCP2_ERR_STREAM_NOT_FOUND))
				{
					/* the browser reset it: nothing more to send there */
					c->side[side].sent = c->side[side].len;
					c->side[side].finSent = TRUE;
				}
				else
				{
					WLog_ERR(TAG, "ngtcp2_conn_writev_stream: %s", ngtcp2_strerror((int)n));
					return FALSE;
				}
				continue;
			}
			if ((sid >= 0) &&
			    ((n == NGTCP2_ERR_STREAM_DATA_BLOCKED) || (n == NGTCP2_ERR_STREAM_SHUT_WR) ||
			     (fin && (n == NGTCP2_ERR_STREAM_NOT_FOUND))))
			{
				c->blocked = TRUE;
				continue;
			}
			WLog_ERR(TAG, "ngtcp2_conn_writev_stream: %s", ngtcp2_strerror((int)n));
			return FALSE;
		}
		if (n == 0)
			break;
		quic_engine_send(e, &ps.path, buf, (size_t)n);
		sent += (size_t)n;
	}
	ngtcp2_conn_update_pkt_tx_time(c->conn, ts);
	return TRUE;
}

static void quic_conn_send_close(quicEngine* e, rdpQuicConn* c, int liberr)
{
	if (c->closeSent || !c->conn)
		return;
	c->closeSent = TRUE;

	uint8_t buf[QUIC_PKT];
	ngtcp2_path_storage ps;
	ngtcp2_pkt_info pi = WINPR_C_ARRAY_INIT;
	ngtcp2_ccerr ccerr;
	ngtcp2_path_storage_zero(&ps);
	ngtcp2_ccerr_default(&ccerr);
	EnterCriticalSection(&c->lock);
	const UINT64 appError = c->closeError;
	LeaveCriticalSection(&c->lock);
	if (liberr != 0)
		ngtcp2_ccerr_set_liberr(&ccerr, liberr, nullptr, 0);
	else if (appError != 0)
		ngtcp2_ccerr_set_application_error(&ccerr, appError, nullptr, 0);
	const ngtcp2_ssize n = ngtcp2_conn_write_connection_close(c->conn, &ps.path, &pi, buf,
	                                                          sizeof(buf), &ccerr, quic_now());
	/* nothing retransmits a CONNECTION_CLOSE, and the sender goes away: one lost datagram would
	 * leave the peer waiting for its idle timeout (30 s; TestQuic at 3 % loss, kit run
	 * 46720120884). Three copies of the same packet: the first to arrive closes, the others are
	 * duplicates. */
	for (int x = 0; (n > 0) && (x < 3); x++)
		quic_engine_send(e, &ps.path, buf, (size_t)n);
}

static BOOL quic_conn_read(quicEngine* e, rdpQuicConn* c, const struct sockaddr* from, int fromLen,
                           const uint8_t* pkt, size_t len)
{
	ngtcp2_path path = WINPR_C_ARRAY_INIT;
	ngtcp2_pkt_info pi = WINPR_C_ARRAY_INIT;
	path.local.addr = (ngtcp2_sockaddr*)&e->local;
	path.local.addrlen = WINPR_ASSERTING_INT_CAST(ngtcp2_socklen, e->localLen);
	path.remote.addr = (ngtcp2_sockaddr*)from;
	path.remote.addrlen = WINPR_ASSERTING_INT_CAST(ngtcp2_socklen, fromLen);

	const int rv = ngtcp2_conn_read_pkt(c->conn, &path, &pi, pkt, len, quic_now());
	quic_client_test_freeze(e, QUIC_FREEZE_IN_PACKET);
	if (rv == 0)
	{
		/* not the time now: the thread may have stood still since the packet was read */
		c->lastRx = e->lastMark;
		/* 0 for a packet that was thrown away too: anybody can send that */
		ngtcp2_conn_info info = WINPR_C_ARRAY_INIT;
		ngtcp2_conn_get_conn_info2(c->conn, &info);
		EnterCriticalSection(&c->lock);
		memcpy(&c->remote, from, (size_t)fromLen); /* follows the client on migration */
		c->remoteLen = fromLen;
		if (c->rxPackets != info.pkt_recv)
			c->unanswered = 0;
		c->rxPackets = info.pkt_recv;
		LeaveCriticalSection(&c->lock);
		return TRUE;
	}

	if (!c->handshakeDone && ((rv == NGTCP2_ERR_RETRY) || (rv == NGTCP2_ERR_DROP_CONN)))
	{
		/* e.g. the 2nd Initial of a split ClientHello came first: forget it, the client resends */
		WLog_DBG(TAG, "%s before the handshake: state dropped", ngtcp2_strerror(rv));
		c->closeSent = TRUE;
	}
	else if ((rv == NGTCP2_ERR_DRAINING) || (rv == NGTCP2_ERR_CLOSING))
		c->closeSent = TRUE;
	else
	{
		WLog_WARN(TAG, "ngtcp2_conn_read_pkt: %s", ngtcp2_strerror(rv));
		quic_conn_send_close(e, c, rv);
	}
	if (rv == NGTCP2_ERR_DRAINING)
	{
		/* the peer closed it (CONNECTION_CLOSE), maybe with an error code */
		const ngtcp2_ccerr* cc = ngtcp2_conn_get_ccerr(c->conn);
		if (cc && (cc->type == NGTCP2_CCERR_TYPE_APPLICATION) && (cc->error_code != 0))
		{
			EnterCriticalSection(&c->lock);
			c->peerCloseError = cc->error_code;
			LeaveCriticalSection(&c->lock);
		}
		if (!c->resetReceived)
		{
			EnterCriticalSection(&c->lock);
			c->peerClosed = TRUE;
			LeaveCriticalSection(&c->lock);
		}
		if (c->resetReceived)
			quic_conn_set_closed_why(c,
			                         "QUIC: the %s does not know this connection any more (a "
			                         "stateless reset): it was started again",
			                         e->server ? "client" : "server");
		else if (cc && (cc->error_code != 0))
			quic_conn_set_closed_why(c, "QUIC: the %s closed the connection (error 0x%" PRIx64 ")",
			                         e->server ? "client" : "server", cc->error_code);
		else
			quic_conn_set_closed_why(c, "QUIC: the %s closed the connection",
			                         e->server ? "client" : "server");
	}
	else
		quic_conn_set_closed_why(c, "QUIC: %s", ngtcp2_strerror(rv));
	return FALSE;
}

static BOOL quic_cid_equal(const ngtcp2_cid* a, const uint8_t* data, size_t len)
{
	return (a->datalen == len) && (memcmp(a->data, data, len) == 0);
}

static rdpQuicConn* quic_engine_find(quicEngine* e, const uint8_t* dcid, size_t dcidlen)
{
	for (size_t x = 0; x < e->nconns; x++)
	{
		rdpQuicConn* c = e->conns[x];
		if (quic_cid_equal(&c->odcid, dcid, dcidlen))
			return c;
		if (quic_cids_has(&c->scids, dcid, dcidlen))
			return c;
	}
	return nullptr;
}

/* a protocol in an ALPN list (length-prefixed names) */
static BOOL quic_alpn_find(const unsigned char* in, size_t inlen, const char* name,
                           const unsigned char** out, unsigned char* outlen)
{
	const size_t want = strlen(name);
	for (size_t x = 0; x < inlen; x += 1u + in[x])
	{
		if ((in[x] == want) && (x + 1u + want <= inlen) && (memcmp(&in[x + 1], name, want) == 0))
		{
			*out = &in[x + 1];
			*outlen = (unsigned char)want;
			return TRUE;
		}
	}
	return FALSE;
}

/* rdp-quic/1 (our client); with /quic-web also h3 (a browser) */
static int quic_alpn_select(WINPR_ATTR_UNUSED SSL* ssl, const unsigned char** out,
                            unsigned char* outlen, const unsigned char* in, unsigned int inlen,
                            void* arg)
{
	const quicEngine* e = arg;
	if (quic_alpn_find(in, inlen, QUIC_ALPN_NAME, out, outlen))
		return SSL_TLSEXT_ERR_OK;
	if (e && e->wtOrigins && quic_alpn_find(in, inlen, H3WT_ALPN, out, outlen))
		return SSL_TLSEXT_ERR_OK;
	return SSL_TLSEXT_ERR_ALERT_FATAL;
}

/* Browsers take a self-signed certificate for WebTransport only when the page pins its SHA-256
 * (serverCertificateHashes), and only ECDSA P-256 valid for at most 14 days: a certificate the
 * system trusts is the other way, and a CA the user installed is refused for WebTransport
 * (Chromium 156: "certificate unknown"). With a folder (FreeRDP_QuicWebTransportCertDir) they
 * come from its chain, a year ahead (wtcerts.h), the same list across restarts, which the page
 * pins whole. Without one, one certificate per process, a new one a day before it ends. Either
 * way one for the whole process, so every listener (IPv4, IPv6) shows the same. */
static INIT_ONCE quicWtOnce = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION quicWtLock;
static wtCertChain quicWtChain;   /* the folder's chain, or this process's one certificate */
static char* quicWtDir = nullptr; /* the folder; nullptr: one certificate per process */
static UINT64 quicWtCheckAt = 0;  /* GetTickCount64() of the next look at the folder */
static BOOL quicWtLooked = FALSE; /* the chain was only read (quic_wt_refresh) */

#define QUIC_WT_CHECK_MS (3600ULL * 1000) /* the folder is looked at hourly */
#define QUIC_WT_MARGIN_S (24LL * 3600)    /* a certificate with less left is replaced */

static BOOL CALLBACK quic_wt_once(WINPR_ATTR_UNUSED PINIT_ONCE once, WINPR_ATTR_UNUSED PVOID param,
                                  WINPR_ATTR_UNUSED PVOID* context)
{
	return InitializeCriticalSectionAndSpinCount(&quicWtLock, 4000);
}

static BOOL quic_wt_same(const wtCertChain* a, const wtCertChain* b)
{
	if (a->n != b->n)
		return FALSE;
	for (size_t x = 0; x < a->n; x++)
	{
		if (memcmp(a->c[x].hash, b->c[x].hash, sizeof(a->c[x].hash)) != 0)
			return FALSE;
	}
	return TRUE;
}

static void quic_wt_log(INT64 now)
{
	const wtCert* cur = wtcerts_current(&quicWtChain, now);
	char hex[2 * sizeof(cur->hash) + 1] = WINPR_C_ARRAY_INIT;
	for (size_t x = 0; cur && (x < sizeof(cur->hash)); x++)
		(void)_snprintf(&hex[2 * x], 3, "%02x", cur->hash[x]);
	if (quicWtDir)
		WLog_INFO(TAG,
		          "WebTransport: the browsers' certificates in %s: %" PRIuz
		          ", a year ahead, renewed by themselves; the pages pin the whole list (%s "
		          "there, or the server tells it in a session); the one now: SHA-256 %s",
		          quicWtDir, quicWtChain.n, WTCERTS_HASHES_FILE, hex);
	else
		WLog_INFO(TAG,
		          "WebTransport: the browsers' certificate (ECDSA P-256, 13 days), SHA-256 %s: the "
		          "page pins this hash; a new one at each start and every 12 days (no folder to "
		          "keep them in)",
		          hex);
}

/* under quicWtLock: the chain fresh enough for a handshake now. look: a server at the door makes
 * nothing in the user's folder, it shows what is there; without a certificate there a browser waits
 * until the desktop is open */
static BOOL quic_wt_refresh(BOOL look)
{
	const INT64 now = (INT64)time(nullptr);
	const wtCert* cur = wtcerts_current(&quicWtChain, now);
	if (look && quicWtDir)
	{
		if (!cur)
		{
			(void)wtcerts_look(quicWtDir, now, &quicWtChain);
			quicWtLooked = TRUE;
		}
		return wtcerts_current(&quicWtChain, now) != nullptr;
	}
	if (cur && !quicWtLooked && (GetTickCount64() < quicWtCheckAt) &&
	    (cur->notAfter > now + QUIC_WT_MARGIN_S))
		return TRUE;

	BOOL changed = FALSE;
	if (quicWtDir)
	{
		wtCertChain fresh = WINPR_C_ARRAY_INIT;
		if (wtcerts_ensure(quicWtDir, now, &fresh))
		{
			changed = !quic_wt_same(&fresh, &quicWtChain);
			wtcerts_free(&quicWtChain);
			quicWtChain = fresh;
		}
		else
		{
			wtcerts_free(&fresh);
			WLog_ERR(TAG, "WebTransport: no certificate in %s: one for this process only",
			         quicWtDir);
			free(quicWtDir);
			quicWtDir = nullptr;
		}
	}
	if (!quicWtDir && (!cur || (cur->notAfter <= now + QUIC_WT_MARGIN_S)))
	{
		wtCert c = WINPR_C_ARRAY_INIT;
		if (wtcerts_make(now - 60, &c.cert, &c.key))
		{
			wtcerts_free(&quicWtChain);
			quicWtChain.c[0] = c;
			quicWtChain.n = 1;
			unsigned int len = 0;
			(void)X509_digest(c.cert, EVP_sha256(), quicWtChain.c[0].hash, &len);
			quicWtChain.c[0].notBefore = now - 60;
			quicWtChain.c[0].notAfter = now - 60 + WTCERTS_VALID_S;
			changed = TRUE;
		}
	}
	quicWtCheckAt = GetTickCount64() + QUIC_WT_CHECK_MS;
	quicWtLooked = FALSE;
	if (changed)
		quic_wt_log(now);
	return wtcerts_current(&quicWtChain, now) != nullptr;
}

/* the certificate a browser gets now (new references); dir: the folder, once per process */
static BOOL quic_wt_cert_get(const char* dir, BOOL look, X509** cert, EVP_PKEY** key)
{
	if (!InitOnceExecuteOnce(&quicWtOnce, quic_wt_once, nullptr, nullptr))
		return FALSE;
	BOOL ok = FALSE;
	EnterCriticalSection(&quicWtLock);
	if (dir && dir[0] && !quicWtDir && (quicWtChain.n == 0))
		quicWtDir = _strdup(dir);
	const wtCert* c =
	    quic_wt_refresh(look) ? wtcerts_current(&quicWtChain, (INT64)time(nullptr)) : nullptr;
	if (c && (X509_up_ref(c->cert) == 1))
	{
		if (EVP_PKEY_up_ref(c->key) == 1)
		{
			*cert = c->cert;
			*key = c->key;
			ok = TRUE;
		}
		else
			X509_free(c->cert);
	}
	LeaveCriticalSection(&quicWtLock);
	return ok;
}

/* a client that offers h3 and not rdp-quic/1 is a browser: it gets the ECDSA certificate */
static int quic_client_hello(SSL* ssl, int* al, void* arg)
{
	const quicEngine* e = arg;
	const unsigned char* ext = nullptr;
	size_t n = 0;
	if (!SSL_client_hello_get0_ext(ssl, TLSEXT_TYPE_application_layer_protocol_negotiation, &ext,
	                               &n) ||
	    (n < 2))
		return SSL_CLIENT_HELLO_SUCCESS;
	const size_t listLen = MIN(n - 2, ((size_t)ext[0] << 8) | ext[1]);
	const unsigned char* o = nullptr;
	unsigned char ol = 0;
	if (quic_alpn_find(&ext[2], listLen, QUIC_ALPN_NAME, &o, &ol) ||
	    !quic_alpn_find(&ext[2], listLen, H3WT_ALPN, &o, &ol))
		return SSL_CLIENT_HELLO_SUCCESS; /* our client: the server certificate */

	X509* cert = nullptr;
	EVP_PKEY* key = nullptr;
	const BOOL ok = quic_wt_cert_get(nullptr, quic_engine_at_door(e), &cert, &key);
	if (ok)
		SSL_certs_clear(ssl);
	const BOOL used =
	    ok && (SSL_use_certificate(ssl, cert) == 1) && (SSL_use_PrivateKey(ssl, key) == 1);
	X509_free(cert);
	EVP_PKEY_free(key);
	if (!used)
	{
		*al = SSL_AD_INTERNAL_ERROR;
		return SSL_CLIENT_HELLO_ERROR;
	}
	return SSL_CLIENT_HELLO_SUCCESS;
}

static BOOL quic_conn_init_tls(quicEngine* e, rdpQuicConn* c, const char* sni)
{
	c->ref.get_conn = quic_get_conn;
	c->ref.user_data = c;
	c->ssl = SSL_new(e->sslCtx);
	if (!c->ssl)
		return FALSE;
	if (ngtcp2_crypto_ossl_ctx_new(&c->octx, c->ssl) != 0)
		return FALSE;
	SSL_set_app_data(c->ssl, &c->ref);
	if (e->server)
	{
		SSL_set_accept_state(c->ssl);
		if (ngtcp2_crypto_ossl_configure_server_session(c->ssl) != 0)
			return FALSE;
	}
	else
	{
		SSL_set_connect_state(c->ssl);
		if (SSL_set_alpn_protos(c->ssl, quic_alpn, sizeof(quic_alpn) - 1) != 0)
			return FALSE;
		if (sni && (SSL_set_tlsext_host_name(c->ssl, sni) != 1))
			return FALSE;
		if (ngtcp2_crypto_ossl_configure_client_session(c->ssl) != 0)
			return FALSE;
	}
	ngtcp2_conn_set_tls_native_handle(c->conn, c->octx);
	ngtcp2_conn_set_keep_alive_timeout(c->conn, QUIC_KEEP_ALIVE);
	return TRUE;
}

/* The answer to the first packet of a client the server does not take: the client goes to TCP at
 * once. Nothing is kept for it. */
static void quic_engine_refuse(quicEngine* e, const struct sockaddr* from, int fromLen,
                               const ngtcp2_pkt_hd* hd, uint64_t code, const char* reason)
{
	if (quic_lose())
		return;
	BYTE message[UDPOTHER_HEADER + QUIC_PKT];
	const ngtcp2_ssize n = ngtcp2_crypto_write_connection_close(
	    &message[UDPOTHER_HEADER], QUIC_PKT, hd->version, &hd->scid, &hd->dcid, code,
	    (const uint8_t*)reason, strlen(reason));
	if ((n <= 0) || !udpother_encode(message, from, (size_t)fromLen))
		return;
	message[0] = UDPOTHER_ANSWER_ONLY; /* whoever sent this is no client of ours */
	if (_send(e->sock, (const char*)message, WINPR_ASSERTING_INT_CAST(int, UDPOTHER_HEADER + n),
	          MSG_NOSIGNAL) < 0)
		WLog_DBG(TAG, "relay send of a refusal: error %d", WSAGetLastError());
	else
		WLog_INFO(TAG, "a new QUIC client is refused: %s", reason);
}

/* The client waits for the next server: the relay keeps its first packet until that one is there.
 * FALSE when this relay keeps none (an older session manager, or no next server to expect). */
static BOOL quic_engine_give_back(quicEngine* e, const struct sockaddr* from, int fromLen,
                                  const uint8_t* pkt, size_t len)
{
	BYTE message[UDPOTHER_HEADER + QUIC_PKT];
	if (!e->relayKeeps || (len > QUIC_PKT) || !udpother_encode(message, from, (size_t)fromLen))
		return FALSE;
	message[0] = UDPOTHER_KEEP;
	memcpy(&message[UDPOTHER_HEADER], pkt, len);
	return _send(e->sock, (const char*)message,
	             WINPR_ASSERTING_INT_CAST(int, UDPOTHER_HEADER + len), MSG_NOSIGNAL) >= 0;
}

static BOOL quic_is_retry_token(const ngtcp2_pkt_hd* hd)
{
	return hd->token && (hd->tokenlen > 0) && (hd->token[0] == NGTCP2_CRYPTO_TOKEN_MAGIC_RETRY2);
}

/* At the door a client proves its address first (RFC 9000 8.1.2): its first packet is answered with
 * a token that names the address, smaller than the question, and nothing is kept until the client
 * comes again with it. Its next packets go to the ID we name here, so that ID says again which
 * congestion control the client named in its own (quic_cid_cc). */
static void quic_engine_send_retry(quicEngine* e, const struct sockaddr* from, int fromLen,
                                   const ngtcp2_pkt_hd* hd)
{
	if (quic_lose())
		return;
	ngtcp2_cid scid = WINPR_C_ARRAY_INIT;
	scid.datalen = QUIC_SCID_LEN;
	if (RAND_bytes(scid.data, QUIC_SCID_LEN) != 1)
		return;
	scid.data[0] = QUIC_SCID_FIRST;
	const int asked = quic_cid_cc(hd->dcid.data, hd->dcid.datalen);
	if (asked >= 0)
		quic_cid_set_cc(&scid, (BYTE)asked);

	uint8_t token[NGTCP2_CRYPTO_MAX_RETRY_TOKENLEN2] = WINPR_C_ARRAY_INIT;
	const ngtcp2_ssize tokenlen = ngtcp2_crypto_generate_retry_token2(
	    token, e->retrySecret, sizeof(e->retrySecret), hd->version, (const ngtcp2_sockaddr*)from,
	    WINPR_ASSERTING_INT_CAST(ngtcp2_socklen, fromLen), &scid, &hd->dcid, quic_now());
	if (tokenlen <= 0)
		return;
	BYTE message[UDPOTHER_HEADER + QUIC_PKT];
	const ngtcp2_ssize n = ngtcp2_crypto_write_retry(
	    &message[UDPOTHER_HEADER], QUIC_PKT, hd->version, &hd->scid, &scid, &hd->dcid, token,
	    WINPR_ASSERTING_INT_CAST(size_t, tokenlen));
	if ((n <= 0) || !udpother_encode(message, from, (size_t)fromLen))
		return;
	message[0] = UDPOTHER_ANSWER_ONLY; /* whoever sent this is no client of ours yet */
	if (_send(e->sock, (const char*)message, WINPR_ASSERTING_INT_CAST(int, UDPOTHER_HEADER + n),
	          MSG_NOSIGNAL) < 0)
		WLog_DBG(TAG, "relay send of a retry: error %d", WSAGetLastError());
}

static void quic_engine_accept_new(quicEngine* e, const struct sockaddr* from, int fromLen,
                                   const uint8_t* pkt, size_t len)
{
	ngtcp2_pkt_hd hd = WINPR_C_ARRAY_INIT;
	if (ngtcp2_accept(&hd, pkt, len) != 0)
		return;
	/* ngtcp2 takes version 2 too; we offer version 1 only, as everything beside us that reads a
	 * packet's head expects */
	if (hd.version != NGTCP2_PROTO_VER_V1)
		return;
	const LONG gate = e->gate ? InterlockedCompareExchange(e->gate, 0, 0) : 0;
	if ((gate & QUIC_GATE_HOLD) != 0)
	{
		if (!quic_engine_give_back(e, from, fromLen, pkt, len))
			quic_engine_refuse(e, from, fromLen, &hd, NGTCP2_CONNECTION_REFUSED,
			                   "the server's desktop ends");
		return;
	}
	/* also when the desktop opened between a client's Retry and its answer */
	const BOOL proven = e->gate && quic_is_retry_token(&hd);
	ngtcp2_cid odcid = hd.dcid;
	if (proven)
	{
		if (ngtcp2_crypto_verify_retry_token2(
		        &odcid, hd.token, hd.tokenlen, e->retrySecret, sizeof(e->retrySecret), hd.version,
		        (const ngtcp2_sockaddr*)from, WINPR_ASSERTING_INT_CAST(ngtcp2_socklen, fromLen),
		        &hd.dcid, QUIC_RETRY_VALID, quic_now()) != 0)
		{
			quic_engine_refuse(e, from, fromLen, &hd, NGTCP2_INVALID_TOKEN,
			                   "the token is not valid here");
			return;
		}
	}
	else if ((gate & QUIC_GATE_DOOR) != 0)
	{
		quic_engine_send_retry(e, from, fromLen, &hd);
		return;
	}
	if (((gate & QUIC_GATE_DOOR) != 0) && (e->nconns >= QUIC_DOOR_CONNS))
	{
		quic_engine_refuse(e, from, fromLen, &hd, NGTCP2_CONNECTION_REFUSED,
		                   "too many clients wait for a login");
		return;
	}
	if (e->nconns >= QUIC_MAX_CONNS)
	{
		WLog_WARN(TAG, "%u QUIC connections: a new one is refused", QUIC_MAX_CONNS);
		return;
	}

	rdpQuicConn* c = quic_conn_new(e);
	if (!c)
		return;
	memcpy(&c->remote, from, (size_t)fromLen);
	c->remoteLen = fromLen;
	c->odcid = hd.dcid;

	c->cc = e->cc;
	const int asked = quic_cid_cc(hd.dcid.data, hd.dcid.datalen);
	if (asked > QUIC_CC_OPEN)
	{
		if (quic_cc_name(asked))
		{
			c->cc.code = (BYTE)asked;
			c->cc.from = "the client named it";
		}
		else
			WLog_WARN(
			    TAG,
			    "a client named congestion control %d, not known here: this server sends with "
			    "%s (%s), which it will refuse",
			    asked, quic_cc_name(c->cc.code), c->cc.from);
	}

	ngtcp2_cid scid = WINPR_C_ARRAY_INIT;
	scid.datalen = QUIC_SCID_LEN;
	if (RAND_bytes(scid.data, QUIC_SCID_LEN) != 1)
		goto fail;
	scid.data[0] = QUIC_SCID_FIRST;
	quic_cid_set_cc(&scid, c->cc.code); /* what we send with, for the client to check */
	if (!quic_cids_add(&c->scids, &scid))
		goto fail;

	ngtcp2_path path = WINPR_C_ARRAY_INIT;
	path.local.addr = (ngtcp2_sockaddr*)&e->local;
	path.local.addrlen = WINPR_ASSERTING_INT_CAST(ngtcp2_socklen, e->localLen);
	path.remote.addr = (ngtcp2_sockaddr*)&c->remote;
	path.remote.addrlen = WINPR_ASSERTING_INT_CAST(ngtcp2_socklen, fromLen);

	ngtcp2_callbacks cb;
	ngtcp2_settings st;
	ngtcp2_transport_params tp;
	quic_callbacks(&cb, TRUE);
	quic_settings(&st, &tp, 10000, c->cc.code);
	if (e->wtOrigins)
	{
		/* set before ALPN tells a browser from our client: every connection may be one. A browser
		 * opens the CONNECT stream and the session's stream, and its control and two QPACK
		 * streams; HTTP/3 datagrams must be allowed (RDP sends none) */
		tp.initial_max_streams_bidi = 2;
		tp.initial_max_streams_uni = 4;
		tp.initial_max_stream_data_uni = 64u * 1024u;
		tp.max_datagram_frame_size = 65535;
	}
	tp.original_dcid = odcid;
	tp.original_dcid_present = 1;
	if (proven)
	{
		tp.retry_scid = hd.dcid;
		tp.retry_scid_present = 1;
		st.token = hd.token;
		st.tokenlen = hd.tokenlen;
		st.token_type = NGTCP2_TOKEN_TYPE_RETRY;
	}
	/* the first connection ID's token; the later ones carry theirs (quic_cb_new_cid) */
	if (ngtcp2_crypto_generate_stateless_reset_token(tp.stateless_reset_token, e->resetSecret,
	                                                 sizeof(e->resetSecret), &scid) != 0)
		goto fail;
	tp.stateless_reset_token_present = 1;

	if (ngtcp2_conn_server_new(&c->conn, &hd.scid, &scid, &path, hd.version, &cb, &st, &tp, nullptr,
	                           c) != 0)
		goto fail;
	if (!quic_conn_init_tls(e, c, nullptr))
		goto fail;

	EnterCriticalSection(&e->lock);
	e->conns[e->nconns++] = c;
	LeaveCriticalSection(&e->lock);

	(void)quic_conn_read(e, c, from, fromLen, pkt, len);
	return;

fail:
	WLog_WARN(TAG, "a new QUIC connection could not be set up");
	quic_conn_unref(c);
}

/* a packet for a connection we do not have: a client of the server before us, maybe */
static void quic_engine_send_reset(quicEngine* e, const struct sockaddr* from, int fromLen,
                                   const uint8_t* pkt, size_t len)
{
	/* through the relay only: a socket of our own has no key that outlives us yet */
	if (!e->resetKeyed || !e->relay || quic_lose())
		return;
	BYTE message[UDPOTHER_HEADER + QUIC_RESET_MAX];
	const size_t n = quic_reset_answer(&e->resetLimit, e->resetSecret, from, GetTickCount64(), pkt,
	                                   len, &message[UDPOTHER_HEADER]);
	if ((n == 0) || !udpother_encode(message, from, (size_t)fromLen))
		return;
	message[0] = UDPOTHER_ANSWER_ONLY; /* whoever sent this is no client of ours */
	if (_send(e->sock, (const char*)message, WINPR_ASSERTING_INT_CAST(int, UDPOTHER_HEADER + n),
	          MSG_NOSIGNAL) < 0)
		WLog_DBG(TAG, "relay send of a stateless reset: error %d", WSAGetLastError());
	else
		WLog_DBG(TAG, "a client goes on with a connection of another time: a stateless reset");
}

/* A client that stood still (a phone app in the background, a laptop asleep) for longer than the
 * idle timeout: the server, which heard nothing, has given the session up. ngtcp2 does not say so:
 * its idle time is max(30 s, 3 x PTO), and the old packets that waited in the socket read as a
 * round trip as long as the sleep (135 s after a sleep of 40 s), those of earlier, shorter sleeps
 * too. A client that ran all the time and heard nothing (a bad link) keeps ngtcp2's rule, and a
 * shorter sleep goes on.
 *
 * The thread can be stopped anywhere, also between two packets. So it marks that it runs before
 * each read of the socket, and a packet counts with the mark before it: wherever it stood still,
 * the next mark is late, and a packet read since the last one has the time from before the sleep.
 */
static void quic_client_mark(quicEngine* e)
{
	if (e->server)
		return;
	const UINT64 now = quic_now_with_sleep();
	const UINT64 lastRx = (e->nconns > 0) ? e->conns[0]->lastRx : 0;
	if ((lastRx != 0) && (now - e->lastMark >= QUIC_STOOD_STILL) &&
	    (now - lastRx >= QUIC_IDLE_TIMEOUT))
		e->overslept = TRUE;
	e->lastMark = now;
}

/* tests only (quic_set_test_freeze): stand still at this place of a pass, long enough for the
 * answers to wait in the socket, then move the clock */
static void quic_client_test_freeze(quicEngine* e, quicTestFreeze where)
{
	if (e->server || (e->nconns == 0) ||
	    (InterlockedCompareExchange(&quic_test_freeze_ms, 0, 0) == 0) ||
	    (InterlockedCompareExchange(&quic_test_where, 0, 0) != (LONG)where))
		return;
	if (where == QUIC_FREEZE_WAITING)
	{
		/* something is sent and not acknowledged yet */
		rdpQuicConn* c = e->conns[0];
		EnterCriticalSection(&c->lock);
		const BOOL waiting = c->txSent > c->txAcked;
		LeaveCriticalSection(&c->lock);
		if (!waiting)
			return;
	}
	Sleep(300);
	(void)InterlockedExchangeAdd(InterlockedCompareExchange(&quic_test_asleep, 0, 0)
	                                 ? &quic_test_slept_ms
	                                 : &quic_test_ahead_ms,
	                             InterlockedExchange(&quic_test_freeze_ms, 0));
}

/* server: a client that logged in gets a ticket for its next connection. The session manager makes
 * it, for this server's user: whichever of the clients that wait for one gets it */
static void quic_engine_ask_tickets(quicEngine* e, rdpQuicConn* c, UINT32 count)
{
	const BYTE ask[UDPOTHER_HEADER] = { UDPOTHER_TICKET };
	for (UINT32 x = 0; x < count; x++)
	{
		if (_send(e->sock, (const char*)ask, sizeof(ask), MSG_NOSIGNAL) == sizeof(ask))
			c->ticketsAsked++;
	}
}

static void quic_engine_give_ticket(quicEngine* e, const BYTE* ticket)
{
	for (size_t x = 0; x < e->nconns; x++)
	{
		rdpQuicConn* c = e->conns[x];
		if (c->ticketsAsked == 0)
			continue;
		c->ticketsAsked--;
		const int rv = ngtcp2_conn_submit_new_token(c->conn, ticket, QUICTICKET_LEN);
		if (rv != 0)
			WLog_WARN(TAG, "ngtcp2_conn_submit_new_token: %s", ngtcp2_strerror(rv));
		return;
	}
}

static void quic_engine_receive(quicEngine* e)
{
	uint8_t buf[65536];
	size_t softErrors = 0;

	for (;;)
	{
		struct sockaddr_storage from = WINPR_C_ARRAY_INIT;
		int fromLen = sizeof(from);
		int n = 0;
		quic_client_mark(e);
		if (e->relay)
		{
			/* a message: the header naming the client, then its datagram */
			n = _recv(e->sock, (char*)buf, sizeof(buf), MSG_DONTWAIT);
			if (n == 0)
			{
				WLog_WARN(TAG, "the relay for RDP over QUIC closed: no new QUIC connections");
				EnterCriticalSection(&e->lock);
				e->relayClosed = TRUE;
				/* the listener's thread looks: this one is to be dropped */
				(void)SetEvent(e->acceptEvent);
				LeaveCriticalSection(&e->lock);
				return;
			}
			if (n < 0)
				return;
			if ((n == UDPOTHER_HEADER) && (buf[0] == UDPOTHER_KEEPS))
				e->relayKeeps = (buf[1] == 1);
			if ((n == UDPOTHER_HEADER + QUICTICKET_LEN) && (buf[0] == UDPOTHER_TICKET) &&
			    quicticket_is(&buf[UDPOTHER_HEADER], QUICTICKET_LEN))
				quic_engine_give_ticket(e, &buf[UDPOTHER_HEADER]);
			size_t len = 0;
			if (((size_t)n <= UDPOTHER_HEADER) || !udpother_decode(buf, (size_t)n, &from, &len))
				continue;
			fromLen = (int)len;
			n -= UDPOTHER_HEADER;
			memmove(buf, &buf[UDPOTHER_HEADER], (size_t)n);
		}
		else
			n = _recvfrom(e->sock, (char*)buf, sizeof(buf), 0, (struct sockaddr*)&from, &fromLen);
		if (n <= 0)
		{
			const int err = (n < 0) ? WSAGetLastError() : 0;
			/* a server socket hears of a client that went away: skip it, read on */
			if (e->server && quic_is_refused(err))
				continue;
			if ((n < 0) && !e->server)
			{
				if ((err != WSAEWOULDBLOCK) && (err != WSAEINTR) && (e->nconns > 0))
				{
					/* the error was for an earlier datagram: read on, the next one may be there
					 * (a bounded number of times: one error per ICMP message) */
					if (quic_client_error_is_soft(e, err))
					{
						if (++softErrors < 64)
							continue;
						return;
					}
					/* nothing listens there (ICMP port unreachable on a connected socket) */
					WLog_DBG(TAG, "UDP receive error %d", err);
					quic_conn_set_closed_why(e->conns[0], "QUIC: receiving failed (error %d)", err);
				}
			}
			return;
		}
		if (quic_lose())
			continue;

		if (!e->server)
		{
			if (e->nconns > 0)
			{
				(void)quic_conn_read(e, e->conns[0], (struct sockaddr*)&from, fromLen, buf,
				                     (size_t)n);
				quic_client_test_freeze(e, QUIC_FREEZE_AFTER_PACKET);
			}
			continue;
		}

		ngtcp2_version_cid vc = WINPR_C_ARRAY_INIT;
		const int rv = ngtcp2_pkt_decode_version_cid(&vc, buf, (size_t)n, QUIC_SCID_LEN);
		if (rv != 0)
			continue; /* version negotiation is not offered */

		rdpQuicConn* c = quic_engine_find(e, vc.dcid, vc.dcidlen);
		if (c)
			(void)quic_conn_read(e, c, (struct sockaddr*)&from, fromLen, buf, (size_t)n);
		else if ((buf[0] & 0x80) == 0) /* a short header starts no connection */
			quic_engine_send_reset(e, (struct sockaddr*)&from, fromLen, buf, (size_t)n);
		else
			quic_engine_accept_new(e, (struct sockaddr*)&from, fromLen, buf, (size_t)n);
	}
}

/* c has ended: it leaves the accept queue too, if nobody took it. So only connections in conns
 * wait there, and ready, as large as conns, holds them all. */
static void quic_engine_drop_ready(quicEngine* e, rdpQuicConn* c)
{
	BOOL found = FALSE;
	EnterCriticalSection(&e->lock);
	for (size_t x = 0; (x < e->nready) && !found; x++)
	{
		if (e->ready[x] != c)
			continue;
		found = TRUE;
		memmove(&e->ready[x], &e->ready[x + 1], sizeof(rdpQuicConn*) * (e->nready - x - 1));
		e->nready--;
	}
	LeaveCriticalSection(&e->lock);
	if (found)
		quic_conn_unref(c); /* the accept queue's */
}

/* timers, flow control credit, sending, closing, the accept queue; returns the next wake-up in ms
 */
static DWORD quic_engine_service(quicEngine* e)
{
	UINT64 next = UINT64_MAX;
	size_t x = 0;

	while (x < e->nconns)
	{
		rdpQuicConn* c = e->conns[x];
		const UINT64 now = quic_now();

		EnterCriticalSection(&c->lock);
		const size_t credit = c->credit;
		c->credit = 0;
		const int64_t sid = c->sid;
		const BOOL appClosed = c->appClosed;
		const BOOL closed = c->closed;
		const BOOL drained = c->dropUnsent || (c->txAcked == c->txEnd);
		const BOOL queued = c->queued;
		const BOOL ask = c->ask && c->handshakeDone;
		if (ask)
			c->ask = FALSE;
		const UINT32 tickets = c->ticketsWanted;
		c->ticketsWanted = 0;
		const UINT64 answerBy =
		    (!e->server && (c->firstTx != 0) && !c->rxAny) ? c->firstTx + QUIC_ANSWER_TIMEOUT : 0;
		LeaveCriticalSection(&c->lock);

		if (!closed)
		{
			if ((credit > 0) && (sid >= 0))
			{
				(void)ngtcp2_conn_extend_max_stream_offset(c->conn, sid, credit);
				ngtcp2_conn_extend_max_offset(c->conn, credit);
			}

			/* ngtcp2 has no call for a PING: its keep-alive sends one when it is due, and it is due
			 * now. The flush below sends it, then the usual time counts again. */
			if (ask)
				ngtcp2_conn_set_keep_alive_timeout(c->conn, 1);
			if (tickets > 0)
				quic_engine_ask_tickets(e, c, tickets);

			if (ngtcp2_conn_get_expiry2(c->conn) <= now)
			{
				const int rv = ngtcp2_conn_handle_expiry(c->conn, now);
				if (rv != 0)
				{
					WLog_Print(WLog_Get(TAG), e->endLevel, "QUIC connection ended: %s",
					           ngtcp2_strerror(rv));
					c->closeSent = TRUE; /* idle or handshake timeout: nothing to say */
					if (rv == NGTCP2_ERR_IDLE_CLOSE)
						quic_conn_set_closed_why(
						    c, "QUIC: nothing heard from the %s for %" PRIu64 " s (idle timeout)",
						    e->server ? "client" : "server",
						    (uint64_t)(QUIC_IDLE_TIMEOUT / NGTCP2_SECONDS));
					else if (rv == NGTCP2_ERR_HANDSHAKE_TIMEOUT)
						quic_conn_set_closed_why(c, "QUIC: the handshake did not finish in time");
					else
						quic_conn_set_closed_why(c, "QUIC: %s", ngtcp2_strerror(rv));
					continue; /* removed below on the next pass */
				}
			}

			if ((answerBy != 0) && (answerBy <= now))
			{
				EnterCriticalSection(&c->lock);
				c->noAnswer = TRUE;
				LeaveCriticalSection(&c->lock);
				quic_conn_send_close(e, c, 0);
				quic_conn_set_closed_why(
				    c,
				    "QUIC: the server took the connection but sent nothing back in %" PRIu64
				    " s (UDP blocked on the way after the handshake?)",
				    (uint64_t)(QUIC_ANSWER_TIMEOUT / NGTCP2_SECONDS));
				WLog_INFO(TAG, "%s", c->why);
				continue; /* removed below on the next pass */
			}

			if (c->wtEnd && !queued)
			{
				/* no RDP yet to see the end: the connection goes now, not at its idle timeout */
				(void)quic_conn_flush(e, c, now); /* a refusal's answer, if any */
				quic_conn_send_close(e, c, 0);
				quic_conn_set_closed(c);
				continue;
			}

			if (appClosed)
			{
				if (c->closeDeadline == 0)
					c->closeDeadline = GetTickCount64() + QUIC_CLOSE_LINGER_MS;
				const BOOL silent =
				    (c->unanswered != 0) && (now - c->unanswered >= QUIC_UNANSWERED);
				if (drained || silent || (GetTickCount64() >= c->closeDeadline))
				{
					quic_conn_send_close(e, c, 0);
					quic_conn_set_closed(c);
					continue;
				}
			}

			const BOOL flushed = quic_conn_flush(e, c, now);
			if (ask)
				ngtcp2_conn_set_keep_alive_timeout(c->conn, QUIC_KEEP_ALIVE);
			if (!flushed)
			{
				quic_conn_send_close(e, c, NGTCP2_ERR_INTERNAL);
				quic_conn_set_closed_why(c, "QUIC: sending failed");
				continue;
			}

			ngtcp2_conn_info info = WINPR_C_ARRAY_INIT;
			ngtcp2_conn_get_conn_info2(c->conn, &info);
			if (info.bytes_in_flight == 0)
				c->unanswered = 0;
			else if (c->unanswered == 0)
				c->unanswered = now;

			if (e->server)
			{
				EnterCriticalSection(&c->lock);
				const BOOL ready = c->handshakeDone && (c->sid >= 0) && !c->queued;
				if (ready)
					c->queued = TRUE;
				LeaveCriticalSection(&c->lock);
				if (ready)
				{
					quic_conn_ref(c); /* the accept queue's */
					EnterCriticalSection(&e->lock);
					const BOOL room = e->nready < ARRAYSIZE(e->ready);
					if (room)
					{
						e->ready[e->nready++] = c;
						(void)SetEvent(e->acceptEvent);
					}
					LeaveCriticalSection(&e->lock);
					if (!room)
					{
						/* ready holds as many as conns, so it cannot be full here; should that
						 * ever change, close this connection rather than add past the end */
						quic_conn_unref(c); /* the accept queue's, not taken */
						WLog_WARN(TAG, "the QUIC accept queue is full: this connection is closed");
						quic_conn_send_close(e, c, 0);
						quic_conn_set_closed_why(c, "QUIC: the accept queue is full");
						continue; /* removed below on the next pass */
					}
				}
			}

			const UINT64 exp = ngtcp2_conn_get_expiry2(c->conn);
			if (exp < next)
				next = exp;
			if ((answerBy != 0) && (answerBy < next))
				next = answerBy;
			if (appClosed && (next > now + 50 * NGTCP2_MILLISECONDS))
				next = now + 50 * NGTCP2_MILLISECONDS;
			x++;
			continue;
		}

		/* closed: the engine lets go of it */
		EnterCriticalSection(&e->lock);
		e->conns[x] = e->conns[--e->nconns];
		LeaveCriticalSection(&e->lock);
		EnterCriticalSection(&c->lock);
		c->engine = e->server ? nullptr : c->engine; /* a client engine is freed by Close */
		LeaveCriticalSection(&c->lock);
		quic_engine_drop_ready(e, c);
		quic_conn_unref(c);
	}

	if (next == UINT64_MAX)
		return 1000;
	const UINT64 now = quic_now();
	if (next <= now)
		return 0;
	const UINT64 ms = (next - now) / NGTCP2_MILLISECONDS + 1;
	return (DWORD)MIN(ms, 1000);
}

static DWORD WINAPI quic_engine_thread(LPVOID arg)
{
	quicEngine* e = arg;
	DWORD timeout = 0;

	for (;;)
	{
		/* a closed relay stays readable: it is not waited on any more */
		HANDLE events[] = { e->stopEvent, e->wakeEvent, e->sockEvent };
		const DWORD count = e->relayClosed ? 2 : ARRAYSIZE(events);
		const DWORD status = WaitForMultipleObjects(count, events, FALSE, timeout);
		if (status == WAIT_OBJECT_0)
			break;
		if (status == WAIT_FAILED)
		{
			WLog_ERR(TAG, "WaitForMultipleObjects failed");
			break;
		}
		(void)ResetEvent(e->wakeEvent);
		(void)WSAResetEvent(e->sockEvent);
		quic_client_test_freeze(e, QUIC_FREEZE_BEFORE_READ);
		if (!e->relayClosed)
			quic_engine_receive(e);
		if (e->overslept && (e->nconns > 0))
		{
			/* the waiting packets may hold the server's own close: its reason stays */
			rdpQuicConn* c = e->conns[0];
			EnterCriticalSection(&c->lock);
			const BOOL closed = c->closed;
			LeaveCriticalSection(&c->lock);
			if (!closed)
			{
				/* the server's own limit may come later than ours: it needn't wait for that */
				quic_conn_send_close(e, c, 0);
				quic_conn_set_closed_why(
				    c, "QUIC: away for longer than %" PRIu64 " s, the server has ended the session",
				    (uint64_t)(QUIC_IDLE_TIMEOUT / NGTCP2_SECONDS));
				WLog_INFO(TAG, "%s", c->why);
			}
		}
		quic_client_test_freeze(e, QUIC_FREEZE_BEFORE_SERVICE);
		timeout = quic_engine_service(e);
		quic_client_test_freeze(e, QUIC_FREEZE_WAITING);

		/* a client engine ends with its connection */
		if (!e->server && (e->nconns == 0))
			break;
	}
	return 0;
}

static void quic_engine_free(quicEngine* e)
{
	if (!e)
		return;
	if (e->thread)
	{
		(void)SetEvent(e->stopEvent);
		(void)WaitForSingleObject(e->thread, INFINITE);
		(void)CloseHandle(e->thread);
		e->thread = nullptr;
	}
	for (size_t x = 0; x < e->nconns; x++)
	{
		rdpQuicConn* c = e->conns[x];
		quic_conn_send_close(e, c, 0);
		quic_conn_set_closed(c);
		EnterCriticalSection(&c->lock);
		c->engine = nullptr;
		LeaveCriticalSection(&c->lock);
		quic_conn_unref(c);
	}
	e->nconns = 0;
	for (size_t x = 0; x < e->nready; x++)
		quic_conn_unref(e->ready[x]);
	e->nready = 0;
	if (e->sock != INVALID_SOCKET)
	{
		/* a relay's socket pair may not signal the close (udpsocket_message_pair(): macOS and
		 * Windows): the listener is told with an empty message, after the last packets above, or
		 * the port stays taken. It may be gone already: no signal, the error doesn't matter. */
		if (e->relay && !e->relayClosed && (_send(e->sock, "", 0, MSG_DONTWAIT | MSG_NOSIGNAL) < 0))
			WLog_DBG(TAG, "the relay's other end has already closed");
		closesocket(e->sock);
	}
	if (e->sockEvent)
		(void)CloseHandle(e->sockEvent);
	if (e->wakeEvent)
		(void)CloseHandle(e->wakeEvent);
	if (e->stopEvent)
		(void)CloseHandle(e->stopEvent);
	if (e->acceptEvent)
		(void)CloseHandle(e->acceptEvent);
	SSL_CTX_free(e->sslCtx);
	X509_free(e->cert);
	sk_X509_pop_free(e->chain, X509_free);
	free(e->wtOrigins);
	OPENSSL_cleanse(e->resetSecret, sizeof(e->resetSecret));
	OPENSSL_cleanse(e->retrySecret, sizeof(e->retrySecret));
	DeleteCriticalSection(&e->lock);
	free(e);
}

static quicEngine* quic_engine_new(BOOL server)
{
	quicEngine* e = calloc(1, sizeof(quicEngine));
	if (!e)
		return nullptr;
	e->server = server;
	e->endLevel = WLOG_INFO;
	e->sock = INVALID_SOCKET;
	if (!InitializeCriticalSectionAndSpinCount(&e->lock, 4000))
	{
		free(e);
		return nullptr;
	}
	e->wakeEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	e->stopEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	e->acceptEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	e->sockEvent = WSACreateEvent();
	if (!e->wakeEvent || !e->stopEvent || !e->acceptEvent || !e->sockEvent ||
	    (RAND_bytes(e->resetSecret, sizeof(e->resetSecret)) != 1) ||
	    (RAND_bytes(e->retrySecret, sizeof(e->retrySecret)) != 1) ||
	    (ngtcp2_crypto_ossl_init() != 0))
	{
		quic_engine_free(e);
		return nullptr;
	}
	return e;
}

static BOOL quic_engine_start(quicEngine* e)
{
	if (WSAEventSelect(e->sock, e->sockEvent, FD_READ) != 0)
	{
		WLog_ERR(TAG, "WSAEventSelect failed: %d", WSAGetLastError());
		return FALSE;
	}
	e->thread = CreateThread(nullptr, 0, quic_engine_thread, e, 0, nullptr);
	return e->thread != nullptr;
}

/* ------------------------------------------------------------------------------------------ */
/* client                                                                                      */
/* ------------------------------------------------------------------------------------------ */

static BOOL quic_is_address(const char* hostname)
{
	struct sockaddr_in6 a6 = WINPR_C_ARRAY_INIT;
	struct sockaddr_in a4 = WINPR_C_ARRAY_INIT;
	return (inet_pton(AF_INET, hostname, &a4.sin_addr) == 1) ||
	       (inet_pton(AF_INET6, hostname, &a6.sin6_addr) == 1);
}

/* ticket (may be nullptr): says whose server is meant (quicticket.h). cancel (may be nullptr): an
 * event that ends the wait */
static rdpQuicConn* quic_client_try(const struct addrinfo* ai, const char* hostname, UINT16 port,
                                    const BYTE* ticket, DWORD timeout, HANDLE cancel,
                                    const quicCc* cc, DWORD level, BOOL* refused)
{
	quicEngine* e = quic_engine_new(FALSE);
	rdpQuicConn* c = nullptr;
	if (!e)
		return nullptr;
	e->endLevel = level;

	e->sock = _socket(ai->ai_family, SOCK_DGRAM, IPPROTO_UDP);
	if (e->sock == INVALID_SOCKET)
		goto fail;
	if (_connect(e->sock, ai->ai_addr, WINPR_ASSERTING_INT_CAST(int, ai->ai_addrlen)) != 0)
		goto fail;
	e->localLen = sizeof(e->local);
	if (_getsockname(e->sock, (struct sockaddr*)&e->local, &e->localLen) != 0)
		goto fail;

	e->sslCtx = SSL_CTX_new(TLS_client_method());
	if (!e->sslCtx)
		goto fail;

	e->cc = *cc;
	c = quic_conn_new(e);
	if (!c)
		goto fail;
	c->cc = *cc;
	c->dialled = _strdup(hostname);
	c->dialledPort = port;
	if (!c->dialled)
		goto fail;
	memcpy(&c->remote, ai->ai_addr, ai->ai_addrlen);
	c->remoteLen = WINPR_ASSERTING_INT_CAST(int, ai->ai_addrlen);

	{
		ngtcp2_cid dcid = WINPR_C_ARRAY_INIT;
		ngtcp2_cid scid = WINPR_C_ARRAY_INIT;
		dcid.datalen = QUIC_SCID_LEN;
		scid.datalen = QUIC_SCID_LEN;
		if ((RAND_bytes(dcid.data, QUIC_SCID_LEN) != 1) ||
		    (RAND_bytes(scid.data, QUIC_SCID_LEN) != 1))
			goto fail;
		/* level 1 for the server: what the user named, else open (the server's choice) */
		quic_cid_set_cc(&dcid, cc->named ? cc->code : QUIC_CC_OPEN);

		ngtcp2_path path = WINPR_C_ARRAY_INIT;
		path.local.addr = (ngtcp2_sockaddr*)&e->local;
		path.local.addrlen = WINPR_ASSERTING_INT_CAST(ngtcp2_socklen, e->localLen);
		path.remote.addr = (ngtcp2_sockaddr*)&c->remote;
		path.remote.addrlen = WINPR_ASSERTING_INT_CAST(ngtcp2_socklen, c->remoteLen);

		ngtcp2_callbacks cb;
		ngtcp2_settings st;
		ngtcp2_transport_params tp;
		quic_callbacks(&cb, FALSE);
		quic_settings(&st, &tp, timeout, cc->code);
		if (ticket)
		{
			st.token = ticket;
			st.tokenlen = QUICTICKET_LEN;
			st.token_type = NGTCP2_TOKEN_TYPE_NEW_TOKEN;
		}
		if (ngtcp2_conn_client_new(&c->conn, &dcid, &scid, &path, NGTCP2_PROTO_VER_V1, &cb, &st,
		                           &tp, nullptr, c) != 0)
			goto fail;
	}
	if (!quic_conn_init_tls(e, c, quic_is_address(hostname) ? nullptr : hostname))
		goto fail;

	e->conns[e->nconns++] = c;
	quic_conn_ref(c); /* ours, until we know how it went */
	if (!quic_engine_start(e))
	{
		e->nconns = 0;
		quic_conn_unref(c); /* the engine's */
		goto fail;
	}

	const HANDLE events[] = { c->doneEvent, cancel };
	const DWORD status = WaitForMultipleObjects(cancel ? 2 : 1, events, FALSE, timeout);
	EnterCriticalSection(&c->lock);
	const BOOL ok = (status == WAIT_OBJECT_0) && c->handshakeDone && !c->closed && (c->sid >= 0);
	LeaveCriticalSection(&c->lock);
	if (!ok)
	{
		quic_conn_set_closed(c);
		quic_engine_free(e); /* stops the thread, drops the engine's reference */
		quic_conn_unref(c);
		return nullptr;
	}

	EnterCriticalSection(&c->lock);
	const int peerCc = c->peerCc;
	LeaveCriticalSection(&c->lock);
	char why[192] = WINPR_C_ARRAY_INIT;
	char other[32] = WINPR_C_ARRAY_INIT;
	if ((peerCc >= 0) && !quic_cc_name(peerCc))
		(void)_snprintf(other, sizeof(other), "code %d", peerCc);
	const char* answer =
	    (peerCc < 0) ? nullptr : (quic_cc_name(peerCc) ? quic_cc_name(peerCc) : other);
	if (cc->named && quic_cc_refused(quic_cc_name(cc->code), answer, why, sizeof(why)))
	{
		/* the user's expectation is honoured or refused, never replaced: no TCP either */
		WLog_ERR(TAG, "%s", why);
		*refused = TRUE;
		quic_conn_close(c);
		return nullptr;
	}
	return c; /* the caller's reference; the layer's Close or quic_conn_close() ends the engine */

fail:
	if (c)
	{
		c->engine = nullptr;
		quic_conn_unref(c);
	}
	quic_engine_free(e);
	return nullptr;
}

static rdpQuicConn* quic_client_connect_int(const rdpSettings* settings, const char* hostname,
                                            UINT16 port, DWORD timeout, HANDLE cancel, DWORD level,
                                            BOOL* refused)
{
	WINPR_ASSERT(hostname);
	WINPR_ASSERT(refused);
	*refused = FALSE;

	quicCc cc = WINPR_C_ARRAY_INIT;
	if (!quic_cc_choose(settings, &cc))
	{
		*refused = TRUE;
		return nullptr;
	}

	char service[16] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(service, sizeof(service), "%" PRIu16, port);
	struct addrinfo hints = WINPR_C_ARRAY_INIT;
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_DGRAM;
	hints.ai_protocol = IPPROTO_UDP;
	struct addrinfo* result = nullptr;
	if ((getaddrinfo(hostname, service, &hints, &result) != 0) || !result)
	{
		WLog_Print(WLog_Get(TAG), level, "QUIC: cannot resolve %s", hostname);
		return nullptr;
	}

	/* one for all of the host's addresses: at most one of them answers */
	BYTE ticket[QUICTICKET_LEN] = WINPR_C_ARRAY_INIT;
	char* tickets = quicticket_path(settings, hostname, port);
	const BOOL ticketed = tickets && quicticket_take(tickets, ticket, (UINT64)time(nullptr));
	free(tickets);

	rdpQuicConn* c = nullptr;
	const UINT64 end = GetTickCount64() + timeout;
	for (const struct addrinfo* ai = result; ai && !c && !*refused; ai = ai->ai_next)
	{
		const UINT64 now = GetTickCount64();
		if ((now >= end) || (cancel && (WaitForSingleObject(cancel, 0) == WAIT_OBJECT_0)))
			break;
		c = quic_client_try(ai, hostname, port, ticketed ? ticket : nullptr, (DWORD)(end - now),
		                    cancel, &cc, level, refused);
	}
	freeaddrinfo(result);

	if (c)
	{
		const int peerCc = c->peerCc; /* set before the handshake was done */
		char server[64] = WINPR_C_ARRAY_INIT;
		if (peerCc < 0)
			(void)_snprintf(server, sizeof(server), "does not say (an older server)");
		else if (!quic_cc_name(peerCc))
			(void)_snprintf(server, sizeof(server), "sends with code %d (not known here)", peerCc);
		else
			(void)_snprintf(server, sizeof(server), "sends with %s (%s)", quic_cc_name(peerCc),
			                cc.named ? "as asked" : "its choice");
		WLog_Print(WLog_Get(TAG), level,
		           "QUIC connection to %s:%" PRIu16 " (ALPN %s): congestion control %s here (%s), "
		           "the server %s",
		           hostname, port, QUIC_ALPN_NAME, quic_cc_name(cc.code), cc.from, server);
	}
	else if (cancel && (WaitForSingleObject(cancel, 0) == WAIT_OBJECT_0))
		WLog_Print(WLog_Get(TAG), level, "QUIC: stopped while %s:%" PRIu16 " was asked", hostname,
		           port);
	else if (!*refused)
		WLog_Print(WLog_Get(TAG), level, "QUIC: no answer from %s:%" PRIu16, hostname, port);
	return c;
}

rdpQuicConn* quic_client_connect(rdpContext* context, const char* hostname, UINT16 port,
                                 DWORD timeout, BOOL* refused)
{
	HANDLE cancel = (context && context->rdp) ? freerdp_abort_event(context) : nullptr;
	return quic_client_connect_int(context ? context->settings : nullptr, hostname, port, timeout,
	                               cancel, WLOG_INFO, refused);
}

BOOL quic_client_answers(const char* hostname, UINT16 port, DWORD timeout, HANDLE cancel,
                         BOOL often)
{
	/* no settings: any congestion control will do, nothing but the handshake is sent */
	BOOL refused = FALSE;
	rdpQuicConn* c = quic_client_connect_int(nullptr, hostname, port, timeout, cancel,
	                                         often ? WLOG_DEBUG : WLOG_INFO, &refused);
	if (!c)
		return FALSE;
	quic_conn_close(c);
	return TRUE;
}

/* ------------------------------------------------------------------------------------------ */
/* server                                                                                      */
/* ------------------------------------------------------------------------------------------ */

static BOOL quic_engine_server_tls(quicEngine* e, const rdpSettings* settings)
{
	const rdpPrivateKey* key = freerdp_settings_get_pointer(settings, FreeRDP_RdpServerRsaKey);
	const rdpCertificate* ccert =
	    freerdp_settings_get_pointer(settings, FreeRDP_RdpServerCertificate);
	if (!key || !ccert)
	{
		WLog_ERR(TAG, "QUIC needs the server certificate and key");
		return FALSE;
	}
	rdpCertificate* cert = WINPR_CAST_CONST_PTR_AWAY(ccert, rdpCertificate*);

	e->sslCtx = SSL_CTX_new(TLS_server_method());
	if (!e->sslCtx)
		return FALSE;
	SSL_CTX_set_alpn_select_cb(e->sslCtx, quic_alpn_select, e);
	if (e->wtOrigins)
	{
		/* made or loaded now, so the list is in the log from the start */
		X509* wc = nullptr;
		EVP_PKEY* wk = nullptr;
		const BOOL look = quic_engine_at_door(e);
		if (!quic_wt_cert_get(
		        freerdp_settings_get_string(settings, FreeRDP_QuicWebTransportCertDir), look, &wc,
		        &wk) &&
		    !look)
		{
			WLog_ERR(TAG, "WebTransport: no certificate for the browsers");
			return FALSE;
		}
		X509_free(wc);
		EVP_PKEY_free(wk);
		SSL_CTX_set_client_hello_cb(e->sslCtx, quic_client_hello, e);
	}

	EVP_PKEY* pkey = freerdp_key_get_evp_pkey(key);
	const int krc = pkey ? SSL_CTX_use_PrivateKey(e->sslCtx, pkey) : 0;
	EVP_PKEY_free(pkey);
	if (krc != 1)
		return FALSE;

	X509* x509 = freerdp_certificate_get_x509(cert);
	if (!x509 || (X509_up_ref(x509) != 1))
		return FALSE;
	e->cert = x509;
	if (SSL_CTX_use_certificate(e->sslCtx, e->cert) != 1)
		return FALSE;

	const size_t cnt = freerdp_certificate_get_chain_len(cert);
	if (cnt > 0)
	{
		e->chain = sk_X509_new_null();
		if (!e->chain)
			return FALSE;
	}
	for (size_t x = 0; x < cnt; x++)
	{
		X509* xc = freerdp_certificate_get_chain_at(cert, x);
		if (!xc || (SSL_CTX_add1_chain_cert(e->sslCtx, xc) != 1) || (X509_up_ref(xc) != 1))
			return FALSE;
		if (sk_X509_push(e->chain, xc) <= 0)
		{
			X509_free(xc);
			return FALSE;
		}
	}
	return SSL_CTX_check_private_key(e->sslCtx) == 1;
}

/* a server engine with its TLS and congestion control, no socket yet */
static rdpQuicListener* quic_listener_alloc(const rdpSettings* settings, LONG* gate)
{
	WINPR_ASSERT(settings);

	rdpQuicListener* listener = calloc(1, sizeof(rdpQuicListener));
	if (!listener)
		return nullptr;
	quicEngine* e = listener->engine = quic_engine_new(TRUE);
	if (e)
		e->gate = gate;
	const char* origins = freerdp_settings_get_string(settings, FreeRDP_QuicWebTransportOrigins);
	if (e && origins && (origins[0] != '\0'))
	{
		e->wtOrigins = _strdup(origins);
		if (!e->wtOrigins)
		{
			quic_listener_free(listener);
			return nullptr;
		}
		WLog_INFO(TAG, "WebTransport on (ALPN %s, path %s) for the pages %s", H3WT_ALPN, H3WT_PATH,
		          origins);
	}
	if (!e || !quic_cc_choose(settings, &e->cc) || !quic_engine_server_tls(e, settings))
	{
		quic_listener_free(listener);
		return nullptr;
	}
	e->cc.named = FALSE; /* the server's /quic-cc is level 2: a client's name comes first */
	return listener;
}

rdpQuicListener* quic_listener_new_relay(int fd, BOOL manager, const rdpSettings* settings,
                                         const BYTE* resetKey, LONG* gate)
{
	rdpQuicListener* listener = quic_listener_alloc(settings, gate);
	if (!listener)
		return nullptr;
	quicEngine* e = listener->engine;
	e->relay = TRUE;
	e->manager = manager;
	e->sock = (SOCKET)fd;
	if (resetKey)
	{
		memcpy(e->resetSecret, resetKey, sizeof(e->resetSecret));
		e->resetKeyed = TRUE;
	}
	/* every connection's path has this one local address: the relay knows the real ones */
	struct sockaddr_in* local = (struct sockaddr_in*)&e->local;
	local->sin_family = AF_INET;
	e->localLen = sizeof(*local);
	if (!quic_engine_start(e))
	{
		e->sock = INVALID_SOCKET; /* the caller keeps fd */
		quic_listener_free(listener);
		return nullptr;
	}
	WLog_INFO(TAG,
	          "listening for RDP over QUIC through a relay (ALPN %s, congestion control %s (%s) "
	          "unless a client names one, ngtcp2 %s)",
	          QUIC_ALPN_NAME, quic_cc_name(e->cc.code), e->cc.from, ngtcp2_version(0)->version_str);
	return listener;
}

rdpQuicListener* quic_listener_new(const char* bind_address, UINT16 port,
                                   const rdpSettings* settings)
{
	rdpQuicListener* listener = quic_listener_alloc(settings, nullptr);
	if (!listener)
		return nullptr;
	quicEngine* e = listener->engine;

	{
		char service[16] = WINPR_C_ARRAY_INIT;
		(void)_snprintf(service, sizeof(service), "%" PRIu16, port);
		struct addrinfo hints = WINPR_C_ARRAY_INIT;
		hints.ai_family = AF_UNSPEC;
		hints.ai_socktype = SOCK_DGRAM;
		hints.ai_protocol = IPPROTO_UDP;
		hints.ai_flags = AI_PASSIVE;
		struct addrinfo* result = nullptr;
		if ((getaddrinfo(bind_address, service, &hints, &result) != 0) || !result)
			goto fail;
		/* batch 1: one socket. Without an address, IPv4 (any): getaddrinfo() may list :: first,
		 * and an IPv6 socket is IPv6-only on Windows. An address given chooses the family. */
		const struct addrinfo* ai = result;
		if (!bind_address)
		{
			for (const struct addrinfo* it = result; it; it = it->ai_next)
			{
				if (it->ai_family == AF_INET)
				{
					ai = it;
					break;
				}
			}
		}
		e->sock = _socket(ai->ai_family, SOCK_DGRAM, IPPROTO_UDP);
		const BOOL ok =
		    (e->sock != INVALID_SOCKET) &&
		    (_bind(e->sock, ai->ai_addr, WINPR_ASSERTING_INT_CAST(int, ai->ai_addrlen)) == 0);
		freeaddrinfo(result);
		if (!ok)
		{
			WLog_ERR(TAG, "QUIC: cannot bind UDP %s:%" PRIu16, bind_address ? bind_address : "*",
			         port);
			goto fail;
		}
	}
	e->localLen = sizeof(e->local);
	if (_getsockname(e->sock, (struct sockaddr*)&e->local, &e->localLen) != 0)
		goto fail;
	if (!quic_engine_start(e))
		goto fail;

	WLog_INFO(TAG,
	          "listening for RDP over QUIC on UDP %s:%" PRIu16
	          " (ALPN %s, congestion control %s (%s) unless a client names one, ngtcp2 %s)",
	          bind_address ? bind_address : "*", port, QUIC_ALPN_NAME, quic_cc_name(e->cc.code),
	          e->cc.from, ngtcp2_version(0)->version_str);
	return listener;

fail:
	quic_listener_free(listener);
	return nullptr;
}

void quic_listener_free(rdpQuicListener* listener)
{
	if (!listener)
		return;
	quic_engine_free(listener->engine);
	free(listener);
}

BOOL quic_listener_relay_closed(rdpQuicListener* listener)
{
	WINPR_ASSERT(listener);
	quicEngine* e = listener->engine;
	EnterCriticalSection(&e->lock);
	const BOOL closed = e->relayClosed;
	LeaveCriticalSection(&e->lock);
	return closed;
}

size_t quic_listener_count(rdpQuicListener* listener)
{
	WINPR_ASSERT(listener);
	quicEngine* e = listener->engine;
	EnterCriticalSection(&e->lock);
	const size_t count = e->nconns;
	LeaveCriticalSection(&e->lock);
	return count;
}

HANDLE quic_listener_get_event(rdpQuicListener* listener)
{
	WINPR_ASSERT(listener);
	return listener->engine->acceptEvent;
}

rdpQuicConn* quic_listener_accept(rdpQuicListener* listener)
{
	WINPR_ASSERT(listener);
	quicEngine* e = listener->engine;
	rdpQuicConn* c = nullptr;

	EnterCriticalSection(&e->lock);
	if (e->nready > 0)
	{
		c = e->ready[0];
		memmove(&e->ready[0], &e->ready[1], sizeof(rdpQuicConn*) * (e->nready - 1));
		e->nready--;
	}
	if (e->nready == 0)
		(void)ResetEvent(e->acceptEvent);
	LeaveCriticalSection(&e->lock);
	return c;
}
