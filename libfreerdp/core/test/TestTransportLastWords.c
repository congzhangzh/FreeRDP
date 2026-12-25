#include <stdio.h>
#include <errno.h>

#include <winpr/crt.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>

#include <freerdp/freerdp.h>
#include <freerdp/client.h>
#include <freerdp/channels/channels.h>
#include <freerdp/error.h>
#include <freerdp/input.h>
#include <freerdp/transport_io.h>

#include "../client.h"
#include "../connection.h"
#include "../input.h"
#include "../mcs.h"
#include "../rdp.h"
#include "../transport.h"

/* A server says why it ends the session and closes. The client is just writing: that write fails
 * before the reason was read. What has arrived is read first, only then is the connection lost;
 * without the reason a client connects again to a session its user has logged out of. Nothing else
 * that is read so late does anything, and nothing is sent any more. */

/* MCS send data indication from the server on a channel: TPKT, X.224, MCS */
#define FROM_SERVER(channel, payload)                                                            \
	0x03, 0x00, 0x00, (payload) + 15, 0x02, 0xF0, 0x80, 0x68, 0x00, 0x01, 0x03, (channel), 0x70, \
	    0x80, (payload)

enum
{
	GLOBAL = 0xEB,  /* 1003 */
	MESSAGE = 0xEC, /* 1004 */
	CLIPBOARD = 0xED
};

/* clang-format off */
/* Set Error Info, ERRINFO_LOGOFF_BY_USER */
static const BYTE s_logoff[] = { FROM_SERVER(GLOBAL, 22),
	0x16, 0x00, 0x17, 0x00, 0xEA, 0x03,             /* share control header: data */
	0xEA, 0x03, 0x01, 0x00, 0x00, 0x01, 0x16, 0x00, /* share data header */
	0x2F, 0x00, 0x00, 0x00,                         /* set error info, not compressed */
	0x0C, 0x00, 0x00, 0x00 };
/* the keyboard's lights: Caps Lock on */
static const BYTE s_lights[] = { FROM_SERVER(GLOBAL, 22),
	0x16, 0x00, 0x17, 0x00, 0xEA, 0x03,
	0xEA, 0x03, 0x01, 0x00, 0x00, 0x01, 0x16, 0x00,
	0x29, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x04, 0x00 };
/* Server Redirection to a load balancer's token */
static const BYTE s_redirect[] = { FROM_SERVER(GLOBAL, 40),
	0x28, 0x00, 0x1A, 0x00, 0xEA, 0x03, 0x00, 0x00,
	0x00, 0x04, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00,
	'C', 'o', 'o', 'k', 'i', 'e', ':', ' ', 'm', 's', 't', 's', '=', '1', '\r', '\n' };
/* MCS disconnect provider ultimatum, all that some servers say: the user asked for it, the server
 * did */
static const BYTE s_userEnds[] = { 0x03, 0x00, 0x00, 0x09, 0x02, 0xF0, 0x80, 0x21, 0x80 };
static const BYTE s_serverEnds[] = { 0x03, 0x00, 0x00, 0x09, 0x02, 0xF0, 0x80, 0x20, 0x80 };
/* RTT Measure Request: the client answers it at once */
static const BYTE s_ping[] = { FROM_SERVER(MESSAGE, 10),
	0x00, 0x10, 0x00, 0x00, 0x06, 0x00, 0x01, 0x00, 0x01, 0x00 };
/* four bytes for a static channel */
static const BYTE s_channel[] = { FROM_SERVER(CLIPBOARD, 12),
	0x04, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 1, 2, 3, 4 };
/* clang-format on */

typedef enum
{
	WRITE_NONE,    /* the client only reads */
	WRITE_INPUT,   /* the mouse moves */
	WRITE_CHANNEL, /* a channel's answer, after the client has read all there was */
} Writer;

static HANDLE s_layerEvent = nullptr;
static BYTE s_arrived[512] = WINPR_C_ARRAY_INIT;
static size_t s_length = 0;
static size_t s_at = 0;
static BOOL s_ended = FALSE;   /* the server's end was seen, too */
static BOOL s_endless = FALSE; /* the server goes on sending */
static size_t s_writes = 0;
static size_t s_did = 0; /* what the client did for messages other than the end's reason */

