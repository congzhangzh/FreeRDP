/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 *
 * Copyright 2015 Jiang Zihao <zihao.jiang@yahoo.com>
 * Copyright 2023 Pascal Nowack <Pascal.Nowack@gmx.de>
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

#include <freerdp/log.h>
#include "shadow.h"

#include "shadow_audin.h"
#include <freerdp/server/server-common.h>

#if defined(CHANNEL_AUDIN_SERVER)
#include <freerdp/server/audin.h>
#include <freerdp/codec/audio.h>
#include <freerdp/codec/dsp.h>
#endif

#define TAG SERVER_TAG("shadow.audin")

#if defined(CHANNEL_AUDIN_SERVER)

/* The microphone travels as Opus where both ends can: uncompressed 48 kHz 16-bit is 768 kbit/s
 * for one channel, more than many uplinks carry, and what does not fit queues ahead of
 * everything else the client sends (graphics acks, sound confirms, drive answers). The subsystem
 * still gets the PCM it asked for: the server decodes. */
#define SHADOW_AUDIN_OPUS_BYTES_PER_SECOND_PER_CHANNEL 3000 /* 24 kbit/s */

typedef struct
{
	rdpShadowClient* client;
	FREERDP_DSP_CONTEXT* decoder; /* the audin channel's thread only, like everything below */
	AUDIO_FORMAT decoding;        /* what the decoder was set up for */
	wStream* pcm;
	UINT64 dropped; /* Opus packets that did not decode */
} ShadowAudin;

static BOOL shadow_audin_opus_rate(UINT32 rate)
{
	return (rate == 8000) || (rate == 12000) || (rate == 16000) || (rate == 24000) ||
	       (rate == 48000);
}

size_t shadow_audin_offer(const AUDIO_FORMAT* pcm, size_t count, AUDIO_FORMAT** offer)
{
	WINPR_ASSERT(offer);
	*offer = nullptr;
	if (!pcm || (count == 0) || (count > SIZE_MAX / 2))
		return 0;

	AUDIO_FORMAT* formats = audio_formats_new(2 * count);
	if (!formats)
		return 0;

	size_t n = 0;
	/* Opus first: the server takes the first of its formats the client also has */
	for (size_t x = 0; x < count; x++)
	{
		const AUDIO_FORMAT* f = &pcm[x];
		if ((f->wFormatTag != WAVE_FORMAT_PCM) || (f->wBitsPerSample != 16) || (f->nChannels < 1) ||
		    (f->nChannels > 2) || !shadow_audin_opus_rate(f->nSamplesPerSec))
			continue;
		const AUDIO_FORMAT opus = { WAVE_FORMAT_OPUS,
			                        f->nChannels,
			                        f->nSamplesPerSec,
			                        SHADOW_AUDIN_OPUS_BYTES_PER_SECOND_PER_CHANNEL * f->nChannels,
			                        1,
			                        16,
			                        0,
			                        nullptr };
		if (freerdp_dsp_supports_format(&opus, FALSE))
			formats[n++] = opus;
	}
	for (size_t x = 0; x < count; x++)
	{
		if (!audio_format_copy(&pcm[x], &formats[n]))
		{
			audio_formats_free(formats, 2 * count);
			return 0;
		}
		n++;
	}
	*offer = formats;
	return n;
}

/* The samples as the subsystem takes them: PCM as it came, Opus decoded to 16-bit PCM of the same
 * rate and channels. FALSE: nothing to hand on (a packet that did not decode is dropped and
 * counted, the next one decodes on its own). */
