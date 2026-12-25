/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The timers of a context stand still while its connection is aborted, and go on after it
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
#include <time.h>

#include <winpr/interlocked.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>

#include <freerdp/freerdp.h>
#include <freerdp/timer.h>

#include "../rdp.h"
#include "../utils.h"

#define EVERY_NS 5000000ull /* 5 ms */

#define CHECK(x)                                                          \
	do                                                                    \
	{                                                                     \
		if (!(x))                                                         \
		{                                                                 \
			(void)fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #x); \
			goto fail;                                                    \
		}                                                                 \
	} while (0)

static volatile LONG s_ticks = 0;

static uint64_t on_timer(WINPR_ATTR_UNUSED rdpContext* context, WINPR_ATTR_UNUSED void* userdata,
                         WINPR_ATTR_UNUSED FreeRDP_TimerID timerID,
                         WINPR_ATTR_UNUSED uint64_t timestamp, uint64_t interval)
{
	(void)InterlockedIncrement(&s_ticks);
	return interval;
}

static LONG ticks(void)
{
	return InterlockedCompareExchange(&s_ticks, 0, 0);
}

/* the timer ran <more> times more, within 5 s */
static BOOL runs(LONG more)
{
	const LONG before = ticks();
	const UINT64 end = GetTickCount64() + 5000;
	while (GetTickCount64() < end)
	{
		if (ticks() >= before + more)
			return TRUE;
		Sleep(5);
	}
	return FALSE;
}

/* Also when the thread is woken meanwhile: each new timer does that. What runs at this moment may
 * still end. */
static BOOL stands_still(rdpContext* context)
{
	Sleep(50);
	const LONG before = ticks();
	for (int x = 0; x < 10; x++)
	{
		if (freerdp_timer_add(context, 3600ull * 1000000000ull, on_timer, nullptr, false) == 0)
			return FALSE;
		Sleep(10);
	}
	return ticks() == before;
}

static freerdp* instance_new(void)
{
	freerdp* instance = freerdp_new();
	if (instance && !freerdp_context_new(instance))
	{
		freerdp_free(instance);
		return nullptr;
	}
	return instance;
}

/* also when the context is freed while the abort is set: waits for the timers' thread */
static BOOL ends(freerdp* instance)
{
	const UINT64 start = GetTickCount64();
	freerdp_context_free(instance);
	freerdp_free(instance);
	const UINT64 took = GetTickCount64() - start;
	if (took > 2000)
		(void)fprintf(stderr, "the context took %" PRIu64 " ms to end\n", took);
	return took <= 2000;
}

static BOOL test_abort_and_back(BOOL early)
{
	BOOL rc = FALSE;
	freerdp* instance = instance_new();
	if (!instance)
		return FALSE;
	rdpContext* context = instance->context;
	s_ticks = 0;
	if (early)
	{
		CHECK(freerdp_timer_add(context, EVERY_NS, on_timer, nullptr, false) != 0);
		CHECK(runs(5));
	}
	for (int x = 0; x < 3; x++)
	{
		CHECK(freerdp_abort_connect_context(context));
		/* one that is added while the abort is set waits too */
		if (!early && (x == 0))
			CHECK(freerdp_timer_add(context, EVERY_NS, on_timer, nullptr, false) != 0);
		CHECK(stands_still(context));
		CHECK(utils_reset_abort(context->rdp));
		CHECK(runs(5));
	}
	/* set and taken back at once, again and again: no wake-up is lost */
	for (int x = 0; x < 2000; x++)
	{
		CHECK(utils_abort_connect(context->rdp));
		CHECK(utils_reset_abort(context->rdp));
	}
	CHECK(runs(5));
	rc = TRUE;
fail:
	return ends(instance) && rc;
}

/* The abort event stays set until somebody takes it back: the thread must not run round and round
 * meanwhile, nor keep the context from ending. */
static BOOL test_stays_aborted(BOOL timer)
{
	BOOL rc = FALSE;
	freerdp* instance = instance_new();
	if (!instance)
		return FALSE;
	rdpContext* context = instance->context;
	s_ticks = 0;
	if (timer)
	{
		CHECK(freerdp_timer_add(context, EVERY_NS, on_timer, nullptr, false) != 0);
		CHECK(runs(5));
	}
	CHECK(freerdp_abort_connect_context(context));
	Sleep(50);
#if !defined(_WIN32)
	{
		/* of all threads of this program; on Windows clock() is the time of day */
		const clock_t before = clock();
		Sleep(400);
		const double busy = (double)(clock() - before) * 1000.0 / CLOCKS_PER_SEC;
		if (busy >= 100.0)
			(void)fprintf(stderr, "busy for %.0f of 400 ms\n", busy);
		CHECK(busy < 100.0);
	}
#endif
	rc = TRUE;
fail:
	return ends(instance) && rc;
}

/* freed right after the abort, when the thread is anywhere in its round */
static BOOL test_freed_at_once(void)
{
	for (int x = 0; x < 50; x++)
	{
		freerdp* instance = instance_new();
		if (!instance)
			return FALSE;
		const BOOL rc =
		    (freerdp_timer_add(instance->context, 1000, on_timer, nullptr, false) != 0) &&
		    freerdp_abort_connect_context(instance->context);
		if (!ends(instance) || !rc)
			return FALSE;
	}
	return TRUE;
}

int TestTimerAbort(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

#if !defined(__EMSCRIPTEN__) /* as FREERDP_TIMER_SUPPORTED in timer.c */
	if (!test_abort_and_back(TRUE) || !test_abort_and_back(FALSE))
		return -1;
	if (!test_stays_aborted(TRUE) || !test_stays_aborted(FALSE))
		return -1;
	if (!test_freed_at_once())
		return -1;
#endif
	return 0;
}
