#include <cstdio>
#include <cstdlib>

#include "../../SDL3/sdl_slow_link.hpp"

using namespace sdl::slowlink;

#define CHECK(x)                                                                 \
	do                                                                           \
	{                                                                            \
		if (!(x))                                                                \
		{                                                                        \
			(void)fprintf(stderr, "%s:%d: %s failed\n", __FILE__, __LINE__, #x); \
			return -1;                                                           \
		}                                                                        \
	} while (0)

/* The server's running average (1/8, a probe every 2 s) after one probe that took cutMs, from the
 * moment the line is back. @return when it was said, 0 for never */
static uint64_t cut(Watch& watch, uint64_t back, uint32_t base, uint32_t cutMs, uint32_t then)
{
	double average = base + (cutMs - base) / 8.0;
	for (uint64_t now = back + base; now <= back + 120000; now += 2000)
	{
		if (watch.report(static_cast<uint32_t>(average), base, now))
			return now - back;
		average += (then - average) / 8.0;
	}
	return 0;
}

static void silent(Watch& watch, uint64_t now, uint64_t back)
{
	watch.silence();
	(void)watch.report(100, 100, now); /* what was on its way */
	watch.heard(back);
	watch.heard(back + 2500); /* the line is gone from the screen: the first one counts */
}

static int checkCut()
{
	/* the server's own numbers: a cut alone is never told, near or far */
	for (const uint32_t base : { 1U, 30U, 100U, 231U, 350U, 400U })
	{
		for (const uint32_t length : { 4000U, 5000U, 7000U, 10000U })
		{
			Watch watch;
			CHECK(!watch.report(base, base, 1000));
			silent(watch, 4000, 20000);
			CHECK(cut(watch, 20000, base, length, base) == 0);
		}
	}

	/* without the silence it would have been */
	Watch plain;
	CHECK(cut(plain, 20000, 1, 7000, 1) != 0);
	return 0;
}

static int checkStale()
{
	/* sent before the silence, there after it: says nothing about the line now */
	Watch watch;
	silent(watch, 4000, 20000);
	CHECK(!watch.report(1, 1, 20010));
	CHECK(cut(watch, 20020, 1, 7000, 1) == 0);
	return 0;
}

static int checkSlowAfter()
{
	/* slow ever since the cut: 30 s, then the 10 s */
	Watch watch;
	silent(watch, 4000, 20000);
	const auto said = cut(watch, 20000, 100, 7000, 900);
	CHECK((said >= 40000) && (said <= 44000));

	/* normal for a while, then slow: 10 s, as without a cut */
	watch.reset();
	silent(watch, 4000, 20000);
	for (uint64_t now = 20000; now < 40000; now += 2000)
		CHECK(!watch.report(100, 100, now));
	for (uint64_t now = 40000; now < 50000; now += 2000)
		CHECK(!watch.report(900, 100, now));
	CHECK(watch.report(900, 100, 50000).value_or(0) == 900);
	return 0;
}

static int checkAgain()
{
	/* the slowness before a silence is not added to the one after it */
	Watch watch;
	CHECK(!watch.report(900, 100, 1000));
	CHECK(!watch.report(900, 100, 9000));
	silent(watch, 12000, 14000);
	for (uint64_t now = 14000; now < 54000; now += 2000)
		CHECK(!watch.report(900, 100, now));
	CHECK(watch.report(900, 100, 54000).value_or(0) == 900);

	/* a second silence before the first one settled: all over again */
	watch.reset();
	silent(watch, 4000, 20000);
	CHECK(!watch.report(900, 100, 48000));
	silent(watch, 49000, 60000);
	for (uint64_t now = 60000; now < 100000; now += 2000)
		CHECK(!watch.report(900, 100, now));
	CHECK(watch.report(900, 100, 100000).value_or(0) == 900);

	/* not heard yet: never */
	watch.reset();
	watch.silence();
	for (uint64_t now = 1000; now < 200000; now += 2000)
		CHECK(!watch.report(900, 100, now));

	/* a new connection knows nothing of it */
	watch.reset();
	for (uint64_t now = 200000; now < 210000; now += 2000)
		CHECK(!watch.report(900, 100, now));
	CHECK(watch.report(900, 100, 210000).value_or(0) == 900);
	return 0;
}

int TestSDLSlowLinkCut(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	if ((checkCut() != 0) || (checkStale() != 0) || (checkSlowAfter() != 0) || (checkAgain() != 0))
		return EXIT_FAILURE;
	return EXIT_SUCCESS;
}
