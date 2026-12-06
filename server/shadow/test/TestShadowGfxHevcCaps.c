#include <stdio.h>

#include <freerdp/config.h>

#include <winpr/wtypes.h>
#include <freerdp/channels/rdpgfx.h>

#include "../shadow_gfx_caps.h"

/* The HEVC flags of the shadow server's GFX caps confirm, and whether it then sends HEVC: a client
 * gets HEVC only when it offered it, whatever the server's /gfx-hevc says. */
typedef struct
{
	const char* what;
	UINT32 version;
	UINT32 offered; /* the client's capability set flags */
	BOOL hevc;      /* the server takes HEVC 4:2:0 */
	BOOL hevc444;   /* the server takes HEVC 4:4:4 */
	UINT32 confirm; /* the HEVC flags the confirm must carry */
	BOOL used;      /* the server sends HEVC */
} hevc_case;

#define AVC_OFF RDPGFX_CAPS_FLAG_AVC_DISABLED
#define HEVC RDPGFX_CAPS_FLAG_HEVC_ENABLE
#define I444 RDPGFX_CAPS_FLAG_HEVC_I444

static const hevc_case cases[] = {
	/* e.g. FreeRDP Web's "Least CPU" without hardware AV1: AVC420 only, no HEVC asked for */
	{ "11.2, AVC off, no HEVC offered, server HEVC on", RDPGFX_CAPVERSION_112, AVC_OFF, TRUE, FALSE,
	  0, FALSE },
	{ "11.5, AVC off, no HEVC offered, server HEVC + 4:4:4 on", RDPGFX_CAPVERSION_115, AVC_OFF,
	  TRUE, TRUE, 0, FALSE },
	{ "11.2, AVC off, HEVC offered, server HEVC on", RDPGFX_CAPVERSION_112, AVC_OFF | HEVC, TRUE,
	  FALSE, HEVC, TRUE },
	{ "11.2, AVC off, HEVC offered, server HEVC off", RDPGFX_CAPVERSION_112, AVC_OFF | HEVC, FALSE,
	  FALSE, 0, FALSE },
	{ "11.5, HEVC + 4:4:4 offered, server 4:2:0 only", RDPGFX_CAPVERSION_115, AVC_OFF | HEVC | I444,
	  TRUE, FALSE, HEVC, TRUE },
	{ "11.5, HEVC + 4:4:4 offered, server both", RDPGFX_CAPVERSION_115, AVC_OFF | HEVC | I444, TRUE,
	  TRUE, HEVC | I444, TRUE },
	{ "11.5, only 4:4:4 offered (no HEVC_ENABLE)", RDPGFX_CAPVERSION_115, AVC_OFF | I444, TRUE,
	  TRUE, 0, FALSE },
	/* FreeRDP Web's /gfx-codec-order:HEVC,AVC420: HEVC with AVC on as the fallback */
	{ "11.5, AVC on, HEVC offered, server HEVC on", RDPGFX_CAPVERSION_115, HEVC, TRUE, FALSE, HEVC,
	  TRUE },
	{ "11.2, AVC on, HEVC offered, server HEVC on", RDPGFX_CAPVERSION_112, HEVC, TRUE, FALSE, HEVC,
	  TRUE },
	{ "11.5, AVC on, HEVC offered, server HEVC off", RDPGFX_CAPVERSION_115, HEVC, FALSE, FALSE, 0,
	  FALSE },
	/* HEVC is not valid before 11.2 */
	{ "11.1, AVC on, HEVC offered, server HEVC on", RDPGFX_CAPVERSION_111, HEVC, TRUE, FALSE, HEVC,
	  FALSE },
};

/* The HEVC chroma the server confirms, level by level (the owner, 2026-12-02): the client's named
 * form > the server's switches and ceilings > what the build has > for an open chroma, 4:4:4
 * whenever an encoder makes it, hardware first picking only that encoder. The encoders found at
 * the start: some encoder makes 4:4:4 (any444), a hardware one makes 4:4:4 (hw444), a hardware
 * one makes 4:2:0 (hw420): the hardware ones must not change the chroma. */
