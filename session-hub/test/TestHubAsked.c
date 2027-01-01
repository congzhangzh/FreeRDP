/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Session hub: test that an ID leads to that computer only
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

/* the program itself: what it does with the hub's words has no name outside of it */
#define main hub_program
#include "../freerdp-session-hub.c"
#undef main

#define CHECK(x)                                                      \
	do                                                                \
	{                                                                 \
		if (!(x))                                                     \
		{                                                             \
			(void)printf("     line %d: not so: %s\n", __LINE__, #x); \
			return 1;                                                 \
		}                                                             \
	} while (0)

static program p;

static void asks(const char* once, const char* target)
{
	memset(&p, 0, sizeof(p));
	p.folder = "/nonexistent/TestHubAsked"; /* nothing is known, nothing is kept */
	p.ours = "hub";
	p.once = once;
	p.target = target;
	p.result = 1;
	stop = 0;
}

static int test_find(void)
{
	asks("find 482913007", "482 913 007"); /* as it was typed */
	once_text(&p, "computer 482913007 office on");
	CHECK((strcmp(p.id, "482913007") == 0) && !stop);
	once_text(&p, "end");
	CHECK(p.result == 0);

	asks("find 482913007", "482913007");
	once_text(&p, "computer 519204663 office on");
	CHECK(!p.id[0] && stop && (p.result != 0));

	asks("find Office", "Office"); /* a name may lead to any ID: name_moved() looks at that */
	once_text(&p, "computer 519204663 office on");
	CHECK((strcmp(p.id, "519204663") == 0) && !stop);

	asks("find office", "office");
	once_text(&p, "computer 519204663 other on");
	CHECK(!p.id[0] && stop && (p.result != 0));

	asks("find office", "office"); /* it has none */
	once_text(&p, "computer 519204663 - on");
	CHECK(!p.id[0] && stop && (p.result != 0));

	asks("list", NULL);
	once_text(&p, "computer 519204663 office on");
	CHECK(!stop);
	return 0;
}

/* the desktop server must never take a hub's caller for somebody at the computer: see own_address()
 */
static int test_own_address(void)
{
	char key[HUB_FINGERPRINT] = "";
	memset(key, 'a', sizeof(key) - 1);
	for (unsigned number = 0; number <= 0xffff; number++)
	{
		(void)snprintf(key, 5, "%04x", number);
		key[4] = 'a';
		const uint32_t own = ntohl(own_address(key).s_addr);
		CHECK((own >> 16) == 0x7f4d); /* 127.77 */
		CHECK(((own & 0xff) != 0) && ((own & 0xff) != 0xff));
#if defined(__APPLE__)
		CHECK((own & 0xffff) <= 8); /* the ones that are added there */
#endif
	}
	return 0;
}

static int test_connect(void)
{
	asks(NULL, "482913007");
	device_found(&p, "482913007", "office");
	CHECK((strcmp(p.id, "482913007") == 0) && !stop);

	asks(NULL, "482-913-007");
	device_found(&p, "519204663", "office");
	CHECK(!p.id[0] && !p.known[0] && stop && (p.result == 1));
	/* the hub's next words change nothing: who started us takes "ready" for a yes */
	p.ready = 1;
	device_text(&p, "ready");
	CHECK((p.ready == 1) && !p.hubReady);

	asks(NULL, "office");
	device_found(&p, "519204663", "other");
	CHECK(!p.id[0] && !p.known[0] && stop && (p.result == 1));

	/* the line came back, and the computer has another name now: it is still the same one */
	asks(NULL, "office");
	device_found(&p, "482913007", "Office");
	CHECK((strcmp(p.id, "482913007") == 0) && !stop);
	device_found(&p, "482913007", "study");
	CHECK((strcmp(p.id, "482913007") == 0) && !stop);
	device_found(&p, "519204663", "office");
	CHECK(!p.id[0] && stop);
	return 0;
}

/* --window: only the exact answer to the question that was asked is a yes */
static int test_window(void)
{
	char key[HUB_FINGERPRINT] = "";
	char other[HUB_FINGERPRINT] = "";
	char answer[2 * HUB_FINGERPRINT + 32];
	memset(key, 'a', sizeof(key) - 1);
	memset(other, 'b', sizeof(other) - 1);

	asks(NULL, "482913007");
	(void)snprintf(answer, sizeof(answer), "yes \n");
	CHECK(!window_answer(&p, answer)); /* nothing was asked yet */
	windowed = 1;
	endWhy = NULL;
	device_found(&p, "482913007", "office");
	CHECK(!stop);
	key_shown(&p, key);
	CHECK(p.asking && !p.proved && !p.known[0] && !stop);
	(void)snprintf(answer, sizeof(answer), "yes %s\n", key);
	CHECK(window_answer(&p, answer));
	(void)snprintf(answer, sizeof(answer), "yes %s", key);
	CHECK(!window_answer(&p, answer));
	(void)snprintf(answer, sizeof(answer), "yes %s\r\n", key);
	CHECK(!window_answer(&p, answer));
	(void)snprintf(answer, sizeof(answer), "Yes %s\n", key);
	CHECK(!window_answer(&p, answer));
	(void)snprintf(answer, sizeof(answer), " yes %s\n", key);
	CHECK(!window_answer(&p, answer));
	(void)snprintf(answer, sizeof(answer), "yes %s\nyes %s\n", key, key);
	CHECK(!window_answer(&p, answer));
	(void)snprintf(answer, sizeof(answer), "yes %s\n", other);
	CHECK(!window_answer(&p, answer));
	CHECK(!window_answer(&p, "yes\n") && !window_answer(&p, "y\n") && !window_answer(&p, ""));

	/* another key than the first time is never a question */
	asks(NULL, "482913007");
	memcpy(p.known, key, sizeof(p.known));
	CHECK(!may_computer(&p, other) && p.otherKey && !p.asking);
	key_ask(&p, hub_now());
	CHECK(stop && (p.result == 1) && endWhy && (strcmp(endWhy, "key") == 0));
	windowed = 0;
	endWhy = NULL;
	return 0;
}

int main(void)
{
	int bad = 0;
#define RUN(x)                                             \
	do                                                     \
	{                                                      \
		const int rc = (x);                                \
		(void)printf("%s %s\n", rc ? "FAIL" : "ok  ", #x); \
		bad += rc != 0;                                    \
	} while (0)
	RUN(test_find());
	RUN(test_connect());
	RUN(test_window());
	RUN(test_own_address());
	return bad ? 1 : 0;
}
