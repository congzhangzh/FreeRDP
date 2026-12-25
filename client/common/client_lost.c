/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Client: what the user sees when the connection is lost, and what the client does then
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

#include <string.h>

#include <winpr/assert.h>
#include <winpr/synch.h>
#include <winpr/crt.h>

#include <freerdp/client.h>
#include <freerdp/client/lost.h>

/* without an answer for so long: the small line */
#define QUIET_MS 3000
/* without a sign of life for so long: lost */
#define GONE_MS 10000
/* Without the address the connection uses for so long: lost too. A renewed lease or a short gap
 * of the Wi-Fi brings the same one back. */
#define NO_ADDRESS_MS 1000
/* a question to an idle server after so long */
#define ASK_MS 4000
/* "Connected again" stays so long */
#define BACK_MS 2000
/* a knock every so often in the first minutes, then slower and slower */
#define KNOCK_MS 2000
#define KNOCK_FAST_FOR_MS (3 * 60000)
#define KNOCK_SLOWEST_MS 10000
/* The server answers a knock: so long the old connection may still win, asked at once and then
 * every OLD_ASK_MS. A session that goes on is better than a new one. */
#define OLD_FIRST_MS 3000
#define OLD_ASK_MS 1000
/* a connection that ends sooner after its login counts as a login that failed */
#define LIVED_MS 10000
/* Looked at every TICK_MS while an answer is due. More than ASLEEP_MS between two looks: the
 * device slept, that time says nothing about the server. */
#define TICK_MS 500
#define ASLEEP_MS 5000
/* A login may block whoever looks: up to so long between two looks is the login, only what is over
 * it the device slept. */
#define LOGIN_MS 60000
/* the default of FreeRDP_AutoReconnectMaxRetries (freerdp_settings_new()) */
#define DEFAULT_RETRIES 20
#define DEFAULT_LIMIT_MS (10ull * 60ull * 1000ull)

struct client_lost
{
	BOOL knocks;
	UINT64 limit;

	CLIENT_LOST_STATE state;
	UINT64 since;    /* of this state */
	UINT64 lastLook; /* of anybody at this */
	UINT32 todo;     /* CLIENT_LOST_DO, for the next step */
	BOOL front;

	/* the connection there is */
	BOOL connected; /* it may still answer */
	BOOL fresh;     /* its counters were not seen yet */
	UINT64 received;
	UINT64 acked;
	UINT64 lastLife;
	/* Something waits for an answer, since it was first seen waiting: the time of the last answer
	 * alone is old after a quiet hour, the first key would be "no answer" at once. */
	BOOL waiting;
	BOOL asked; /* only a sign of life answers a question */
	UINT64 waitingSince;
	BOOL noAddress; /* the device lost the one it uses: it can't answer */
	UINT64 noAddressSince;

	/* connecting again */
	BOOL knocking;
	BOOL answered;     /* a knock; the login follows, see OLD_FIRST_MS */
	UINT64 answeredAt; /* and when */
	UINT64 nextAsk;    /* of the old connection, meanwhile */
	BOOL login;
	size_t tries;
	size_t failed;     /* logins, one after the other, at a server that answers */
	UINT32 authFailed; /* CLIENT_LOGIN_AUTH_FAILED since the last picture */
	UINT32 closed;     /* CLIENT_LOGIN_CLOSED since the last session that lived */
	UINT64 interval;
	UINT64 fastSince; /* the first minutes begin again when there is news */
	UINT64 nextTry;

	/* the last login that worked, 0: none, and since when the connection before was lost */
	UINT64 bornAt; /* the first connection */
	UINT64 loginAt;
	UINT64 lostSince;
};

static void set_state(CLIENT_LOST* lost, UINT64 now, CLIENT_LOST_STATE state)
{
	lost->state = state;
	lost->since = now;
}

static void ask(CLIENT_LOST* lost, UINT64 now)
{
	if (!lost->connected)
		return;
	lost->todo |= CLIENT_LOST_DO_ASK;
	lost->asked = TRUE;
	if (!lost->waiting)
	{
		lost->waiting = TRUE;
		lost->waitingSince = now;
	}
}

static void try_now(CLIENT_LOST* lost, UINT64 now)
{
	lost->failed = 0;
	lost->interval = KNOCK_MS;
	lost->fastSince = now;
	lost->nextTry = now;
}

