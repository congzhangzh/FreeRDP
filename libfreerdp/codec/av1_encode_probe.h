/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * AV1 GPU encoders, asked about one form for /codec-list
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

#ifndef FREERDP_LIB_CODEC_AV1_ENCODE_PROBE_H
#define FREERDP_LIB_CODEC_AV1_ENCODE_PROBE_H

#include <winpr/wtypes.h>
#include <freerdp/api.h>

/** Whether an AV1 GPU encoder of list 2 ("D3D12VA", "MediaFoundation-hardware", "VA-API") takes
 *  a form, by a session's conditions (4:2:0 8-bit, the quality floor, a device that opens)
 *  @return FALSE when this build does not have it */
FREERDP_LOCAL BOOL av1_encoder_probe_backend(const char* backend, UINT32 chroma, UINT32 bitDepth,
                                             BOOL* takes, char* text, size_t size);

#endif /* FREERDP_LIB_CODEC_AV1_ENCODE_PROBE_H */