static void arrives(const BYTE* data, size_t length)
{
	WINPR_ASSERT(s_length + length <= sizeof(s_arrived));
	memcpy(&s_arrived[s_length], data, length);
	s_length += length;
}

WINPR_ATTR_NODISCARD
static int layer_read(WINPR_ATTR_UNUSED void* userContext, void* data, int bytes)
{
	if (s_endless && (s_at == s_length))
		s_at = 0;
	const size_t left = s_length - s_at;
	if (left == 0)
	{
		if (s_ended)
			return 0;
		errno = EAGAIN;
		return -1;
	}
	const size_t n = MIN(left, (size_t)bytes);
	memcpy(data, &s_arrived[s_at], n);
	s_at += n;
	return (int)n;
}

WINPR_ATTR_NODISCARD
static int layer_write(WINPR_ATTR_UNUSED void* userContext, WINPR_ATTR_UNUSED const void* data,
                       WINPR_ATTR_UNUSED int bytes)
{
	s_writes++;
	errno = EPIPE;
	return -1;
}

WINPR_ATTR_NODISCARD
static BOOL layer_wait(WINPR_ATTR_UNUSED void* userContext, WINPR_ATTR_UNUSED BOOL waitWrite,
                       WINPR_ATTR_UNUSED DWORD timeout)
{
	return FALSE;
}

WINPR_ATTR_NODISCARD
static HANDLE layer_get_event(WINPR_ATTR_UNUSED void* userContext)
{
	return s_layerEvent;
}

