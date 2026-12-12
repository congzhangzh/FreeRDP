/**
 * WinPR: Windows Portable Runtime
 * Object Pool
 *
 * Copyright 2012 Marc-Andre Moreau <marcandre.moreau@gmail.com>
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

#include <winpr/config.h>
#include <winpr/interlocked.h>

#include <winpr/crt.h>
#include <winpr/wlog.h>

#include <winpr/collections.h>

#include "../stream.h"
#include "../log.h"
#define XTAG WINPR_TAG("utils.streampool")

#if !defined(STREAMPOOL_SIZE_LIMIT)
#error "CMake must define STREAMPOOL_SIZE_LIMIT=<unsigned>"
#endif
static const size_t POOL_COMMON_LIMIT = STREAMPOOL_SIZE_LIMIT;

struct s_StreamPoolEntry
{
#if defined(WITH_DEBUG_STREAMPOOL)
	char** msg;
	size_t lines;
#endif
	wStream* s;
};

/* where a stream in use sits in uArray: an open-addressing table keyed by the stream's address,
 * so returning one costs O(1) whatever the number in use (a burst of thousands queued for a
 * channel used to make each return move the whole array) */
struct s_StreamPoolSlot
{
	wStream* s; /* nullptr: empty */
	size_t index;
};

struct s_wStreamPool
{
	size_t aSize;
	size_t aCapacity;
	struct s_StreamPoolEntry* aArray;

	size_t uSize;
	size_t uCapacity;
	struct s_StreamPoolEntry* uArray;

	size_t uSlotCount; /* a power of two, at least twice uSize; 0: none yet */
	struct s_StreamPoolSlot* uSlots;

	CRITICAL_SECTION lock;
	BOOL synchronized;
	size_t defaultSize;
	wLog* log;
};

/* The counters change under the pool's lock: read them only with it held (or before another
 * thread can see the pool). A check before the lock read the capacity, another thread grew the
 * arrays and took streams, then it read the count: in use > capacity, an abort of a healthy
 * pool (sdl-freerdp 20261212.1, in Stream_Release on the dynamic channel thread). */
static inline void ispoolvalid(WINPR_ATTR_UNUSED wStreamPool* pool)
{
	WINPR_ASSERT(pool);
	WINPR_ASSERT(pool->aSize <= pool->aCapacity);
	WINPR_ASSERT(pool->uSize <= pool->uCapacity);
}

static void discard_entry(struct s_StreamPoolEntry* entry, BOOL discardStream)
{
	if (!entry)
		return;

#if defined(WITH_DEBUG_STREAMPOOL)
	free((void*)entry->msg);
#endif

	if (discardStream && entry->s)
		Stream_Free(entry->s, entry->s->isAllocatedStream);

	const struct s_StreamPoolEntry empty = WINPR_C_ARRAY_INIT;
	*entry = empty;
}

static struct s_StreamPoolEntry add_entry(wStream* s)
{
	struct s_StreamPoolEntry entry = WINPR_C_ARRAY_INIT;

#if defined(WITH_DEBUG_STREAMPOOL)
	void* stack = winpr_backtrace(20);
	if (stack)
		entry.msg = winpr_backtrace_symbols(stack, &entry.lines);
	winpr_backtrace_free(stack);
#endif

	entry.s = s;
	return entry;
}

/**
 * Lock the stream pool
 */

static inline void StreamPool_Lock(wStreamPool* pool)
{
	WINPR_ASSERT(pool);

	if (pool->synchronized)
		EnterCriticalSection(&pool->lock);

	ispoolvalid(pool);
}

/**
 * Unlock the stream pool
 */

static inline void StreamPool_Unlock(wStreamPool* pool)
{
	ispoolvalid(pool);

	if (pool->synchronized)
		LeaveCriticalSection(&pool->lock);
}

static BOOL StreamPool_ShrinkToCommonLimit(wStream* s)
{
	if (Stream_Capacity(s) <= POOL_COMMON_LIMIT)
		return TRUE;

	return Stream_ResizeToCapacity(s, POOL_COMMON_LIMIT);
}

