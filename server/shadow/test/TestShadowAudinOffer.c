/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The microphone formats the shadow server offers: Opus ahead of the subsystem's PCM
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

#include <winpr/crt.h>

#include <freerdp/codec/audio.h>
#include <freerdp/codec/dsp.h>
#include <freerdp/server/audin.h>

#include "../shadow_audin.h"

#define TEST(cond)                                                         \
	do                                                                     \
	{                                                                      \
		if (!(cond))                                                       \
		{                                                                  \
			(void)printf("%s:%d: %s failed\n", __func__, __LINE__, #cond); \
			goto fail;                                                     \
		}                                                                  \
	} while (0)

static UINT32 s_initialFormat = UINT32_MAX;

static UINT fake_send_open(WINPR_ATTR_UNUSED audin_server_context* context, const SNDIN_OPEN* open)
{
	s_initialFormat = open->initialFormat;
	return CHANNEL_RC_OK;
}

/* The server's choice for a client that answered the offer with reply[0..count): the Open PDU's
 * initialFormat, an index into the client's reply ([MS-RDPEAI] 2.2.2.3), and the format the
 * server then expects. */
static BOOL negotiate(const AUDIO_FORMAT* offer, size_t n, AUDIO_FORMAT* reply, UINT32 count,
                      UINT32* initialFormat, AUDIO_FORMAT* negotiated)
{
	audin_server_context* ctx = audin_server_context_new(nullptr);
	if (!ctx)
		return FALSE;
	BOOL ok = audin_server_set_formats(ctx, (SSIZE_T)n, offer);
	ctx->SendOpen = fake_send_open;
	s_initialFormat = UINT32_MAX;
	const SNDIN_FORMATS formats = { .NumFormats = count, .SoundFormats = reply };
	ok = ok && (ctx->ReceiveFormats(ctx, &formats) == CHANNEL_RC_OK);
	const AUDIO_FORMAT* chosen = audin_server_get_negotiated_format(ctx);
	ok = ok && chosen;
	if (ok)
		*negotiated = *chosen;
	*initialFormat = s_initialFormat;
	audin_server_context_free(ctx);
	return ok;
}

static BOOL is_format(const AUDIO_FORMAT* f, UINT16 tag, UINT16 channels, UINT32 rate,
                      UINT32 bytesPerSecond)
{
	return (f->wFormatTag == tag) && (f->nChannels == channels) && (f->nSamplesPerSec == rate) &&
	       (f->nAvgBytesPerSec == bytesPerSecond) && (f->wBitsPerSample == 16);
}

int TestShadowAudinOffer(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);
	int rc = -1;
	AUDIO_FORMAT* offer = nullptr;
	size_t freeCount = 0;

	/* what the PipeWire subsystem takes: 48 kHz 16-bit mono and stereo (768 and 1536 kbit/s) */
	const AUDIO_FORMAT pcm[] = {
		{ WAVE_FORMAT_PCM, 1, 48000, 96000, 2, 16, 0, nullptr },
		{ WAVE_FORMAT_PCM, 2, 48000, 192000, 4, 16, 0, nullptr },
	};
	const AUDIO_FORMAT probe = { WAVE_FORMAT_OPUS, 1, 48000, 3000, 1, 16, 0, nullptr };
	const BOOL opus = freerdp_dsp_supports_format(&probe, FALSE);

	size_t n = shadow_audin_offer(pcm, ARRAYSIZE(pcm), &offer);
	freeCount = 2 * ARRAYSIZE(pcm);
	TEST(offer);
	if (opus)
	{
		/* Opus first, so a client with Opus sends 24 kbit/s a channel, not 768 */
		TEST(n == 4);
		TEST(is_format(&offer[0], WAVE_FORMAT_OPUS, 1, 48000, 3000));
		TEST(is_format(&offer[1], WAVE_FORMAT_OPUS, 2, 48000, 6000));
		TEST(is_format(&offer[2], WAVE_FORMAT_PCM, 1, 48000, 96000));
		TEST(is_format(&offer[3], WAVE_FORMAT_PCM, 2, 48000, 192000));

		/* a client with Opus answers with all four: Opus mono, index 0 of its answer */
		UINT32 initial = UINT32_MAX;
		AUDIO_FORMAT chosen = WINPR_C_ARRAY_INIT;
		TEST(negotiate(offer, n, offer, (UINT32)n, &initial, &chosen));
		TEST(initial == 0);
		TEST(is_format(&chosen, WAVE_FORMAT_OPUS, 1, 48000, 3000));

		/* a client without Opus (mstsc) answers with the two PCM formats: the server's third,
		 * but index 0 of what the client sent; index 2 made the client refuse the Open PDU */
		AUDIO_FORMAT pcmOnly[] = { pcm[0], pcm[1] };
		TEST(negotiate(offer, n, pcmOnly, ARRAYSIZE(pcmOnly), &initial, &chosen));
		TEST(initial == 0);
		TEST(is_format(&chosen, WAVE_FORMAT_PCM, 1, 48000, 96000));

		/* a client with stereo PCM only: index 0 of its one format */
		AUDIO_FORMAT stereoOnly[] = { pcm[1] };
		TEST(negotiate(offer, n, stereoOnly, ARRAYSIZE(stereoOnly), &initial, &chosen));
		TEST(initial == 0);
		TEST(is_format(&chosen, WAVE_FORMAT_PCM, 2, 48000, 192000));
	}
	else
	{
		/* without an Opus decoder the subsystem's formats as they are */
		TEST(n == 2);
		TEST(is_format(&offer[0], WAVE_FORMAT_PCM, 1, 48000, 96000));
		TEST(is_format(&offer[1], WAVE_FORMAT_PCM, 2, 48000, 192000));
	}
	audio_formats_free(offer, freeCount);
	offer = nullptr;

	/* no Opus companion for a rate Opus does not have, or for 8-bit samples */
	const AUDIO_FORMAT other[] = {
		{ WAVE_FORMAT_PCM, 2, 44100, 176400, 4, 16, 0, nullptr },
		{ WAVE_FORMAT_PCM, 1, 16000, 16000, 1, 8, 0, nullptr },
	};
	n = shadow_audin_offer(other, ARRAYSIZE(other), &offer);
	freeCount = 2 * ARRAYSIZE(other);
	TEST(n == 2);
	TEST(offer[0].wFormatTag == WAVE_FORMAT_PCM);
	TEST(offer[0].nSamplesPerSec == 44100);
	TEST(offer[1].wBitsPerSample == 8);
	audio_formats_free(offer, freeCount);
	offer = nullptr;

	/* nothing in, nothing out */
	TEST(shadow_audin_offer(nullptr, 0, &offer) == 0);
	TEST(!offer);

	if (opus)
	{
		/* what a client sends in the offered Opus (from its PCM capture) decodes back to the
		 * subsystem's PCM size */
		FREERDP_DSP_CONTEXT* enc = freerdp_dsp_context_new(TRUE);
		FREERDP_DSP_CONTEXT* dec = freerdp_dsp_context_new(FALSE);
		wStream* packet = Stream_New(nullptr, 4000);
		wStream* out = Stream_New(nullptr, 4000);
		INT16 samples[960] = WINPR_C_ARRAY_INIT; /* 20 ms at 48 kHz */
		for (size_t x = 0; x < ARRAYSIZE(samples); x++)
			samples[x] = (INT16)((x % 48) * 500 - 12000);
		const BOOL ok =
		    enc && dec && packet && out && freerdp_dsp_context_reset(enc, &probe, 960) &&
		    freerdp_dsp_context_reset(dec, &probe, 0) &&
		    freerdp_dsp_encode(enc, &pcm[0], (const BYTE*)samples, sizeof(samples), packet) &&
		    (Stream_GetPosition(packet) > 0) &&
		    (Stream_GetPosition(packet) < 200) && /* 24 kbit/s: ~60 bytes per 20 ms */
		    freerdp_dsp_decode(dec, &probe, Stream_Buffer(packet), Stream_GetPosition(packet),
		                       out) &&
		    (Stream_GetPosition(out) == sizeof(samples));
		if (!ok)
			(void)printf("Opus round trip: packet %" PRIuz " bytes, decoded %" PRIuz " bytes\n",
			             packet ? Stream_GetPosition(packet) : 0,
			             out ? Stream_GetPosition(out) : 0);
		freerdp_dsp_context_free(enc);
		freerdp_dsp_context_free(dec);
		Stream_Free(packet, TRUE);
		Stream_Free(out, TRUE);
		TEST(ok);
	}

	rc = 0;
fail:
	audio_formats_free(offer, freeCount);
	return rc;
}