static void end_knock(CLIENT_LOST* lost)
{
	if (lost->knocking)
		lost->todo |= CLIENT_LOST_DO_END_KNOCK;
	lost->todo &= ~(UINT32)CLIENT_LOST_DO_KNOCK;
	lost->knocking = FALSE;
	lost->answered = FALSE;
}

/* The time in which nobody looked, because the device slept, is taken out of all that is counted */
static void look(CLIENT_LOST* lost, UINT64 now)
{
	UINT64 gap = (now > lost->lastLook) ? now - lost->lastLook : 0;
	lost->lastLook = now;
	if ((gap <= (lost->login ? LOGIN_MS : ASLEEP_MS)) ||
	    (!lost->waiting && !lost->noAddress && (lost->state != CLIENT_LOST_GONE)))
		return;

	if (lost->login)
		gap -= LOGIN_MS;
	lost->since += gap;
	lost->lastLife += gap;
	lost->waitingSince += gap;
	lost->noAddressSince += gap;
	if (lost->state == CLIENT_LOST_GONE)
	{
		if (!lost->login)
			end_knock(lost);
		try_now(lost, now);
	}
	ask(lost, now);
}

static void gone(CLIENT_LOST* lost, UINT64 now)
{
	set_state(lost, now, CLIENT_LOST_GONE);
	lost->tries = 0;
	try_now(lost, now);
	lost->login = FALSE;
}

/* The pause after a login that failed. A server that answers a knock and then fails the login has
 * something of each in its log: it is asked less and less often. */
static UINT64 next_after_failed(CLIENT_LOST* lost)
{
	static const UINT64 delays[] = { 2000, 4000, 8000, 10000 };
	if (!lost->knocks)
		return lost->interval;
	const size_t x = MIN(lost->failed, ARRAYSIZE(delays) - 1);
	lost->failed++;
	return delays[x];
}

/* The server took the login and ended the connection right after it: the pauses and the time of
 * the limit go on, or it would be asked again and again without a pause, for ever */
static void gone_again(CLIENT_LOST* lost, UINT64 now)
{
	set_state(lost, now, CLIENT_LOST_GONE);
	lost->since = lost->lostSince;
	lost->nextTry = now + next_after_failed(lost);
}

/* One more login that is not to be tried often. @return TRUE when it was the last: Connect again
 * does not start the count over, each is one login then */
static BOOL enough(CLIENT_LOST* lost, UINT64 now, UINT32* count)
{
	if (*count < CLIENT_LOGIN_AUTH_FAILED_MAX)
		(*count)++;
	if (lost->authFailed + lost->closed < CLIENT_LOGIN_AUTH_FAILED_MAX)
		return FALSE;
	set_state(lost, now, CLIENT_LOST_ENDED);
	return TRUE;
}

static void alive(CLIENT_LOST* lost, UINT64 now)
{
	lost->lastLife = now;
	lost->asked = FALSE;
	lost->waiting = FALSE;
	switch (lost->state)
	{
		case CLIENT_LOST_QUIET:
			set_state(lost, now, CLIENT_LOST_FINE);
			lost->todo |= CLIENT_LOST_DO_RELEASE;
			break;
		case CLIENT_LOST_GONE:
			/* the old connection was faster than a new one */
			end_knock(lost);
			set_state(lost, now, CLIENT_LOST_BACK);
			lost->todo |= CLIENT_LOST_DO_RELEASE;
			break;
		default:
			break;
	}
}

void client_lost_free(CLIENT_LOST* lost)
{
	free(lost);
}

CLIENT_LOST* client_lost_new(BOOL knocks, UINT64 limit, UINT64 now)
{
	CLIENT_LOST* lost = calloc(1, sizeof(CLIENT_LOST));
	if (!lost)
		return nullptr;
	lost->knocks = knocks;
	lost->limit = limit;
	lost->front = TRUE;
	lost->connected = TRUE;
	lost->fresh = TRUE;
	lost->bornAt = now;
	lost->lastLife = now;
	lost->lastLook = now;
	set_state(lost, now, CLIENT_LOST_FINE);
	return lost;
}

