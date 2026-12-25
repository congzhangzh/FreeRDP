/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Client: what the user sees when the connection is lost, test with a clock of its own
 *
 * Copyright 2026 Cong Zhang <congzhangzh@gmail.com>
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <stdio.h>
#include <string.h>

#include <winpr/crt.h>
#include <winpr/synch.h>

#include <freerdp/freerdp.h>
#include <freerdp/settings.h>
#include <freerdp/client/lost.h>

#define STEP_MS 100
#define RTT_MS 200
#define LIMIT_MS 600000
/* the old connection's, after the server's first answer */
#define OLD_FIRST_MS 3000

#define CHECK(x)                                                                                   \
	do                                                                                             \
	{                                                                                              \
		if (!(x))                                                                                  \
		{                                                                                          \
			(void)fprintf(stderr, "%s:%d at %" PRIu64 " ms: %s\n", __func__, __LINE__, w.now, #x); \
			goto fail;                                                                             \
		}                                                                                          \
	} while (0)

/* A network, a server and the client's caller: what client_lost_step() asks for is done */
typedef struct
{
	CLIENT_LOST* lost;
	UINT64 now;
	BOOL net;     /* the network is there */
	BOOL server;  /* the server runs */
	BOOL session; /* it knows the connection there is */
	BOOL refuse;  /* it refuses the login */
	BOOL slow;    /* sends the oldest first: the network is back, the old connection is not yet */
	UINT64 rx;    /* the counters of the connection there is */
	UINT64 acked;
	UINT64 sent;  /* when the oldest unconfirmed was sent, 0: none */
	UINT64 knock; /* when the knock that runs began, 0: none */
	UINT64 login; /* the same of a login */
	UINT32 asks;
	UINT32 knocks;
	UINT32 logins;
	UINT32 releases;
	UINT64 lastKnock;
	UINT64 maxKnockGap;
	BOOL twoKnocks; /* a second one while one ran */
	BOOL overlap;   /* a login while the old connection answered */
	UINT64 quietAt; /* when the states were first seen, 0: never */
	UINT64 goneAt;
	UINT64 backAt;
	UINT64 endedAt;
} World;

static BOOL world_init(World* w, BOOL knocks, UINT64 limit)
{
	memset(w, 0, sizeof(*w));
	w->now = 1000000;
	w->net = w->server = w->session = TRUE;
	w->lost = client_lost_new(knocks, limit, w->now);
	return w->lost != nullptr;
}

static void forget(World* w)
{
	w->quietAt = w->goneAt = w->backAt = w->endedAt = 0;
	w->asks = w->knocks = w->logins = w->releases = 0;
}

/* a key: sent only when the client takes it */
static BOOL key(World* w)
{
	if (!client_lost_takes_input(w->lost))
		return FALSE;
	if (w->sent == 0)
		w->sent = w->now;
	return TRUE;
}

static void once(UINT64* when, UINT64 now)
{
	if (*when == 0)
		*when = now;
}

static void tick(World* w)
{
	w->now += STEP_MS;
	const BOOL reachable = w->net && w->server;

	if (w->sent && reachable && w->session && !w->slow && (w->now >= w->sent + RTT_MS))
	{
		w->sent = 0;
		w->acked++;
		w->rx += 10;
	}
	client_lost_sample(w->lost, w->now, w->rx, w->acked, w->sent != 0);

	if (w->knock && reachable && (w->now >= w->knock + RTT_MS))
	{
		w->knock = 0;
		client_lost_knocked(w->lost, w->now, TRUE);
	}
	if (w->login && reachable && (w->now >= w->login + 3 * RTT_MS))
	{
		w->login = 0;
		w->session = !w->refuse;
		w->slow = FALSE;
		w->sent = 0;
		w->rx = w->acked = 0;
		client_lost_login(w->lost, w->now, w->refuse ? CLIENT_LOGIN_REFUSED : CLIENT_LOGIN_OK);
	}
	else if (w->login && (w->now >= w->login + 15000))
	{
		w->login = 0;
		client_lost_login(w->lost, w->now, CLIENT_LOGIN_FAILED);
	}

	const UINT32 todo = client_lost_step(w->lost, w->now);
	if (todo & CLIENT_LOST_DO_ASK)
	{
		w->asks++;
		if (w->sent == 0)
			w->sent = w->now;
	}
	if (todo & CLIENT_LOST_DO_END_KNOCK)
		w->knock = 0;
	if (todo & CLIENT_LOST_DO_KNOCK)
	{
		if (w->knock)
			w->twoKnocks = TRUE;
		if (w->knocks++ > 0)
			w->maxKnockGap = MAX(w->maxKnockGap, w->now - w->lastKnock);
		w->knock = w->lastKnock = w->now;
	}
	if (todo & CLIENT_LOST_DO_LOGIN)
	{
		w->logins++;
		if (reachable && w->session && !w->slow)
			w->overlap = TRUE;
		w->login = w->now;
		w->sent = 0;
	}
	if (todo & CLIENT_LOST_DO_RELEASE)
		w->releases++;

	switch (client_lost_state(w->lost))
	{
		case CLIENT_LOST_QUIET:
			once(&w->quietAt, w->now);
			break;
		case CLIENT_LOST_GONE:
			once(&w->goneAt, w->now);
			break;
		case CLIENT_LOST_BACK:
			once(&w->backAt, w->now);
			break;
		case CLIENT_LOST_ENDED:
			once(&w->endedAt, w->now);
			break;
		default:
			break;
	}
}

static void run(World* w, UINT64 ms)
{
	for (UINT64 t = 0; t < ms; t += STEP_MS)
		tick(w);
}

static void typing(World* w, UINT64 ms)
{
	for (UINT64 t = 0; t < ms; t += STEP_MS)
	{
		(void)key(w);
		tick(w);
	}
}

static BOOL shown(const World* w)
{
	return w->quietAt || w->goneAt || w->backAt || w->endedAt;
}

/* An idle healthy session never shows a line, in front or not, however long */
static BOOL test_idle(void)
{
	BOOL rc = FALSE;
	World w;
	if (!world_init(&w, TRUE, LIMIT_MS))
		return FALSE;
	run(&w, 600000);
	CHECK(!shown(&w));
	CHECK((w.asks >= 100) && (w.asks <= 151));

	/* in the background it asks nothing, and need not be looked at */
	client_lost_front(w.lost, w.now, FALSE);
	run(&w, 1000);
	w.asks = 0;
	run(&w, 600000);
	CHECK(!shown(&w));
	CHECK(w.asks == 0);
	CHECK(client_lost_wait(w.lost, w.now) == INFINITE);

	/* to the front again: asks at once, still no line */
	client_lost_front(w.lost, w.now, TRUE);
	CHECK(client_lost_wait(w.lost, w.now) == 0);
	tick(&w);
	CHECK(w.asks == 1);
	run(&w, 10000);
	CHECK(!shown(&w));
	rc = TRUE;
fail:
	client_lost_free(w.lost);
	return rc;
}

/* The server was quiet for 5 s, or an hour, then one key: its answer has just been asked for */
static BOOL test_quiet_then_key(UINT64 quiet)
{
	BOOL rc = FALSE;
	World w;
	if (!world_init(&w, TRUE, LIMIT_MS))
		return FALSE;
	client_lost_front(w.lost, w.now, FALSE);
	run(&w, quiet);
	CHECK(key(&w));
	run(&w, 5000);
	CHECK(!shown(&w));

	/* and when that key gets no answer: the small line first, not "lost" at once */
	run(&w, quiet);
	w.net = FALSE;
	const UINT64 start = w.now;
	CHECK(key(&w));
	run(&w, 20000);
	CHECK((w.quietAt >= start + 3000) && (w.quietAt <= start + 3200));
	CHECK((w.goneAt >= start + 6000) && (w.goneAt <= start + 10000));
	rc = TRUE;
fail:
	client_lost_free(w.lost);
	return rc;
}

/* 5 s without a network: the small line comes and goes, no key gets lost in between */
static BOOL test_short(void)
{
	BOOL rc = FALSE;
	World w;
	if (!world_init(&w, TRUE, LIMIT_MS))
		return FALSE;
	typing(&w, 5000);
	w.net = FALSE;
	const UINT64 start = w.now;
	typing(&w, 2800);
	CHECK(!shown(&w));
	typing(&w, 2200);
	CHECK((w.quietAt > 0) && (w.quietAt <= start + 3500));
	CHECK(!key(&w));
	w.net = TRUE;
	run(&w, 1000);
	CHECK(client_lost_state(w.lost) == CLIENT_LOST_FINE);
	CHECK(key(&w));
	CHECK(w.releases == 1);
	CHECK(!w.goneAt && !w.knocks && !w.logins);
	rc = TRUE;
fail:
	client_lost_free(w.lost);
	return rc;
}

/* The network is away for so long, while the user types or only looks: lost after 10 s at the
 * latest, back within 2 s after the network. slow: the old connection doesn't answer in time, a
 * login follows. */
static BOOL test_away(UINT64 away, BOOL types, BOOL slow)
{
	BOOL rc = FALSE;
	World w;
	if (!world_init(&w, TRUE, LIMIT_MS))
		return FALSE;
	run(&w, 5000);
	w.net = FALSE;
	w.slow = slow;
	const UINT64 start = w.now;
	if (types)
		typing(&w, away);
	else
		run(&w, away);
	CHECK((w.quietAt > 0) && (w.quietAt < w.goneAt));
	CHECK(w.goneAt <= start + 10000 + STEP_MS);
	CHECK((w.knocks > 0) && (w.logins == 0));
	CHECK(!key(&w));

	w.net = TRUE;
	const UINT64 again = w.now;
	run(&w, 20000);
	CHECK(w.backAt > 0);
	/* a knock under way has to end first, a new one and the login take 4 round trips */
	const UINT64 old = slow ? OLD_FIRST_MS : 0;
	const UINT64 fast = slow ? 2000 + 4 * RTT_MS + 2 * STEP_MS : 2000;
	CHECK(w.backAt <= again + old + ((away <= 180000) ? fast : w.maxKnockGap + 1000));
	CHECK(w.logins == (slow ? 1u : 0u));
	CHECK(!w.twoKnocks && !w.overlap);
	CHECK(w.releases == 1);
	CHECK(client_lost_state(w.lost) == CLIENT_LOST_FINE);
	rc = TRUE;
fail:
	client_lost_free(w.lost);
	return rc;
}

/* The server is gone, and says so (the connection ends) or not; it runs again later. No line for
 * a moment first when it is known, and no login before it answers. */
static BOOL test_server_restarts(BOOL says)
{
	BOOL rc = FALSE;
	World w;
	if (!world_init(&w, TRUE, LIMIT_MS))
		return FALSE;
	run(&w, 5000);
	w.server = w.session = FALSE;
	const UINT64 start = w.now;
	if (says)
	{
		client_lost_closed(w.lost, w.now);
		tick(&w);
		CHECK(w.goneAt == start + STEP_MS);
		CHECK(w.knocks == 1);
		/* refused at once: the next one still waits */
		w.knock = 0;
		client_lost_knocked(w.lost, w.now, FALSE);
		run(&w, 1500);
		CHECK(w.knocks == 1);
	}
	run(&w, 30000);
	CHECK(w.logins == 0);
	CHECK(w.goneAt && (says ? (w.quietAt == 0) : (w.quietAt > 0)));
	w.server = TRUE;
	const UINT64 again = w.now;
	run(&w, 10000);
	CHECK(w.backAt && (w.backAt <= again + 10000));
	CHECK((w.logins == 1) && !w.twoKnocks);
	CHECK(client_lost_state(w.lost) == CLIENT_LOST_FINE);

	/* and once more: the new connection is watched like the first */
	forget(&w);
	w.net = FALSE;
	run(&w, 11000);
	CHECK(w.quietAt && w.goneAt);
	rc = TRUE;
fail:
	client_lost_free(w.lost);
	return rc;
}

/* 10 minutes, then it waits for the user, whose "Connect again" works; slower after 3 minutes */
static BOOL test_gives_up(void)
{
	BOOL rc = FALSE;
	World w;
	if (!world_init(&w, TRUE, LIMIT_MS))
		return FALSE;
	run(&w, 5000);
	w.net = FALSE;
	run(&w, 180000);
	CHECK((w.maxKnockGap == 2000) && (w.knocks >= 80));
	run(&w, LIMIT_MS - 180000);
	CHECK((w.maxKnockGap == 10000) && !w.endedAt);
	run(&w, 11000);
	CHECK(w.endedAt >= w.goneAt + LIMIT_MS);
	CHECK(w.endedAt <= w.goneAt + LIMIT_MS + STEP_MS);
	CHECK((w.knock == 0) && !key(&w));
	CHECK(client_lost_wait(w.lost, w.now) == INFINITE);

	/* the network alone brings nothing back now, the user decides */
	w.net = TRUE;
	forget(&w);
	run(&w, 60000);
	CHECK(!w.knocks && !w.logins && !w.backAt);
	client_lost_again(w.lost, w.now);
	run(&w, 3000);
	CHECK(w.goneAt && w.backAt && (w.logins == 1));
	rc = TRUE;
fail:
	client_lost_free(w.lost);
	return rc;
}

static BOOL test_stop_and_no_limit(void)
{
	BOOL rc = FALSE;
	World w;
	if (!world_init(&w, TRUE, 0))
		return FALSE;
	run(&w, 5000);
	w.net = FALSE;
	run(&w, 24ull * 3600000ull);
	CHECK(w.goneAt && !w.endedAt);
	client_lost_stop(w.lost, w.now);
	tick(&w);
	CHECK(w.endedAt && (w.knock == 0));
	/* what comes late now changes nothing */
	client_lost_knocked(w.lost, w.now, TRUE);
	client_lost_login(w.lost, w.now, CLIENT_LOGIN_OK);
	client_lost_closed(w.lost, w.now);
	run(&w, 5000);
	CHECK(client_lost_state(w.lost) == CLIENT_LOST_ENDED);
	rc = TRUE;
fail:
	client_lost_free(w.lost);
	return rc;
}

/* The password was changed meanwhile: not tried again */
static BOOL test_refused(void)
{
	BOOL rc = FALSE;
	World w;
	if (!world_init(&w, TRUE, LIMIT_MS))
		return FALSE;
	w.server = w.session = FALSE;
	client_lost_closed(w.lost, w.now);
	run(&w, 5000);
	w.server = w.refuse = TRUE;
	run(&w, 60000);
	CHECK(w.endedAt && (w.logins == 1));
	rc = TRUE;
fail:
	client_lost_free(w.lost);
	return rc;
}

/* The old connection and a new one, both at once: only one of them is used */
static BOOL test_race(void)
{
	BOOL rc = FALSE;
	World w;
	if (!world_init(&w, TRUE, LIMIT_MS))
		return FALSE;

	/* the old one answers while a knock runs: that is ended, its late answer is no login */
	run(&w, 5000);
	w.net = FALSE;
	while (w.knocks == 0)
		tick(&w);
	w.now += STEP_MS;
	client_lost_sample(w.lost, w.now, w.rx + 1, w.acked, FALSE);
	CHECK(client_lost_state(w.lost) == CLIENT_LOST_BACK);
	CHECK(client_lost_step(w.lost, w.now) == (CLIENT_LOST_DO_END_KNOCK | CLIENT_LOST_DO_RELEASE));
	client_lost_knocked(w.lost, w.now, TRUE);
	CHECK((client_lost_step(w.lost, w.now) & CLIENT_LOST_DO_LOGIN) == 0);

	/* the old one answers while the login runs: too late, it was closed */
	client_lost_free(w.lost);
	if (!world_init(&w, TRUE, LIMIT_MS))
		return FALSE;
	w.net = FALSE;
	(void)key(&w);
	while (w.knocks == 0)
		tick(&w);
	client_lost_knocked(w.lost, w.now, TRUE);
	w.now += OLD_FIRST_MS;
	CHECK((client_lost_step(w.lost, w.now) & CLIENT_LOST_DO_LOGIN) != 0);
	w.now += STEP_MS;
	client_lost_sample(w.lost, w.now, w.rx + 1, w.acked + 1, FALSE);
	CHECK(client_lost_state(w.lost) == CLIENT_LOST_GONE);
	CHECK(client_lost_step(w.lost, w.now) == 0);
	client_lost_login(w.lost, w.now, CLIENT_LOGIN_OK);
	CHECK(client_lost_state(w.lost) == CLIENT_LOST_BACK);
	rc = TRUE;
fail:
	client_lost_free(w.lost);
	return rc;
}

/* The server answers, the old connection not yet: it is asked at that moment and every second, and
 * has 3 s. No knock and no login meanwhile. <late>: it answers so long after the server did, 0:
 * never; <ends>: it ends then instead. */
static BOOL test_old_first(UINT64 late, BOOL ends)
{
	BOOL rc = FALSE;
	World w;
	if (!world_init(&w, TRUE, LIMIT_MS))
		return FALSE;
	run(&w, 5000);
	w.net = FALSE;
	w.slow = TRUE;
	(void)key(&w);
	run(&w, 15000);
	CHECK(w.goneAt && !w.logins);
	w.net = TRUE;
	while (!w.knock)
		tick(&w);
	const UINT32 knocks = w.knocks;
	UINT32 asks = 0;
	do
	{
		asks = w.asks;
		tick(&w);
	} while (w.knock);
	const UINT64 answer = w.now;
	CHECK((w.asks == asks + 1) && !w.logins);

	if (late > 0)
	{
		while (w.now < answer + late - STEP_MS)
			tick(&w);
		CHECK(!w.logins && (client_lost_state(w.lost) == CLIENT_LOST_GONE));
		if (ends)
			client_lost_closed(w.lost, w.now);
		else
			w.slow = FALSE;
		tick(&w);
		CHECK(w.logins == (ends ? 1u : 0u));
		CHECK((w.backAt == w.now) == !ends);
	}
	else
	{
		while (w.now < answer + OLD_FIRST_MS - STEP_MS)
			tick(&w);
		CHECK(!w.logins && (w.asks == asks + 3));
		CHECK(client_lost_wait(w.lost, w.now) == STEP_MS);
		tick(&w);
		CHECK(w.logins == 1);
	}
	CHECK(w.knocks == knocks);
	run(&w, 5000);
	CHECK((client_lost_state(w.lost) == CLIENT_LOST_FINE) && (w.releases == 1) && !w.overlap);
	CHECK((w.logins == ((ends || (late == 0)) ? 1u : 0u)) && (w.knocks == knocks));
	rc = TRUE;
fail:
	client_lost_free(w.lost);
	return rc;
}

/* The device's network changed. The connection there is may be fine (QUIC moves with it): it is
 * asked at once, no knock. While lost, it is tried at once. */
static BOOL test_network_changed(void)
{
	BOOL rc = FALSE;
	World w;
	if (!world_init(&w, TRUE, LIMIT_MS))
		return FALSE;
	run(&w, 5000);
	w.asks = 0;
	client_lost_network_changed(w.lost, w.now);
	tick(&w);
	CHECK((w.asks == 1) && !w.knocks);
	run(&w, 10000);
	CHECK(!shown(&w) && !w.knocks);

	w.net = FALSE;
	w.slow = TRUE;
	run(&w, 300000);
	/* in the middle of the slow knocks */
	while (w.now < w.lastKnock + 3000)
		tick(&w);
	w.net = TRUE;
	w.knock = 0; /* it went out over the old network */
	const UINT64 again = w.now;
	client_lost_network_changed(w.lost, w.now);
	run(&w, OLD_FIRST_MS + 2000);
	CHECK(w.backAt && (w.backAt <= again + OLD_FIRST_MS + 2000) && !w.twoKnocks);

	/* and when that did not help, or the app comes to the front: every 2 s again */
	for (int x = 0; x < 2; x++)
	{
		client_lost_front(w.lost, w.now, FALSE);
		run(&w, 5000);
		(void)key(&w);
		w.net = FALSE;
		w.slow = TRUE;
		w.knocks = 0;
		w.maxKnockGap = 0;
		run(&w, 400000);
		CHECK(w.maxKnockGap == 10000);
		if (x == 0)
			client_lost_network_changed(w.lost, w.now);
		else
			client_lost_front(w.lost, w.now, TRUE);
		w.knocks = 0;
		w.maxKnockGap = 0;
		run(&w, 60000);
		CHECK((w.knocks >= 30) && (w.maxKnockGap == 2000));
		w.net = TRUE;
		run(&w, OLD_FIRST_MS + 5000);
		CHECK(client_lost_state(w.lost) == CLIENT_LOST_FINE);
	}
	rc = TRUE;
fail:
	client_lost_free(w.lost);
	return rc;
}

/* A laptop sleeps an hour, idle, with a key under way, or while lost: that hour says nothing
 * about the server, and is not taken from the 10 minutes */
static BOOL test_sleep(void)
{
	BOOL rc = FALSE;
	World w;
	if (!world_init(&w, TRUE, LIMIT_MS))
		return FALSE;
	run(&w, 5000);
	w.asks = 0;
	w.now += 3600000;
	tick(&w);
	CHECK((w.asks == 1) && !shown(&w));
	run(&w, 5000);
	CHECK(!shown(&w));

	CHECK(key(&w));
	tick(&w);
	w.now += 3600000;
	w.sent = w.now; /* sent again after it */
	run(&w, 5000);
	CHECK(!shown(&w));

	w.net = FALSE;
	run(&w, 20000);
	CHECK(w.goneAt);
	w.now += 3600000;
	const UINT32 knocks = w.knocks;
	w.knock = 0;
	tick(&w);
	CHECK(!w.endedAt && (w.knocks == knocks + 1));
	run(&w, LIMIT_MS - 30000);
	CHECK(!w.endedAt);
	run(&w, 30000);
	CHECK(w.endedAt);
	rc = TRUE;
fail:
	client_lost_free(w.lost);
	return rc;
}

/* The session died while the laptop slept: asked at once, and that answer decides: the small line
 * and "lost" come within seconds. busy: a key was under way before */
static BOOL test_died_asleep(BOOL busy)
{
	BOOL rc = FALSE;
	World w;
	if (!world_init(&w, TRUE, LIMIT_MS))
		return FALSE;
	run(&w, 5000);
	if (busy)
	{
		CHECK(key(&w));
		tick(&w);
	}
	w.session = FALSE;
	w.asks = 0;
	w.now += 3600000;
	const UINT64 awake = w.now;
	tick(&w);
	CHECK((w.asks == 1) && !shown(&w));
	run(&w, 15000);
	CHECK(w.quietAt && (w.quietAt <= awake + 3000 + 2 * STEP_MS));
	CHECK(w.goneAt && (w.goneAt <= awake + 10000));
	CHECK(w.backAt && (w.logins == 1) && !w.overlap);
	rc = TRUE;
fail:
	client_lost_free(w.lost);
	return rc;
}

/* The app itself stood still for so long, the session is fine: nothing is shown, no key refused */
static BOOL test_stood_still(UINT64 still)
{
	BOOL rc = FALSE;
	World w;
	if (!world_init(&w, TRUE, LIMIT_MS))
		return FALSE;
	for (int x = 0; x < 20; x++)
	{
		run(&w, 3000);
		CHECK(key(&w));
		tick(&w);
		w.now += still;
		/* the answer came meanwhile, or comes a moment later */
		if (x % 2)
			w.sent = w.now;
		run(&w, 1000);
		CHECK(!shown(&w) && key(&w));
	}
	CHECK(!w.knocks && !w.logins);
	rc = TRUE;
fail:
	client_lost_free(w.lost);
	return rc;
}

/* A large upload on a slow link: something always waits, but the confirmations go on */
static BOOL test_slow_upload(void)
{
	BOOL rc = FALSE;
	World w;
	if (!world_init(&w, TRUE, LIMIT_MS))
		return FALSE;
	for (UINT64 t = 0; t < 120000; t += STEP_MS)
	{
		w.now += STEP_MS;
		if (t % 2500 == 0)
			w.acked++;
		client_lost_sample(w.lost, w.now, w.rx, w.acked, TRUE);
		CHECK((client_lost_step(w.lost, w.now) & ~(UINT32)CLIENT_LOST_DO_ASK) == 0);
		CHECK(client_lost_state(w.lost) == CLIENT_LOST_FINE);
	}
	rc = TRUE;
fail:
	client_lost_free(w.lost);
	return rc;
}

/* The server answers, each login fails after 15 s and blocks its caller, who looks at nothing
 * meanwhile: that time counts, the limit is kept. sleeps: the device sleeps an hour in the middle
 * of one of them, that hour does not count. */
static BOOL test_login_blocks(BOOL sleeps)
{
	BOOL rc = FALSE;
	World w;
	if (!world_init(&w, TRUE, LIMIT_MS))
		return FALSE;
	const UINT64 begin = w.now;
	UINT64 slept = 0;
	client_lost_closed(w.lost, w.now);
	while ((client_lost_state(w.lost) == CLIENT_LOST_GONE) &&
	       (w.now - slept - begin < 2ull * LIMIT_MS))
	{
		w.now += STEP_MS;
		if (client_lost_step(w.lost, w.now) & CLIENT_LOST_DO_KNOCK)
			client_lost_knocked(w.lost, w.now, TRUE);
		if (client_lost_step(w.lost, w.now) & CLIENT_LOST_DO_LOGIN)
		{
			w.logins++;
			w.now += 15000;
			if (sleeps && (w.logins == 3))
			{
				slept = 3600000;
				w.now += slept;
			}
			client_lost_login(w.lost, w.now, CLIENT_LOGIN_FAILED);
		}
	}
	const UINT64 tried = w.now - slept - begin;
	CHECK(client_lost_state(w.lost) == CLIENT_LOST_ENDED);
	/* the sleep in a login is known to the minute only */
	CHECK((tried >= LIMIT_MS - (sleeps ? 60000 : 0)) && (tried <= LIMIT_MS + 20000));
	CHECK((w.logins >= 20) && (w.logins <= 40));
	rc = TRUE;
fail:
	client_lost_free(w.lost);
	return rc;
}

/* Behind a gateway: no knocks, logins as often as before */
static BOOL test_gateway(void)
{
	BOOL rc = FALSE;
	World w;
	if (!world_init(&w, FALSE, LIMIT_MS))
		return FALSE;
	run(&w, 5000);
	w.net = w.session = FALSE;
	run(&w, 120000);
	CHECK(!w.knocks && (w.logins >= 4) && (w.logins <= 12));
	w.net = TRUE;
	run(&w, 20000);
	CHECK(w.backAt);
	rc = TRUE;
fail:
	client_lost_free(w.lost);
	return rc;
}

/* the knock that is due now is answered, the login after it ends with <result> */
static BOOL knock_and_login(CLIENT_LOST* lost, UINT64* now, CLIENT_LOGIN_RESULT result)
{
	if (client_lost_step(lost, *now) != CLIENT_LOST_DO_KNOCK)
		return FALSE;
	client_lost_knocked(lost, *now, TRUE);
	if (client_lost_step(lost, *now) != CLIENT_LOST_DO_LOGIN)
		return FALSE;
	/* no knock beside a login, however long it takes */
	for (int x = 0; x < 100; x++)
	{
		*now += STEP_MS;
		if (client_lost_step(lost, *now) != 0)
			return FALSE;
	}
	client_lost_login(lost, *now, result);
	return TRUE;
}

/* nothing is asked for in <ms>, up to its last moment */
static BOOL pause_of(CLIENT_LOST* lost, UINT64* now, UINT64 ms)
{
	const UINT64 end = *now + ms;
	while (*now + STEP_MS < end)
	{
		*now += STEP_MS;
		if (client_lost_step(lost, *now) != 0)
			return FALSE;
	}
	if (client_lost_step(lost, end - 1) != 0)
		return FALSE;
	*now = end;
	return TRUE;
}

/* The server takes each login and ends the connection <lived> ms later: the pauses grow as if the
 * login had failed, and the 10 minutes go on. One that lived for 10 s was a good one. */
static BOOL test_dropped(UINT64 lived)
{
	static const UINT64 pauses[] = { 2000, 4000, 8000, 10000 };
	BOOL rc = FALSE;
	World w;
	if (!world_init(&w, TRUE, LIMIT_MS))
		return FALSE;
	client_lost_closed(w.lost, w.now);
	const UINT64 start = w.now;
	size_t logins = 0;
	while ((client_lost_state(w.lost) != CLIENT_LOST_ENDED) && (logins < 200))
	{
		CHECK(knock_and_login(w.lost, &w.now, CLIENT_LOGIN_OK));
		CHECK(client_lost_state(w.lost) == CLIENT_LOST_BACK);
		CHECK(client_lost_step(w.lost, w.now) == CLIENT_LOST_DO_RELEASE);
		w.now += lived;
		client_lost_closed(w.lost, w.now);
		CHECK(client_lost_state(w.lost) == CLIENT_LOST_GONE);
		if (lived < 10000)
		{
			/* the limit may come in a pause. In small steps: a jump is a sleep */
			const UINT64 due = w.now + pauses[MIN(logins, ARRAYSIZE(pauses) - 1)];
			while ((w.now + STEP_MS < due) && (client_lost_state(w.lost) == CLIENT_LOST_GONE))
			{
				w.now += STEP_MS;
				CHECK(client_lost_step(w.lost, w.now) == 0);
			}
			if (client_lost_state(w.lost) == CLIENT_LOST_GONE)
				w.now = due;
		}
		logins++;
	}
	/* a login takes 10 s here, the limit may come in one */
	if (lived < 10000)
		CHECK((logins > 20) && (w.now >= start + LIMIT_MS) && (w.now < start + LIMIT_MS + 21000));
	else
		CHECK(logins == 200);
	rc = TRUE;
fail:
	client_lost_free(w.lost);
	return rc;
}

/* A refused login is never tried again by itself: whatever happens, no knock and no login, or the
 * account is locked in the end. Only the user can ask for it. */
static BOOL test_refused_stays(BOOL knocks)
{
	BOOL rc = FALSE;
	World w;
	if (!world_init(&w, knocks, 0))
		return FALSE;
	w.refuse = TRUE;
	client_lost_closed(w.lost, w.now);
	run(&w, 5000);
	CHECK((w.logins == 1) && (client_lost_state(w.lost) == CLIENT_LOST_ENDED));
	forget(&w);
	for (int x = 0; x < 100; x++)
	{
		client_lost_network_changed(w.lost, w.now);
		client_lost_front(w.lost, w.now, FALSE);
		run(&w, 5000);
		client_lost_front(w.lost, w.now, TRUE);
		client_lost_knocked(w.lost, w.now, TRUE);
		client_lost_closed(w.lost, w.now);
		w.now += 3600000; /* asleep */
		run(&w, 5000);
	}
	CHECK(!w.knocks && !w.logins && !w.asks);
	CHECK(client_lost_state(w.lost) == CLIENT_LOST_ENDED);
	client_lost_again(w.lost, w.now);
	run(&w, 5000);
	CHECK(w.logins == 1);
	rc = TRUE;
fail:
	client_lost_free(w.lost);
	return rc;
}

/* The authentication failed and nobody says why: three such logins for one lost connection,
 * whatever else comes between them, then the user decides about each. Only a picture forgets them.
 */
static BOOL test_auth_failed(void)
{
	BOOL rc = FALSE;
	World w;
	if (!world_init(&w, TRUE, 0))
		return FALSE;
	client_lost_closed(w.lost, w.now);
	CHECK(knock_and_login(w.lost, &w.now, CLIENT_LOGIN_AUTH_FAILED));
	CHECK(client_lost_state(w.lost) == CLIENT_LOST_GONE);
	CHECK(pause_of(w.lost, &w.now, 2000));
	CHECK(knock_and_login(w.lost, &w.now, CLIENT_LOGIN_FAILED));
	CHECK(pause_of(w.lost, &w.now, 4000));
	CHECK(knock_and_login(w.lost, &w.now, CLIENT_LOGIN_AUTH_FAILED));
	CHECK(client_lost_state(w.lost) == CLIENT_LOST_GONE);
	CHECK(pause_of(w.lost, &w.now, 8000));
	/* a login that worked and never showed a picture */
	CHECK(knock_and_login(w.lost, &w.now, CLIENT_LOGIN_OK));
	(void)client_lost_step(w.lost, w.now);
	client_lost_closed(w.lost, w.now);
	CHECK(pause_of(w.lost, &w.now, 10000));
	CHECK(knock_and_login(w.lost, &w.now, CLIENT_LOGIN_AUTH_FAILED));
	CHECK(client_lost_state(w.lost) == CLIENT_LOST_ENDED);
	CHECK(pause_of(w.lost, &w.now, 60000));

	for (int x = 0; x < 3; x++)
	{
		client_lost_again(w.lost, w.now);
		CHECK(knock_and_login(w.lost, &w.now, CLIENT_LOGIN_AUTH_FAILED));
		CHECK(client_lost_state(w.lost) == CLIENT_LOST_ENDED);
		CHECK(pause_of(w.lost, &w.now, 60000));
	}

	client_lost_again(w.lost, w.now);
	CHECK(knock_and_login(w.lost, &w.now, CLIENT_LOGIN_OK));
	client_lost_picture(w.lost);
	(void)client_lost_step(w.lost, w.now);
	client_lost_closed(w.lost, w.now);
	CHECK(pause_of(w.lost, &w.now, 2000));
	CHECK(knock_and_login(w.lost, &w.now, CLIENT_LOGIN_AUTH_FAILED));
	CHECK(client_lost_state(w.lost) == CLIENT_LOST_GONE);
	rc = TRUE;
fail:
	client_lost_free(w.lost);
	return rc;
}

/* The server answers, but the login fails: it is tried again after longer and longer pauses, which
 * start over after a good login and when this device's network is another one. Refused: never. */
static BOOL test_login_fails(void)
{
	static const UINT64 pauses[] = { 2000, 4000, 8000, 10000, 10000 };
	BOOL rc = FALSE;
	World w;
	if (!world_init(&w, TRUE, LIMIT_MS))
		return FALSE;
	for (int round = 0; round < 3; round++)
	{
		if (round != 2)
			client_lost_closed(w.lost, w.now);
		for (size_t x = 0; x < ARRAYSIZE(pauses); x++)
		{
			CHECK(knock_and_login(w.lost, &w.now, CLIENT_LOGIN_FAILED));
			CHECK(client_lost_state(w.lost) == CLIENT_LOST_GONE);
			CHECK(pause_of(w.lost, &w.now, pauses[x]));
		}
		if (round == 0)
		{
			CHECK(knock_and_login(w.lost, &w.now, CLIENT_LOGIN_OK));
			CHECK(client_lost_step(w.lost, w.now) == CLIENT_LOST_DO_RELEASE);
			w.now += 10000; /* sooner it would not be a good one: test_dropped() */
		}
		else if (round == 1)
		{
			CHECK(knock_and_login(w.lost, &w.now, CLIENT_LOGIN_FAILED));
			client_lost_network_changed(w.lost, w.now);
		}
	}
	CHECK(knock_and_login(w.lost, &w.now, CLIENT_LOGIN_REFUSED));
	CHECK(client_lost_state(w.lost) == CLIENT_LOST_ENDED);
	CHECK(pause_of(w.lost, &w.now, 60000));
	rc = TRUE;
fail:
	client_lost_free(w.lost);
	return rc;
}

static BOOL test_limit(UINT32 retries, UINT64 expected)
{
	rdpSettings* settings = freerdp_settings_new(0);
	if (!settings)
		return FALSE;
	BOOL rc = (retries == UINT32_MAX) ||
	          freerdp_settings_set_uint32(settings, FreeRDP_AutoReconnectMaxRetries, retries);
	const UINT64 limit = client_lost_limit(settings);
	if (limit != expected)
	{
		(void)fprintf(stderr, "%" PRIu32 " tries: %" PRIu64 " ms, not %" PRIu64 "\n", retries,
		              limit, expected);
		rc = FALSE;
	}
	freerdp_settings_free(settings);
	return rc;
}

static BOOL test_texts(void)
{
	for (int x = CLIENT_LOST_TEXT_QUIET; x <= CLIENT_LOST_TEXT_CLOSE; x++)
	{
		static const char* const languages[] = { nullptr, "zh-CN", "ja_JP", "fr", "de" };
		for (size_t y = 0; y < ARRAYSIZE(languages); y++)
		{
			const char* text = client_lost_text((CLIENT_LOST_TEXT)x, languages[y]);
			if (!text || (text[0] == '\0'))
				return FALSE;
		}
	}
	return (strcmp(client_lost_text(CLIENT_LOST_TEXT_STOP, "FR-fr"), "Arrêter") == 0) &&
	       (strcmp(client_lost_text(CLIENT_LOST_TEXT_STOP, "de"), "Stop") == 0);
}

int TestClientLost(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	if (!test_idle())
		return -1;
	if (!test_quiet_then_key(5000) || !test_quiet_then_key(3600000))
		return -1;
	if (!test_short())
		return -1;
	static const UINT64 away[] = { 15000, 120000, 300000 };
	for (size_t x = 0; x < ARRAYSIZE(away); x++)
	{
		if (!test_away(away[x], FALSE, FALSE) || !test_away(away[x], TRUE, FALSE) ||
		    !test_away(away[x], FALSE, TRUE) || !test_away(away[x], TRUE, TRUE))
			return -1;
	}
	if (!test_server_restarts(TRUE) || !test_server_restarts(FALSE))
		return -1;
	if (!test_gives_up() || !test_stop_and_no_limit() || !test_refused())
		return -1;
	if (!test_race() || !test_network_changed() || !test_sleep() || !test_slow_upload() ||
	    !test_gateway())
		return -1;
	if (!test_died_asleep(FALSE) || !test_died_asleep(TRUE) || !test_stood_still(5500) ||
	    !test_stood_still(30000))
		return -1;
	if (!test_login_blocks(FALSE) || !test_login_blocks(TRUE))
		return -1;
	if (!test_login_fails())
		return -1;
	if (!test_old_first(0, FALSE) || !test_old_first(2000, FALSE) || !test_old_first(2900, FALSE) ||
	    !test_old_first(1000, TRUE))
		return -1;
	if (!test_dropped(0) || !test_dropped(9900) || !test_dropped(10000))
		return -1;
	if (!test_auth_failed())
		return -1;
	if (!test_refused_stays(TRUE) || !test_refused_stays(FALSE))
		return -1;
	/* the default, no limit, 3 tries of today: 1 + 1 + 2 + 4 + 8 + 2 * 15 s */
	if (!test_limit(UINT32_MAX, LIMIT_MS) || !test_limit(0, 0) || !test_limit(3, 46000))
		return -1;
	if (!test_texts())
		return -1;
	return 0;
}