static BOOL StreamPool_EnsureCapacity(wStreamPool* pool, size_t count, BOOL usedOrAvailable)
{
	ispoolvalid(pool);

	size_t* cap = (usedOrAvailable) ? &pool->uCapacity : &pool->aCapacity;
	size_t* size = (usedOrAvailable) ? &pool->uSize : &pool->aSize;
	struct s_StreamPoolEntry** array = (usedOrAvailable) ? &pool->uArray : &pool->aArray;

	size_t new_cap = 0;
	if (*cap == 0)
		new_cap = *size + count;
	else if (*size + count > *cap)
		new_cap = (*size + count + 2) / 2 * 3;
	else if ((*size + count) < *cap / 3)
		new_cap = *cap / 2;

	if (new_cap > 0)
	{
		struct s_StreamPoolEntry* new_arr = nullptr;

		if (*cap < *size + count)
			*cap += count;

		new_arr =
		    (struct s_StreamPoolEntry*)realloc(*array, sizeof(struct s_StreamPoolEntry) * new_cap);
		if (!new_arr)
			return FALSE;
		*cap = new_cap;
		*array = new_arr;
	}
	return TRUE;
}

/**
 * Methods
 */

static size_t StreamPool_SlotOf(const wStreamPool* pool, const wStream* s)
{
	/* Fibonacci hashing of the address (its low bits are alignment) */
	const UINT64 h = ((UINT64)(uintptr_t)s >> 4) * 0x9E3779B97F4A7C15ull;
	return (size_t)(h >> 32) & (pool->uSlotCount - 1);
}

static struct s_StreamPoolSlot* StreamPool_FindSlot(wStreamPool* pool, const wStream* s)
{
	if (pool->uSlotCount == 0)
		return nullptr;
	for (size_t x = StreamPool_SlotOf(pool, s);; x = (x + 1) & (pool->uSlotCount - 1))
	{
		struct s_StreamPoolSlot* slot = &pool->uSlots[x];
		if (!slot->s)
			return nullptr;
		if (slot->s == s)
			return slot;
	}
}

static void StreamPool_PutSlot(wStreamPool* pool, wStream* s, size_t index)
{
	size_t x = StreamPool_SlotOf(pool, s);
	while (pool->uSlots[x].s)
		x = (x + 1) & (pool->uSlotCount - 1);
	pool->uSlots[x].s = s;
	pool->uSlots[x].index = index;
}

/* the table for count slots, filled again from uArray */
static BOOL StreamPool_Rehash(wStreamPool* pool, size_t count)
{
	struct s_StreamPoolSlot* slots = calloc(count, sizeof(struct s_StreamPoolSlot));
	if (!slots)
		return FALSE;
	free(pool->uSlots);
	pool->uSlots = slots;
	pool->uSlotCount = count;
	for (size_t x = 0; x < pool->uSize; x++)
		StreamPool_PutSlot(pool, pool->uArray[x].s, x);
	return TRUE;
}

/* linear probing's deletion: the entries after it that hashed before it move back */
static void StreamPool_DeleteSlot(wStreamPool* pool, struct s_StreamPoolSlot* slot)
{
	const size_t mask = pool->uSlotCount - 1;
	size_t hole = (size_t)(slot - pool->uSlots);
	for (size_t x = (hole + 1) & mask; pool->uSlots[x].s; x = (x + 1) & mask)
	{
		const size_t home = StreamPool_SlotOf(pool, pool->uSlots[x].s);
		/* it may fill the hole when its home is not in (hole, x] (cyclically) */
		const BOOL between =
		    (hole <= x) ? ((home > hole) && (home <= x)) : ((home > hole) || (home <= x));
		if (!between)
		{
			pool->uSlots[hole] = pool->uSlots[x];
			hole = x;
		}
	}
	pool->uSlots[hole].s = nullptr;
	pool->uSlots[hole].index = 0;
}

/**
 * Adds a used stream to the pool.
 */