UINT64 client_lost_limit(const rdpSettings* settings)
{
	const UINT32 retries = freerdp_settings_get_uint32(settings, FreeRDP_AutoReconnectMaxRetries);
	if (retries == 0)
		return 0;
	if (retries == DEFAULT_RETRIES)
		return DEFAULT_LIMIT_MS;

	UINT64 limit = 0;
	const UINT32 max = client_common_retry_max(settings, "connection");
	for (UINT32 x = 0; x < max; x++)
		limit += client_common_retry_delay(settings, "connection", x);
	/* 0 would be "no limit" */
	return (limit > 0) ? limit : 1;
}

void client_lost_sample(CLIENT_LOST* lost, UINT64 now, UINT64 received, UINT64 acked, BOOL waiting)
{
	WINPR_ASSERT(lost);
	look(lost, now);
	if (!lost->connected)
		return;

	const BOOL life = !lost->fresh && ((received != lost->received) || (acked != lost->acked));
	lost->fresh = FALSE;
	lost->received = received;
	lost->acked = acked;
	if (life)
		alive(lost, now);

	if (waiting && !lost->waiting)
	{
		lost->waiting = TRUE;
		lost->waitingSince = now;
	}
	else if (!waiting && !lost->asked)
		lost->waiting = FALSE;
}

void client_lost_closed(CLIENT_LOST* lost, UINT64 now)
{
	WINPR_ASSERT(lost);
	look(lost, now);
	if (!lost->connected)
		return;
	lost->connected = FALSE;
	lost->waiting = FALSE;
	lost->asked = FALSE;
	lost->todo &= ~(UINT32)CLIENT_LOST_DO_ASK;
	if (now - MAX(lost->bornAt, lost->loginAt) >= LIVED_MS)
		lost->closed = 0;
	if (lost->state == CLIENT_LOST_GONE)
		return;
	if ((lost->loginAt > 0) && (now - lost->loginAt < LIVED_MS))
		gone_again(lost, now);
	else
		gone(lost, now);
}

void client_lost_closed_by_server(CLIENT_LOST* lost, UINT64 now)
{
	WINPR_ASSERT(lost);
	const BOOL connected = lost->connected;
	client_lost_closed(lost, now);
	if (connected && (now - MAX(lost->bornAt, lost->loginAt) < LIVED_MS))
		(void)enough(lost, now, &lost->closed);
}

/* Both say: what was true a moment ago may not be any more. The connection there is comes first,
 * it may be fine. */
static void look_again(CLIENT_LOST* lost, UINT64 now)
{
	ask(lost, now);
	if ((lost->state == CLIENT_LOST_GONE) && !lost->login && !lost->answered)
	{
		end_knock(lost);
		try_now(lost, now);
	}
}

void client_lost_front(CLIENT_LOST* lost, UINT64 now, BOOL front)
{
	WINPR_ASSERT(lost);
	look(lost, now);
	if (front && !lost->front)
		look_again(lost, now);
	lost->front = front;
}

void client_lost_network_changed(CLIENT_LOST* lost, UINT64 now)
{
	WINPR_ASSERT(lost);
	look(lost, now);
	look_again(lost, now);
}

void client_lost_address(CLIENT_LOST* lost, UINT64 now, BOOL there)
{
	WINPR_ASSERT(lost);
	look(lost, now);
	const BOOL gone = !there && lost->connected;
	if (gone == lost->noAddress)
		return;
	lost->noAddress = gone;
	lost->noAddressSince = now;
	if (there && lost->connected)
		look_again(lost, now);
}

void client_lost_knocked(CLIENT_LOST* lost, UINT64 now, BOOL answered)
{
	WINPR_ASSERT(lost);
	look(lost, now);
	if (!lost->knocking)
		return;
	lost->knocking = FALSE;
	lost->answered = answered;
	lost->answeredAt = now;
	lost->nextAsk = now;
}

