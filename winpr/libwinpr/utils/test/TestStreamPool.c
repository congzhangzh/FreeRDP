
#include <winpr/crt.h>
#include <winpr/stream.h>
#include <winpr/collections.h>
#include <winpr/sysinfo.h>

#define BUFFER_SIZE 16384

#define BURST 100000

/* A channel queues a burst (a microphone faster than real time: thousands of PDUs) and the
 * streams come back oldest first. Each return used to move the whole array of those in use
 * (O(n) each, ~100000^2 / 2 entries moved: seconds); it must stay linear. */
static BOOL test_burst(void)
{
	BOOL ok = TRUE;
	wStream** s = calloc(BURST, sizeof(wStream*));
	wStreamPool* pool = StreamPool_New(TRUE, 64);
	if (!s || !pool)
		goto fail;

	for (int round = 0; round < 3; round++)
	{
		const UINT64 start = GetTickCount64();
		for (size_t x = 0; x < BURST; x++)
		{
			s[x] = StreamPool_Take(pool, 0);
			if (!s[x])
				goto fail;
		}
		/* round 0 oldest first, round 1 newest first, round 2 in a scattered order */
		for (size_t x = 0; x < BURST; x++)
		{
			const size_t i = (round == 0)   ? x
			                 : (round == 1) ? BURST - 1 - x
			                                : (x * 7919u) % BURST; /* 7919 is prime to BURST */
			/* StreamPool_Find scans every stream in use: sampled, or the test is quadratic */
			if ((x % 997 == 0) && (StreamPool_Find(pool, Stream_Buffer(s[i])) != s[i]))
			{
				(void)fprintf(stderr, "round %d: stream %" PRIuz " not found in use\n", round, i);
				ok = FALSE;
			}
			Stream_Release(s[i]);
			s[i] = nullptr;
			if ((x % 997 == 0) && (StreamPool_UsedCount(pool) != BURST - 1 - x))
			{
				(void)fprintf(stderr, "round %d: %" PRIuz " in use, want %" PRIuz "\n", round,
				              StreamPool_UsedCount(pool), (size_t)(BURST - 1 - x));
				ok = FALSE;
			}
		}
		const UINT64 took = GetTickCount64() - start;
		printf("burst round %d: %d streams taken and returned in %" PRIu64 " ms\n", round, BURST,
		       took);
		if (took > 1500)
		{
			(void)fprintf(stderr, "round %d: %" PRIu64 " ms, want < 1500 (quadratic?)\n", round,
			              took);
			ok = FALSE;
		}
		if (StreamPool_UsedCount(pool) != 0)
			ok = FALSE;
	}

	/* a stream returned twice by StreamPool_Return is kept once */
	{
		wStream* a = StreamPool_Take(pool, 0);
		StreamPool_Return(pool, a);
		StreamPool_Return(pool, a);
		wStream* b = StreamPool_Take(pool, 0);
		wStream* c = StreamPool_Take(pool, 0);
		if ((b != a) || (c == a))
		{
			(void)fprintf(stderr, "a stream returned twice came back twice\n");
			ok = FALSE;
		}
		Stream_Release(b);
		Stream_Release(c);
	}
	StreamPool_Free(pool);
	free(s);
	return ok;

fail:
	(void)fprintf(stderr, "burst: allocation failed\n");
	StreamPool_Free(pool);
	free(s);
	return FALSE;
}

/* One pool, used from several threads at once, as a dynamic channel's is (the channel thread
 * takes and returns, the main loop returns what it sent, the virtual channel thread takes what
 * it received). Two threads take bursts and return them, so the arrays grow and shrink; two take
 * and return one at a time. Nothing of the pool may be read outside its lock: a check of
 * "in use <= capacity" read before the lock saw the capacity before a burst grew it and the count
 * after (sdl-freerdp 20261212.1 aborted in Stream_Release on that, about 1 s into a session). */
#define STRESS_THREADS 4
#define STRESS_MS 3000
#define STRESS_BURST_MAX 256

typedef struct
{
	wStreamPool* pool;
	size_t id;
	UINT64 ops;
	BOOL failed;
} StressArg;

