/* For whom a server waits at the door, and whose desktop it may ask for (sesman_door_rules.h) */

#include <stdio.h>
#include <string.h>

#include "../sesman_door_rules.h"

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return -1;                                                       \
		}                                                                    \
	} while (0)

static int test_why(void)
{
	const SesmanDoorFacts good = {
		.quic = true, .last = 1000, .member = true, .certificate = true
	};
	CHECK(sesman_door_why(&good) == SESMAN_DOOR_OPEN);
	SesmanDoorFacts root = good;
	root.last = 0;
	CHECK(sesman_door_why(&root) == SESMAN_DOOR_OPEN);

	/* one thing against it each */
	SesmanDoorFacts f = good;
	f.quic = false;
	CHECK(sesman_door_why(&f) == SESMAN_DOOR_NO_QUIC);
	f = good;
	f.served = true;
	CHECK(sesman_door_why(&f) == SESMAN_DOOR_SERVED);
	f = good;
	f.last = -1;
	CHECK(sesman_door_why(&f) == SESMAN_DOOR_NOBODY);
	f = good;
	f.member = false;
	CHECK(sesman_door_why(&f) == SESMAN_DOOR_NO_MEMBER);
	f = good;
	f.desktop = true;
	CHECK(sesman_door_why(&f) == SESMAN_DOOR_DESKTOP);
	f = good;
	f.others = true; /* only for the clients that name the user */
	CHECK(sesman_door_why(&f) == SESMAN_DOOR_OPEN_TICKET);
	f.certificate = false;
	CHECK(sesman_door_why(&f) == SESMAN_DOOR_NO_CERTIFICATE);
	f = good;
	f.certificate = false;
	CHECK(sesman_door_why(&f) == SESMAN_DOOR_NO_CERTIFICATE);

	/* nothing known: shut */
	const SesmanDoorFacts nothing = { 0 };
	CHECK(!sesman_door_is_open(sesman_door_why(&nothing)));
	for (int why = SESMAN_DOOR_OPEN; why <= SESMAN_DOOR_NO_CERTIFICATE; why++)
	{
		CHECK(strlen(sesman_door_why_text((SesmanDoorWhy)why)) > 1);
		CHECK(sesman_door_is_open((SesmanDoorWhy)why) == (why <= SESMAN_DOOR_OPEN_TICKET));
	}
	return 0;
}

static int test_wait(void)
{
	CHECK(sesman_door_wait(SESMAN_DOOR_OPEN, 0) == 300000);
	CHECK(sesman_door_wait(SESMAN_DOOR_NO_MEMBER, 1) == 300000);
	CHECK(sesman_door_wait(SESMAN_DOOR_OPEN, 1) == 10000);
	CHECK(sesman_door_wait(SESMAN_DOOR_OPEN_TICKET, 1) == 10000);
	CHECK(sesman_door_wait(SESMAN_DOOR_OPEN, 2) == 20000);
	CHECK(sesman_door_wait(SESMAN_DOOR_OPEN, 5) == 160000);
	CHECK(sesman_door_wait(SESMAN_DOOR_OPEN, 6) == 300000);
	CHECK(sesman_door_wait(SESMAN_DOOR_OPEN, 4000000000u) == 300000);
	return 0;
}

static int test_start(void)
{
	SesmanDoor none = { .user = -1 };
	CHECK(!sesman_door_start(&none, 1000, 5));
	CHECK(!sesman_door_start(&none, -1, 5));

	SesmanDoor door = { .user = 1000 };
	CHECK(!sesman_door_start(&door, 1001, 5));
	CHECK(!sesman_door_start(&door, -1, 5)); /* the kernel did not say */
	CHECK(!door.starting && !sesman_door_late(&door, 1000000));

	CHECK(sesman_door_start(&door, 1000, 1000));
	CHECK(door.starting);
	CHECK(!sesman_door_start(&door, 1000, 1001)); /* one at a time */
	CHECK(door.started == 1000);
	CHECK(!sesman_door_late(&door, 1000));
	CHECK(!sesman_door_late(&door, 120999));
	CHECK(sesman_door_late(&door, 121000));
	return 0;
}

/* another user logged in over TCP: the server at the door is asked to go */
static int test_yields(void)
{
	SesmanDoor door = { .user = 1000 };
	CHECK(sesman_door_yields(&door, 1001));
	CHECK(sesman_door_yields(&door, 0));
	CHECK(!sesman_door_yields(&door, 1000)); /* its own user */
	CHECK(!sesman_door_yields(&door, -1));   /* the kernel did not say */

	/* somebody logged in there: their desktop starts */
	CHECK(sesman_door_start(&door, 1000, 5));
	CHECK(!sesman_door_yields(&door, 1001));

	const SesmanDoor none = { .user = -1 };
	CHECK(!sesman_door_yields(&none, 1001));
	CHECK(!sesman_door_yields(&none, -1));
	return 0;
}

/* somebody with many tickets cannot make servers come and go without end */
static int test_swaps(void)
{
	SesmanDoorSwaps swaps = { 0 };
	for (uint64_t x = 1; x <= SESMAN_DOOR_SWAPS; x++)
		CHECK(sesman_door_swap(&swaps, x * 1000));
	CHECK(!sesman_door_swap(&swaps, 5000));
	CHECK(!sesman_door_swap(&swaps, 1000 + SESMAN_DOOR_SWAPS_MS - 1));
	CHECK(sesman_door_swap(&swaps, 1000 + SESMAN_DOOR_SWAPS_MS));
	CHECK(!sesman_door_swap(&swaps, 1000 + SESMAN_DOOR_SWAPS_MS)); /* the next one was at 2000 */
	CHECK(sesman_door_swap(&swaps, 2000 + SESMAN_DOOR_SWAPS_MS));
	return 0;
}

int TestSesmanDoorRules(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	return ((test_why() == 0) && (test_wait() == 0) && (test_start() == 0) &&
	        (test_yields() == 0) && (test_swaps() == 0))
	           ? 0
	           : -1;
}
