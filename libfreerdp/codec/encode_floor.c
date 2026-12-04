/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The quality floor of the hardware video encoders: the ones a measurement passed by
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

#include <freerdp/config.h>

#include <stdio.h>
#include <string.h>

#include <winpr/interlocked.h>
#include <winpr/synch.h>
#include <winpr/string.h>

#include <freerdp/codec/encode_floor.h>

/* a process has a handful of hardware encoders and forms: a small table, never emptied */
#define ENCODE_FLOOR_MAX 32

typedef struct
{
	FREERDP_VIDEO_CODEC codec;
	UINT32 chroma;
	UINT32 bitDepth;
	char backend[64];
	char why[192];
	LONG seq; /* the generation its last decline made */
} ENCODE_FLOOR_ENTRY;

static INIT_ONCE floorOnce = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION floorLock;
static ENCODE_FLOOR_ENTRY floorList[ENCODE_FLOOR_MAX];
static size_t floorCount = 0;
static LONG floorGeneration = 0; /* freerdp_encoder_floor_generation() */
/* freerdp_encoder_floor_probe(): the generation when this thread began to measure, -1 when not;
 * WINPR_TLS is empty only on iOS, which runs no server */
static WINPR_TLS LONG floorProbeSince = -1;

static BOOL CALLBACK encode_floor_init(WINPR_ATTR_UNUSED PINIT_ONCE once,
                                       WINPR_ATTR_UNUSED PVOID param,
                                       WINPR_ATTR_UNUSED PVOID* context)
{
	return InitializeCriticalSectionAndSpinCount(&floorLock, 0);
}

static BOOL encode_floor_ready(void)
{
	return InitOnceExecuteOnce(&floorOnce, encode_floor_init, nullptr, nullptr);
}

/* the entry of a form and encoder, under floorLock */
static ENCODE_FLOOR_ENTRY* encode_floor_find(FREERDP_VIDEO_CODEC codec, UINT32 chroma,
                                             UINT32 bitDepth, const char* backend)
{
	for (size_t x = 0; x < floorCount; x++)
	{
		ENCODE_FLOOR_ENTRY* e = &floorList[x];
		if ((e->codec == codec) && (e->chroma == chroma) && (e->bitDepth == bitDepth) &&
		    (strcmp(e->backend, backend) == 0))
			return e;
	}
	return nullptr;
}

BOOL freerdp_encoder_floor_decline(FREERDP_VIDEO_CODEC codec, UINT32 chroma, UINT32 bitDepth,
                                   const char* backend, const char* why)
{
	if (!backend || (backend[0] == '\0') || !encode_floor_ready())
		return FALSE;

	BOOL rc = TRUE;
	EnterCriticalSection(&floorLock);
	ENCODE_FLOOR_ENTRY* e = encode_floor_find(codec, chroma, bitDepth, backend);
	if (!e && (floorCount < ENCODE_FLOOR_MAX))
	{
		e = &floorList[floorCount++];
		e->codec = codec;
		e->chroma = chroma;
		e->bitDepth = bitDepth;
		(void)_snprintf(e->backend, sizeof(e->backend), "%s", backend);
	}
	if (e)
	{
		(void)_snprintf(e->why, sizeof(e->why), "%s", why ? why : "under the quality floor");
		e->seq = InterlockedIncrement(&floorGeneration);
	}
	else
		rc = FALSE;
	LeaveCriticalSection(&floorLock);
	return rc;
}

size_t freerdp_encoder_floor_lift(FREERDP_VIDEO_CODEC codec, UINT32 chroma, UINT32 bitDepth,
                                  const char* backend)
{
	if (!encode_floor_ready())
		return 0;
	size_t lifted = 0;
	EnterCriticalSection(&floorLock);
	for (size_t x = 0; x < floorCount;)
	{
		const ENCODE_FLOOR_ENTRY* e = &floorList[x];
		if ((e->codec == codec) && (e->chroma == chroma) && (e->bitDepth == bitDepth) &&
		    (!backend || (strcmp(e->backend, backend) == 0)))
		{
			floorList[x] = floorList[floorCount - 1];
			floorCount--;
			lifted++;
		}
		else
			x++;
	}
	LeaveCriticalSection(&floorLock);
	return lifted;
}

void freerdp_encoder_floor_probe(BOOL probing)
{
	floorProbeSince = probing ? InterlockedCompareExchange(&floorGeneration, 0, 0) : -1;
}

UINT32 freerdp_encoder_floor_generation(void)
{
	return (UINT32)InterlockedCompareExchange(&floorGeneration, 0, 0);
}

BOOL freerdp_encoder_floor_declined(FREERDP_VIDEO_CODEC codec, UINT32 chroma, UINT32 bitDepth,
                                    const char* backend, char* why, size_t size)
{
	if (!backend || !encode_floor_ready())
		return FALSE;

	EnterCriticalSection(&floorLock);
	const ENCODE_FLOOR_ENTRY* e = encode_floor_find(codec, chroma, bitDepth, backend);
	if (e && (floorProbeSince >= 0) && (e->seq <= floorProbeSince))
		e = nullptr; /* made before this thread began to measure */
	if (e && why && (size > 0))
		(void)_snprintf(why, size, "%s", e->why);
	LeaveCriticalSection(&floorLock);
	return e != nullptr;
}
