/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Shadow server: the encoder in use set aside while another form is tried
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

#include <stdio.h>
#include <stdlib.h>

#include "../shadow.h"
#include "../shadow_encoder.h"

/* the stand-ins for the rest of the server are in TestShadowEncoderFree.c */

#define WIDTH 320
#define HEIGHT 256

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return FALSE;                                                    \
		}                                                                    \
	} while (0)

static BOOL encode(rdpShadowEncoder* encoder, const BYTE* picture)
{
	const RECTANGLE_16 all = { 0, 0, WIDTH, HEIGHT };
	BYTE* data = nullptr;
	UINT32 size = 0;
	RDPGFX_H264_METABLOCK meta = WINPR_C_ARRAY_INIT;
	const INT32 rc = freerdp_hevc_compress(encoder->hevc, picture, PIXEL_FORMAT_BGRX32, WIDTH * 4,
	                                       WIDTH, HEIGHT, &all, &data, &size, &meta);
	free_h264_metablock(&meta);
	return (rc > 0) && (size > 0);
}

static BOOL test_park(rdpShadowEncoder* encoder, const BYTE* picture)
{
	const UINT32 i420 = FREERDP_CODEC_HEVC_I420;
	BYTE codec = 0;
	UINT32 chroma = 0;
	UINT32 depth = 0;
	CHECK(shadow_encoder_prepare(encoder, i420) >= 0);
	const FREERDP_HEVC_CONTEXT* old = encoder->hevc;
	CHECK(old && encode(encoder, picture));
	CHECK(shadow_encoder_form(encoder, i420, &codec, &chroma, &depth));
	CHECK((codec == ASTATS_CODEC_HEVC) && (chroma == 420) && (depth == 8));

	/* another one is opened for the same codec, the old one is kept, and comes back working */
	shadow_encoder_park(encoder);
	CHECK(!encoder->hevc && ((encoder->codecs & i420) == 0));
	CHECK(shadow_encoder_prepare(encoder, i420) >= 0);
	CHECK(encoder->hevc && (encoder->hevc != old));
	shadow_encoder_unpark(encoder);
	CHECK((encoder->hevc == old) && ((encoder->codecs & i420) != 0) && !encoder->parked.used);
	CHECK(freerdp_hevc_context_reset(encoder->hevc, WIDTH, HEIGHT));
	CHECK(encode(encoder, picture));

	/* nothing opened in between: the old one comes back too */
	shadow_encoder_park(encoder);
	shadow_encoder_unpark(encoder);
	CHECK(encoder->hevc == old);

	/* the new one stays */
	shadow_encoder_park(encoder);
	CHECK(shadow_encoder_prepare(encoder, i420) >= 0);
	const FREERDP_HEVC_CONTEXT* fresh = encoder->hevc;
	shadow_encoder_drop_parked(encoder);
	CHECK((encoder->hevc == fresh) && ((encoder->codecs & i420) != 0));
	CHECK(!encoder->parked.hevc && !encoder->parked.used && (encoder->parked.codecs == 0));
	CHECK(encode(encoder, picture));

	/* freed while one is parked: the caller frees the rest, a sanitizer sees a leak */
	shadow_encoder_park(encoder);
	return TRUE;
}

int TestShadowEncoderPark(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	const char* backend = nullptr;
	BOOL hardware = FALSE;
	if (!shadow_encoder_hevc_probe(FALSE, &backend, &hardware))
	{
		(void)printf("no HEVC encoder in this build: skipped\n");
		return 0;
	}

	BOOL ok = FALSE;
	rdpShadowServer* server = calloc(1, sizeof(rdpShadowServer));
	rdpShadowClient* client = calloc(1, sizeof(rdpShadowClient));
	BYTE* picture = malloc(4ull * WIDTH * HEIGHT);
	if (server && client && picture)
	{
		client->server = server;
		client->context.settings = freerdp_settings_new(FREERDP_SETTINGS_SERVER_MODE);
		server->HEVCRateControlMode = FREERDP_HEVC_Q;
		server->HEVCQP = 30;
		server->HEVCBitDepth = 8;
		for (size_t x = 0; x < 4ull * WIDTH * HEIGHT; x++)
			picture[x] = (BYTE)(x * 7 + x / 1021);
		rdpShadowEncoder* encoder =
		    client->context.settings ? shadow_encoder_new_output(client, WIDTH, HEIGHT) : nullptr;
		ok = encoder && test_park(encoder, picture);
		shadow_encoder_free(encoder);
		freerdp_settings_free(client->context.settings);
	}
	free(picture);
	free(client);
	free(server);
	return ok ? 0 : -1;
}
