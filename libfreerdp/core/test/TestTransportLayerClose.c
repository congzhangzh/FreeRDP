#include <stdio.h>
#include <errno.h>

#include <openssl/bio.h>

#include <winpr/crt.h>

#include <freerdp/freerdp.h>
#include <freerdp/client.h>
#include <freerdp/transport_io.h>

#include "../tcp.h"
#include "../transport.h"
#include "../../crypto/tls.h"

/* Two faults of a session over a transport layer (QUIC's stream 0), both seen live:
 *
 * 1. Over QUIC the transport's TLS is QUIC's own handshake: it keeps the certificate and holds no
 *    BIO. Disconnect freed only that TLS, so the layer was never closed: the QUIC connection stayed
 *    open with nothing behind it, and the other side waited on it for good (its keep-alives were
 *    answered). Disconnect must close the layer.
 *
 * 2. The layer's BIO cleared SHOULD_RETRY on every write. One thread reads while another writes
 *    (the shadow's input thread during an encode): a write between an empty read and the BIO above
 *    it erased the read's retry, and the empty read ended the session ("BIO_read returned a system
 *    error 11"). A write that succeeds must leave the read's retry as it is. */

static int s_closes = 0;

WINPR_ATTR_NODISCARD
static int layer_read(WINPR_ATTR_UNUSED void* userContext, WINPR_ATTR_UNUSED void* data,
                      WINPR_ATTR_UNUSED int bytes)
{
	errno = EAGAIN; /* nothing yet */
	return -1;
}

WINPR_ATTR_NODISCARD
static int layer_write(WINPR_ATTR_UNUSED void* userContext, WINPR_ATTR_UNUSED const void* data,
                       int bytes)
{
	return bytes;
}

WINPR_ATTR_NODISCARD
static BOOL layer_close(WINPR_ATTR_UNUSED void* userContext)
{
	s_closes++;
	return TRUE;
}

WINPR_ATTR_NODISCARD
static rdpContext* new_context(void)
{
	RDP_CLIENT_ENTRY_POINTS ep = WINPR_C_ARRAY_INIT;
	ep.Size = sizeof(RDP_CLIENT_ENTRY_POINTS);
	ep.Version = RDP_CLIENT_INTERFACE_VERSION;
	ep.ContextSize = sizeof(rdpClientContext);
	return freerdp_client_context_new(&ep);
}

WINPR_ATTR_NODISCARD
static rdpTransportLayer* new_layer(rdpTransport* transport)
{
	rdpTransportLayer* layer = transport_layer_new(transport, 0);
	if (!layer)
		return nullptr;
	layer->Read = layer_read;
	layer->Write = layer_write;
	layer->Close = layer_close;
	return layer;
}

/* 1: a TLS without a BIO (QUIC's) on the transport, then disconnect */
WINPR_ATTR_NODISCARD
static BOOL test_disconnect_closes_layer(void)
{
	BOOL ok = FALSE;
	rdpContext* context = new_context();
	if (!context)
		return FALSE;

	rdpTransport* transport = freerdp_get_transport(context);
	rdpTransportLayer* layer = transport ? new_layer(transport) : nullptr;
	if (!layer || !transport_attach_layer(transport, layer))
	{
		transport_layer_free(layer);
		goto fail;
	}

	rdpTls* tls = freerdp_tls_new(context);
	if (!tls || !transport_set_tls(transport, tls))
	{
		freerdp_tls_free(tls);
		goto fail;
	}
	if (tls->bio || tls->underlying)
	{
		(void)fprintf(stderr, "a new TLS holds a BIO already: not QUIC's case\n");
		goto fail;
	}

	s_closes = 0;
	(void)transport_disconnect(transport);
	(void)fprintf(stderr, "disconnect with QUIC's TLS: the layer closed %d time(s)\n", s_closes);
	if (s_closes != 1)
	{
		(void)fprintf(stderr, "the layer was not closed: the QUIC connection stays open\n");
		goto fail;
	}
	ok = TRUE;
fail:
	freerdp_client_context_free(context);
	return ok;
}

/* 2: the layer's BIO under the buffered BIO, as transport_attach_layer() stacks them */
WINPR_ATTR_NODISCARD
static BOOL test_write_keeps_read_retry(void)
{
	BOOL ok = FALSE;
	rdpContext* context = new_context();
	if (!context)
		return FALSE;

	BIO* layerBio = nullptr;
	BIO* front = nullptr;
	rdpTransport* transport = freerdp_get_transport(context);
	rdpTransportLayer* layer = transport ? new_layer(transport) : nullptr;
	if (!layer)
		goto fail;
	layerBio = BIO_new(BIO_s_transport_layer());
	front = BIO_new(BIO_s_buffered_socket());
	if (!layerBio || !front)
	{
		transport_layer_free(layer);
		goto fail;
	}
	BIO_set_data(layerBio, layer); /* the BIO frees it */
	front = BIO_push(front, layerBio);
	layerBio = nullptr;

	{
		char buf[16] = WINPR_C_ARRAY_INIT;
		BIO* next = BIO_next(front);
		const int r = BIO_read(next, buf, sizeof(buf));
		const BOOL retryBefore = BIO_should_retry(next) && BIO_should_read(next);
		/* the other thread writes now, before the buffered BIO looks at the read */
		const int w = BIO_write(next, "x", 1);
		const BOOL retryAfter = BIO_should_retry(next) && BIO_should_read(next);
		(void)fprintf(stderr, "empty read %d (retry %s), then a write %d: the read's retry %s\n", r,
		              retryBefore ? "yes" : "no", w, retryAfter ? "kept" : "LOST");
		if ((r != -1) || !retryBefore || (w != 1))
			goto fail;
		if (!retryAfter)
		{
			(void)fprintf(stderr, "a write erased an empty read's retry: the read ends the "
			                      "session\n");
			goto fail;
		}

		/* and through the buffered BIO, as transport_read_layer() reads */
		const int r2 = BIO_read(front, buf, sizeof(buf));
		if ((r2 != -1) || !BIO_should_retry(front))
		{
			(void)fprintf(stderr, "an empty read through the buffered BIO is not retried\n");
			goto fail;
		}
	}
	ok = TRUE;
fail:
	BIO_free_all(front);
	BIO_free_all(layerBio);
	freerdp_client_context_free(context);
	return ok;
}

int TestTransportLayerClose(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	int rc = 0;
	if (!test_disconnect_closes_layer())
		rc = -1;
	if (!test_write_keeps_read_retry())
		rc = -1;
	return rc;
}