WINPR_ATTR_NODISCARD
static BOOL shadow_audin_pcm(ShadowAudin* sa, const AUDIO_FORMAT* format, wStream* data,
                             AUDIO_FORMAT* pcmFormat, wStream** pcm)
{
	WINPR_ASSERT(sa);
	WINPR_ASSERT(format);
	WINPR_ASSERT(data);
	WINPR_ASSERT(pcmFormat);
	WINPR_ASSERT(pcm);

	if (format->wFormatTag != WAVE_FORMAT_OPUS)
	{
		*pcmFormat = *format;
		*pcm = data;
		return TRUE;
	}

	if (!sa->decoder)
	{
		sa->decoder = freerdp_dsp_context_new(FALSE);
		sa->pcm = Stream_New(nullptr, 4096);
		if (!sa->decoder || !sa->pcm)
			return FALSE;
	}
	if ((sa->decoding.wFormatTag != format->wFormatTag) ||
	    (sa->decoding.nSamplesPerSec != format->nSamplesPerSec) ||
	    (sa->decoding.nChannels != format->nChannels))
	{
		if (!freerdp_dsp_context_reset(sa->decoder, format, 0))
		{
			WLog_WARN(TAG,
			          "microphone: cannot decode Opus at %" PRIu32 " Hz, %" PRIu16 " channel(s)",
			          format->nSamplesPerSec, format->nChannels);
			return FALSE;
		}
		sa->decoding = *format;
		sa->decoding.data = nullptr;
		sa->decoding.cbSize = 0;
	}

	Stream_ResetPosition(sa->pcm);
	if (!freerdp_dsp_decode(sa->decoder, format, Stream_ConstPointer(data),
	                        Stream_GetRemainingLength(data), sa->pcm))
	{
		if ((sa->dropped++ % 500) == 0)
			WLog_WARN(TAG,
			          "microphone: an Opus packet of %" PRIuz " bytes did not decode (%" PRIu64
			          " so far), it is dropped",
			          Stream_GetRemainingLength(data), sa->dropped);
		return FALSE;
	}
	Stream_SealLength(sa->pcm);
	Stream_ResetPosition(sa->pcm);

	*pcmFormat = (AUDIO_FORMAT){ WAVE_FORMAT_PCM,
		                         format->nChannels,
		                         format->nSamplesPerSec,
		                         format->nSamplesPerSec * 2u * format->nChannels,
		                         WINPR_ASSERTING_INT_CAST(UINT16, 2u * format->nChannels),
		                         16,
		                         0,
		                         nullptr };
	*pcm = sa->pcm;
	return TRUE;
}

WINPR_ATTR_NODISCARD
static UINT AudinServerData(audin_server_context* audin, const SNDIN_DATA* data)
{
	WINPR_ASSERT(audin);
	WINPR_ASSERT(data);

	ShadowAudin* sa = audin->userdata;
	WINPR_ASSERT(sa);
	rdpShadowClient* client = sa->client;
	WINPR_ASSERT(client);
	WINPR_ASSERT(client->server);
	rdpShadowSubsystem* subsystem = client->server->subsystem;
	WINPR_ASSERT(subsystem);

	if (!client->mayInteract)
		return CHANNEL_RC_OK;

	const AUDIO_FORMAT* format = audin_server_get_negotiated_format(client->audin);
	if (!format || !data->Data)
		return CHANNEL_RC_OK;

	AUDIO_FORMAT pcmFormat = WINPR_C_ARRAY_INIT;
	wStream* pcm = nullptr;
	if (!shadow_audin_pcm(sa, format, data->Data, &pcmFormat, &pcm))
		return CHANNEL_RC_OK;

	if (!IFCALLRESULT(TRUE, subsystem->AudinServerReceiveSamples, subsystem, client, &pcmFormat,
	                  pcm))
		return ERROR_INTERNAL_ERROR;

	return CHANNEL_RC_OK;
}

static void shadow_audin_free(ShadowAudin* sa)
{
	if (!sa)
		return;
	freerdp_dsp_context_free(sa->decoder);
	Stream_Free(sa->pcm, TRUE);
	free(sa);
}

#endif

BOOL shadow_client_audin_init(rdpShadowClient* client)
{
	WINPR_ASSERT(client);

#if defined(CHANNEL_AUDIN_SERVER)
	ShadowAudin* sa = calloc(1, sizeof(ShadowAudin));
	if (!sa)
		return FALSE;
	sa->client = client;

	audin_server_context* audin = client->audin = audin_server_context_new(client->vcm);

	if (!audin)
	{
		free(sa);
		return FALSE;
	}

	audin->userdata = sa;

	audin->Data = AudinServerData;

	if (client->subsystem->audinFormats)
	{
		AUDIO_FORMAT* offer = nullptr;
		const size_t n = shadow_audin_offer(client->subsystem->audinFormats,
		                                    client->subsystem->nAudinFormats, &offer);
		const BOOL ok = (n > 0) && (n <= SSIZE_MAX) &&
		                audin_server_set_formats(client->audin, (SSIZE_T)n, offer);
		audio_formats_free(offer, 2 * client->subsystem->nAudinFormats);
		if (!ok)
			goto fail;
	}
	else
	{
		if (!audin_server_set_formats(client->audin, -1, nullptr))
			goto fail;
	}

	return TRUE;
fail:
	audin_server_context_free(audin);
	client->audin = nullptr;
	shadow_audin_free(sa);
#endif
	return FALSE;
}

void shadow_client_audin_uninit(rdpShadowClient* client)
{
	WINPR_ASSERT(client);

#if defined(CHANNEL_AUDIN_SERVER)
	ShadowAudin* sa = client->audin ? client->audin->userdata : nullptr;
	/* frees the channel and joins its thread: nothing uses sa after it */
	audin_server_context_free(client->audin);
	client->audin = nullptr;
	shadow_audin_free(sa);
#endif
}