void client_lost_login(CLIENT_LOST* lost, UINT64 now, CLIENT_LOGIN_RESULT result)
{
	WINPR_ASSERT(lost);
	look(lost, now);
	if (!lost->login)
		return;
	lost->login = FALSE;
	switch (result)
	{
		case CLIENT_LOGIN_OK:
			lost->connected = TRUE;
			lost->fresh = TRUE;
			lost->noAddress = FALSE;
			lost->waiting = FALSE;
			lost->asked = FALSE;
			lost->lastLife = now;
			lost->loginAt = now;
			lost->lostSince = lost->since;
			set_state(lost, now, CLIENT_LOST_BACK);
			lost->todo |= CLIENT_LOST_DO_RELEASE;
			break;
		case CLIENT_LOGIN_REFUSED:
			set_state(lost, now, CLIENT_LOST_ENDED);
			break;
		case CLIENT_LOGIN_AUTH_FAILED:
		case CLIENT_LOGIN_CLOSED:
			if (!enough(lost, now,
			            (result == CLIENT_LOGIN_CLOSED) ? &lost->closed : &lost->authFailed))
				lost->nextTry = now + next_after_failed(lost);
			break;
		default:
			lost->nextTry = now + next_after_failed(lost);
			break;
	}
}

void client_lost_picture(CLIENT_LOST* lost)
{
	WINPR_ASSERT(lost);
	lost->authFailed = 0;
}

void client_lost_stop(CLIENT_LOST* lost, UINT64 now)
{
	WINPR_ASSERT(lost);
	look(lost, now);
	if (lost->state != CLIENT_LOST_GONE)
		return;
	end_knock(lost);
	lost->login = FALSE;
	lost->connected = FALSE;
	lost->waiting = FALSE;
	set_state(lost, now, CLIENT_LOST_ENDED);
}

void client_lost_again(CLIENT_LOST* lost, UINT64 now)
{
	WINPR_ASSERT(lost);
	look(lost, now);
	if (lost->state == CLIENT_LOST_ENDED)
		gone(lost, now);
}

/* The next try is so much later than this one. Without knocks each is a login: as
 * client_common_retry_delay(). */
static UINT64 next_interval(const CLIENT_LOST* lost, UINT64 now)
{
	if (!lost->knocks)
	{
		static const UINT64 delays[] = { 1000, 1000, 2000, 4000, 8000, 15000 };
		return delays[MIN(lost->tries, ARRAYSIZE(delays) - 1)];
	}
	if (now - lost->fastSince < KNOCK_FAST_FOR_MS)
		return KNOCK_MS;
	return MIN(lost->interval + KNOCK_MS, KNOCK_SLOWEST_MS);
}

static void step_gone(CLIENT_LOST* lost, UINT64 now)
{
	if (lost->login)
		return;
	if ((lost->limit > 0) && (now - lost->since >= lost->limit))
	{
		client_lost_stop(lost, now);
		return;
	}
	if (lost->answered)
	{
		/* the server is there: the old connection first, unless it is known to have ended or
		 * can't answer */
		if (lost->connected && !lost->noAddress && (now - lost->answeredAt < OLD_FIRST_MS))
		{
			if (now >= lost->nextAsk)
			{
				ask(lost, now);
				lost->nextAsk = now + OLD_ASK_MS;
			}
			return;
		}
		lost->answered = FALSE;
		lost->login = TRUE;
	}
	else if (now >= lost->nextTry)
	{
		end_knock(lost);
		lost->interval = next_interval(lost, now);
		lost->nextTry = now + lost->interval;
		lost->tries++;
		if (lost->knocks)
		{
			lost->knocking = TRUE;
			lost->todo |= CLIENT_LOST_DO_KNOCK;
			ask(lost, now); /* the old connection too, it may be the first to answer */
		}
		else
			lost->login = TRUE;
	}
	if (lost->login)
	{
		/* from here on the old one can't win any more: never two sessions at once */
		lost->connected = FALSE;
		lost->waiting = FALSE;
		lost->asked = FALSE;
		lost->todo &= ~(UINT32)CLIENT_LOST_DO_ASK;
		lost->todo |= CLIENT_LOST_DO_LOGIN;
	}
}

/* Lost when there was no sign of life for GONE_MS. Its last one may be from long before
 * something was asked: then the question gets as long as after the usual pause. */
static UINT64 gone_at(const CLIENT_LOST* lost)
{
	return MAX(lost->lastLife + GONE_MS, lost->waitingSince + GONE_MS - ASK_MS);
}