typedef struct
{
	const char* what;
	BOOL offers444;      /* the client offers an 11.5 set with 4:4:4 */
	BOOL ceiling444;     /* the server takes 4:4:4 (not /gfx-hevc:i420) */
	BOOL serverNamed444; /* /gfx-hevc:i444 */
	BOOL clientNamed444; /* the client offers HEVC only with 4:4:4 */
	BOOL any444;
	BOOL hw444;
	BOOL hw420;
	UINT32 confirm; /* the HEVC flags the confirm must carry */
	SHADOW_HEVC_CHROMA_WHY why;
} chroma_case;

#define RT SHADOW_HEVC_CHROMA_RUNTIME
static const chroma_case chroma_cases[] = {
	/* level 4, open */
	{ "open, VideoToolbox passed the 4:4:4 probe", TRUE, TRUE, FALSE, FALSE, TRUE, TRUE, TRUE,
	  HEVC | I444, RT },
	/* VideoToolbox makes 4:2:0 only: still 4:4:4, from Kvazaar (the owner, 2026-12-02, late: an
	 * open chroma never gets a lower form; for a few hours that day this one was 4:2:0) */
	{ "open, VideoToolbox makes only 4:2:0, Kvazaar makes 4:4:4", TRUE, TRUE, FALSE, FALSE, TRUE,
	  FALSE, TRUE, HEVC | I444, RT },
	/* Linux, Windows: no HEVC encoder in hardware (the product owner chose 4:4:4, as before) */
	{ "open, no hardware HEVC encoder, Kvazaar makes 4:4:4", TRUE, TRUE, FALSE, FALSE, TRUE, FALSE,
	  FALSE, HEVC | I444, RT },
	/* level 3 */
	{ "open, no 4:4:4 encoder in the build", TRUE, TRUE, FALSE, FALSE, FALSE, FALSE, TRUE, HEVC,
	  SHADOW_HEVC_CHROMA_NO_ENCODER },
	{ "the client named 4:4:4, no 4:4:4 encoder in the build (it refuses)", TRUE, TRUE, FALSE, TRUE,
	  FALSE, FALSE, TRUE, HEVC, SHADOW_HEVC_CHROMA_NO_ENCODER },
	/* level 1 over level 4: VideoToolbox 4:2:0 only, the client still gets its 4:4:4 */
	{ "the client named 4:4:4, VideoToolbox makes only 4:2:0", TRUE, TRUE, FALSE, TRUE, TRUE, FALSE,
	  TRUE, HEVC | I444, SHADOW_HEVC_CHROMA_CLIENT_NAMED },
	/* level 2: /gfx-hevc:i420 caps whatever the client and the hardware say */
	{ "/gfx-hevc:i420, the client named 4:4:4", TRUE, FALSE, FALSE, TRUE, TRUE, TRUE, TRUE, HEVC,
	  SHADOW_HEVC_CHROMA_SERVER_CEILING },
	{ "/gfx-hevc:i420, open, VideoToolbox makes 4:4:4", TRUE, FALSE, FALSE, FALSE, TRUE, TRUE, TRUE,
	  HEVC, SHADOW_HEVC_CHROMA_SERVER_CEILING },
	/* level 2: /gfx-hevc:i444 insists, in software too */
	{ "/gfx-hevc:i444, open, VideoToolbox makes only 4:2:0", TRUE, TRUE, TRUE, FALSE, TRUE, FALSE,
	  TRUE, HEVC | I444, SHADOW_HEVC_CHROMA_SERVER_NAMED },
	/* level 1: a client that offers no 4:4:4 gets 4:2:0, whatever the server could do */
	{ "the client offers 4:2:0 only, VideoToolbox makes 4:4:4", FALSE, TRUE, FALSE, FALSE, TRUE,
	  TRUE, TRUE, HEVC, SHADOW_HEVC_CHROMA_CLIENT_420 },
	{ "the client offers 4:2:0 only, /gfx-hevc:i444", FALSE, TRUE, TRUE, FALSE, TRUE, FALSE, TRUE,
	  HEVC, SHADOW_HEVC_CHROMA_CLIENT_420 },
};
#undef RT

