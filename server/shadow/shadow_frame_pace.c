/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * A timer-paced capture skipping the pictures no client would take
 *
 * Copyright 2026 Cong Zhang <congzhangzh@gmail.com>
 *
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

#include "shadow_frame_pace.h"

BOOL shadow_frame_pace_due(UINT64 beganNs, UINT64 lastNs, UINT64 nowNs, UINT64 leadNs)
{
	if ((beganNs == 0) || (lastNs == 0))
		return TRUE;
	/* a clock read before the encode began (another thread's): the encode has just begun */
	const UINT64 elapsed = (nowNs > beganNs) ? nowNs - beganNs : 0;
	if (elapsed >= lastNs)
		return TRUE;
	return (lastNs - elapsed) <= leadNs;
}
