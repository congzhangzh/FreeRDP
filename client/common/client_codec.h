/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The codec changed in the running session: what the common client code calls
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

#ifndef FREERDP_CLIENT_COMMON_CODEC_H
#define FREERDP_CLIENT_COMMON_CODEC_H

#include <freerdp/client/codec.h>
#include <freerdp/client/astats.h>
#include <freerdp/client/rdpgfx.h>

FREERDP_LOCAL void client_codec_free(rdpClientCodec* codec);

WINPR_ATTR_MALLOC(client_codec_free, 1)
WINPR_ATTR_NODISCARD
FREERDP_LOCAL rdpClientCodec* client_codec_new(void);

/* the channels the choice goes over, nullptr when one is gone */
FREERDP_LOCAL void client_codec_set_gfx(rdpContext* context, RdpgfxClientContext* gfx);
FREERDP_LOCAL void client_codec_set_astats(rdpContext* context, AstatsClientContext* astats);

#endif /* FREERDP_CLIENT_COMMON_CODEC_H */
