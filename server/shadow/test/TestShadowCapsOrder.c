#include <freerdp/config.h>

#include <stdio.h>

#include <winpr/wtypes.h>

#include "../shadow_caps_order.h"

/* The client's own order of its GFX capability sets (shadow_caps_client_order): its last
 * supported set first; a set whose codec the server does not send after the others. */

#if defined(WITH_GFX_AV1) && defined(WITH_GFX_AV2) && defined(WITH_GFX_AZURE)
/* the server's versions, every codec built in */
static const UINT32 supported[] = {
	RDPGFX_CAPVERSION_FRDP_2, RDPGFX_CAPVERSION_FRDP_1, RDPGFX_CAPVERSION_115,
	RDPGFX_CAPVERSION_113,    RDPGFX_CAPVERSION_112,    RDPGFX_CAPVERSION_111,
	RDPGFX_CAPVERSION_107,    RDPGFX_CAPVERSION_106,    RDPGFX_CAPVERSION_106_ERR,
	RDPGFX_CAPVERSION_105,    RDPGFX_CAPVERSION_104,    RDPGFX_CAPVERSION_103,
	RDPGFX_CAPVERSION_102,    RDPGFX_CAPVERSION_101,    RDPGFX_CAPVERSION_10,
};

#define SETS(name, ...)                                           \
	static const UINT32 name##_v[] = { __VA_ARGS__ };             \
	RDPGFX_CAPSET name[ARRAYSIZE(name##_v)] = WINPR_C_ARRAY_INIT; \
	for (size_t i_ = 0; i_ < ARRAYSIZE(name##_v); i_++)           \
	name[i_].version = name##_v[i_]

static BOOL expect(const char* what, const RDPGFX_CAPSET* sets, size_t count, BOOL av2, BOOL av1,
                   BOOL hevc, size_t size, const UINT32* want, size_t wantCount)
{
	UINT32 got[32] = WINPR_C_ARRAY_INIT;
	const size_t n = shadow_caps_client_order(sets, count, supported, ARRAYSIZE(supported), av2,
	                                          av1, hevc, got, size);
	BOOL ok = (n == wantCount);
	for (size_t x = 0; ok && (x < n); x++)
		ok = (got[x] == want[x]);
	(void)fprintf(stderr, "%s %s:", ok ? "ok  " : "FAIL", what);
	for (size_t x = 0; x < n; x++)
		(void)fprintf(stderr, " 0x%05" PRIx32, got[x]);
	(void)fprintf(stderr, "\n");
	return ok;
}

int TestShadowCapsOrder(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	int rc = 0;

	/* a client without an order of its own: ascending, so the server's own order */
	SETS(plain, RDPGFX_CAPVERSION_8, RDPGFX_CAPVERSION_81, RDPGFX_CAPVERSION_10,
	     RDPGFX_CAPVERSION_101, RDPGFX_CAPVERSION_102, RDPGFX_CAPVERSION_103, RDPGFX_CAPVERSION_104,
	     RDPGFX_CAPVERSION_105, RDPGFX_CAPVERSION_106, RDPGFX_CAPVERSION_107, RDPGFX_CAPVERSION_111,
	     RDPGFX_CAPVERSION_112, RDPGFX_CAPVERSION_113, RDPGFX_CAPVERSION_115,
	     RDPGFX_CAPVERSION_FRDP_1, RDPGFX_CAPVERSION_FRDP_2);
	{
		const UINT32 want[] = { RDPGFX_CAPVERSION_FRDP_2, RDPGFX_CAPVERSION_FRDP_1,
			                    RDPGFX_CAPVERSION_115,    RDPGFX_CAPVERSION_113,
			                    RDPGFX_CAPVERSION_112,    RDPGFX_CAPVERSION_111,
			                    RDPGFX_CAPVERSION_107,    RDPGFX_CAPVERSION_106,
			                    RDPGFX_CAPVERSION_105,    RDPGFX_CAPVERSION_104,
			                    RDPGFX_CAPVERSION_103,    RDPGFX_CAPVERSION_102,
			                    RDPGFX_CAPVERSION_101,    RDPGFX_CAPVERSION_10 };
		if (!expect("ascending, all on: the server's order, 8.x left out", plain, ARRAYSIZE(plain),
		            TRUE, TRUE, TRUE, 32, want, ARRAYSIZE(want)))
			rc = -1;
	}
	{
		const UINT32 want[] = { RDPGFX_CAPVERSION_FRDP_1, RDPGFX_CAPVERSION_115 };
		if (!expect("ascending, AV2 off: FRDP_1 first, FRDP_2 last", plain, ARRAYSIZE(plain), FALSE,
		            TRUE, TRUE, 2, want, ARRAYSIZE(want)))
			rc = -1;
	}

	/* freerdp-tk's HEVC entry, /gfx-codec-order:HEVC,AV1,AVC420: 10.x, FRDP_1, then 11.x last */
	SETS(tk, RDPGFX_CAPVERSION_10, RDPGFX_CAPVERSION_107, RDPGFX_CAPVERSION_FRDP_1,
	     RDPGFX_CAPVERSION_111, RDPGFX_CAPVERSION_115);
	{
		const UINT32 want[] = { RDPGFX_CAPVERSION_115, RDPGFX_CAPVERSION_111,
			                    RDPGFX_CAPVERSION_FRDP_1, RDPGFX_CAPVERSION_107,
			                    RDPGFX_CAPVERSION_10 };
		if (!expect("tk HEVC, all on: 11.x first", tk, ARRAYSIZE(tk), TRUE, TRUE, TRUE, 32, want,
		            ARRAYSIZE(want)))
			rc = -1;
	}
	{
		const UINT32 want[] = { RDPGFX_CAPVERSION_FRDP_1, RDPGFX_CAPVERSION_107,
			                    RDPGFX_CAPVERSION_10, RDPGFX_CAPVERSION_115,
			                    RDPGFX_CAPVERSION_111 };
		if (!expect("tk HEVC, HEVC off: AV1 first, 11.x after everything", tk, ARRAYSIZE(tk), TRUE,
		            TRUE, FALSE, 32, want, ARRAYSIZE(want)))
			rc = -1;
	}
	{
		const UINT32 want[] = { RDPGFX_CAPVERSION_107, RDPGFX_CAPVERSION_10, RDPGFX_CAPVERSION_115,
			                    RDPGFX_CAPVERSION_111, RDPGFX_CAPVERSION_FRDP_1 };
		if (!expect("tk HEVC, HEVC and AV1 off: 10.7 first", tk, ARRAYSIZE(tk), TRUE, FALSE, FALSE,
		            32, want, ARRAYSIZE(want)))
			rc = -1;
	}

	/* an order of its own with AV1 last; unknown and 8.x sets and a repeated set */
	SETS(own, RDPGFX_CAPVERSION_FRDP_2, 0x12345, RDPGFX_CAPVERSION_81, RDPGFX_CAPVERSION_106,
	     RDPGFX_CAPVERSION_106, RDPGFX_CAPVERSION_FRDP_1);
	{
		const UINT32 want[] = { RDPGFX_CAPVERSION_FRDP_1, RDPGFX_CAPVERSION_106,
			                    RDPGFX_CAPVERSION_FRDP_2 };
		if (!expect("own order, AV1 last: FRDP_1 before FRDP_2, each once", own, ARRAYSIZE(own),
		            TRUE, TRUE, TRUE, 32, want, ARRAYSIZE(want)))
			rc = -1;
	}
	{
		const UINT32 want[] = { RDPGFX_CAPVERSION_FRDP_1 };
		if (!expect("size 1", own, ARRAYSIZE(own), TRUE, TRUE, TRUE, 1, want, ARRAYSIZE(want)))
			rc = -1;
	}
	if (!expect("no sets", own, 0, TRUE, TRUE, TRUE, 32, nullptr, 0))
		rc = -1;

	/* FreeRDP's information only set first, as our clients send it: its flags are read, and it
	 * is never a version to confirm, even when the server's list named it */
	SETS(info, RDPGFX_CAPVERSION_FRDP_3, RDPGFX_CAPVERSION_107, RDPGFX_CAPVERSION_115);
	info[0].flags = RDPGFX_CAPS_FLAG_HEVC_10BIT;
	{
		const UINT32 want[] = { RDPGFX_CAPVERSION_115, RDPGFX_CAPVERSION_107 };
		if (!expect("FRDP_3 first: 11.5 then 10.7, never FRDP_3", info, ARRAYSIZE(info), TRUE, TRUE,
		            TRUE, 32, want, ARRAYSIZE(want)))
			rc = -1;
		const UINT32 withInfo[] = { RDPGFX_CAPVERSION_FRDP_3, RDPGFX_CAPVERSION_115,
			                        RDPGFX_CAPVERSION_107 };
		UINT32 got[8] = WINPR_C_ARRAY_INIT;
		const size_t n =
		    shadow_caps_client_order(info, ARRAYSIZE(info), withInfo, ARRAYSIZE(withInfo), TRUE,
		                             TRUE, TRUE, got, ARRAYSIZE(got));
		for (size_t x = 0; x < n; x++)
		{
			if (got[x] == RDPGFX_CAPVERSION_FRDP_3)
			{
				(void)fprintf(stderr, "FRDP_3 returned as a version to confirm\n");
				rc = -1;
			}
		}
	}
	if ((shadow_caps_hevc_flags(info, ARRAYSIZE(info)) != RDPGFX_CAPS_FLAG_HEVC_10BIT) ||
	    (shadow_caps_hevc_flags(own, ARRAYSIZE(own)) != 0) || (shadow_caps_hevc_flags(own, 0) != 0))
	{
		(void)fprintf(stderr, "FRDP_3 flags not read as sent\n");
		rc = -1;
	}

	/* a strict FreeRDP client with /gfx:HEVC:i420,AVC420 offers 8.1 with AVC420 and 11.2+ with
	 * HEVC and AVC off: a server without HEVC takes 8.1 (AVC420), one with HEVC 11.x; with
	 * /gfx:AVC444 (AVC on in 11.x) 8.1 never goes first */
	SETS(strict, RDPGFX_CAPVERSION_81, RDPGFX_CAPVERSION_112, RDPGFX_CAPVERSION_115);
	strict[0].flags = RDPGFX_CAPS_FLAG_AVC420_ENABLED | RDPGFX_CAPS_FLAG_SMALL_CACHE;
	strict[1].flags = RDPGFX_CAPS_FLAG_AVC_DISABLED | RDPGFX_CAPS_FLAG_HEVC_ENABLE;
	strict[2].flags = RDPGFX_CAPS_FLAG_AVC_DISABLED | RDPGFX_CAPS_FLAG_HEVC_ENABLE;
	{
		const BOOL noHevc =
		    shadow_caps_81_first(strict, ARRAYSIZE(strict), RDPGFX_CAPVERSION_115, FALSE);
		const BOOL hevc =
		    shadow_caps_81_first(strict, ARRAYSIZE(strict), RDPGFX_CAPVERSION_115, TRUE);
		strict[2].flags &= ~RDPGFX_CAPS_FLAG_AVC_DISABLED;
		const BOOL avcOn =
		    shadow_caps_81_first(strict, ARRAYSIZE(strict), RDPGFX_CAPVERSION_115, FALSE);
		strict[2].flags |= RDPGFX_CAPS_FLAG_AVC_DISABLED;
		strict[0].flags = 0;
		const BOOL no81 =
		    shadow_caps_81_first(strict, ARRAYSIZE(strict), RDPGFX_CAPVERSION_115, FALSE);
		const BOOL ok = noHevc && !hevc && !avcOn && !no81;
		(void)fprintf(stderr,
		              "%s 8.1 first: HEVC off %d, HEVC on %d, 11.5 with AVC %d, 8.1 without "
		              "AVC420 %d\n",
		              ok ? "ok  " : "FAIL", noHevc, hevc, avcOn, no81);
		if (!ok)
			rc = -1;
	}

	return rc;
}
#else
/* a build without AV1, AV2 or HEVC: 10.x only, the client's last first, 8.x left out */
int TestShadowCapsOrder(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	static const UINT32 supported[] = { RDPGFX_CAPVERSION_107, RDPGFX_CAPVERSION_106,
		                                RDPGFX_CAPVERSION_10 };
	RDPGFX_CAPSET sets[4] = WINPR_C_ARRAY_INIT;
	sets[0].version = RDPGFX_CAPVERSION_8;
	sets[1].version = RDPGFX_CAPVERSION_107;
	sets[2].version = RDPGFX_CAPVERSION_10;
	sets[3].version = RDPGFX_CAPVERSION_81;
	UINT32 got[8] = WINPR_C_ARRAY_INIT;
	const size_t n =
	    shadow_caps_client_order(sets, ARRAYSIZE(sets), supported, ARRAYSIZE(supported), FALSE,
	                             FALSE, FALSE, got, ARRAYSIZE(got));
	(void)fprintf(stderr, "10.x only: %" PRIuz " versions\n", n);
	if ((n != 2) || (got[0] != RDPGFX_CAPVERSION_10) || (got[1] != RDPGFX_CAPVERSION_107))
		return -1;
	return 0;
}
#endif
