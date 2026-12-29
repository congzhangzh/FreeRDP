/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The subsystem a server picks by itself never shares another desktop's screen
 *
 * Copyright 2026 Cong Zhang <congzhangzh@users.noreply.github.com>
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

#include <stdio.h>
#include <string.h>

#include <winpr/crt.h>
#include <winpr/environment.h>

#include <freerdp/server/shadow.h>

#include "../shadow_subsystem.h"

static const char* picked = "";
static UINT32 waylandMonitors = 0;
static int x11Probes = 0;

static UINT32 wayland_monitors(WINPR_ATTR_UNUSED MONITOR_DEF* monitors,
                               WINPR_ATTR_UNUSED UINT32 max)
{
	return waylandMonitors;
}

static UINT32 x11_monitors(WINPR_ATTR_UNUSED MONITOR_DEF* monitors, WINPR_ATTR_UNUSED UINT32 max)
{
	x11Probes++;
	return 1;
}

static rdpShadowSubsystem* wayland_new(void)
{
	picked = "wlroots";
	return nullptr;
}

static rdpShadowSubsystem* x11_new(void)
{
	picked = "X11";
	return nullptr;
}

static int wayland_entry(RDP_SHADOW_ENTRY_POINTS* ep)
{
	ep->New = wayland_new;
	ep->EnumMonitors = wayland_monitors;
	return 1;
}

static int x11_entry(RDP_SHADOW_ENTRY_POINTS* ep)
{
	ep->New = x11_new;
	ep->EnumMonitors = x11_monitors;
	return 1;
}

static BOOL expect(const char* what, const char* name, int probes)
{
	picked = "";
	x11Probes = 0;
	shadow_subsystem_set_entry(nullptr); /* choose again */
	shadow_subsystem_free(shadow_subsystem_new());
	if ((strcmp(picked, name) == 0) && (x11Probes == probes))
		return TRUE;
	(void)fprintf(stderr, "%s: picked '%s' after %d look(s) at X11, expected '%s' after %d\n", what,
	              picked, x11Probes, name, probes);
	return FALSE;
}

int TestShadowOtherScreen(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	/* none of the desktop this test runs in */
	(void)SetEnvironmentVariableA("WAYLAND_DISPLAY", nullptr);
	(void)SetEnvironmentVariableA("FREERDP_SHADOW_MUTTER_VIRTUAL", nullptr);
	if (!shadow_subsystem_add_entry("wlroots", wayland_entry) ||
	    !shadow_subsystem_add_entry("X11", x11_entry))
		return -1;

	/* nothing named: X11 is the last choice, as ever */
	BOOL ok = expect("nothing named", "X11", 1);

	/* a Wayland desktop is named and not there: X11 is not even looked at */
	if (!shadow_subsystem_set_env("WAYLAND_DISPLAY", "wayland-gone"))
		return -1;
	ok = expect("a desktop that is not there", "wlroots", 0) && ok;
	waylandMonitors = 1;
	ok = expect("a desktop that is there", "wlroots", 0) && ok;
	waylandMonitors = 0;

	/* a monitor for GNOME, which does not answer */
	if (!shadow_subsystem_set_env("WAYLAND_DISPLAY", "") ||
	    !shadow_subsystem_set_env("FREERDP_SHADOW_MUTTER_VIRTUAL", "1920x1080"))
		return -1;
	ok = expect("a GNOME that does not answer", "wlroots", 0) && ok;

	/* the user's own word */
	if (!shadow_subsystem_set_order("wlroots,X11"))
		return -1;
	ok = expect("/subsystem:wlroots,X11", "X11", 1) && ok;
	return ok ? 0 : -1;
}