static DWORD WINAPI stress_thread(LPVOID arg)
{
	StressArg* a = arg;
	wStream* held[STRESS_BURST_MAX] = WINPR_C_ARRAY_INIT;
	UINT32 seed = (UINT32)(a->id * 2654435761u + 1u);
	const UINT64 end = GetTickCount64() + STRESS_MS;
	while (GetTickCount64() < end)
	{
		seed = seed * 1103515245u + 12345u;
		const size_t n = (a->id < 2) ? (1 + (seed >> 16) % STRESS_BURST_MAX) : 1;
		for (size_t x = 0; x < n; x++)
		{
			held[x] = StreamPool_Take(a->pool, 64 + (x % 4) * 512);
			if (!held[x])
			{
				a->failed = TRUE;
				return 1;
			}
			Stream_Write_UINT8(held[x], (BYTE)x);
		}
		for (size_t x = 0; x < n; x++)
		{
			/* half by the stream's reference count, half straight back to the pool */
			if (x % 2)
				Stream_Release(held[n - 1 - x]);
			else
				StreamPool_Return(a->pool, held[n - 1 - x]);
			held[n - 1 - x] = nullptr;
		}
		a->ops += 2 * n;
	}
	return 0;
}

static BOOL test_threads(void)
{
	wStreamPool* pool = StreamPool_New(TRUE, 64);
	if (!pool)
		return FALSE;
	StressArg args[STRESS_THREADS] = WINPR_C_ARRAY_INIT;
	HANDLE threads[STRESS_THREADS] = WINPR_C_ARRAY_INIT;
	BOOL ok = TRUE;
	for (size_t x = 0; x < STRESS_THREADS; x++)
	{
		args[x].pool = pool;
		args[x].id = x;
		threads[x] = CreateThread(nullptr, 0, stress_thread, &args[x], 0, nullptr);
		if (!threads[x])
			ok = FALSE;
	}
	UINT64 ops = 0;
	for (size_t x = 0; x < STRESS_THREADS; x++)
	{
		if (!threads[x])
			continue;
		(void)WaitForSingleObject(threads[x], INFINITE);
		(void)CloseHandle(threads[x]);
		ok = ok && !args[x].failed;
		ops += args[x].ops;
	}
	if (StreamPool_UsedCount(pool) != 0)
	{
		(void)fprintf(stderr, "threads: %" PRIuz " streams still in use\n",
		              StreamPool_UsedCount(pool));
		ok = FALSE;
	}
	printf("threads: %d threads, %" PRIu64 " takes and returns in %d ms\n", STRESS_THREADS, ops,
	       STRESS_MS);
	StreamPool_Free(pool);
	return ok;
}

int TestStreamPool(int argc, char* argv[])
{
	wStream* s[5] = WINPR_C_ARRAY_INIT;
	char buffer[8192] = WINPR_C_ARRAY_INIT;

	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	wStreamPool* pool = StreamPool_New(TRUE, BUFFER_SIZE);

	s[0] = StreamPool_Take(pool, 0);
	s[1] = StreamPool_Take(pool, 0);
	s[2] = StreamPool_Take(pool, 0);

	printf("%s\n", StreamPool_GetStatistics(pool, buffer, sizeof(buffer)));

	Stream_Release(s[0]);
	Stream_Release(s[1]);
	Stream_Release(s[2]);

	printf("%s\n", StreamPool_GetStatistics(pool, buffer, sizeof(buffer)));

	s[3] = StreamPool_Take(pool, 0);
	s[4] = StreamPool_Take(pool, 0);

	printf("%s\n", StreamPool_GetStatistics(pool, buffer, sizeof(buffer)));

	Stream_Release(s[3]);
	Stream_Release(s[4]);

	printf("%s\n", StreamPool_GetStatistics(pool, buffer, sizeof(buffer)));

	s[2] = StreamPool_Take(pool, 0);
	s[3] = StreamPool_Take(pool, 0);
	s[4] = StreamPool_Take(pool, 0);

	printf("%s\n", StreamPool_GetStatistics(pool, buffer, sizeof(buffer)));

	Stream_AddRef(s[2]);

	Stream_AddRef(s[3]);
	Stream_AddRef(s[3]);

	Stream_AddRef(s[4]);
	Stream_AddRef(s[4]);
	Stream_AddRef(s[4]);

	Stream_Release(s[2]);
	Stream_Release(s[2]);

	Stream_Release(s[3]);
	Stream_Release(s[3]);
	Stream_Release(s[3]);

	Stream_Release(s[4]);
	Stream_Release(s[4]);
	Stream_Release(s[4]);
	Stream_Release(s[4]);

	printf("%s\n", StreamPool_GetStatistics(pool, buffer, sizeof(buffer)));

	s[2] = StreamPool_Take(pool, 0);
	s[3] = StreamPool_Take(pool, 0);
	s[4] = StreamPool_Take(pool, 0);

	printf("%s\n", StreamPool_GetStatistics(pool, buffer, sizeof(buffer)));

	Stream_Release(s[2]);
	Stream_Release(s[3]);
	Stream_Release(s[4]);

	StreamPool_Free(pool);

	return (test_burst() && test_threads()) ? 0 : -1;
}
