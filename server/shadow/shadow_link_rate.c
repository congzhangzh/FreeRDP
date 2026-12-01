/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The encoders' bit rate following a link's rate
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

#include <freerdp/types.h>

#include "shadow_link_rate.h"

UINT32 shadow_encoder_link_kbps_next(UINT32 configured, UINT32 current, UINT64 linkBytesPerSecond,
                                     BOOL quiet)
{
	if ((configured == 0) || (linkBytesPerSecond == 0))
		return 0;
	if (current == 0)
		current = configured;
	/* 80 % of the link, in kbit/s: room for the sound, input and the rest */
	const UINT64 fit = linkBytesPerSecond * 8u * 8u / 10u / 1000u;
	/* the floor first, then the server's own target: never above what it was given */
	const UINT32 target = (UINT32)MIN(MAX(fit, SHADOW_LINK_KBPS_MIN), configured);
	if (100ull * target <= 85ull * current)
		return target;
	if ((target > current) && quiet)
	{
		const UINT32 up = (UINT32)MIN((UINT64)target, (UINT64)current + current / 4u);
		if (100ull * up >= 105ull * current)
			return up;
	}
	return 0;
}
