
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

	return test_burst() ? 0 : -1;
}
