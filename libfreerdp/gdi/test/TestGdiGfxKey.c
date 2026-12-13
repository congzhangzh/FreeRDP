/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * gfx_key.c: a key picture asked of the server after a decoder fell back mid-stream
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

#include "gfx_key.h"

static int failures = 0;

#define CHECK(cond)                                                                 \
	do                                                                              \
	{                                                                               \
		if (!(cond))                                                                \
		{                                                                           \
			(void)fprintf(stderr, "%s:%d: %s failed\n", __func__, __LINE__, #cond); \
			failures++;                                                             \
		}                                                                           \
	} while (0)

static FREERDP_DECODE_RESULT result_of(FREERDP_DECODE_STATUS status, BOOL keyFrame, BOOL fellBack)
{
	FREERDP_DECODE_RESULT r = { 0 };
	r.status = status;
	r.keyFrame = keyFrame;
	r.fellBack = fellBack;
	return r;
}

int TestGdiGfxKey(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	GDI_GFX_KEY key = { 0 };
	const UINT64 t = 100000;
	const FREERDP_DECODE_RESULT picture = result_of(FREERDP_DECODE_PICTURE, FALSE, FALSE);
	const FREERDP_DECODE_RESULT failed = result_of(FREERDP_DECODE_FAILED, FALSE, FALSE);

	/* a stream that decodes: nothing asked */
	CHECK(gdi_gfx_key_step(&key, 1, &picture, t) == GDI_GFX_KEY_NOTHING);
	CHECK(gdi_gfx_key_step(&key, 1, &failed, t) == GDI_GFX_KEY_NOTHING);

	/* a fall back on a key picture: the next decoder takes it, nothing asked */
	const FREERDP_DECODE_RESULT onKey = result_of(FREERDP_DECODE_PICTURE, TRUE, TRUE);
	CHECK(gdi_gfx_key_step(&key, 1, &onKey, t) == GDI_GFX_KEY_NOTHING);

	/* mid-stream (Chrome 159's WebCodecs 1.5 s in): asked at once */
	const FREERDP_DECODE_RESULT mid = result_of(FREERDP_DECODE_FAILED, FALSE, TRUE);
	CHECK(gdi_gfx_key_step(&key, 1, &mid, t) == GDI_GFX_KEY_ASK);
	CHECK(key.asks == 1);
	/* the next pictures before the key: not again within GDI_GFX_KEY_ASK_MS... */
	CHECK(gdi_gfx_key_step(&key, 1, &failed, t + 500) == GDI_GFX_KEY_NOTHING);
	/* ...a sticky fellBack does not start over either */
	CHECK(gdi_gfx_key_step(&key, 1, &mid, t + 600) == GDI_GFX_KEY_NOTHING);
	/* another surface's pictures do not end the wait */
	CHECK(gdi_gfx_key_step(&key, 2, &picture, t + 700) == GDI_GFX_KEY_NOTHING);
	CHECK(key.waiting);
	/* still nothing after GDI_GFX_KEY_ASK_MS: asked again */
	CHECK(gdi_gfx_key_step(&key, 1, &failed, t + GDI_GFX_KEY_ASK_MS) == GDI_GFX_KEY_ASK);
	CHECK(key.asks == 2);
	/* the key came, a picture: done */
	const FREERDP_DECODE_RESULT keyPicture = result_of(FREERDP_DECODE_PICTURE, TRUE, FALSE);
	CHECK(gdi_gfx_key_step(&key, 1, &keyPicture, t + 2100) == GDI_GFX_KEY_RECOVERED);
	CHECK(!key.waiting);
	CHECK(gdi_gfx_key_step(&key, 1, &failed, t + 9000) == GDI_GFX_KEY_NOTHING);

	/* a server that never sends one: GDI_GFX_KEY_ASKS_MAX asks, then the client gives up */
	GDI_GFX_KEY never = { 0 };
	UINT64 now = t;
	UINT32 asks = 0;
	GDI_GFX_KEY_STEP step = gdi_gfx_key_step(&never, 3, &mid, now);
	while (step == GDI_GFX_KEY_ASK)
	{
		asks++;
		now += GDI_GFX_KEY_ASK_MS;
		step = gdi_gfx_key_step(&never, 3, &failed, now);
	}
	CHECK(asks == GDI_GFX_KEY_ASKS_MAX);
	CHECK(step == GDI_GFX_KEY_GAVE_UP);
	CHECK(!never.waiting);

	(void)fprintf(stderr, "TestGdiGfxKey: %s (%d failed)\n", failures ? "FAILURE" : "SUCCESS",
	              failures);
	return failures ? -1 : 0;
}