UINT32 client_lost_step(CLIENT_LOST* lost, UINT64 now)
{
	WINPR_ASSERT(lost);
	look(lost, now);

	if ((lost->state == CLIENT_LOST_BACK) && (now - lost->since >= BACK_MS))
		set_state(lost, now, CLIENT_LOST_FINE);

	if ((lost->state == CLIENT_LOST_FINE) || (lost->state == CLIENT_LOST_QUIET))
	{
		if (lost->front && !lost->waiting && (now - lost->lastLife >= ASK_MS))
			ask(lost, now);
		if (lost->waiting && (now >= gone_at(lost)))
			gone(lost, now);
		else if (lost->waiting && (lost->state == CLIENT_LOST_FINE) &&
		         (now - lost->waitingSince >= QUIET_MS))
			set_state(lost, now, CLIENT_LOST_QUIET);
	}
	if (lost->connected && lost->noAddress && (lost->state != CLIENT_LOST_GONE) &&
	    (now - lost->noAddressSince >= NO_ADDRESS_MS))
		gone(lost, now);
	if (lost->state == CLIENT_LOST_GONE)
		step_gone(lost, now);

	const UINT32 todo = lost->todo;
	lost->todo = 0;
	return todo;
}

UINT32 client_lost_wait(const CLIENT_LOST* lost, UINT64 now)
{
	WINPR_ASSERT(lost);
	if (lost->todo != 0)
		return 0;
	if ((lost->state == CLIENT_LOST_GONE) && lost->answered)
	{
		const UINT64 end =
		    (lost->connected && !lost->noAddress) ? lost->answeredAt + OLD_FIRST_MS : now;
		return (end > now) ? (UINT32)MIN(end - now, TICK_MS) : 0;
	}
	if (lost->waiting || (lost->state == CLIENT_LOST_GONE) || (lost->state == CLIENT_LOST_BACK) ||
	    (lost->connected && lost->noAddress))
		return TICK_MS;
	if ((lost->state == CLIENT_LOST_ENDED) || !lost->front)
		return INFINITE;
	const UINT64 due = lost->lastLife + ASK_MS;
	return (due > now) ? (UINT32)MIN(due - now, ASK_MS) : 0;
}

CLIENT_LOST_STATE client_lost_state(const CLIENT_LOST* lost)
{
	WINPR_ASSERT(lost);
	return lost->state;
}

BOOL client_lost_takes_input(const CLIENT_LOST* lost)
{
	WINPR_ASSERT(lost);
	return (lost->state == CLIENT_LOST_FINE) || (lost->state == CLIENT_LOST_BACK);
}

const char* client_lost_text(CLIENT_LOST_TEXT text, const char* language)
{
	static const struct
	{
		const char* en;
		const char* zh;
		const char* ja;
		const char* fr;
	} texts[] = {
		[CLIENT_LOST_TEXT_QUIET] = { "No answer from the server…", "服务器暂时没有响应…",
		                             "サーバーから応答がありません…", "Le serveur ne répond pas…" },
		[CLIENT_LOST_TEXT_GONE] = { "Connection lost. Connecting again…",
		                            "连接已断开，正在重新连接…",
		                            "接続が切れました。再接続しています…",
		                            "Connexion perdue. Reconnexion en cours…" },
		[CLIENT_LOST_TEXT_BACK] = { "Connected again", "已重新连接", "再接続しました",
		                            "Reconnecté" },
		[CLIENT_LOST_TEXT_ENDED] = { "Could not connect again.", "无法重新连接。",
		                             "再接続できませんでした。", "La reconnexion a échoué." },
		[CLIENT_LOST_TEXT_STOP] = { "Stop", "停止", "停止", "Arrêter" },
		[CLIENT_LOST_TEXT_AGAIN] = { "Connect again", "重新连接", "再接続", "Se reconnecter" },
		[CLIENT_LOST_TEXT_CLOSE] = { "Close", "关闭", "閉じる", "Fermer" }
	};

	if ((size_t)text >= ARRAYSIZE(texts))
		return "";
	if (language && (_strnicmp(language, "zh", 2) == 0))
		return texts[text].zh;
	if (language && (_strnicmp(language, "ja", 2) == 0))
		return texts[text].ja;
	if (language && (_strnicmp(language, "fr", 2) == 0))
		return texts[text].fr;
	return texts[text].en;
}
