/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * A session's encoder: what it opened ends with it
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

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>

#include <winpr/synch.h>

#include "../shadow.h"
#include "../shadow_encoder.h"
#include "../shadow_screen.h"
#include "../shadow_webtransport.h"

#define WIDTH 320
#define HEIGHT 256
#define ROUNDS 5

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return -1;                                                       \
		}                                                                    \
	} while (0)

/* stand-ins: what shadow_encoder.c tells a connected client needs the whole server, no session
 * here gets that far */
UINT32 shadow_screen_shared_mask(WINPR_ATTR_UNUSED const rdpShadowServer* server)
{
	return 0;
}

void shadow_webtransport_check(WINPR_ATTR_UNUSED rdpShadowClient* client)
{
}

/* the threads of this process, 0 where the system does not list them (no /proc) */
static size_t threads(void)
{
	size_t count = 0;
	DIR* dir = opendir("/proc/self/task");
	if (!dir)
		return 0;
	// NOLINTNEXTLINE(concurrency-mt-unsafe)
	for (const struct dirent* e = readdir(dir); e; e = readdir(dir))
	{
		if (e->d_name[0] != '.')
			count++;
	}
	(void)closedir(dir);
	return count;
}

/* One session: the first picture opens the encoder and its worker threads. restart: the client
 * is activated again (a resize): a new stream, so the same picture is sent once more */
static int session(rdpShadowClient* client, const BYTE* picture, BOOL restart)
{
	rdpShadowEncoder* encoder = shadow_encoder_new_output(client, WIDTH, HEIGHT);
	CHECK(encoder);

	for (int x = 0; x < (restart ? 2 : 1); x++)
	{
		const RECTANGLE_16 all = { 0, 0, WIDTH, HEIGHT };
		BYTE* data = nullptr;
		UINT32 size = 0;
		RDPGFX_H264_METABLOCK meta = WINPR_C_ARRAY_INIT;

		CHECK(shadow_encoder_prepare(encoder, FREERDP_CODEC_HEVC_I420) >= 0);
		CHECK(encoder->hevc);
		CHECK((encoder->codecs & FREERDP_CODEC_HEVC_I420) != 0);
		const INT32 rc = freerdp_hevc_compress(encoder->hevc, picture, PIXEL_FORMAT_BGRX32,
		                                       WIDTH * 4, WIDTH, HEIGHT, &all, &data, &size, &meta);
		free_h264_metablock(&meta);
		CHECK(rc >= 0);
		CHECK(size > 0);
		if (x == 0 && restart)
			CHECK(shadow_encoder_reset(encoder) >= 0);
	}

	shadow_encoder_free(encoder);
	return 0;
}

int TestShadowEncoderFree(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	const char* backend = nullptr;
	BOOL hardware = FALSE;
	if (!shadow_encoder_hevc_probe(FALSE, &backend, &hardware))
	{
		(void)printf("no HEVC encoder in this build: skipped\n");
		return 0;
	}

	int rc = -1;
	rdpShadowServer* server = calloc(1, sizeof(rdpShadowServer));
	rdpShadowClient* client = calloc(1, sizeof(rdpShadowClient));
	BYTE* picture = malloc(4ull * WIDTH * HEIGHT);
	if (!server || !client || !picture)
		goto fail;
	client->server = server;
	client->context.settings = freerdp_settings_new(FREERDP_SETTINGS_SERVER_MODE);
	if (!client->context.settings)
		goto fail;
	server->HEVCRateControlMode = FREERDP_HEVC_Q;
	server->HEVCQP = 30;
	server->HEVCBitDepth = 8;
	for (size_t x = 0; x < 4ull * WIDTH * HEIGHT; x++)
		picture[x] = (BYTE)(x * 7 + x / 1021);

	/* the first one also starts what the process keeps (the thread pool) */
	if (session(client, picture, FALSE) < 0)
		goto fail;
	const size_t before = threads();
	for (int x = 0; x < ROUNDS; x++)
	{
		if (session(client, picture, FALSE) < 0)
			goto fail;
	}

	/* a joined thread may be listed a moment longer */
	size_t after = threads();
	for (int x = 0; (x < 100) && (after > before); x++)
	{
		Sleep(10);
		after = threads();
	}
	(void)printf("threads: %" PRIuz " after one session, %" PRIuz " after %d more\n", before, after,
	             ROUNDS);
	if (after > before)
	{
		(void)fprintf(stderr, "sessions that ended left threads of their encoders\n");
		goto fail;
	}
	rc = session(client, picture, TRUE);
fail:
	if (client)
		freerdp_settings_free(client->context.settings);
	free(picture);
	free(client);
	free(server);
	return rc;
}