static BOOL StreamPool_AddUsed(wStreamPool* pool, wStream* s)
{
	ispoolvalid(pool);

	if (!StreamPool_EnsureCapacity(pool, 1, TRUE))
		return FALSE;
	if ((pool->uSize + 1) * 2 > pool->uSlotCount)
	{
		const size_t count = pool->uSlotCount ? pool->uSlotCount * 2 : 64;
		if (!StreamPool_Rehash(pool, count))
			return FALSE;
	}
	pool->uArray[pool->uSize] = add_entry(s);
	StreamPool_PutSlot(pool, s, pool->uSize);
	pool->uSize++;
	return TRUE;
}

/**
 * Removes a used stream from the pool: FALSE when it is not one (never taken from it, or
 * returned already). The last entry takes its place.
 */

static BOOL StreamPool_RemoveUsed(wStreamPool* pool, wStream* s)
{
	ispoolvalid(pool);

	struct s_StreamPoolSlot* slot = StreamPool_FindSlot(pool, s);
	if (!slot)
		return FALSE;
	const size_t index = slot->index;
	StreamPool_DeleteSlot(pool, slot);
	discard_entry(&pool->uArray[index], FALSE);
	const size_t last = pool->uSize - 1;
	if (index != last)
	{
		pool->uArray[index] = pool->uArray[last];
		struct s_StreamPoolSlot* moved = StreamPool_FindSlot(pool, pool->uArray[index].s);
		WINPR_ASSERT(moved);
		moved->index = index;
		const struct s_StreamPoolEntry empty = WINPR_C_ARRAY_INIT;
		pool->uArray[last] = empty;
	}
	pool->uSize--;

	/* a burst is over: the table shrinks with it */
	if ((pool->uSlotCount > 64) && (pool->uSize * 8 < pool->uSlotCount))
		(void)StreamPool_Rehash(pool, pool->uSlotCount / 2);

	ispoolvalid(pool);
	return TRUE;
}

/* removes the available entry at index: the last one takes its place */
static void StreamPool_RemoveAvailable(wStreamPool* pool, size_t index)
{
	ispoolvalid(pool);
	WINPR_ASSERT(index < pool->aSize);

	discard_entry(&pool->aArray[index], FALSE);
	const size_t last = pool->aSize - 1;
	if (index != last)
	{
		pool->aArray[index] = pool->aArray[last];
		const struct s_StreamPoolEntry empty = WINPR_C_ARRAY_INIT;
		pool->aArray[last] = empty;
	}
	pool->aSize--;

	ispoolvalid(pool);
}

/**
 * Gets a stream from the pool.
 */

wStream* StreamPool_Take(wStreamPool* pool, size_t size)
{
	WINPR_ASSERT(pool);

	BOOL found = FALSE;
	size_t foundIndex = 0;
	wStream* s = nullptr;

	StreamPool_Lock(pool);

	if (size == 0)
		size = pool->defaultSize;

	/* the most recently returned first: the end of the array, removed in O(1) */
	for (size_t index = pool->aSize; index > 0; index--)
	{
		struct s_StreamPoolEntry* cur = &pool->aArray[index - 1];
		s = cur->s;

		if (Stream_Capacity(s) >= size)
		{
			found = TRUE;
			foundIndex = index - 1;
			break;
		}
	}

	if (!found)
	{
		s = Stream_New(nullptr, size);
		if (!s)
			goto out_fail;
	}
	else if (s)
	{
		Stream_ResetPosition(s);
		if (!Stream_SetLength(s, Stream_Capacity(s)))
			goto out_fail;
		StreamPool_RemoveAvailable(pool, foundIndex);
	}

	if (s)
	{
		s->pool = pool;
		s->count = 1;
		if (!StreamPool_AddUsed(pool, s))
		{
			Stream_Free(s, TRUE);
			s = nullptr;
		}
	}

out_fail:
	StreamPool_Unlock(pool);

	return s;
}

/**
 * Returns an object to the pool.
 */

static void StreamPool_Remove(wStreamPool* pool, wStream* s)
{
	ispoolvalid(pool);

	if (!StreamPool_EnsureCapacity(pool, 1, FALSE))
		return;
	Stream_EnsureValidity(s);
	StreamPool_ShrinkToCommonLimit(s);
	/* one in use (the usual case) cannot be in the available array too; only one the pool never
	 * gave out, or one returned twice, is looked for there */
	if (!StreamPool_RemoveUsed(pool, s))
	{
		for (size_t x = 0; x < pool->aSize; x++)
		{
			wStream* cs = pool->aArray[x].s;
			if (cs == s)
				return;
		}
	}
	pool->aArray[(pool->aSize)++] = add_entry(s);
	ispoolvalid(pool);
}

