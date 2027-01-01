/**
 * FreeRDP: A Remote Desktop Protocol Implementation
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

#ifndef FREERDP_SERVER_SHADOW_WIN_CLIPRDR_HUB_H
#define FREERDP_SERVER_SHADOW_WIN_CLIPRDR_HUB_H

#include <string.h>

#include <winpr/wtypes.h>

/* A client behind a session hub: the helper on this computer calls for it, always from 127.77.x.y
 * (session-hub, own_address()). The client itself sits at another computer, though it says
 * 127.0.0.1: that is its own helper's address. An app that reaches its own computer through the hub
 * looks the same. Then the clipboard is announced to itself again and again, as
 * clip_client_is_local() says: the same contents each time, nothing piles up, and it ends with the
 * session. source: where the connection really comes from, never what the client says. */
WINPR_ATTR_NODISCARD
static inline BOOL win_shadow_clip_from_hub(const char* source)
{
	return source && (strncmp(source, "127.77.", 7) == 0);
}

#endif /* FREERDP_SERVER_SHADOW_WIN_CLIPRDR_HUB_H */
