/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Shadow server: another codec, colour or depth in a running session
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

#include <freerdp/config.h>

#include <winpr/assert.h>

#include "shadow_codec_switch.h"

BOOL shadow_codec_switch(const SHADOW_CODEC_SWITCH_STEPS* steps, void* arg, BOOL* sent)
{
	WINPR_ASSERT(steps);
	WINPR_ASSERT(sent);

	*sent = FALSE;
	const char* why = nullptr;
	if (!steps->open(arg, &why))
	{
		steps->answer(arg, ASTATS_CODEC_CANT, 0, why);
		return TRUE;
	}

	if (!steps->confirm(arg, FALSE))
		return FALSE;
	if (steps->picture(arg))
	{
		*sent = TRUE;
		steps->done(arg);
		steps->answer(arg, ASTATS_CODEC_DONE, 1, nullptr);
		return TRUE;
	}

	if (!steps->confirm(arg, TRUE) || !steps->picture(arg))
		return FALSE;
	*sent = TRUE;
	steps->answer(arg, ASTATS_CODEC_FAILED, 2, "the encoder failed on its first picture");
	return TRUE;
}

BOOL shadow_codec_fall_back(const SHADOW_CODEC_FALL_STEPS* steps, void* arg, BOOL* left)
{
	WINPR_ASSERT(steps);
	WINPR_ASSERT(left);

	/* it ends: every round takes one codec away */
	while ((*left = steps->next(arg)))
	{
		if (!steps->confirm(arg))
			return FALSE;
		if (steps->picture(arg))
			return TRUE;
	}
	return FALSE;
}

BOOL shadow_codec_wish_met(const ASTATS_CODEC_WISH* wish, BYTE codec, UINT32 chroma,
                           UINT32 bitDepth)
{
	WINPR_ASSERT(wish);
	return ((wish->codec == ASTATS_CODEC_AUTO) || (wish->codec == codec)) &&
	       ((wish->chroma == 0) || (wish->chroma == chroma)) &&
	       ((wish->bitDepth == 0) || (wish->bitDepth == bitDepth));
}
