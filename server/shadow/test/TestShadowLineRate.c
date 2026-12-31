/* The byte control and the quality control together, as shadow_client.c calls them, over a line
 * with a rate, a round trip and stalls (a lost packet, a busy client): a line that carries a lot
 * must not be taken for a slow one because little was sent, and a slow one must still be seen. */
#include <stdio.h>
#include <string.h>

#include "../shadow_gfx_bytes.h"
#include "../shadow_quality.h"

#define MS 1000000ull
#define WIDTH 2560u /* 40 x 25 blocks */
#define HEIGHT 1600u
#define FRAMES 64u

typedef struct
{
	const char* name;
	UINT32 rttMs;
	UINT32 startKbps; /* measured at the connection */
	UINT32 kbps;
	UINT32 fallAt; /* s, 0: never; from then on fallKbps */
	UINT32 fallKbps;
	BOOL types;      /* 1.5 KB eight times a second */
	UINT32 scrollAt; /* s: from then on 20 KB ten times a second, at offset 0 */
	BOOL screens;    /* a new screen every 15 s, 140 KB at offset 0 */
	BOOL stalls;     /* nothing arrives for 500 ms, every 13 s */
} Line;

typedef struct
{
	UINT32 screens;  /* after the first one */
	UINT32 blurred;  /* of them the coarse ones */
	UINT64 lowKbps;  /* the lowest reading after the first 20 s */
	UINT64 lastKbps; /* the last one */
	UINT64 fallMs;   /* from the fall until the picture's rate is under 1 Mbit/s */
	UINT64 ackMs;    /* the longest acknowledgement delay before the fall */
} Seen;

typedef struct
{
	UINT64 sentMs;
	UINT64 ackMs;
} Flight;

static Seen run(const Line* line)
{
	Seen seen = { .lowKbps = UINT64_MAX };
	SHADOW_GFX_BYTES b;
	SHADOW_QUALITY q;
	Flight way[FRAMES] = WINPR_C_ARRAY_INIT;
	UINT32 sent = 0;
	UINT32 acked = 0;
	UINT64 freeUs = 0; /* the line has sent everything before this */
	BOOL typed = FALSE;
	BOOL scrolled = FALSE;
	BOOL screen = TRUE;
	const UINT32 total = (WIDTH / 64) * (HEIGHT / 64);

	shadow_gfx_bytes_init(&b, SHADOW_GFX_BYTES_QUEUE_MS_DEFAULT);
	shadow_quality_init(&q, SHADOW_QUALITY_FRAME_MS_DEFAULT);
	shadow_gfx_bytes_start_rate(&b, line->startKbps);
	shadow_quality_start_rate(&q, 125ull * line->startKbps);
	shadow_quality_base_rtt(&q, line->rttMs * MS);

	for (UINT64 ms = 1; ms < 90000; ms++)
	{
		const UINT64 now = ms * MS;
		const BOOL fell = (line->fallAt > 0) && (ms >= 1000ull * line->fallAt);
		if (line->stalls && (ms % 13000 == 777))
			freeUs = MAX(freeUs, 1000 * (ms + 500));

		while ((acked < sent) && (way[(acked + 1) % FRAMES].ackMs <= ms))
		{
			const UINT32 id = ++acked;
			const UINT64 delay = ms - way[id % FRAMES].sentMs;
			shadow_quality_acked(&q, shadow_gfx_bytes_frame(&b, id), delay * MS, now);
			if (shadow_gfx_bytes_acked(&b, id, now, delay * MS))
				shadow_quality_paced_rate(&q, shadow_gfx_bytes_rate(&b), now);
			if (!fell)
				seen.ackMs = MAX(seen.ackMs, delay);
		}

		typed = typed || (line->types && (ms % 125 == 0));
		scrolled = scrolled || (line->scrollAt && (ms >= 1000ull * line->scrollAt) && !(ms % 100));
		screen = screen || (line->screens && (ms % 15000 == 0));
		if ((ms % 16 == 0) && (typed || scrolled || screen))
		{
			if (!shadow_gfx_bytes_may_send(&b, now))
				shadow_quality_held(&q, now);
			else if (sent - acked < 16)
			{
				const UINT32 blocks = screen ? total : (scrolled ? total / 3 : 2);
				const UINT64 sharp = screen ? 140000 : (scrolled ? 20000 : 1500);
				const INT8 offset = shadow_quality_offset(&q, now, b.unacked, blocks, total);
				const UINT32 bytes = (UINT32)shadow_quality_scale(sharp, offset);
				if (screen && (ms > 1000))
				{
					seen.screens++;
					seen.blurred += (offset > 0) ? 1 : 0;
				}
				shadow_quality_learn(&q, bytes, blocks, total, offset);
				typed = scrolled = screen = FALSE;
				const UINT64 kbps = fell ? line->fallKbps : line->kbps;
				freeUs = MAX(freeUs, 1000 * ms) + 8000ull * bytes / kbps;
				sent++;
				way[sent % FRAMES].sentMs = ms;
				way[sent % FRAMES].ackMs = freeUs / 1000 + line->rttMs + 5;
				shadow_gfx_bytes_sent(&b, sent, bytes, now);
			}
		}

		seen.lastKbps = shadow_quality_capacity(&q, now) * 8 / 1000;
		if (ms > 20000)
			seen.lowKbps = MIN(seen.lowKbps, seen.lastKbps);
		if (fell && (seen.fallMs == 0) && (seen.lastKbps < 1000))
			seen.fallMs = ms - 1000ull * line->fallAt;
	}
	printf("%s: %" PRIu32 " of %" PRIu32 " screens coarse, link %" PRIu64
	       " kbit/s at the lowest, %" PRIu64 " at the end, longest acknowledgement %" PRIu64
	       " ms, fall seen after %" PRIu64 " ms\n",
	       line->name, seen.blurred, seen.screens, seen.lowKbps, seen.lastKbps, seen.ackMs,
	       seen.fallMs);
	return seen;
}

