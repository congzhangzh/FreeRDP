/* A client of a server that has no desktop yet (shadow_door.h): its encoder is made without a
 * screen and gets its size when the client is activated, after the desktop opened.
 *
 * shadow_encoder.c is part of this test program. What it needs of the whole server has stand-ins:
 * here, or in TestShadowEncoderFree.c when that one is built too. */

#include <stdio.h>
#include <stdlib.h>

#include "../shadow.h"
#include "../shadow_encoder.h"
#include "../shadow_screen.h"
#include "../shadow_webtransport.h"

#if !defined(WITH_GFX_AZURE)
UINT32 shadow_screen_shared_mask(WINPR_ATTR_UNUSED const rdpShadowServer* server)
{
	return 0;
}

void shadow_webtransport_check(WINPR_ATTR_UNUSED rdpShadowClient* client)
{
}
#endif

static BOOL sizes(rdpShadowServer* server, rdpShadowClient* client)
{
	rdpShadowEncoder* encoder = shadow_encoder_new(client);
	if (!encoder)
		return FALSE;
	const BOOL none = (encoder->width == 0) && (encoder->height == 0) && !encoder->grid;

	rdpShadowScreen screen = WINPR_C_ARRAY_INIT;
	screen.width = 1920;
	screen.height = 1080;
	server->screen = &screen;
	const BOOL sized = (shadow_encoder_reset(encoder) >= 0) && (encoder->width == 1920) &&
	                   (encoder->height == 1080) && encoder->grid;
	server->screen = nullptr;
	shadow_encoder_free(encoder);
	if (!none || !sized)
		(void)fprintf(stderr, "without a screen %d, with it %d\n", none, sized);
	return none && sized;
}

int TestShadowEncoderNoScreen(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	int rc = -1;
	rdpShadowServer* server = calloc(1, sizeof(rdpShadowServer));
	rdpShadowClient* client = calloc(1, sizeof(rdpShadowClient));
	if (server && client)
	{
		client->server = server;
		client->context.settings = freerdp_settings_new(FREERDP_SETTINGS_SERVER_MODE);
		if (client->context.settings && sizes(server, client))
			rc = 0;
		freerdp_settings_free(client->context.settings);
	}
	free(client);
	free(server);
	return rc;
}
