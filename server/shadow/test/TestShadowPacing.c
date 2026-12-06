#include <stdio.h>

#include "../shadow_pacing.h"

static int check(const char* what, BOOL ok)
{
	if (!ok)
		(void)fprintf(stderr, "%s: failed\n", what);
	return ok ? 1 : 0;
}

int TestShadowPacing(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	int ok = 1;

	/* the capture rate: the fastest client's, whatever the order; a stalled one (5) never wins */
	const UINT32 liveFirst[] = { 30, 5 };
	const UINT32 stalledFirst[] = { 5, 30 };
	const UINT32 alone[] = { 5 };
	ok &= check("live first", shadow_pacing_capture_rate(liveFirst, 2, 5) == 30);
	ok &= check("stalled first", shadow_pacing_capture_rate(stalledFirst, 2, 5) == 30);
	ok &= check("stalled alone", shadow_pacing_capture_rate(alone, 1, 30) == 5);
	ok &= check("no client", shadow_pacing_capture_rate(nullptr, 0, 24) == 24);
	const UINT32 zero[] = { 0, 0 };
	ok &= check("no suggestion", shadow_pacing_capture_rate(zero, 2, 24) == 24);

	/* gone: frames in flight, not minimized, silent for the limit */
	const UINT64 limit = SHADOW_PACING_GONE_MS;
	ok &= check("dead", shadow_pacing_client_gone(100000, 100000 - limit, 8, FALSE, limit));
	ok &= check("just before", !shadow_pacing_client_gone(100000, 100001 - limit, 8, FALSE, limit));
	/* an unchanged screen: nothing in flight, never gone however long it is quiet */
	ok &= check("idle", !shadow_pacing_client_gone(10000000, 0, 0, FALSE, limit));
	/* minimized (Suppress Output): owes no acknowledgement */
	ok &= check("minimized", !shadow_pacing_client_gone(10000000, 0, 8, TRUE, limit));
	/* a slow link: heard 600 ms ago, frames in flight */
	ok &= check("slow", !shadow_pacing_client_gone(100000, 99400, 8, FALSE, limit));
	/* a clock that went back (heard "after" now) is not a silence */
	ok &= check("clock", !shadow_pacing_client_gone(1000, 5000, 8, FALSE, limit));

	return ok ? 0 : -1;
}