static void StreamPool_ReleaseOrReturn(wStreamPool* pool, wStream* s)
{
	WINPR_ASSERT(pool);

	StreamPool_Lock(pool);
	StreamPool_Remove(pool, s);
	StreamPool_Unlock(pool);
}

void StreamPool_Return(wStreamPool* pool, wStream* s)
{
	WINPR_ASSERT(pool);
	if (!s)
		return;

	StreamPool_Lock(pool);
	StreamPool_Remove(pool, s);
	StreamPool_Unlock(pool);
}

/**
 * Increment stream reference count
 */

void Stream_AddRef(wStream* s)
{
	WINPR_ASSERT(s);
	InterlockedIncrement(&s->count);
}

/**
 * Decrement stream reference count
 */

void Stream_Release(wStream* s)
{
	WINPR_ASSERT(s);

	const LONG val = InterlockedDecrement(&s->count);
	if (val == 0)
	{
		if (s->pool)
			StreamPool_ReleaseOrReturn(s->pool, s);
		else
			Stream_Free(s, TRUE);
	}
	WINPR_ASSERT(val >= 0);
}

/**
 * Find stream in pool using pointer inside buffer
 */

wStream* StreamPool_Find(wStreamPool* pool, const BYTE* ptr)
{
	WINPR_ASSERT(pool);
	wStream* s = nullptr;

	StreamPool_Lock(pool);

	for (size_t index = 0; index < pool->uSize; index++)
	{
		struct s_StreamPoolEntry* cur = &pool->uArray[index];

		if ((ptr >= Stream_Buffer(cur->s)) &&
		    (ptr < (Stream_Buffer(cur->s) + Stream_Capacity(cur->s))))
		{
			s = cur->s;
			break;
		}
	}

	StreamPool_Unlock(pool);

	return s;
}

/**
 * Releases the streams currently cached in the pool.
 */

void StreamPool_Clear(wStreamPool* pool)
{
	WINPR_ASSERT(pool);

	StreamPool_Lock(pool);

	for (size_t x = 0; x < pool->aSize; x++)
	{
		struct s_StreamPoolEntry* cur = &pool->aArray[x];
		discard_entry(cur, TRUE);
	}
	pool->aSize = 0;

	if (pool->uSize > 0)
	{
		WLog_Print(pool->log, WLOG_WARN,
		           "Clearing StreamPool, but there are %" PRIuz " streams currently in use",
		           pool->uSize);
		for (size_t x = 0; x < pool->uSize; x++)
		{
			struct s_StreamPoolEntry* cur = &pool->uArray[x];
			discard_entry(cur, TRUE);
		}
		pool->uSize = 0;
		if (pool->uSlots)
			ZeroMemory(pool->uSlots, pool->uSlotCount * sizeof(struct s_StreamPoolSlot));
	}

	StreamPool_Unlock(pool);
}

size_t StreamPool_UsedCount(wStreamPool* pool)
{
	WINPR_ASSERT(pool);

	StreamPool_Lock(pool);
	size_t usize = pool->uSize;
	StreamPool_Unlock(pool);
	return usize;
}

/**
 * Construction, Destruction
 */

wStreamPool* StreamPool_New(BOOL synchronized, size_t defaultSize)
{
	wStreamPool* pool = calloc(1, sizeof(wStreamPool));

	if (!pool)
		return nullptr;

	pool->log = WLog_Create(XTAG, WLog_GetRoot());
	if (!pool->log)
		goto fail;

	pool->synchronized = synchronized;
	pool->defaultSize = defaultSize;

	if (!StreamPool_EnsureCapacity(pool, 32, FALSE))
		goto fail;
	if (!StreamPool_EnsureCapacity(pool, 32, TRUE))
		goto fail;

	if (!InitializeCriticalSectionAndSpinCount(&pool->lock, 4000))
		goto fail;

	return pool;
fail:
	WINPR_PRAGMA_DIAG_PUSH
	WINPR_PRAGMA_DIAG_IGNORED_MISMATCHED_DEALLOC
	StreamPool_Free(pool);
	WINPR_PRAGMA_DIAG_POP
	return nullptr;
}

