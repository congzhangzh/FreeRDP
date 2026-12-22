/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 *
 * Copyright 2026 Cong Zhang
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

#ifndef FREERDP_SERVER_SHADOW_WIN_STOP_H
#define FREERDP_SERVER_SHADOW_WIN_STOP_H

#include <windows.h>

#include <winpr/platform.h>

/* The end of the shadow server that freerdp-shadow-service started: the service signals an event
 * and the server stops as on SIGTERM elsewhere, so its clients are told at once. The server gets
 * the event's name in this variable of its environment. */
#define WIN_SHADOW_STOP_ENV L"FREERDP_SHADOW_STOP_EVENT"

/** The service's side: a new event for one shadow server, its name in this process's environment
 * for the server it starts next. Only SYSTEM and the administrators can open it, and its name is a
 * new one each time: an event of that name that is there already is somebody else's and is not
 * taken.
 *  @return nullptr when there is none (then the server can only be ended by force) */
WINPR_ATTR_NODISCARD
HANDLE win_shadow_stop_event_new(void);

/** The server's side: the event this process was started with, nullptr for none. */
WINPR_ATTR_NODISCARD
HANDLE win_shadow_stop_event_open(void);

#endif /* FREERDP_SERVER_SHADOW_WIN_STOP_H */