static int test_chroma(void)
{
	int rc = 0;
	for (size_t x = 0; x < ARRAYSIZE(chroma_cases); x++)
	{
		const chroma_case* c = &chroma_cases[x];
		SHADOW_HEVC_CHROMA_WHY why = SHADOW_HEVC_CHROMA_RUNTIME;
		const UINT32 offered = AVC_OFF | HEVC | (c->offers444 ? I444 : 0);
		const RDPGFX_CAPSET set = { RDPGFX_CAPVERSION_115, 4, offered };
		const BOOL i444 = shadow_gfx_hevc_chroma(
		    shadow_gfx_hevc_client_offers_444(&set, 1), c->ceiling444, c->serverNamed444, c->any444,
		    c->clientNamed444, shadow_gfx_hevc_open_444(c->any444), &why);
		const UINT32 got =
		    shadow_gfx_hevc_confirm_flags(offered, offered, TRUE, i444) & (HEVC | I444);
		const BOOL ok = (got == c->confirm) && (why == c->why);
		(void)fprintf(
		    stderr, "%s: chroma, %s: confirm 0x%04" PRIx32 " (want 0x%04" PRIx32 "), %s\n",
		    ok ? "ok" : "WRONG", c->what, got, c->confirm, shadow_gfx_hevc_chroma_why_str(why));
		if (!ok)
			rc = -1;
	}
	return rc;
}

/* Whether a client named HEVC 4:4:4: with an FRDP_3 carrying RDPGFX_CAPS_FLAG_HEVC_NAMING its
 * RDPGFX_CAPS_FLAG_HEVC_CHROMA_NAMED says it; without FRDP_3 (a third-party client) or with one
 * of a client before 3.35.0 (10-bit only, no marker) it is inferred from the offer's shape.
 * Every shape with every kind of FRDP_3. */