void StreamPool_Free(wStreamPool* pool)
{
	if (!pool)
		return;

	ispoolvalid(pool);

	StreamPool_Clear(pool);

	DeleteCriticalSection(&pool->lock);

	free(pool->aArray);
	free(pool->uArray);
	free(pool->uSlots);

	WLog_Discard(pool->log);
	free(pool);
}

char* StreamPool_GetStatistics(wStreamPool* pool, char* buffer, size_t size)
{
	WINPR_ASSERT(pool);

	if (!buffer || (size < 1))
		return nullptr;

	size_t used = 0;
	int offset = _snprintf(buffer, size - 1,
	                       "aSize    =%" PRIuz ", uSize    =%" PRIuz ", aCapacity=%" PRIuz
	                       ", uCapacity=%" PRIuz,
	                       pool->aSize, pool->uSize, pool->aCapacity, pool->uCapacity);
	if ((offset > 0) && ((size_t)offset < size))
		used += (size_t)offset;

#if defined(WITH_DEBUG_STREAMPOOL)
	StreamPool_Lock(pool);

	offset = _snprintf(&buffer[used], size - 1 - used, "\n-- dump used array take locations --\n");
	if ((offset > 0) && ((size_t)offset < size - used))
		used += (size_t)offset;
	for (size_t x = 0; x < pool->uSize; x++)
	{
		const struct s_StreamPoolEntry* cur = &pool->uArray[x];
		WINPR_ASSERT(cur->msg || (cur->lines == 0));

		for (size_t y = 0; y < cur->lines; y++)
		{
			offset = _snprintf(&buffer[used], size - 1 - used, "[%" PRIuz " | %" PRIuz "]: %s\n", x,
			                   y, cur->msg[y]);
			if ((offset > 0) && ((size_t)offset < size - used))
				used += (size_t)offset;
		}
	}

	offset = _snprintf(&buffer[used], size - 1 - used, "\n-- statistics called from --\n");
	if ((offset > 0) && ((size_t)offset < size - used))
		used += (size_t)offset;

	struct s_StreamPoolEntry entry = WINPR_C_ARRAY_INIT;
	void* stack = winpr_backtrace(20);
	if (stack)
		entry.msg = winpr_backtrace_symbols(stack, &entry.lines);
	winpr_backtrace_free(stack);

	for (size_t x = 0; x < entry.lines; x++)
	{
		const char* msg = entry.msg[x];
		offset = _snprintf(&buffer[used], size - 1 - used, "[%" PRIuz "]: %s\n", x, msg);
		if ((offset > 0) && ((size_t)offset < size - used))
			used += (size_t)offset;
	}
	free((void*)entry.msg);
	StreamPool_Unlock(pool);
#endif
	buffer[used] = '\0';
	return buffer;
}

BOOL StreamPool_WaitForReturn(wStreamPool* pool, UINT32 timeoutMS)
{
	WINPR_ASSERT(pool);

	/* HACK: We disconnected the transport above, now wait without a read or write lock until all
	 * streams in use have been returned to the pool. */
	while (timeoutMS > 0)
	{
		const size_t used = StreamPool_UsedCount(pool);
		if (used == 0)
			return TRUE;
		WLog_Print(pool->log, WLOG_DEBUG, "%" PRIuz " streams still in use, sleeping...", used);

		char buffer[4096] = WINPR_C_ARRAY_INIT;
		StreamPool_GetStatistics(pool, buffer, sizeof(buffer));
		WLog_Print(pool->log, WLOG_TRACE, "Pool statistics: %s", buffer);

		UINT32 diff = 10;
		if (timeoutMS != INFINITE)
		{
			diff = timeoutMS > 10 ? 10 : timeoutMS;
			timeoutMS -= diff;
		}
		Sleep(diff);
	}

	return FALSE;
}
