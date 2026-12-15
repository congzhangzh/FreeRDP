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

/* reports every 2 s in [from, to]. @return when it was said, 0 for never, 1 for more than once */
static uint64_t run(Watch& watch, uint64_t from, uint64_t to, uint32_t average, uint32_t base)
{
	uint64_t said = 0;
	for (uint64_t now = from; now <= to; now += 2000)
	{
		if (const auto ms = watch.report(average, base, now))
		{
			if ((said != 0) || (*ms != average))
				return 1;
			said = now;
		}
	}
	return said;
}

static int checkSlow()
{
	CHECK(!slow(0, 0));
	CHECK(!slow(499, 231));
	CHECK(slow(500, 450));
	/* a far but steady route is not slow, nor is a short one that only triples */
	CHECK(!slow(431, 231));
	CHECK(!slow(60, 10));
	CHECK(!slow(309, 10));
	CHECK(slow(310, 10));
	CHECK(!slow(440, 150));
	CHECK(slow(450, 150));
	/* the lowest not known: only the fixed limit */
	CHECK(!slow(499, 0));
	return 0;
}

static int checkWatch()
{
	Watch watch;
	CHECK(run(watch, 1000, 61000, 263, 231) == 0);

	/* said after 10 s of it, once, whatever follows */
	CHECK(run(watch, 63000, 120000, 800, 231) == 73000);
	CHECK(run(watch, 122000, 140000, 100, 100) == 0);
	CHECK(run(watch, 142000, 200000, 900, 100) == 0);

	/* an automatic reconnect does not reset it, a new connection does */
	CHECK(run(watch, 300000, 340000, 900, 100) == 0);
	watch.reset();
	CHECK(run(watch, 400000, 440000, 900, 100) == 410000);

	/* one good report starts the 10 s again */
	watch.reset();
	CHECK(run(watch, 1000, 9000, 800, 100) == 0);
	CHECK(run(watch, 11000, 11000, 100, 100) == 0);
	CHECK(run(watch, 13000, 21000, 800, 100) == 0);
	CHECK(run(watch, 23000, 23000, 800, 100) == 23000);

	/* and so does a silence: what was before it is not counted */
	watch.reset();
	CHECK(run(watch, 1000, 5000, 800, 100) == 0);
	CHECK(run(watch, 60000, 90000, 800, 100) == 70000);
	return 0;
}

int TestSDLSlowLink(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	if ((checkSlow() != 0) || (checkWatch() != 0))
		return EXIT_FAILURE;
	if (text(800) != "Slow connection: the server takes about 800 ms to answer. The picture, "
	                 "typing and sound may lag.")
		return EXIT_FAILURE;
	return EXIT_SUCCESS;
}
