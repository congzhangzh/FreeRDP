/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * What the AV1 and AV2 decoder probes say against the libraries the build has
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

#include <freerdp/codecs.h>

/* A client offers the codecs freerdp_codec_supported() says it decodes, and a codec named with
 * /gfx that it says no to is refused, so it must say no for what this build can't decode: AV1
 * needs libaom or dav1d; AV2 needs libavm (4:2:0 and 4:4:4) or dav2d (4:2:0 only). Without the
 * library av1.c and av2.c make a stub context, which the probes took for a decoder. */
int TestFreeRDPCodecAvProbe(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	int failures = 0;
	const struct
	{
		FreeRDP_CodecFlags flag;
		const char* name;
		BOOL expected;
	} cases[] = {
#if defined(WITH_GFX_AV1)
		{ FREERDP_CODEC_AV1_I420, "AV1 4:2:0",
#if defined(WITH_LIBAOM) || defined(WITH_DAV1D)
		  TRUE },
#else
		  FALSE },
#endif
		{ FREERDP_CODEC_AV1_I444, "AV1 4:4:4",
#if defined(WITH_LIBAOM) || defined(WITH_DAV1D)
		  TRUE },
#else
		  FALSE },
#endif
#endif
#if defined(WITH_GFX_AV2)
		{ FREERDP_CODEC_AV2_I420, "AV2 4:2:0",
#if defined(WITH_LIBAVM) || defined(WITH_DAV2D)
		  TRUE },
#else
		  FALSE },
#endif
		{ FREERDP_CODEC_AV2_I444, "AV2 4:4:4",
#if defined(WITH_LIBAVM)
		  TRUE },
#else
		  FALSE },
#endif
#endif
		{ 0, nullptr, FALSE }
	};
	for (size_t x = 0; cases[x].name; x++)
	{
		const BOOL decodes = freerdp_codec_supported(nullptr, cases[x].flag, FALSE);
		(void)printf("%s: decoder %s (this build: %s)\n", cases[x].name, decodes ? "yes" : "no",
		             cases[x].expected ? "yes" : "no");
		if (decodes != cases[x].expected)
			failures++;
	}
	(void)printf("TestFreeRDPCodecAvProbe: %s\n", failures ? "FAILURE" : "SUCCESS");
	return failures ? -1 : 0;
}
