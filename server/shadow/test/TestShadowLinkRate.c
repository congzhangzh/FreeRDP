/* The bit rate following a link (shadow_link_rate.c): down at once, up slowly and only when quiet,
 * never above the configured target nor below SHADOW_LINK_KBPS_MIN, and still in between. */

#include <stdio.h>

#include <winpr/wtypes.h>

#include "../shadow_link_rate.h"

/* bytes per second for kbps at 80 % */
static UINT64 link_for(UINT32 kbps)
{
	return (UINT64)kbps * 1000u * 10u / 8u / 8u;
}

typedef struct
{
	const char* what;
	UINT32 configured;
	UINT32 current;
	UINT64 link;
	BOOL quiet;
	UINT32 expected;
} Case;

int TestShadowLinkRate(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	const Case cases[] = {
		{ "no target configured: nothing", 0, 0, link_for(1000), TRUE, 0 },
		{ "no rate known: nothing", 4000, 0, 0, TRUE, 0 },
		{ "the link carries more: stays at the configured", 4000, 0, link_for(10000), TRUE, 0 },
		{ "the link carries less: down at once", 4000, 0, link_for(1000), FALSE, 1000 },
		{ "down 10 %: too small a step, stays", 4000, 4000, link_for(3600), FALSE, 0 },
		{ "down 15 %: taken", 4000, 4000, link_for(3400), FALSE, 3400 },
		{ "down below the floor: the floor", 4000, 4000, link_for(50), FALSE,
		  SHADOW_LINK_KBPS_MIN },
		{ "up while waiting for the link: stays", 4000, 1000, link_for(4000), FALSE, 0 },
		{ "up when quiet: a quarter at most", 4000, 1000, link_for(4000), TRUE, 1250 },
		{ "up when quiet, close to the link: the link's", 4000, 1000, link_for(1100), TRUE, 1100 },
		{ "up by less than 5 %: stays", 4000, 1000, link_for(1030), TRUE, 0 },
		{ "up never above the configured", 4000, 3800, link_for(9000), TRUE, 4000 },
		{ "configured below the floor: never above it", 150, 0, link_for(50), FALSE, 0 },
		{ "configured below the floor, a fast link: stays", 150, 0, link_for(9000), TRUE, 0 },
	};
	int rc = 0;
	for (size_t x = 0; x < ARRAYSIZE(cases); x++)
	{
		const Case* c = &cases[x];
		const UINT32 got =
		    shadow_encoder_link_kbps_next(c->configured, c->current, c->link, c->quiet);
		if (got != c->expected)
		{
			(void)fprintf(stderr, "%s: %" PRIu32 " kbit/s, expected %" PRIu32 "\n", c->what, got,
			              c->expected);
			rc = -1;
		}
	}
	return rc;
}
