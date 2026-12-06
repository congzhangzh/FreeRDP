/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Pacing with several clients: the capture rate, and when a client is gone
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

#include "shadow_pacing.h"

UINT32 shadow_pacing_capture_rate(const UINT32* suggestions, size_t count, UINT32 current)
{
	UINT32 best = 0;
	for (size_t i = 0; suggestions && (i < count); i++)
	{
		if (suggestions[i] > best)
			best = suggestions[i];
	}
	return (best > 0) ? best : current;
}

BOOL shadow_pacing_client_gone(UINT64 nowMs, UINT64 lastHeardMs, UINT32 inFlight, BOOL suppressed,
                               UINT64 limitMs)
{
	if ((inFlight == 0) || suppressed)
		return FALSE;
	if (nowMs < lastHeardMs)
		return FALSE;
	return (nowMs - lastHeardMs) >= limitMs;
}