#define NAMED RDPGFX_CAPS_FLAG_HEVC_CHROMA_NAMED
#define MARK RDPGFX_CAPS_FLAG_HEVC_NAMING
static int test_client_named(void)
{
	/* the HEVC sets of an open FreeRDP offer, a strict /gfx:HEVC:i444 and :i420 offer, and one
	 * without HEVC */
	const RDPGFX_CAPSET open[] = { { RDPGFX_CAPVERSION_8, 4, 0 },
		                           { RDPGFX_CAPVERSION_81, 4, RDPGFX_CAPS_FLAG_AVC420_ENABLED },
		                           { RDPGFX_CAPVERSION_107, 4, 0 },
		                           { RDPGFX_CAPVERSION_112, 4, HEVC },
		                           { RDPGFX_CAPVERSION_113, 4, HEVC },
		                           { RDPGFX_CAPVERSION_115, 4, HEVC | I444 } };
	const RDPGFX_CAPSET strict444[] = { { RDPGFX_CAPVERSION_115, 4, AVC_OFF | HEVC | I444 } };
	const RDPGFX_CAPSET strict420[] = { { RDPGFX_CAPVERSION_112, 4, AVC_OFF | HEVC },
		                                { RDPGFX_CAPVERSION_115, 4, AVC_OFF | HEVC } };
	const RDPGFX_CAPSET noHevc[] = { { RDPGFX_CAPVERSION_81, 4, RDPGFX_CAPS_FLAG_AVC420_ENABLED },
		                             { RDPGFX_CAPVERSION_115, 4, I444 } };
	const struct
	{
		const char* what;
		const RDPGFX_CAPSET* sets;
		size_t count;
		BOOL inferred; /* no FRDP_3: the shape */
		BOOL withFlag; /* FRDP_3 with CHROMA_NAMED: an 11.5 4:4:4 set offered */
	} shapes[] = {
		{ "open offer", open, ARRAYSIZE(open), FALSE, TRUE },
		{ "only 11.5 with 4:4:4", strict444, ARRAYSIZE(strict444), TRUE, TRUE },
		{ "only 4:2:0 sets", strict420, ARRAYSIZE(strict420), FALSE, FALSE },
		{ "no HEVC", noHevc, ARRAYSIZE(noHevc), FALSE, FALSE },
		{ "no sets", nullptr, 0, FALSE, FALSE },
	};
	/* FRDP_3 absent; of a client before 3.35.0 (10-bit only, no marker: inferred); of a new
	 * client (the marker: trusted), open, depth named, chroma named, both */
	const struct
	{
		const char* what;
		BOOL present;
		UINT32 flags;
	} frdp3[] = {
		{ "no FRDP_3", FALSE, 0 },
		{ "old FRDP_3 10-bit (no marker)", TRUE, RDPGFX_CAPS_FLAG_HEVC_10BIT },
		{ "new FRDP_3 open", TRUE, MARK },
		{ "new FRDP_3 open, 10-bit", TRUE, MARK | RDPGFX_CAPS_FLAG_HEVC_10BIT },
		{ "new FRDP_3 depth named, chroma open", TRUE, MARK | RDPGFX_CAPS_FLAG_HEVC_DEPTH_NAMED },
		{ "new FRDP_3 chroma named", TRUE, MARK | NAMED },
		{ "new FRDP_3 chroma + depth named, 10-bit", TRUE,
		  MARK | NAMED | RDPGFX_CAPS_FLAG_HEVC_DEPTH_NAMED | RDPGFX_CAPS_FLAG_HEVC_10BIT },
		/* the naming bits without the marker mean nothing */
		{ "FRDP_3 chroma named without the marker", TRUE, NAMED }
	};
	int rc = 0;
	for (size_t x = 0; x < ARRAYSIZE(shapes); x++)
	{
		for (size_t f = 0; f < ARRAYSIZE(frdp3); f++)
		{
			RDPGFX_CAPSET sets[8] = WINPR_C_ARRAY_INIT;
			size_t count = 0;
			if (frdp3[f].present) /* first, as a FreeRDP client sends it */
				sets[count++] = (RDPGFX_CAPSET){ RDPGFX_CAPVERSION_FRDP_3, 4, frdp3[f].flags };
			for (size_t y = 0; y < shapes[x].count; y++)
				sets[count++] = shapes[x].sets[y];

			const BOOL marked = frdp3[f].present && ((frdp3[f].flags & MARK) != 0);
			BOOL fromFrdp3 = !marked;
			const BOOL named = shadow_gfx_hevc_client_named_444(sets, count, &fromFrdp3);
			BOOL want = shapes[x].inferred;
			if (marked)
				want = ((frdp3[f].flags & NAMED) != 0) && shapes[x].withFlag;
			const BOOL ok = (named == want) && (fromFrdp3 == marked);
			(void)fprintf(stderr, "%s: client named 4:4:4, %s, %s: %s (%s)\n", ok ? "ok" : "WRONG",
			              shapes[x].what, frdp3[f].what, named ? "yes" : "no",
			              fromFrdp3 ? "FRDP_3" : "inferred");
			if (!ok)
				rc = -1;
		}
	}
	return rc;
}
#undef NAMED
#undef MARK

