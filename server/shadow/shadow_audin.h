/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 *
 * Copyright 2015 Jiang Zihao <zihao.jiang@yahoo.com>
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

#ifndef FREERDP_SERVER_SHADOW_AUDIN_H
#define FREERDP_SERVER_SHADOW_AUDIN_H

#include <freerdp/server/shadow.h>
#include <freerdp/codec/audio.h>

#include <winpr/crt.h>
#include <winpr/synch.h>

#ifdef __cplusplus
extern "C"
{
#endif

	WINPR_ATTR_NODISCARD BOOL shadow_client_audin_init(rdpShadowClient* client);

	/* The microphone formats offered to a client: Opus for each 16-bit PCM format at an Opus rate
	 * (when this build decodes Opus), then the subsystem's own. The caller frees *offer with
	 * audio_formats_free(*offer, 2 * count). Returns how many are set, 0 on failure. */
	WINPR_ATTR_NODISCARD size_t shadow_audin_offer(const AUDIO_FORMAT* pcm, size_t count,
	                                               AUDIO_FORMAT** offer);
	void shadow_client_audin_uninit(rdpShadowClient* client);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_AUDIN_H */
