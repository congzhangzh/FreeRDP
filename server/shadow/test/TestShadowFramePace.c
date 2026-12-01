#include <stdio.h>

#include <winpr/wtypes.h>

#include "../shadow_frame_pace.h"

#define MS 1000000ull

WINPR_ATTR_NODISCARD
static BOOL expect(const char* what, UINT64 began, UINT64 last, UINT64 now, UINT64 lead, BOOL due)
{
	if (shadow_frame_pace_due(began, last, now, lead) == due)
		return TRUE;
	(void)fprintf(stderr,
	              "%s: began %" PRIu64 " last %" PRIu64 " now %" PRIu64 " lead %" PRIu64
	              ": expected %s\n",
	              what, began, last, now, lead, due ? "due" : "not due");
	return FALSE;
}

/* A 60 ms encode began at 1000 ms, the timer ticks every 16.7 ms, a grab takes 7 ms: the lead is
 * 23.7 ms, so captures are skipped until 36.3 ms before its end and taken from there on. */
int TestShadowFramePace(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	const UINT64 began = 1000 * MS;
	const UINT64 last = 60 * MS;
	const UINT64 lead = 16700000ull + 7 * MS;

	if (!expect("not encoding", 0, last, began, lead, TRUE) ||
	    !expect("no encode length yet", began, 0, began, lead, TRUE) ||
	    !expect("encode just began", began, last, began, lead, FALSE) ||
	    !expect("mid-encode", began, last, began + 30 * MS, lead, FALSE) ||
	    !expect("one ns before the lead", began, last, began + last - lead - 1, lead, FALSE) ||
	    !expect("at the lead", began, last, began + last - lead, lead, TRUE) ||
	    !expect("near the end", began, last, began + 55 * MS, lead, TRUE) ||
	    !expect("at the end", began, last, began + last, lead, TRUE) ||
	    !expect("overdue", began, last, began + 200 * MS, lead, TRUE) ||
	    /* a clock read on another thread just before the encode's stamp */
	    !expect("now before began", began, last, began - 1 * MS, lead, FALSE) ||
	    /* an encode shorter than the lead is always due: every tick is grabbed, as before */
	    !expect("short encodes", began, 10 * MS, began, lead, TRUE) ||
	    !expect("no lead", began, last, began + 59 * MS, 0, FALSE))
		return -1;
	return 0;
}