/* A named form is sent or refused, never lowered; an open one is the server's choice */
static int test_named_refusal(void)
{
	const UINT32 N = RDPGFX_CAPS_FLAG_HEVC_NAMING;
	const UINT32 D = RDPGFX_CAPS_FLAG_HEVC_DEPTH_NAMED;
	const UINT32 C = RDPGFX_CAPS_FLAG_HEVC_CHROMA_NAMED;
	const UINT32 T = RDPGFX_CAPS_FLAG_HEVC_10BIT;
	const struct
	{
		const char* what;
		UINT32 flags;
		BOOL named444;
		BOOL hevc444;
		BOOL encodesHevc;
		UINT32 serverDepth;
		BOOL encodes10;
		BOOL refused;
	} cases[] = {
		{ "open, no 10-bit encoder: 8-bit, the server's choice", N | T, FALSE, FALSE, TRUE, 10,
		  FALSE, FALSE },
		{ "open, no HEVC at all: another codec, the server's choice", N | T, FALSE, FALSE, FALSE,
		  10, FALSE, FALSE },
		{ "old FRDP_3 without NAMING: 10-bit is information only", T | D, FALSE, FALSE, TRUE, 10,
		  FALSE, FALSE },
		{ "named 10, encoder makes it: sent", N | D | T, FALSE, FALSE, TRUE, 10, TRUE, FALSE },
		{ "named 10, no 10-bit encoder: refused", N | D | T, FALSE, FALSE, TRUE, 10, FALSE, TRUE },
		{ "named 10, server set to 8-bit: refused", N | D | T, FALSE, FALSE, TRUE, 8, TRUE, TRUE },
		{ "named 8, no 10-bit encoder: sent", N | D, FALSE, FALSE, TRUE, 10, FALSE, FALSE },
		{ "named 4:4:4, chosen 4:4:4: sent", N | C, TRUE, TRUE, TRUE, 10, FALSE, FALSE },
		{ "named 4:4:4, no 4:4:4: refused", N | C, TRUE, FALSE, TRUE, 10, FALSE, TRUE },
		{ "named 4:4:4 (inferred), no 4:4:4: refused", 0, TRUE, FALSE, TRUE, 10, FALSE, TRUE },
		{ "named 4:4:4 10, no 4:4:4 10-bit encoder: refused", N | C | D | T, TRUE, TRUE, TRUE, 10,
		  FALSE, TRUE },
		{ "named 4:2:0, no HEVC at all: refused", N | C, FALSE, FALSE, FALSE, 10, FALSE, TRUE },
	};
	int rc = 0;
	for (size_t x = 0; x < ARRAYSIZE(cases); x++)
	{
		const char* why = shadow_gfx_hevc_named_refusal(cases[x].flags, cases[x].named444,
		                                                cases[x].hevc444, cases[x].encodesHevc,
		                                                cases[x].serverDepth, cases[x].encodes10);
		const BOOL ok = ((why != nullptr) == cases[x].refused);
		(void)fprintf(stderr, "%s: %s: %s\n", ok ? "ok" : "WRONG", cases[x].what,
		              why ? why : "not refused");
		if (!ok)
			rc = -1;
	}
	return rc;
}

int TestShadowGfxHevcCaps(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	int rc = test_chroma();
	if (test_client_named() != 0)
		rc = -1;
	if (test_named_refusal() != 0)
		rc = -1;
	for (size_t x = 0; x < ARRAYSIZE(cases); x++)
	{
		const hevc_case* c = &cases[x];
		/* the confirm starts as a copy of the offered set, as shadow_client.c makes it */
		const UINT32 confirm =
		    shadow_gfx_hevc_confirm_flags(c->offered, c->offered, c->hevc, c->hevc444);
		const UINT32 got = confirm & (HEVC | I444);
		const BOOL used = shadow_gfx_hevc_used(c->version, confirm, c->hevc, c->hevc444);
		const BOOL ok = (got == c->confirm) && (used == c->used) &&
		                ((confirm & ~(HEVC | I444)) == (c->offered & ~(HEVC | I444)));
		(void)fprintf(stderr,
		              "%s: %s: confirm HEVC flags 0x%04" PRIx32 " (want 0x%04" PRIx32
		              "), HEVC sent %s (want %s)\n",
		              ok ? "ok" : "WRONG", c->what, got, c->confirm, used ? "yes" : "no",
		              c->used ? "yes" : "no");
		if (!ok)
			rc = -1;
	}
	return rc;
}
