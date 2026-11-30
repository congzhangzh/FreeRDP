/**
 * FreeRDP: A Remote Desktop Protocol Implementation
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

#ifndef FREERDP_SERVER_SHADOW_KWIN_CLIPBOARD_H
#define FREERDP_SERVER_SHADOW_KWIN_CLIPBOARD_H

#include <winpr/collections.h>

#include "kwin_shadow.h"

/* the subsystem thread's messages of the clipboard (kwin_clipboard_message) */
#define KWIN_MSG_CLIP_OFFER 0x10201
#define KWIN_MSG_CLIP_READ 0x10202

typedef struct kwin_clipboard kwinClipboard;

/* the session's clipboard through ext_data_control_v1 (KWin 6.8 offers it to every program that
 * is not sandboxed), behind the shadow server's clipboard core: kwin_shadow.c calls these on the
 * subsystem thread, except kwin_clipboard_free */

/** a registry global: binds ext_data_control_manager_v1 and the first wl_seat; TRUE when taken */
WINPR_ATTR_NODISCARD
BOOL kwin_clipboard_global(kwinShadowSubsystem* kwin, struct wl_registry* registry, uint32_t name,
                           const char* interface, uint32_t version);

/** after the globals: the data device, the hooks of the clipboard core; FALSE: no clipboard */
WINPR_ATTR_NODISCARD
BOOL kwin_clipboard_start(kwinShadowSubsystem* kwin);

/** the thread that reads and writes the transfers' pipes */
WINPR_ATTR_NODISCARD
BOOL kwin_clipboard_thread_start(kwinShadowSubsystem* kwin);
void kwin_clipboard_thread_stop(kwinShadowSubsystem* kwin);

/** a message of the subsystem thread: TRUE when it was the clipboard's (and is handled) */
WINPR_ATTR_NODISCARD
BOOL kwin_clipboard_message(kwinShadowSubsystem* kwin, const wMessage* message);

/** everything of the clipboard, the Wayland objects too (under the subsystem's input lock) */
void kwin_clipboard_free(kwinShadowSubsystem* kwin);

#endif /* FREERDP_SERVER_SHADOW_KWIN_CLIPBOARD_H */
