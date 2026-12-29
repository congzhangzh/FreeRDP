/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the browser's sound, microphone and cameras, switched by the web page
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

#pragma once

#include <freerdp/freerdp.h>

/* What sdl_devices.hpp is for the client's own panel, for a page that draws the switches itself.
 * It takes part when the page set Module.onFreerdpDevices before the connection; else the channels
 * are the ones the command line asked for, as they always were.
 *
 * The channels of what the user did not choose are then loaded too, switched off, and the login
 * still says what is on. The page switches with Module._freerdp_web_devices_switch() and is told
 * with Module.onFreerdpDevices(live, recording) (sdl_web_devices_emscripten.js). */

/** The instance's LoadChannels */
[[nodiscard]] bool sdl_web_devices_load(freerdp* instance);
/** A channel came or went, its thread */
void sdl_web_devices_connected(const char* name, void* iface);
void sdl_web_devices_disconnected(void* iface);
