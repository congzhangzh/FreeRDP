/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * A lost connection: this device lost the network address it uses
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

#include <winpr/crt.h>

#include <freerdp/client.h>
#include <freerdp/client/lost.h>

#define CHECK(expr)                                                 \
	do                                                              \
	{                                                               \
		if (!(expr))                                                \
		{                                                           \
			(void)printf("%s:%d: %s\n", __func__, __LINE__, #expr); \
			goto fail;                                              \
		}                                                           \
	} while (0)

/* A device with one connection over TCP. The app looks every 10 ms here. */
typedef struct
{
	CLIENT_LOST* lost;
	UINT64 now;
	BOOL there; /* the address the connection uses */
	BOOL net;   /* any address: the server answers a knock at once */
	BOOL dead;  /* the server does not answer over the old connection */
	UINT64 acked;
	UINT32 asks;
	UINT32 knocks;
	UINT32 logins;
	UINT64 loginAt;
	BOOL lostSeen;
	BOOL quietSeen;
} Device;

static BOOL device_init(Device* d)
{
	const Device none = WINPR_C_ARRAY_INIT;
	*d = none;
	d->now = 100000;
	d->there = d->net = TRUE;
	d->lost = client_lost_new(TRUE, 0, d->now);
	if (!d->lost)
		return FALSE;
	client_lost_sample(d->lost, d->now, 0, 0, FALSE);
	return TRUE;
}

static void run(Device* d, UINT64 ms)
{
	for (const UINT64 end = d->now + ms; d->now < end;)
	{
		d->now += 10;
		client_lost_address(d->lost, d->now, d->there);
		const UINT32 todo = client_lost_step(d->lost, d->now);
		if ((todo & CLIENT_LOST_DO_ASK) != 0)
		{
			d->asks++;
			if (d->there && !d->dead)
				d->acked++;
		}
		client_lost_sample(d->lost, d->now, 0, d->acked, FALSE);
		if ((todo & CLIENT_LOST_DO_KNOCK) != 0)
		{
			d->knocks++;
			client_lost_knocked(d->lost, d->now, d->net);
		}
		if ((todo & CLIENT_LOST_DO_LOGIN) != 0)
		{
			d->logins++;
			d->loginAt = d->now;
		}
		if (client_lost_state(d->lost) == CLIENT_LOST_GONE)
			d->lostSeen = TRUE;
		if (client_lost_state(d->lost) == CLIENT_LOST_QUIET)
			d->quietSeen = TRUE;
	}
}

static BOOL is(const Device* d, CLIENT_LOST_STATE state)
{
	return client_lost_state(d->lost) == state;
}

/* From one network to another: lost after 1 s, the login follows the server's answer at once */
static BOOL test_other_network(void)
{
	BOOL rc = FALSE;
	Device d;
	if (!device_init(&d))
		return FALSE;
	run(&d, 60000);
	CHECK(!d.lostSeen && !d.quietSeen);

	d.there = FALSE;
	const UINT64 gone = d.now;
	run(&d, 500);
	CHECK(client_lost_wait(d.lost, d.now) <= 500);
	run(&d, 480);
	CHECK(is(&d, CLIENT_LOST_FINE) && !d.knocks);
	run(&d, 100);
	CHECK(d.lostSeen && (d.knocks == 1) && (d.logins == 1) && (d.loginAt - gone <= 1100));

	/* the new connection has an address of its own */
	d.there = TRUE;
	client_lost_login(d.lost, d.now, CLIENT_LOGIN_OK);
	run(&d, 60000);
	CHECK(is(&d, CLIENT_LOST_FINE) && (d.logins == 1));

	/* and can lose it too */
	d.there = FALSE;
	run(&d, 1100);
	CHECK(d.logins == 2);
	rc = TRUE;
fail:
	client_lost_free(d.lost);
	return rc;
}

/* No network at all for a while: one login, soon after there is one again */
static BOOL test_no_network(void)
{
	BOOL rc = FALSE;
	Device d;
	if (!device_init(&d))
		return FALSE;
	run(&d, 5000);
	d.there = d.net = FALSE;
	run(&d, 30000);
	CHECK(is(&d, CLIENT_LOST_GONE) && (d.knocks > 10) && !d.logins);
	d.net = TRUE;
	const UINT64 again = d.now;
	run(&d, 5000);
	CHECK((d.logins == 1) && (d.loginAt - again <= 2010));

	/* Stop, still without a network: nothing comes after it */
	client_lost_free(d.lost);
	if (!device_init(&d))
		return FALSE;
	d.there = d.net = FALSE;
	run(&d, 5000);
	client_lost_stop(d.lost, d.now);
	CHECK(is(&d, CLIENT_LOST_ENDED));
	d.knocks = 0;
	d.net = TRUE;
	run(&d, 60000);
	CHECK(is(&d, CLIENT_LOST_ENDED) && !d.knocks && !d.logins);
	CHECK(client_lost_wait(d.lost, d.now) == INFINITE);
	rc = TRUE;
fail:
	client_lost_free(d.lost);
	return rc;
}

/* The same address comes back: within the second nothing is seen, later the old connection goes
 * on without a login */
static BOOL test_same_address(void)
{
	BOOL rc = FALSE;
	static const UINT64 gaps[] = { 100, 500, 900, 5000 };
	for (size_t x = 0; x < ARRAYSIZE(gaps); x++)
	{
		Device d;
		if (!device_init(&d))
			return FALSE;
		run(&d, 60000);
		d.there = d.net = FALSE;
		d.asks = 0;
		run(&d, gaps[x]);
		d.there = d.net = TRUE;
		run(&d, 100);
		const BOOL good = (d.lostSeen == (gaps[x] > 1000)) && !d.quietSeen && (d.asks > 0);
		run(&d, 20000);
		const BOOL fine = good && is(&d, CLIENT_LOST_FINE) && !d.logins;
		client_lost_free(d.lost);
		CHECK(fine);
	}
	rc = TRUE;
fail:
	return rc;
}

/* The address is back and the server answers, but not over the old connection any more: that one
 * has its 3 s, then one login */
static BOOL test_same_address_dead(void)
{
	BOOL rc = FALSE;
	Device d;
	if (!device_init(&d))
		return FALSE;
	run(&d, 5000);
	d.there = d.net = FALSE;
	run(&d, 5000);
	d.there = d.net = d.dead = TRUE;
	const UINT64 back = d.now;
	run(&d, 2900);
	CHECK(!d.logins);
	run(&d, 200);
	CHECK((d.logins == 1) && (d.loginAt - back >= 3000));

	/* the address goes and comes while the login is on its way: still the only one */
	d.there = FALSE;
	run(&d, 3000);
	d.there = TRUE;
	run(&d, 3000);
	CHECK(d.logins == 1);
	rc = TRUE;
fail:
	client_lost_free(d.lost);
	return rc;
}

/* The address goes as the device falls asleep, and is back soon after it wakes up: the sleep is
 * not a part of the second */
static BOOL test_sleep(void)
{
	BOOL rc = FALSE;
	Device d;
	if (!device_init(&d))
		return FALSE;
	run(&d, 5000);
	d.there = d.net = FALSE;
	run(&d, 300);
	d.now += 3600000;
	run(&d, 500);
	CHECK(is(&d, CLIENT_LOST_FINE));
	d.there = d.net = TRUE;
	run(&d, 20000);
	CHECK(is(&d, CLIENT_LOST_FINE) && !d.lostSeen && !d.logins);
	rc = TRUE;
fail:
	client_lost_free(d.lost);
	return rc;
}

int TestClientLostAddress(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	if (!test_other_network() || !test_no_network() || !test_same_address() ||
	    !test_same_address_dead() || !test_sleep())
		return -1;
	return 0;
}