static BOOL check(const char* what, BOOL ok)
{
	if (!ok)
		(void)fprintf(stderr, "FAIL: %s\n", what);
	return ok;
}

int TestShadowLineRate(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);
	BOOL ok = TRUE;

	/* 222 ms away, 9 Mbit/s, measured as 400 kbit/s at the connection */
	const Line typing = { "typing", 222, 400, 9000, 0, 0, TRUE, 0, TRUE, FALSE };
	Seen s = run(&typing);
	ok &= check("typing: every screen sharp", (s.screens == 5) && (s.blurred == 0));
	ok &= check("typing: a fast line stays fast", s.lowKbps > 5000);

	const Line late = {
		"typing, late acknowledgements", 222, 400, 9000, 0, 0, TRUE, 0, TRUE, TRUE
	};
	s = run(&late);
	ok &= check("late: every screen sharp", (s.screens == 5) && (s.blurred == 0));
	ok &= check("late: a fast line stays fast", s.lowKbps > 5000);

	const Line scroll = {
		"scrolling, late acknowledgements", 222, 400, 9000, 0, 0, TRUE, 5, TRUE, TRUE
	};
	s = run(&scroll);
	ok &= check("scrolling: every screen sharp", (s.screens == 5) && (s.blurred == 0));
	ok &= check("scrolling: a fast line stays fast", s.lowKbps > 5000);

	/* a slow line: every screen coarse, the queue short; the start rate a third too high too */
	const Line slow = { "190 kbit/s", 180, 180, 190, 0, 0, TRUE, 5, TRUE, FALSE };
	s = run(&slow);
	ok &= check("slow: every screen coarse", s.blurred == s.screens);
	ok &= check("slow: read as slow", (s.lowKbps > 90) && (s.lastKbps < 250));
	ok &= check("slow: a short queue", s.ackMs < 3000);
	const Line guess = { "190 kbit/s taken for 260", 180, 260, 190, 0, 0, TRUE, 5, TRUE, FALSE };
	s = run(&guess);
	ok &= check("slow, a high start: every screen coarse", s.blurred == s.screens);
	ok &= check("slow, a high start: a short queue", s.ackMs < 3000);
	const Line far = { "1 Mbit/s", 200, 1500, 1000, 0, 0, TRUE, 5, TRUE, FALSE };
	s = run(&far);
	ok &= check("1 Mbit/s: every screen coarse", s.blurred == s.screens);
	ok &= check("1 Mbit/s: read as it is", (s.lowKbps > 500) && (s.lastKbps < 1600));
	ok &= check("1 Mbit/s: a short queue", s.ackMs < 2000);

	/* a line that falls to 200 kbit/s is seen in a few seconds, scrolling all along or after
	 * typing alone */
	const Line falls = { "falls", 222, 400, 9000, 40, 200, FALSE, 1, FALSE, FALSE };
	s = run(&falls);
	ok &= check("a fall while scrolling", (s.fallMs > 0) && (s.fallMs < 5000));
	const Line later = { "falls after typing", 222, 400, 9000, 40, 200, TRUE, 40, TRUE, FALSE };
	s = run(&later);
	ok &= check("a fall after typing", (s.fallMs > 0) && (s.fallMs < 5000));
	return ok ? 0 : -1;
}
