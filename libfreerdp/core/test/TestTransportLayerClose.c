#include <stdio.h>
#include <errno.h>

#include <openssl/bio.h>

#include <winpr/crt.h>

#include <freerdp/freerdp.h>
#include <freerdp/client.h>
#include <freerdp/transport_io.h>

#include "../transport.h"
#include "../../crypto/tls.h"

/* A fault of a session over a transport layer (QUIC's stream 0), seen live:
 *
 * 1. Over QUIC the transport's TLS is QUIC's own handshake: it keeps the certificate and holds no
 *    BIO. Disconnect freed only that TLS, so the layer was never closed: the QUIC connection stayed
 *    open with nothing behind it, and the other side waited on it for good (its keep-alives were
 *    answered). Disconnect must close the layer.
 */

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

int TestTransportLayerClose(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	int rc = 0;
	if (!test_disconnect_closes_layer())
		rc = -1;
	return rc;
}