WINPR_ATTR_NODISCARD
static BOOL channel_data(WINPR_ATTR_UNUSED freerdp* instance, WINPR_ATTR_UNUSED UINT16 channelId,
                         WINPR_ATTR_UNUSED const BYTE* data, WINPR_ATTR_UNUSED size_t size,
                         WINPR_ATTR_UNUSED UINT32 flags, WINPR_ATTR_UNUSED size_t totalSize)
{
	s_did++;
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL keyboard_lights(WINPR_ATTR_UNUSED rdpContext* context,
                            WINPR_ATTR_UNUSED UINT16 led_flags)
{
	s_did++;
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL channel_answers(rdpContext* context, WINPR_ATTR_UNUSED void* userdata)
{
	arrives(s_logoff, sizeof(s_logoff));
	return freerdp_input_send_mouse_event(context->input, PTR_FLAGS_MOVE, 10, 10);
}

typedef struct
{
	const char* what;
	Writer writer;
	size_t writes;
	size_t did;
	UINT32 reason;
	BOOL redirected;
} Case;

/** The client writes, then looks at the connection until it is told that it is over */
WINPR_ATTR_NODISCARD
static BOOL run(const Case* c)
{
	BOOL rc = FALSE;
	rdpTransportLayer* layer = nullptr;
	RDP_CLIENT_ENTRY_POINTS entry = WINPR_C_ARRAY_INIT;
	entry.Size = sizeof(entry);
	entry.Version = RDP_CLIENT_INTERFACE_VERSION;
	entry.ContextSize = sizeof(rdpClientContext);

	s_at = 0;
	s_writes = 0;
	s_did = 0;
	rdpContext* context = freerdp_client_context_new(&entry);
	if (!context)
		return FALSE;

	rdpRdp* rdp = context->rdp;
	rdpTransport* transport = freerdp_get_transport(context);
	layer = transport ? transport_layer_new(transport, 0) : nullptr;
	if (!layer)
		goto fail;
	layer->Read = layer_read;
	layer->Write = layer_write;
	layer->Wait = layer_wait;
	layer->GetEvent = layer_get_event;
	if (!transport_attach_layer(transport, layer))
		goto fail;
	layer = nullptr; /* the transport owns it now */

	rdp->mcs->messageChannelId = 0x0300 | MESSAGE;
	rdp->mcs->messageChannelJoined = TRUE;
	rdp->mcs->userId = 1007;
	context->instance->ReceiveChannelData = channel_data;
	context->update->SetKeyboardIndicators = keyboard_lights;
	if (!transport_set_blocking_mode(transport, FALSE) ||
	    !transport_set_recv_callbacks(transport, rdp_recv_callback, rdp) ||
	    !freerdp_settings_set_bool(context->settings, FreeRDP_AutoReconnectionEnabled, TRUE) ||
	    !freerdp_settings_set_bool(context->settings, FreeRDP_NetworkAutoDetect, TRUE) ||
	    !input_register_client_callbacks(context->input) ||
	    !rdp_client_transition_to_state(rdp, CONNECTION_STATE_ACTIVE))
		goto fail;

	if ((c->writer == WRITE_CHANNEL) &&
	    !freerdp_client_channel_register(context->channels, s_layerEvent, channel_answers, nullptr))
		goto fail;
	if ((c->writer == WRITE_INPUT) &&
	    freerdp_input_send_mouse_event(context->input, PTR_FLAGS_MOVE, 10, 10))
	{
		(void)fprintf(stderr, "%s: the write did not fail\n", c->what);
		goto fail;
	}

	const UINT64 begin = GetTickCount64();
	int looks = 0;
	int status = 0;
	if (c->redirected) /* what follows it is a new connection: not here */
		status = transport_check_fds(transport);
	else
	{
		while (freerdp_check_event_handles(context) && (looks < 20))
			looks++;
	}
	const UINT64 took = GetTickCount64() - begin;

	const UINT32 reason = freerdp_error_info(context->instance);
	const UINT32 last = freerdp_get_last_error(context);
	UINT32 wantLast = FREERDP_ERROR_CONNECT_TRANSPORT_FAILED;
	if (c->redirected)
		wantLast = FREERDP_ERROR_SUCCESS;
	else if (c->reason != ERRINFO_SUCCESS)
		wantLast = MAKE_FREERDP_ERROR(ERRINFO, c->reason);
	const BOOL again = client_auto_reconnect_allowed(context->instance);
	/* and nothing goes out afterwards */
	wStream* s = transport_send_stream_init(transport, 16);
	if (!s)
		goto fail;
	Stream_Write_UINT32(s, 0x12345678);
	const BOOL sent = (c->writer != WRITE_NONE) && (transport_write(transport, s) >= 0);
	Stream_Release(s);
	rc = (looks < 20) && (took < 1000) && (reason == c->reason) && (last == wantLast) && !sent &&
	     (again == (c->reason == ERRINFO_SUCCESS)) && (s_writes == c->writes) &&
	     (s_did == c->did) && ((status == 1) == c->redirected);
	(void)fprintf(stderr,
	              "%s %s: over after %d looks, %" PRIu64 " ms, reason 0x%08" PRIx32
	              " (want 0x%08" PRIx32 "), last error 0x%08" PRIx32 " (0x%08" PRIx32
	              "), connects again: %s, writes %" PRIuz " (%" PRIuz "), did %" PRIuz " (%" PRIuz
	              "), status %d\n",
	              rc ? "ok  " : "FAIL", c->what, looks, took, reason, c->reason, last, wantLast,
	              again ? "yes" : "no", s_writes, c->writes, s_did, c->did, status);
fail:
	transport_layer_free(layer);
	freerdp_client_context_free(context);
	return rc;
}

/** What has arrived (up to three messages, the last without its last @p cut bytes) */
static void arrived(BOOL ended, const BYTE* a, size_t alen, const BYTE* b, size_t blen,
                    const BYTE* c, size_t clen, size_t cut)
{
	s_length = 0;
	s_endless = FALSE;
	s_ended = ended;
	if (a)
		arrives(a, alen);
	if (b)
		arrives(b, blen);
	if (c)
		arrives(c, clen);
	s_length -= cut;
}

#define MSG(x) x, sizeof(x)
#define NONE nullptr, 0

int TestTransportLastWords(int argc, char* argv[])
{
	BOOL ok = TRUE;
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	s_layerEvent = CreateEvent(nullptr, TRUE, TRUE, nullptr);
	if (!s_layerEvent)
		return -1;

	/* read in time: the test's own messages are good, and each does what it says */
	arrived(TRUE, MSG(s_channel), MSG(s_lights), MSG(s_logoff), 0);
	ok = run(&(Case){ "read in time", WRITE_NONE, 0, 2, ERRINFO_LOGOFF_BY_USER, FALSE }) && ok;

	arrived(TRUE, MSG(s_logoff), NONE, NONE, 0);
	ok = run(&(Case){ "the reason, then the end", WRITE_INPUT, 1, 0, ERRINFO_LOGOFF_BY_USER,
	                  FALSE }) &&
	     ok;
	arrived(FALSE, MSG(s_logoff), NONE, NONE, 0);
	ok = run(&(Case){ "the reason, no end seen", WRITE_INPUT, 1, 0, ERRINFO_LOGOFF_BY_USER,
	                  FALSE }) &&
	     ok;
	arrived(TRUE, MSG(s_channel), MSG(s_lights), MSG(s_logoff), 0);
	ok = run(&(Case){ "other messages before the reason", WRITE_INPUT, 1, 0, ERRINFO_LOGOFF_BY_USER,
	                  FALSE }) &&
	     ok;
	arrived(TRUE, MSG(s_ping), MSG(s_ping), MSG(s_logoff), 0);
	ok = run(&(Case){ "the answer to a message fails", WRITE_NONE, 1, 0, ERRINFO_LOGOFF_BY_USER,
	                  FALSE }) &&
	     ok;
	arrived(FALSE, NONE, NONE, NONE, 0);
	ok = run(&(Case){ "a channel's answer fails", WRITE_CHANNEL, 1, 0, ERRINFO_LOGOFF_BY_USER,
	                  FALSE }) &&
	     ok;
	arrived(TRUE, MSG(s_userEnds), NONE, NONE, 0);
	ok = run(&(Case){ "the user's ultimatum, read in time", WRITE_NONE, 0, 0,
	                  ERRINFO_LOGOFF_BY_USER, FALSE }) &&
	     ok;
	arrived(TRUE, MSG(s_userEnds), NONE, NONE, 0);
	ok = run(&(Case){ "the user's ultimatum", WRITE_INPUT, 1, 0, ERRINFO_LOGOFF_BY_USER, FALSE }) &&
	     ok;
	arrived(TRUE, MSG(s_serverEnds), NONE, NONE, 0);
	ok = run(&(Case){ "the server's ultimatum, read in time", WRITE_NONE, 0, 0,
	                  ERRINFO_RPC_INITIATED_DISCONNECT, FALSE }) &&
	     ok;
	arrived(TRUE, MSG(s_serverEnds), NONE, NONE, 0);
	ok = run(&(Case){ "the server's ultimatum", WRITE_INPUT, 1, 0, ERRINFO_RPC_INITIATED_DISCONNECT,
	                  FALSE }) &&
	     ok;
	arrived(TRUE, MSG(s_logoff), MSG(s_serverEnds), NONE, 0);
	ok = run(&(Case){ "the reason, then an ultimatum", WRITE_INPUT, 1, 0, ERRINFO_LOGOFF_BY_USER,
	                  FALSE }) &&
	     ok;
	arrived(TRUE, MSG(s_channel), MSG(s_redirect), NONE, 0);
	ok = run(&(Case){ "another server", WRITE_INPUT, 1, 0, ERRINFO_SUCCESS, TRUE }) && ok;

	/* without a reason the connection is lost, as before */
	arrived(TRUE, MSG(s_logoff), NONE, NONE, 1);
	ok = run(&(Case){ "half a message", WRITE_INPUT, 1, 0, ERRINFO_SUCCESS, FALSE }) && ok;
	arrived(FALSE, NONE, NONE, NONE, 0);
	ok = run(&(Case){ "nothing", WRITE_INPUT, 1, 0, ERRINFO_SUCCESS, FALSE }) && ok;
	arrived(FALSE, MSG(s_channel), NONE, NONE, 0);
	s_endless = TRUE;
	ok = run(&(Case){ "a server that goes on sending", WRITE_INPUT, 1, 0, ERRINFO_SUCCESS,
	                  FALSE }) &&
	     ok;

	(void)CloseHandle(s_layerEvent);
	s_layerEvent = nullptr;
	return ok ? 0 : -1;
}
