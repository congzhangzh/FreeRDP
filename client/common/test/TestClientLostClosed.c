/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * A lost connection: a server that takes the login and closes the connection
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

/* The connection there is has ended: until the next login begins. @return how long that took, a
 * minute: there is none */
static UINT64 until_login(CLIENT_LOST* lost, UINT64* now)
{
	const UINT64 begin = *now;
	for (; *now - begin < 60000; *now += 10)
	{
		const UINT32 todo = client_lost_step(lost, *now);
		if ((todo & CLIENT_LOST_DO_KNOCK) != 0)
			client_lost_knocked(lost, *now, TRUE);
		if ((todo & CLIENT_LOST_DO_LOGIN) != 0)
			break;
	}
	return *now - begin;
}

/* the server takes the login, shows a picture and closes the connection after so long */
static void short_session(CLIENT_LOST* lost, UINT64* now, UINT64 ms)
{
	client_lost_login(lost, *now, CLIENT_LOGIN_OK);
	client_lost_picture(lost);
	(void)client_lost_step(lost, *now);
	*now += ms;
	client_lost_closed_by_server(lost, *now);
}

#define GONE(lost) (client_lost_state(lost) == CLIENT_LOST_GONE)
#define ENDED(lost) (client_lost_state(lost) == CLIENT_LOST_ENDED)

/* three such logins, with pauses, then the user decides about each */
static BOOL test_no_picture(void)
{
	BOOL rc = FALSE;
	UINT64 now = 100000;
	CLIENT_LOST* lost = client_lost_new(TRUE, 0, now);
	CHECK(lost);
	now += 60000;
	client_lost_closed_by_server(lost, now);
	CHECK(until_login(lost, &now) < 100);
	client_lost_login(lost, now, CLIENT_LOGIN_CLOSED);
	CHECK(GONE(lost));
	CHECK(until_login(lost, &now) >= 2000);
	client_lost_login(lost, now, CLIENT_LOGIN_CLOSED);
	CHECK(GONE(lost));
	CHECK(until_login(lost, &now) >= 4000);
	client_lost_login(lost, now, CLIENT_LOGIN_CLOSED);
	CHECK(ENDED(lost));
	CHECK(until_login(lost, &now) == 60000);

	for (int x = 0; x < 3; x++)
	{
		client_lost_again(lost, now);
		CHECK(until_login(lost, &now) < 100);
		client_lost_login(lost, now, CLIENT_LOGIN_CLOSED);
		CHECK(ENDED(lost));
	}
	rc = TRUE;
fail:
	client_lost_free(lost);
	return rc;
}

/* a picture proves nothing: only a session that lived 10 s starts the count over */
static BOOL test_picture(void)
{
	BOOL rc = FALSE;
	UINT64 now = 100000;
	CLIENT_LOST* lost = client_lost_new(TRUE, 0, now);
	CHECK(lost);
	now += 60000;
	client_lost_closed_by_server(lost, now);
	for (int round = 0; round < 2; round++)
	{
		(void)until_login(lost, &now);
		short_session(lost, &now, 500);
		CHECK(GONE(lost));
		CHECK(until_login(lost, &now) >= 2000);
		short_session(lost, &now, 9900);
		CHECK(GONE(lost));
		(void)until_login(lost, &now);
		short_session(lost, &now, (round == 0) ? 10000 : 500);
		CHECK((round == 0) ? GONE(lost) : ENDED(lost));
	}
	CHECK(until_login(lost, &now) == 60000);
	rc = TRUE;
fail:
	client_lost_free(lost);
	return rc;
}

/* together with the logins that failed and nobody says why; a line that breaks is none of them */
static BOOL test_together(void)
{
	BOOL rc = FALSE;
	UINT64 now = 100000;
	CLIENT_LOST* lost = client_lost_new(TRUE, 0, now);
	CHECK(lost);
	now += 60000;
	client_lost_closed(lost, now);
	(void)until_login(lost, &now);
	client_lost_login(lost, now, CLIENT_LOGIN_AUTH_FAILED);
	(void)until_login(lost, &now);
	client_lost_login(lost, now, CLIENT_LOGIN_CLOSED);
	for (int x = 0; x < 12; x++)
	{
		CHECK(GONE(lost));
		CHECK(until_login(lost, &now) < 60000);
		if ((x % 2) == 0)
			client_lost_login(lost, now, CLIENT_LOGIN_FAILED);
		else
		{
			client_lost_login(lost, now, CLIENT_LOGIN_OK);
			(void)client_lost_step(lost, now);
			now += 100;
			client_lost_closed(lost, now);
		}
	}
	(void)until_login(lost, &now);
	client_lost_login(lost, now, CLIENT_LOGIN_AUTH_FAILED);
	CHECK(ENDED(lost));
	rc = TRUE;
fail:
	client_lost_free(lost);
	return rc;
}

/* the first connection had shown a picture only just now: that was one of the three */
static BOOL test_first(void)
{
	BOOL rc = FALSE;
	UINT64 now = 100000;
	CLIENT_LOST* lost = client_lost_new(TRUE, 0, now);
	CHECK(lost);
	now += 300;
	client_lost_closed_by_server(lost, now);
	(void)until_login(lost, &now);
	short_session(lost, &now, 300);
	CHECK(GONE(lost));
	(void)until_login(lost, &now);
	short_session(lost, &now, 300);
	CHECK(ENDED(lost));
	rc = TRUE;
fail:
	client_lost_free(lost);
	return rc;
}

int TestClientLostClosed(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	BOOL rc = test_no_picture();
	rc = test_picture() && rc;
	rc = test_together() && rc;
	rc = test_first() && rc;
	return rc ? 0 : -1;
}
