/**
 * FreeRDP: A Remote Desktop Protocol Implementation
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

/* The AV1 and AV2 depth of a GFX caps confirm (shadow_gfx_av1_confirm_flags,
 * shadow_gfx_av2_confirm_flags): 10-bit only by the server's own bit, never by an echo of the
 * client's, and 8 by default (the PO, 2026-12-05); AV2 decides as AV1 does, in its own set */

#include <stdio.h>

#include <freerdp/config.h>

#include <winpr/wtypes.h>
#include <freerdp/channels/rdpgfx.h>

#include "../shadow_gfx_av1_caps.h"

#define SUP RDPGFX_CAPS_FLAG_AV1_10BIT_SUPPORTED
#define NAMED RDPGFX_CAPS_FLAG_AV1_10BIT_NAMED
#define CONF RDPGFX_CAPS_FLAG_AV1_10BIT_CONFIRMED
#define I444OFF RDPGFX_CAPS_FLAG_AV1_I444_DISABLED

typedef struct
{
	const char* name;
	UINT32 offered;     /* the client's FRDP_1 flags */
	UINT32 serverDepth; /* av1:bit-depth: 0, 8 or 10 */
	BOOL encodes10;     /* a 10-bit AV1 encoder here */
	BOOL ten;           /* the confirm says 10-bit */
} av1_case;

static const av1_case cases[] = {
	/* an old client, or AV1:<chroma>:8 */
	{ "no 10-bit offered, server default", 0, 0, TRUE, FALSE },
	{ "no 10-bit offered, av1:bit-depth:10", 0, 10, TRUE, FALSE },
	/* a client that decodes it and named no depth: 8 unless the server is set up for 10 */
	{ "offered, server default", SUP, 0, TRUE, FALSE },
	{ "offered, av1:bit-depth:10", SUP, 10, TRUE, TRUE },
	{ "offered, av1:bit-depth:8", SUP, 8, TRUE, FALSE },
	{ "offered, av1:bit-depth:10, no 10-bit encoder", SUP, 10, FALSE, FALSE },
	/* AV1:<chroma>:10 named: 10 whenever this server can, else no CONFIRMED (the client ends) */
	{ "named, server default", SUP | NAMED, 0, TRUE, TRUE },
	{ "named, av1:bit-depth:10", SUP | NAMED, 10, TRUE, TRUE },
	{ "named, av1:bit-depth:8", SUP | NAMED, 8, TRUE, FALSE },
	{ "named, no 10-bit encoder", SUP | NAMED, 0, FALSE, FALSE },
	/* NAMED without SUPPORTED is no ask: a client never sends it, an odd one gets 8 */
	{ "named alone", NAMED, 10, TRUE, FALSE },
	/* a client that sets CONFIRMED itself gets nothing from it */
	{ "client set CONFIRMED", CONF, 10, TRUE, FALSE },
	{ "client set CONFIRMED, server default", SUP | CONF, 0, TRUE, FALSE },
	/* the other flags go through as they were */
	{ "4:2:0 only, named", SUP | NAMED | I444OFF, 0, TRUE, TRUE },
};

typedef UINT32 (*confirm_fn)(UINT32 offered, UINT32 confirm, UINT32 serverDepth, BOOL encodes10,
                             const char** why);

static int check_codec(const char* codec, confirm_fn fn)
{
	int rc = 0;
	for (size_t x = 0; x < ARRAYSIZE(cases); x++)
	{
		const av1_case* c = &cases[x];
		const char* why = nullptr;
		/* the confirm starts as a copy of the offered set, as shadow_client.c makes it */
		const UINT32 confirm = fn(c->offered, c->offered, c->serverDepth, c->encodes10, &why);
		const BOOL ten = (confirm & CONF) != 0;
		const BOOL clientBitsGone = (confirm & (SUP | NAMED)) == 0;
		const BOOL othersKept = (confirm & ~(SUP | NAMED | CONF)) == (c->offered & ~(SUP | NAMED | CONF));
		const BOOL ok = (ten == c->ten) && clientBitsGone && othersKept && why && (why[0] != '\0');
		(void)fprintf(stderr, "%s: %s %s: confirm 0x%08" PRIx32 ", %s-bit (want %s) - %s\n",
		              ok ? "ok" : "FAIL", codec, c->name, confirm, ten ? "10" : "8",
		              c->ten ? "10" : "8", why ? why : "(no reason)");
		if (!ok)
			rc = -1;
	}
	return rc;
}

int TestShadowGfxAV1Caps(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	int rc = 0;
#if defined(WITH_GFX_AV1)
	if (check_codec("AV1", shadow_gfx_av1_confirm_flags) != 0)
		rc = -1;
#endif
#if defined(WITH_GFX_AV2)
	if (check_codec("AV2", shadow_gfx_av2_confirm_flags) != 0)
		rc = -1;
#endif
	return rc;
}
