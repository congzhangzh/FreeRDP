#include <stdio.h>

#include "../shadow_gfx_bytes.h"

#define MS (1000000ull)

static int check(const char* what, BOOL ok)
{
	if (!ok)
		(void)fprintf(stderr, "%s: failed\n", what);
	return ok ? 1 : 0;
}

/* the live session of 2026-12-12: 190 kbit/s, frames of ~177 KB (5120x1600 HEVC 4:4:4 10-bit) */
static int slow_link(void)
{
	int ok = 1;
	SHADOW_GFX_BYTES b;
	shadow_gfx_bytes_init(&b, SHADOW_GFX_BYTES_QUEUE_MS_DEFAULT);
	shadow_gfx_bytes_start_rate(&b, 190);
	ok &= check("start rate", shadow_gfx_bytes_rate(&b) == 23750);

	/* nothing out: the first frame always goes */
	ok &= check("first frame", shadow_gfx_bytes_may_send(&b, 0));
	shadow_gfx_bytes_sent(&b, 1, 177000, 0);
	ok &= check("a frame's bytes", shadow_gfx_bytes_frame(&b, 1) == 177000);
	ok &=
	    check("another frame's: none", shadow_gfx_bytes_frame(&b, 1 + SHADOW_GFX_BYTES_RING) == 0);
	/* no acknowledgement yet, and the link measured at the connection carries 23.7 KB in the
	 * budget: a second frame would only queue (today's build sends 8) */
	ok &= check("held before the first ack", !shadow_gfx_bytes_may_send(&b, 100 * MS));

	/* acknowledged 7.5 s later: a queue (past the 1 s budget), the rate is the link's */
	shadow_gfx_bytes_acked(&b, 1, 7500 * MS, 7500 * MS);
	ok &= check("rate from the ack",
	            (shadow_gfx_bytes_rate(&b) > 23000) && (shadow_gfx_bytes_rate(&b) < 24000));
	ok &= check("paced", shadow_gfx_bytes_paced(&b, 7500 * MS));
	ok &= check("nothing out: may send", shadow_gfx_bytes_may_send(&b, 7500 * MS));
	ok &= check("acknowledged: no bytes out", shadow_gfx_bytes_frame(&b, 1) == 0);
	shadow_gfx_bytes_sent(&b, 2, 177000, 7500 * MS);
	ok &= check("one big frame at a time", !shadow_gfx_bytes_may_send(&b, 7600 * MS));

	/* small frames (typing) fit: 3 x 4 KB within 23.7 KB */
	shadow_gfx_bytes_acked(&b, 2, 15000 * MS, 7500 * MS);
	for (UINT32 id = 3; id < 6; id++)
	{
		ok &= check("small frames go", shadow_gfx_bytes_may_send(&b, 15000 * MS));
		shadow_gfx_bytes_sent(&b, id, 4000, 15000 * MS);
	}
	ok &= check("unacked", b.unacked == 12000);

	/* one ack covers every frame before it (a client that skips acks) */
	shadow_gfx_bytes_acked(&b, 5, 15500 * MS, 500 * MS);
	ok &= check("cumulative ack", b.unacked == 0);

	/* the hold ends 10 s after the last slow ack */
	ok &= check("still paced", shadow_gfx_bytes_paced(&b, 24000 * MS));
	ok &= check("hold over", !shadow_gfx_bytes_paced(&b, 26000 * MS));
	return ok;
}

/* a LAN: acknowledgements in a few ms are never a queue, whatever the frame sizes */
static int lan(void)
{
	int ok = 1;
	SHADOW_GFX_BYTES b;
	shadow_gfx_bytes_init(&b, SHADOW_GFX_BYTES_QUEUE_MS_DEFAULT);
	UINT64 now = 0;
	for (UINT32 id = 1; id < 200; id++)
	{
		shadow_gfx_bytes_sent(&b, id, (id % 50 == 0) ? 1000000 : 3000, now);
		ok &= check("lan never held", shadow_gfx_bytes_may_send(&b, now));
		now += 16 * MS;
		shadow_gfx_bytes_acked(&b, id, now, 5 * MS);
	}
	ok &= check("lan not paced", !shadow_gfx_bytes_paced(&b, now));
	return ok;
}

/* off, and frame ids that wrap */
static int edges(void)
{
	int ok = 1;
	SHADOW_GFX_BYTES b;
	shadow_gfx_bytes_init(&b, 0);
	shadow_gfx_bytes_start_rate(&b, 100);
	shadow_gfx_bytes_sent(&b, 1, 500000, 0);
	ok &= check("off", shadow_gfx_bytes_may_send(&b, 0));

	shadow_gfx_bytes_init(&b, 1000);
	shadow_gfx_bytes_sent(&b, UINT32_MAX, 1000, 0);
	shadow_gfx_bytes_sent(&b, 0, 1000, 0);
	shadow_gfx_bytes_sent(&b, 1, 1000, 0);
	shadow_gfx_bytes_acked(&b, 0, 10 * MS, 10 * MS);
	ok &= check("wrap: ack 0 covers UINT32_MAX and 0", b.unacked == 1000);

	/* no rate known at all: the frames in flight hold it, not this */
	shadow_gfx_bytes_init(&b, 1000);
	shadow_gfx_bytes_sent(&b, 1, 500000, 0);
	ok &= check("no rate: no limit", shadow_gfx_bytes_may_send(&b, 0));
	return ok;
}

/* the video codecs' data is in cmd->extra: counted from there (cmd->length is 0 for them) */
static int command_bytes(void)
{
	RDPGFX_SURFACE_COMMAND cmd = { 0 };
	RDPGFX_AVC420_BITMAP_STREAM avc420 = { 0 };
	RDPGFX_AVC444_BITMAP_STREAM avc444 = { 0 };
#if defined(WITH_GFX_AZURE)
	RDPGFX_HEVC_BITMAP_STREAM hevc = { 0 };
#endif
	int ok = 1;

	cmd.length = 1000;
	ok &= check("planar and the others: cmd->length", shadow_gfx_command_bytes(&cmd) == 1000);

	cmd.length = 0;
	avc420.length = 4321;
	cmd.extra = &avc420;
	cmd.codecId = RDPGFX_CODECID_AVC420;
	ok &= check("AVC420 from its bitstream", shadow_gfx_command_bytes(&cmd) == 4321);
#if defined(WITH_GFX_AV1) || defined(WITH_GFX_AV2)
	cmd.codecId = RDPGFX_CODECID_AV1;
	ok &= check("AV1 from its bitstream", shadow_gfx_command_bytes(&cmd) == 4321);
#endif

	avc444.bitstream[0].length = 3000;
	avc444.bitstream[1].length = 700;
	cmd.extra = &avc444;
	cmd.codecId = RDPGFX_CODECID_AVC444v2;
	ok &= check("AVC444: both bitstreams", shadow_gfx_command_bytes(&cmd) == 3700);

#if defined(WITH_GFX_AZURE)
	hevc.length = 177000;
	cmd.extra = &hevc;
	cmd.codecId = RDPGFX_CODECID_HEVC444;
	ok &= check("HEVC from its bitstream", shadow_gfx_command_bytes(&cmd) == 177000);
#endif
	return ok;
}

int TestShadowGfxBytes(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	const int ok = slow_link() & lan() & edges() & command_bytes();
	return ok ? 0 : -1;
}
