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

/* JavaScript side of sdl_web_devices.cpp, linked with --js-library. A page with switches for the
 * devices sets Module.onFreerdpDevices(live, recording) before it connects, and calls
 * Module._freerdp_web_devices_switch(kind, place, name, on). Both masks have a bit per kind, 0 the
 * sound, 1 the microphone, 2 the cameras; recording has bit 8 + n for camera n of
 * Module.freerdpCameras, not bit 2. live: the server takes it, a switch works at once. recording:
 * the remote computer uses it, the browser has it open. */
function freerdp_web_devices_wanted_js()
{
	return typeof Module.onFreerdpDevices === "function" ? 1 : 0;
}

function freerdp_web_devices_js(live, recording)
{
	if (typeof Module.onFreerdpDevices === "function")
		Module.onFreerdpDevices(live, recording);
}

addToLibrary({
	freerdp_web_devices_wanted_js,
	freerdp_web_devices_wanted_js__sig: "i",
	freerdp_web_devices_wanted_js__proxy: "sync",
	freerdp_web_devices_js,
	freerdp_web_devices_js__sig: "vii",
	freerdp_web_devices_js__proxy: "async",
});
