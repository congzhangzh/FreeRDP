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

#ifndef FREERDP_SERVER_SHADOW_WAYLAND_CLIPBOARD_H
#define FREERDP_SERVER_SHADOW_WAYLAND_CLIPBOARD_H

#include <winpr/collections.h>

#include <freerdp/server/shadow.h>

struct wl_display;
struct wl_registry;

/* the subsystem thread's messages of the clipboard (wayland_clipboard_message), apart from the
 * subsystems' own: Mutter 0x100xx, KWin 0x101xx, wlroots 0x102xx */
#define WAYLAND_CLIPBOARD_MSG_OFFER 0x10301
#define WAYLAND_CLIPBOARD_MSG_READ 0x10302

typedef struct wayland_clipboard waylandClipboard;

/* The session's clipboard through ext_data_control_v1 (KWin 6.8 offers it to every program that
 * is not sandboxed, wlroots to every program), behind the shadow server's clipboard core, for a
 * subsystem that is a client of its compositor (KWin, wlroots). The subsystem calls these on its
 * own thread, except wayland_clipboard_free and the three hooks. */

/** The clipboard of a subsystem's Wayland connection; compositor names the compositor in the
 *  log ("KWin"). nullptr: no memory, or built without ext-data-control-v1 (every call below takes
 *  nullptr: no clipboard). */
WINPR_ATTR_NODISCARD
waylandClipboard* wayland_clipboard_new(rdpShadowSubsystem* subsystem, struct wl_display* display,
                                        const char* compositor);

/** a registry global: binds ext_data_control_manager_v1 and the first wl_seat; TRUE when taken */
WINPR_ATTR_NODISCARD
BOOL wayland_clipboard_global(waylandClipboard* clip, struct wl_registry* registry, uint32_t name,
                              const char* interface, uint32_t version);

/** after the globals: the data device; FALSE: no clipboard. On TRUE the subsystem sets its
 *  ClipboardOffer, ClipboardRead and ClipboardProvide to its wrappers of the three below, and
 *  ClipboardFiles (the pipes are written on a thread of their own: they can wait for a client's
 *  files). */
WINPR_ATTR_NODISCARD
BOOL wayland_clipboard_start(waylandClipboard* clip);

/** the thread that reads and writes the transfers' pipes */
WINPR_ATTR_NODISCARD
BOOL wayland_clipboard_thread_start(waylandClipboard* clip);
void wayland_clipboard_thread_stop(waylandClipboard* clip);

/** a message of the subsystem thread: TRUE when it was the clipboard's (and is handled) */
WINPR_ATTR_NODISCARD
BOOL wayland_clipboard_message(waylandClipboard* clip, const wMessage* message);

/** everything of the clipboard, the Wayland objects too (under the subsystem's input lock) */
void wayland_clipboard_free(waylandClipboard* clip);

/** the clipboard core's hooks (any thread: the work goes to the subsystem's and the clipboard's
 *  threads) */
WINPR_ATTR_NODISCARD
BOOL wayland_clipboard_offer(waylandClipboard* clip, const char* const* mimeTypes, size_t count);
WINPR_ATTR_NODISCARD
BOOL wayland_clipboard_read(waylandClipboard* clip, const char* mimeType);
WINPR_ATTR_NODISCARD
BOOL wayland_clipboard_provide(waylandClipboard* clip, UINT32 request, const BYTE* data,
                               size_t size);

#endif /* FREERDP_SERVER_SHADOW_WAYLAND_CLIPBOARD_H */
