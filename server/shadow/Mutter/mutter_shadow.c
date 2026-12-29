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

/* The shadow server for a GNOME session, through Mutter's own D-Bus APIs on
 * the session bus (no portal, so no permission dialog: only the session's own
 * user reaches its bus):
 *
 *   1. org.gnome.Mutter.DisplayConfig.GetCurrentState   the monitors
 *   2. RemoteDesktop.CreateSession                      a remote desktop session
 *   3. ScreenCast.CreateSession, tied to it             a screen cast session
 *   4. ScreenCast.Session.RecordMonitor(connector)      a stream of one monitor,
 *      the cursor as metadata (the clients draw it)
 *   5. RemoteDesktop.Session.Start                      PipeWireStreamAdded(node)
 *   6. RemoteDesktop.Session.ConnectToEIS               input through libei
 *
 * The frames arrive as a PipeWire stream in shared memory, with the damaged
 * regions and the cursor as buffer metadata. One thread waits on the session
 * bus, the PipeWire loop and libei; the clients' threads post input to libei
 * under a lock.
 */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <linux/input-event-codes.h>

#include <spa/param/video/format-utils.h>
#if defined(__has_include)
#if __has_include(<spa/param/tag-utils.h>)
#include <spa/param/tag-utils.h> /* PipeWire 0.3.79 and newer */
#define MUTTER_STREAM_TAGS 1
#endif
#endif
#include <spa/param/buffers.h>
#include <spa/buffer/meta.h>

#include <winpr/assert.h>
#include <winpr/crt.h>
#include <winpr/collections.h>
#include <winpr/input.h>
#include <winpr/interlocked.h>
#include <winpr/path.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>

#include <freerdp/server/server-common.h>
#include <freerdp/codec/color.h>
#include <freerdp/codec/region.h>
#include <freerdp/constants.h>
#include <freerdp/log.h>

#include "mutter_shadow.h"
#include "../shadow_client.h"
#include "../shadow_layout.h"

#define TAG SERVER_TAG("shadow.mutter")

#define DC_NAME "org.gnome.Mutter.DisplayConfig"
#define DC_PATH "/org/gnome/Mutter/DisplayConfig"
#define RD_NAME "org.gnome.Mutter.RemoteDesktop"
#define RD_PATH "/org/gnome/Mutter/RemoteDesktop"
#define RD_SESSION_IFACE "org.gnome.Mutter.RemoteDesktop.Session"
#define SC_NAME "org.gnome.Mutter.ScreenCast"
#define SC_PATH "/org/gnome/Mutter/ScreenCast"
#define SC_SESSION_IFACE "org.gnome.Mutter.ScreenCast.Session"
#define SC_STREAM_IFACE "org.gnome.Mutter.ScreenCast.Stream"

/* ScreenCast cursor mode: the cursor comes as buffer metadata, not painted in */
#define MUTTER_CURSOR_MODE_EMBEDDED 1u
#define MUTTER_CURSOR_MODE_METADATA 2u
#define MUTTER_VIRTUAL_ENV "FREERDP_SHADOW_MUTTER_VIRTUAL"
/* "0" turns off the check for changes Mutter left out of its damage */
#define MUTTER_DAMAGE_CHECK_ENV "FREERDP_SHADOW_MUTTER_DAMAGE_CHECK"
#define MUTTER_KEEP_MONITORS_ENV "FREERDP_SHADOW_MUTTER_KEEP_MONITORS"
#define MUTTER_CHECK_TILE 64
#define SCREEN_SAVER_NAME "org.gnome.ScreenSaver"
#define SCREEN_SAVER_PATH "/org/gnome/ScreenSaver"
/* a lock screen that comes later than this after Lock is another one */
#define SCREEN_SAVER_LOCK_MS 10000u

/* FREERDP_SHADOW_MUTTER_VIRTUAL=<w>x<h>: TRUE and the size when set and valid */
WINPR_ATTR_NODISCARD
static BOOL mutter_virtual_size(UINT32* width, UINT32* height)
{
	WINPR_ASSERT(width);
	WINPR_ASSERT(height);

	*width = 0;
	*height = 0;

	const char* env = shadow_subsystem_env(MUTTER_VIRTUAL_ENV);
	if (!env)
		return FALSE;

	errno = 0;

	char* next = nullptr;
	unsigned long w = strtoul(env, &next, 0);
	if ((errno != 0) || (w < 64) || (w > 8192))
		return FALSE;
	if (!next || (*next != 'x'))
		return FALSE;

	unsigned long h = strtoul(&next[1], nullptr, 0);
	if ((errno != 0) || (h < 64) || (h > 8192))
		return FALSE;

	*width = WINPR_ASSERTING_INT_CAST(UINT32, w);
	*height = WINPR_ASSERTING_INT_CAST(UINT32, h);
	return TRUE;
}

/* cursor metadata: position, hot spot and, when the shape changes, a bitmap;
 * Mutter's bitmaps are up to 384x384 */
#define MUTTER_CURSOR_META_SIZE(width, height) \
	(sizeof(struct spa_meta_cursor) + sizeof(struct spa_meta_bitmap) + 4ull * (width) * (height))
#define MUTTER_CURSOR_META_MAX 384u

/* the largest pointer sent to the clients */
#define MUTTER_SHADOW_CURSOR_MAX 96u

/* how long after a client's own pointer motion the server leaves the pointer
 * position to that client */
#define MUTTER_SHADOW_CURSOR_QUIET_MS 500u

/* damage rectangles taken from one buuffer */
#define MUTTER_MAX_DAMAGE 16u

/* how long Mutter may take to offer its API, announce the stream, and give
 * the stream a format */
#define MUTTER_NAME_TIMEOUT_MS 10000u
#define MUTTER_STREAM_TIMEOUT_MS 5000u
#define MUTTER_FORMAT_TIMEOUT_MS 5000u
/* after Mutter's node goes away, how long a Closed may take to follow it */
#define MUTTER_STREAM_GONE_GRACE_MS 250u

/* the messages of the clipboard, to the subsystem thread and its data thread */
#define MUTTER_MSG_CLIPBOARD_OFFER 0x10001
#define MUTTER_MSG_CLIPBOARD_READ 0x10002
#define MUTTER_MSG_CLIPBOARD_PROVIDE 0x10003
#define MUTTER_MSG_CLIPBOARD_WRITE_DONE 0x10004
#define MUTTER_MSG_VIRTUAL_SIZE 0x10005
/* input: nothing to do, it wakes the thread (mutter_input_check) */
#define MUTTER_MSG_INPUT_GONE 0x100FF
#define MUTTER_MSG_UNLOCK 0x10006
#define MUTTER_MSG_LAYOUT 0x10007
#define MUTTER_MSG_RELOCK 0x10008
/* a client came while the picture's memory was given back: it wakes the thread
 * (mutter_memory_check) */
#define MUTTER_MSG_RETURN 0x10009

/* GNOME's layout waits this long for the outputs' streams at most */
#define MUTTER_LAYOUT_WAIT_MS 5000
/* gaps and overlaps between the client's monitors that GNOME gets closed: it refuses monitors
 * that do not touch, and a client that splits an area can be a pixel off */
#define MUTTER_LAYOUT_SNAP 4

/* How long a client waits for the virtual monitor to take its size */
#define MUTTER_VIRTUAL_SIZE_WAIT_MS 1000
/* a transfer gives up when its application stays silent for this long */
#define MUTTER_CLIPBOARD_STALL_MS 5000
#define MUTTER_CLIPBOARD_CALL_USEC (2ull * 1000ull * 1000ull)
/* the mime types of a selection that the session offers */
#define MUTTER_CLIPBOARD_MAX_MIMES 64

/* xkbcommon's core modifiers: Lock is Caps Lock, Mod2 is Num Lock in every
 * stock keymap */
#define MUTTER_MOD_LOCK (1u << 1)
#define MUTTER_MOD_NUM (1u << 4)

/* DisplayConfig.GetCurrentState: a physical monitor's connector and the size of
 * its current mode */
#define MUTTER_SHADOW_MAX_SCALES 64

typedef struct
{
	char connector[MUTTER_SHADOW_CONNECTOR_SIZE];
	char modeId[MUTTER_SHADOW_CONNECTOR_SIZE];
	INT32 width;
	INT32 height;
	/* the scales GNOME takes for the current mode (in its layout mode) */
	double scales[MUTTER_SHADOW_MAX_SCALES];
	size_t nscales;
} MUTTER_MODE;

/* the client's monitors, to the subsystem thread */
typedef struct
{
	UINT32 count;
	rdpMonitor monitors[MUTTER_SHADOW_MAX_MONITORS];
	/* the connected client's own screens changed (not a client that came with fewer) */
	BOOL follow;
} MUTTER_LAYOUT;

/* DisplayConfig.GetCurrentState: a logical monitor, where it is in the layout */
typedef struct
{
	INT32 x;
	INT32 y;
	double scale;
	uint32_t transform;
	int primary;
	char connector[MUTTER_SHADOW_CONNECTOR_SIZE];
} MUTTER_LOGICAL;

/* ------------------------------------------------------------------------ */
/* D-Bus                                                                     */
/* ------------------------------------------------------------------------ */

WINPR_ATTR_NODISCARD
static BOOL mutter_wait_for_name(sd_bus* bus, const char* name, UINT64 timeoutMs)
{
	WINPR_ASSERT(bus);
	WINPR_ASSERT(name);

	const UINT64 start = GetTickCount64();
	BOOL logged = FALSE;

	for (;;)
	{
		sd_bus_error err = SD_BUS_ERROR_NULL;
		sd_bus_message* reply = nullptr;
		int hasOwner = 0;

		const int called =
		    sd_bus_call_method(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
		                       "org.freedesktop.DBus", "NameHasOwner", &err, &reply, "s", name);
		const BOOL owned =
		    (called >= 0) && (sd_bus_message_read(reply, "b", &hasOwner) >= 0) && hasOwner;
		sd_bus_message_unref(reply);
		sd_bus_error_free(&err);
		if (owned)
			return TRUE;

		if (GetTickCount64() - start > timeoutMs)
			return FALSE;
		if (!logged)
		{
			WLog_INFO(TAG, "waiting for %s on the session bus", name);
			logged = TRUE;
		}
		Sleep(200);
	}
}

/* Calls a method that returns one object path; *out gets a copy */
WINPR_ATTR_NODISCARD
static BOOL mutter_call_for_path(sd_bus* bus, sd_bus_message* call, const char* what, char** out)
{
	WINPR_ASSERT(bus);
	WINPR_ASSERT(call);
	WINPR_ASSERT(what);
	WINPR_ASSERT(out);

	sd_bus_error err = SD_BUS_ERROR_NULL;
	sd_bus_message* reply = nullptr;
	const char* path = nullptr;

	const int called = sd_bus_call(bus, call, 0, &err, &reply);
	if (called < 0)
	{
		char buffer[128] = WINPR_C_ARRAY_INIT;
		WLog_ERR(TAG, "%s failed: %s", what,
		         err.message ? err.message : winpr_strerror(-called, buffer, sizeof(buffer)));
		sd_bus_error_free(&err);
		return FALSE;
	}

	if ((sd_bus_message_read(reply, "o", &path) >= 0) && path)
		*out = _strdup(path);
	sd_bus_message_unref(reply);
	return *out != nullptr;
}

/* Reads a dictionary, a{sv}: the value of key (of type 'b', 'u' or 's') goes to value
 * when the key is there, the other entries are skipped */
WINPR_ATTR_NODISCARD
static BOOL mutter_read_dict(sd_bus_message* msg, const char* key, char type, void* value)
{
	WINPR_ASSERT(msg);
	WINPR_ASSERT(key);
	WINPR_ASSERT(value);

	const char contents[2] = { type, '\0' };

	if (sd_bus_message_enter_container(msg, 'a', "{sv}") < 0)
		return FALSE;

	for (;;)
	{
		const int entered = sd_bus_message_enter_container(msg, 'e', "sv");
		if (entered < 0)
			return FALSE;
		if (entered == 0)
			break;

		const char* name = nullptr;
		if (sd_bus_message_read(msg, "s", &name) < 0)
			return FALSE;
		if (name && (strcmp(name, key) == 0))
		{
			if (sd_bus_message_read(msg, "v", contents, value) < 0)
				return FALSE;
		}
		else if (sd_bus_message_skip(msg, "v") < 0)
			return FALSE;

		if (sd_bus_message_exit_container(msg) < 0)
			return FALSE;
	}

	return sd_bus_message_exit_container(msg) >= 0;
}

/* Reads one physical monitor, ((ssss)a(siiddada{sv})a{sv}): its connector and the
 * size of its current mode. *more is FALSE after the last one. */
WINPR_ATTR_NODISCARD
static BOOL mutter_read_monitor(sd_bus_message* reply, MUTTER_MODE* mode, BOOL* more)
{
	WINPR_ASSERT(reply);
	WINPR_ASSERT(mode);
	WINPR_ASSERT(more);

	const int entered = sd_bus_message_enter_container(reply, 'r', "(ssss)a(siiddada{sv})a{sv}");
	if (entered < 0)
		return FALSE;
	*more = (entered > 0);
	if (!*more)
		return TRUE;

	const char* connector = nullptr;
	if (sd_bus_message_read(reply, "(ssss)", &connector, nullptr, nullptr, nullptr) < 0)
		return FALSE;
	(void)_snprintf(mode->connector, sizeof(mode->connector), "%s", connector ? connector : "");

	if (sd_bus_message_enter_container(reply, 'a', "(siiddada{sv})") < 0)
		return FALSE;
	for (;;)
	{
		const int modeEntered = sd_bus_message_enter_container(reply, 'r', "siiddada{sv}");
		if (modeEntered < 0)
			return FALSE;
		if (modeEntered == 0)
			break;

		const char* modeId = nullptr;
		int32_t width = 0;
		int32_t height = 0;
		int current = 0;
		const void* scales = nullptr;
		size_t scalesSize = 0;
		if ((sd_bus_message_read(reply, "siidd", &modeId, &width, &height, nullptr, nullptr) < 0) ||
		    (sd_bus_message_read_array(reply, 'd', &scales, &scalesSize) < 0) ||
		    !mutter_read_dict(reply, "is-current", 'b', &current) ||
		    (sd_bus_message_exit_container(reply) < 0))
			return FALSE;

		if (current)
		{
			mode->width = width;
			mode->height = height;
			(void)_snprintf(mode->modeId, sizeof(mode->modeId), "%s", modeId ? modeId : "");
			mode->nscales = MIN(scalesSize / sizeof(double), (size_t)MUTTER_SHADOW_MAX_SCALES);
			if (scales && (mode->nscales > 0))
				memcpy(mode->scales, scales, mode->nscales * sizeof(double));
		}
	}

	return (sd_bus_message_exit_container(reply) >= 0) && /* the modes */
	       (sd_bus_message_skip(reply, "a{sv}") >= 0) &&
	       (sd_bus_message_exit_container(reply) >= 0);
}

/* Reads one logical monitor, (iiduba(ssss)a{sv}): where it is and its (first)
 * connector. *more is FALSE after the last one. */
WINPR_ATTR_NODISCARD
static BOOL mutter_read_logical(sd_bus_message* reply, MUTTER_LOGICAL* logical, BOOL* more)
{
	WINPR_ASSERT(reply);
	WINPR_ASSERT(logical);
	WINPR_ASSERT(more);

	const int entered = sd_bus_message_enter_container(reply, 'r', "iiduba(ssss)a{sv}");
	if (entered < 0)
		return FALSE;
	*more = (entered > 0);
	if (!*more)
		return TRUE;

	int32_t x = 0;
	int32_t y = 0;
	double scale = 1.0;
	uint32_t transform = 0;
	int primary = 0;
	if ((sd_bus_message_read(reply, "iidub", &x, &y, &scale, &transform, &primary) < 0) ||
	    (sd_bus_message_enter_container(reply, 'a', "(ssss)") < 0))
		return FALSE;

	const char* connector = nullptr;
	for (;;)
	{
		const char* name = nullptr;
		const int read = sd_bus_message_read(reply, "(ssss)", &name, nullptr, nullptr, nullptr);
		if (read < 0)
			return FALSE;
		if (read == 0)
			break;
		if (!connector)
			connector = name;
	}

	logical->x = x;
	logical->y = y;
	logical->scale = (scale > 0.0) ? scale : 1.0;
	logical->transform = transform;
	logical->primary = primary;
	(void)_snprintf(logical->connector, sizeof(logical->connector), "%s",
	                connector ? connector : "");

	return (sd_bus_message_exit_container(reply) >= 0) && /* the connectors */
	       (sd_bus_message_skip(reply, "a{sv}") >= 0) &&
	       (sd_bus_message_exit_container(reply) >= 0);
}

/* Reads GetCurrentState's reply: the physical monitors' modes, the logical
 * monitors, and the layout mode */
WINPR_ATTR_NODISCARD
static BOOL mutter_read_state(sd_bus_message* reply, MUTTER_MODE* modes, size_t* nmodes,
                              MUTTER_LOGICAL* logical, size_t* nlogical, uint32_t* layoutMode,
                              uint32_t* serial)
{
	WINPR_ASSERT(reply);
	WINPR_ASSERT(modes);
	WINPR_ASSERT(nmodes);
	WINPR_ASSERT(logical);
	WINPR_ASSERT(nlogical);
	WINPR_ASSERT(layoutMode);

	if ((sd_bus_message_read(reply, "u", serial) < 0) ||
	    (sd_bus_message_enter_container(reply, 'a', "((ssss)a(siiddada{sv})a{sv})") < 0))
		return FALSE;
	for (;;)
	{
		MUTTER_MODE mode = WINPR_C_ARRAY_INIT;
		BOOL more = FALSE;
		if (!mutter_read_monitor(reply, &mode, &more))
			return FALSE;
		if (!more)
			break;
		if (*nmodes < MUTTER_SHADOW_MAX_MONITORS)
			modes[(*nmodes)++] = mode;
	}
	if ((sd_bus_message_exit_container(reply) < 0) ||
	    (sd_bus_message_enter_container(reply, 'a', "(iiduba(ssss)a{sv})") < 0))
		return FALSE;

	for (;;)
	{
		MUTTER_LOGICAL entry = WINPR_C_ARRAY_INIT;
		BOOL more = FALSE;
		if (!mutter_read_logical(reply, &entry, &more))
			return FALSE;
		if (!more)
			break;
		if (*nlogical < MUTTER_SHADOW_MAX_MONITORS)
			logical[(*nlogical)++] = entry;
	}
	if (sd_bus_message_exit_container(reply) < 0)
		return FALSE;

	return mutter_read_dict(reply, "layout-mode", 'u', layoutMode);
}

/* The logical monitors, in Mutter's layout, primary first. connectors gets
 * each one's (first) connector. Returns the count. */
WINPR_ATTR_NODISCARD
static UINT32 mutter_list_monitors(sd_bus* bus, MONITOR_DEF* monitors,
                                   char (*connectors)[MUTTER_SHADOW_CONNECTOR_SIZE], UINT32 max)
{
	WINPR_ASSERT(bus);
	WINPR_ASSERT(monitors);

	sd_bus_error err = SD_BUS_ERROR_NULL;
	sd_bus_message* reply = nullptr;
	MUTTER_MODE modes[MUTTER_SHADOW_MAX_MONITORS] = WINPR_C_ARRAY_INIT;
	MUTTER_LOGICAL logical[MUTTER_SHADOW_MAX_MONITORS] = WINPR_C_ARRAY_INIT;
	size_t nmodes = 0;
	size_t nlogical = 0;
	uint32_t layoutMode = 1; /* logical: sizes are divided by the scale */
	UINT32 count = 0;

	const int called =
	    sd_bus_call_method(bus, DC_NAME, DC_PATH, DC_NAME, "GetCurrentState", &err, &reply, "");
	if (called < 0)
	{
		char buffer[128] = WINPR_C_ARRAY_INIT;
		WLog_WARN(TAG, "GetCurrentState failed: %s",
		          err.message ? err.message : winpr_strerror(-called, buffer, sizeof(buffer)));
		sd_bus_error_free(&err);
		return 0;
	}

	const BOOL parsed =
	    mutter_read_state(reply, modes, &nmodes, logical, &nlogical, &layoutMode, nullptr);
	sd_bus_message_unref(reply);
	if (!parsed)
		WLog_WARN(TAG, "GetCurrentState: unexpected reply");

	/* primary first, then Mutter's order */
	for (int pass = 0; pass < 2; pass++)
	{
		for (size_t x = 0; (x < nlogical) && (count < max); x++)
		{
			if ((pass == 0) != (logical[x].primary != 0))
				continue;

			INT32 width = 0;
			INT32 height = 0;
			for (size_t m = 0; m < nmodes; m++)
			{
				if (strcmp(modes[m].connector, logical[x].connector) == 0)
				{
					width = modes[m].width;
					height = modes[m].height;
				}
			}
			if ((width <= 0) || (height <= 0))
				continue;

			/* 90 and 270 degrees, flipped or not */
			if (logical[x].transform & 1)
			{
				const INT32 tmp = width;
				width = height;
				height = tmp;
			}
			if (layoutMode == 1)
			{
				width = (INT32)(width / logical[x].scale + 0.5);
				height = (INT32)(height / logical[x].scale + 0.5);
			}

			MONITOR_DEF* monitor = &monitors[count];
			monitor->left = logical[x].x;
			monitor->top = logical[x].y;
			monitor->right = logical[x].x + width - 1;
			monitor->bottom = logical[x].y + height - 1;
			monitor->flags = logical[x].primary ? 1 : 0;
			if (connectors)
				(void)_snprintf(connectors[count], MUTTER_SHADOW_CONNECTOR_SIZE, "%s",
				                logical[x].connector);
			count++;
		}
	}

	return count;
}

WINPR_ATTR_NODISCARD
static UINT32 mutter_shadow_enum_monitors(MONITOR_DEF* monitors, UINT32 maxMonitors)
{
	WINPR_ASSERT(monitors);

	UINT32 width = 0;
	UINT32 height = 0;
	if ((maxMonitors > 0) && mutter_virtual_size(&width, &height))
	{
		/* the monitor this server will add: a GNOME session may have none yet */
		monitors[0] = (MONITOR_DEF){ 0, 0, (INT32)width - 1, (INT32)height - 1, 1 };
		return 1;
	}

	sd_bus* bus = nullptr;
	const int opened = sd_bus_open_user(&bus);
	if (opened < 0)
	{
		char buffer[128] = WINPR_C_ARRAY_INIT;
		WLog_WARN(TAG, "cannot connect to the session bus: %s",
		          winpr_strerror(-opened, buffer, sizeof(buffer)));
		return 0;
	}

	const UINT32 count = mutter_list_monitors(bus, monitors, nullptr, maxMonitors);
	WLog_DBG(TAG, "%" PRIu32 " monitors", count);
	sd_bus_flush_close_unref(bus);
	return count;
}

WINPR_ATTR_NODISCARD
static int mutter_on_stream_added(sd_bus_message* msg, void* data,
                                  WINPR_ATTR_UNUSED sd_bus_error* err)
{
	mutterOutput* output = (mutterOutput*)data;
	WINPR_ASSERT(msg);
	WINPR_ASSERT(output);

	uint32_t node = 0;
	if (sd_bus_message_read(msg, "u", &node) >= 0)
	{
		output->nodeId = node;
		output->haveNode = TRUE;
		WLog_DBG(TAG, "output %" PRIu32 ": PipeWire node %" PRIu32, output->index, output->nodeId);
		if (output->awaitNode)
		{
			output->awaitNode = FALSE;
			output->reconnect = TRUE;
		}
	}
	return 0;
}

WINPR_ATTR_NODISCARD
static int mutter_on_closed(sd_bus_message* msg, void* data, WINPR_ATTR_UNUSED sd_bus_error* err)
{
	mutterShadowSubsystem* mutter = (mutterShadowSubsystem*)data;
	WINPR_ASSERT(mutter);

	const char* sender = sd_bus_message_get_sender(msg);
	if (sender && !mutter->closed)
	{
		(void)_snprintf(mutter->closedBy, sizeof(mutter->closedBy), "%s", sender);
		mutter->closedAt = GetTickCount64();
	}
	mutter->closed = TRUE;
	return 0;
}

static int mutter_on_lock_changed(sd_bus_message* message, void* userdata, sd_bus_error* error);
static void mutter_warm_screen_saver(mutterShadowSubsystem* mutter);

/* GNOME Shell left the session bus (it ended, or crashed): the sessions went with it */
WINPR_ATTR_NODISCARD
static int mutter_on_name_owner_changed(sd_bus_message* msg, void* data,
                                        WINPR_ATTR_UNUSED sd_bus_error* err)
{
	mutterShadowSubsystem* mutter = (mutterShadowSubsystem*)data;
	WINPR_ASSERT(msg);
	WINPR_ASSERT(mutter);

	const char* name = nullptr;
	const char* oldOwner = nullptr;
	const char* newOwner = nullptr;
	if ((sd_bus_message_read(msg, "sss", &name, &oldOwner, &newOwner) >= 0) && newOwner &&
	    (newOwner[0] == '\0'))
	{
		mutter->shellGone = TRUE;
		mutter->closed = TRUE;
	}
	return 0;
}

/* The stream's "mapping-id" parameter names the libei region of its monitor */
static void mutter_read_stream_parameters(mutterShadowSubsystem* mutter, mutterOutput* output)
{
	WINPR_ASSERT(mutter);
	WINPR_ASSERT(output);

	sd_bus_error err = SD_BUS_ERROR_NULL;
	sd_bus_message* reply = nullptr;
	const char* mappingId = nullptr;

	const int got = sd_bus_get_property(mutter->bus, SC_NAME, output->streamPath, SC_STREAM_IFACE,
	                                    "Parameters", &err, &reply, "a{sv}");
	if (got < 0)
	{
		char buffer[128] = WINPR_C_ARRAY_INIT;
		WLog_DBG(TAG, "no stream parameters: %s",
		         err.message ? err.message : winpr_strerror(-got, buffer, sizeof(buffer)));
		sd_bus_error_free(&err);
		return;
	}

	if (mutter_read_dict(reply, "mapping-id", 's', (void*)(&mappingId)) && mappingId)
	{
		/* the client threads look it up when they move the pointer */
		char* copy = _strdup(mappingId);
		EnterCriticalSection(&mutter->eiLock);
		free(output->mappingId);
		output->mappingId = copy;
		LeaveCriticalSection(&mutter->eiLock);
	}
	sd_bus_message_unref(reply);
}

/* A stream of the monitor, in the screen cast session, with the cursor drawn
 * into the picture.
 *
 * With the cursor as metadata instead (the clients would draw it, with no lag),
 * Mutter 50 records a cursor frame at each stage update and skips the picture
 * that follows it as "too early": on a stream that has just started, the
 * stage may keep updating and no picture comes at all, neither the first one
 * nor later changes (MUTTER_DEBUG=screen-cast: no full frame and about a
 * thousand skipped in 10 s). Drawn in, there are no cursor frames to skip. */
WINPR_ATTR_NODISCARD
static BOOL mutter_record_monitor(mutterShadowSubsystem* mutter, mutterOutput* output,
                                  const char* connector)
{
	WINPR_ASSERT(mutter);
	WINPR_ASSERT(output);
	WINPR_ASSERT(connector);

	sd_bus_message* call = nullptr;
	BOOL rc = FALSE;

	if (mutter->virtualMonitor)
	{
		/* a monitor of its own: Mutter records it directly, with no "too early"
		 * skips, so the clients draw the cursor (metadata, no lag) */
		if ((sd_bus_message_new_method_call(mutter->bus, &call, SC_NAME, mutter->scSessionPath,
		                                    SC_SESSION_IFACE, "RecordVirtual") < 0) ||
		    (sd_bus_message_append(call, "a{sv}", 1, "cursor-mode", "u",
		                           (uint32_t)MUTTER_CURSOR_MODE_METADATA) < 0))
			goto out;
		WLog_DBG(TAG,
		         "ScreenCast.Session.RecordVirtual(%" PRIu32 "x%" PRIu32 ") for output %" PRIu32,
		         output->wantWidth, output->wantHeight, output->index);
		if (!mutter_call_for_path(mutter->bus, call, "ScreenCast.Session.RecordVirtual",
		                          &output->streamPath))
			goto out;
	}
	else
	{
		if ((sd_bus_message_new_method_call(mutter->bus, &call, SC_NAME, mutter->scSessionPath,
		                                    SC_SESSION_IFACE, "RecordMonitor") < 0) ||
		    (sd_bus_message_append(call, "sa{sv}", connector, 1, "cursor-mode", "u",
		                           (uint32_t)MUTTER_CURSOR_MODE_EMBEDDED) < 0))
			goto out;
		WLog_DBG(TAG, "ScreenCast.Session.RecordMonitor('%s')", connector);
		if (!mutter_call_for_path(mutter->bus, call, "ScreenCast.Session.RecordMonitor",
		                          &output->streamPath))
			goto out;
	}

	if (sd_bus_match_signal(mutter->bus, &output->streamAddedSlot, SC_NAME, output->streamPath,
	                        SC_STREAM_IFACE, "PipeWireStreamAdded", mutter_on_stream_added,
	                        output) < 0)
	{
		WLog_ERR(TAG, "cannot watch the stream's signals");
		goto out;
	}
	rc = TRUE;
out:
	sd_bus_message_unref(call);
	return rc;
}
static void mutter_clipboard_enable(mutterShadowSubsystem* mutter);
static void mutter_note_foreign_monitors(mutterShadowSubsystem* mutter);

#define MUTTER_INPUT_CALL_TIMEOUT_US 2000000ull
/* RemoteDesktop.Session.ConnectToEIS, at the session's start and again after GNOME closed the
 * connection: each call gives a connection of its own, with new devices */
WINPR_ATTR_NODISCARD
static BOOL mutter_input_connect(mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

	sd_bus_error err = SD_BUS_ERROR_NULL;
	sd_bus_message* call = nullptr;
	sd_bus_message* reply = nullptr;
	struct ei* ei = nullptr;
	int fd = -1;

	mutter->inputConnectAt = GetTickCount64();
	int rc = sd_bus_message_new_method_call(mutter->bus, &call, RD_NAME, mutter->rdSessionPath,
	                                        RD_SESSION_IFACE, "ConnectToEIS");
	if (rc >= 0)
		rc = sd_bus_message_append(call, "a{sv}", 0);
	if (rc >= 0)
		rc = sd_bus_call(mutter->bus, call, MUTTER_INPUT_CALL_TIMEOUT_US, &err, &reply);
	if (rc >= 0)
		rc = sd_bus_message_read(reply, "h", &fd);
	if (rc < 0)
	{
		if (sd_bus_error_has_name(&err, SD_BUS_ERROR_UNKNOWN_METHOD))
			mutter->inputOff = TRUE;
		WLog_WARN(TAG, "ConnectToEIS failed: %s: the clients can only watch%s",
		          err.message ? err.message : "bad reply",
		          mutter->inputOff ? "" : " until it works");
		goto out;
	}

	/* the reply owns the fd */
	fd = fcntl(fd, F_DUPFD_CLOEXEC, 3);
	ei = (fd >= 0) ? ei_new_sender(mutter) : nullptr;
	if (!ei)
	{
		if (fd >= 0)
			close(fd);
		goto out;
	}
	ei_configure_name(ei, "FreeRDP shadow server");
	if (ei_setup_backend_fd(ei, fd) != 0)
	{
		WLog_WARN(TAG, "libei setup failed: the clients can only watch until it works");
		ei = ei_unref(ei);
	}

out:
	sd_bus_error_free(&err);
	sd_bus_message_unref(reply);
	sd_bus_message_unref(call);
	if (!ei)
		return FALSE;
	EnterCriticalSection(&mutter->eiLock);
	mutter->ei = ei;
	mutter->inputGone = FALSE;
	LeaveCriticalSection(&mutter->eiLock);
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL mutter_setup_sessions(mutterShadowSubsystem* mutter, const char* connector)
{
	WINPR_ASSERT(mutter);
	WINPR_ASSERT(connector);

	sd_bus_error err = SD_BUS_ERROR_NULL;
	sd_bus_message* call = nullptr;
	sd_bus_message* reply = nullptr;
	char* sessionId = nullptr;
	BOOL rc = FALSE;

	/* 1. the remote desktop session */
	if (sd_bus_message_new_method_call(mutter->bus, &call, RD_NAME, RD_PATH, RD_NAME,
	                                   "CreateSession") < 0)
		goto out;
	WLog_DBG(TAG, "RemoteDesktop.CreateSession");
	if (!mutter_call_for_path(mutter->bus, call, "RemoteDesktop.CreateSession",
	                          &mutter->rdSessionPath))
		goto out;
	call = sd_bus_message_unref(call);

	const int gotId = sd_bus_get_property_string(mutter->bus, RD_NAME, mutter->rdSessionPath,
	                                             RD_SESSION_IFACE, "SessionId", &err, &sessionId);
	if (gotId < 0)
	{
		char buffer[128] = WINPR_C_ARRAY_INIT;
		WLog_ERR(TAG, "no SessionId: %s",
		         err.message ? err.message : winpr_strerror(-gotId, buffer, sizeof(buffer)));
		goto out;
	}

	/* 2. the screen cast session, tied to it */
	if ((sd_bus_message_new_method_call(mutter->bus, &call, SC_NAME, SC_PATH, SC_NAME,
	                                    "CreateSession") < 0) ||
	    (sd_bus_message_append(call, "a{sv}", 1, "remote-desktop-session-id", "s", sessionId) < 0))
		goto out;
	WLog_DBG(TAG, "ScreenCast.CreateSession");
	if (!mutter_call_for_path(mutter->bus, call, "ScreenCast.CreateSession",
	                          &mutter->scSessionPath))
		goto out;
	call = sd_bus_message_unref(call);

	/* 3. the monitor: output 0 */
	if (mutter->virtualMonitor)
		mutter_note_foreign_monitors(mutter);
	mutterOutput* output = &mutter->outputs[0];
	if (!mutter_record_monitor(mutter, output, connector))
		goto out;

	if ((sd_bus_match_signal(mutter->bus, &mutter->closedSlot, RD_NAME, mutter->rdSessionPath,
	                         RD_SESSION_IFACE, "Closed", mutter_on_closed, mutter) < 0) ||
	    (sd_bus_add_match(mutter->bus, &mutter->ownerSlot,
	                      "type='signal',sender='org.freedesktop.DBus',"
	                      "path='/org/freedesktop/DBus',interface='org.freedesktop.DBus',"
	                      "member='NameOwnerChanged',arg0='" RD_NAME "'",
	                      mutter_on_name_owner_changed, mutter) < 0))
	{
		WLog_ERR(TAG, "cannot watch the stream's signals");
		goto out;
	}
	if (sd_bus_match_signal(mutter->bus, &mutter->lockSlot, SCREEN_SAVER_NAME, SCREEN_SAVER_PATH,
	                        SCREEN_SAVER_NAME, "ActiveChanged", mutter_on_lock_changed, mutter) < 0)
		WLog_WARN(TAG, "cannot watch GNOME's lock screen");
	mutter->lockOwner = SHADOW_LOCK_OTHERS;
	/* org.gnome.ScreenSaver is a program of its own that D-Bus starts for its first question. It
	 * stays for who asked, and forwards ActiveChanged: ask now, the first login finds it there */
	mutter_warm_screen_saver(mutter);

	/* 4. start, then wait for the PipeWire node */
	WLog_DBG(TAG, "RemoteDesktop.Session.Start");
	const int started = sd_bus_call_method(mutter->bus, RD_NAME, mutter->rdSessionPath,
	                                       RD_SESSION_IFACE, "Start", &err, nullptr, "");
	if (started < 0)
	{
		char buffer[128] = WINPR_C_ARRAY_INIT;
		WLog_ERR(TAG, "RemoteDesktop.Session.Start failed: %s",
		         err.message ? err.message : winpr_strerror(-started, buffer, sizeof(buffer)));
		goto out;
	}
	mutter->started = TRUE;

	const UINT64 start = GetTickCount64();
	while (!output->haveNode)
	{
		const int processed = sd_bus_process(mutter->bus, nullptr);
		if (processed < 0)
			goto out;
		if (processed > 0)
			continue;
		if (GetTickCount64() - start > MUTTER_STREAM_TIMEOUT_MS)
		{
			WLog_ERR(TAG, "Mutter announced no PipeWire stream");
			goto out;
		}
		(void)sd_bus_wait(mutter->bus, 100ull * 1000ull);
	}
	mutter_read_stream_parameters(mutter, output);

	/* 5. input */
	if (!mutter_input_connect(mutter))
		mutter->inputLostAt = GetTickCount64();

	mutter_clipboard_enable(mutter);

	rc = TRUE;
out:
	sd_bus_error_free(&err);
	sd_bus_message_unref(reply);
	sd_bus_message_unref(call);
	free(sessionId);
	return rc;
}

/* ------------------------------------------------------------------------ */
/* the cursor                                                                */
/* ------------------------------------------------------------------------ */

static void mutter_cursor_msg_free(UINT32 id, SHADOW_MSG_OUT* msg)
{
	if (msg && (id == SHADOW_MSG_OUT_POINTER_ALPHA_UPDATE_ID))
	{
		SHADOW_MSG_OUT_POINTER_ALPHA_UPDATE* shape = (SHADOW_MSG_OUT_POINTER_ALPHA_UPDATE*)msg;
		free(shape->xorMaskData);
		free(shape->andMaskData);
	}
	free(msg);
}

WINPR_ATTR_NODISCARD
static UINT32 mutter_cursor_hash(const BYTE* pixels, UINT32 width, UINT32 height, UINT32 xHot,
                                 UINT32 yHot)
{
	WINPR_ASSERT(pixels);

	/* FNV-1a over the size, the hot spot and the pixels */
	UINT32 hash = 2166136261u;
	const UINT32 header[] = { width, height, xHot, yHot };
	const BYTE* parts[] = { (const BYTE*)header, pixels };
	const size_t sizes[] = { sizeof(header), 4ull * width * height };
	for (size_t p = 0; p < ARRAYSIZE(parts); p++)
	{
		for (size_t x = 0; x < sizes[p]; x++)
		{
			hash ^= parts[p][x];
			hash *= 16777619u;
		}
	}
	return hash;
}

static void mutter_cursor_send_shape(mutterShadowSubsystem* mutter, const BYTE* pixels,
                                     UINT32 width, UINT32 height, UINT32 xHot, UINT32 yHot)
{
	WINPR_ASSERT(mutter);
	WINPR_ASSERT(pixels);

	const UINT32 hash = mutter_cursor_hash(pixels, width, height, xHot, yHot);
	WLog_DBG(TAG, "pointer shape %" PRIu32 "x%" PRIu32 ", resend %d", width, height,
	         mutter->cursorResend);
	if (mutter->cursorKnown && !mutter->cursorResend && (hash == mutter->cursorHash))
		return;

	SHADOW_MSG_OUT_POINTER_ALPHA_UPDATE* msg =
	    calloc(1, sizeof(SHADOW_MSG_OUT_POINTER_ALPHA_UPDATE));
	if (!msg)
		return;

	msg->xHot = xHot;
	msg->yHot = yHot;
	msg->width = width;
	msg->height = height;
	/* Mutter's bitmaps are premultiplied RGBA */
	if (shadow_subsystem_pointer_convert_alpha_pointer_data_to_format(pixels, PIXEL_FORMAT_RGBA32,
	                                                                  TRUE, width, height, msg) < 0)
	{
		free(msg);
		return;
	}

	msg->common.Free = mutter_cursor_msg_free;
	if (shadow_client_boardcast_msg(mutter->common.server, nullptr,
	                                SHADOW_MSG_OUT_POINTER_ALPHA_UPDATE_ID, &msg->common,
	                                nullptr) >= 0)
	{
		mutter->cursorHash = hash;
		mutter->cursorKnown = TRUE;
		mutter->cursorResend = FALSE;
	}
}

static void mutter_cursor_send_position(mutterShadowSubsystem* mutter, INT32 x, INT32 y)
{
	WINPR_ASSERT(mutter);

	if ((x == mutter->cursorX) && (y == mutter->cursorY))
		return;
	mutter->cursorX = x;
	mutter->cursorY = y;

	/* while a client moves the pointer, it already knows where it is */
	EnterCriticalSection(&mutter->eiLock);
	const UINT64 input = mutter->pointerInput;
	LeaveCriticalSection(&mutter->eiLock);
	if (GetTickCount64() - input < MUTTER_SHADOW_CURSOR_QUIET_MS)
		return;

	if ((x < 0) || (y < 0) || ((UINT32)x >= mutter->width) || ((UINT32)y >= mutter->height))
		return;

	mutter->common.pointerX = (UINT32)x;
	mutter->common.pointerY = (UINT32)y;

	SHADOW_MSG_OUT_POINTER_POSITION_UPDATE* msg =
	    calloc(1, sizeof(SHADOW_MSG_OUT_POINTER_POSITION_UPDATE));
	if (!msg)
		return;
	msg->xPos = (UINT32)x;
	msg->yPos = (UINT32)y;
	msg->common.Free = mutter_cursor_msg_free;
	/* the message is freed with its last reference, also when no client took it */
	if (shadow_client_boardcast_msg(mutter->common.server, nullptr,
	                                SHADOW_MSG_OUT_POINTER_POSITION_UPDATE_ID, &msg->common,
	                                nullptr) < 0)
		WLog_DBG(TAG, "the pointer position was not sent");
}

/* Mutter sends a shape only when it changes, so a client that connects later would
 * have no pointer until something else changed it */
static void mutter_cursor_remember(mutterShadowSubsystem* mutter, const BYTE* pixels, UINT32 width,
                                   UINT32 height, UINT32 xHot, UINT32 yHot)
{
	WINPR_ASSERT(mutter);
	WINPR_ASSERT(pixels);

	const size_t size = 4ull * width * height;
	BYTE* copy = malloc(size);
	if (!copy)
		return;
	memcpy(copy, pixels, size);

	free(mutter->cursorPixels);
	mutter->cursorPixels = copy;
	mutter->cursorWidth = width;
	mutter->cursorHeight = height;
	mutter->cursorXHot = xHot;
	mutter->cursorYHot = yHot;
}

/* Until Mutter has sent a shape, which it may not do for long: an arrow, so a client is
 * never left with no pointer */
static void mutter_cursor_send_default(mutterShadowSubsystem* mutter)
{
	static const char* const arrow[] = { "X          ", "XX         ", "X.X        ", "X..X       ",
		                                 "X...X      ", "X....X     ", "X.....X    ", "X......X   ",
		                                 "X.......X  ", "X........X ", "X.....XXXXX", "X..X..X    ",
		                                 "X.X X..X   ", "XX  X..X   ", "X    X..X  ", "     X..X  ",
		                                 "      XX   " };
	enum
	{
		ARROW_WIDTH = 11,
		ARROW_HEIGHT = ARRAYSIZE(arrow)
	};
	BYTE pixels[4ull * ARROW_WIDTH * ARROW_HEIGHT] = WINPR_C_ARRAY_INIT;
	for (size_t y = 0; y < ARROW_HEIGHT; y++)
	{
		for (size_t x = 0; x < ARROW_WIDTH; x++)
		{
			BYTE* pixel = &pixels[4ull * (y * ARROW_WIDTH + x)];
			if (arrow[y][x] == ' ')
				continue;
			const BYTE value = (arrow[y][x] == '.') ? 0xff : 0x00;
			pixel[0] = pixel[1] = pixel[2] = value;
			pixel[3] = 0xff;
		}
	}
	mutter_cursor_send_shape(mutter, pixels, ARROW_WIDTH, ARROW_HEIGHT, 0, 0);
}

/* The cursor in a buffer's metadata: its position, and its shape when it changed */
static void mutter_cursor_update(mutterShadowSubsystem* mutter, const mutterOutput* output,
                                 struct spa_buffer* buf)
{
	WINPR_ASSERT(mutter);
	WINPR_ASSERT(output);
	WINPR_ASSERT(buf);

	struct spa_meta* meta = spa_buffer_find_meta(buf, SPA_META_Cursor);
	if (!meta || (meta->size < sizeof(struct spa_meta_cursor)))
		return;

	const struct spa_meta_cursor* mc = (const struct spa_meta_cursor*)meta->data;
	if (mc->id == 0)
		return; /* no cursor in this buffer */

	/* with several outputs only the one the pointer is on speaks for it: another one may
	 * call it hidden */
	if ((mutter->outputCount > 1) &&
	    ((mc->position.x < 0) || (mc->position.y < 0) ||
	     ((UINT32)mc->position.x >= output->width) || ((UINT32)mc->position.y >= output->height)))
		return;

	if (mc->bitmap_offset != 0)
	{
		if ((size_t)mc->bitmap_offset + sizeof(struct spa_meta_bitmap) > meta->size)
			return;

		const struct spa_meta_bitmap* mb =
		    SPA_PTROFF(mc, mc->bitmap_offset, const struct spa_meta_bitmap);
		if ((mb->format == 0) || (mb->offset == 0) || (mb->size.width == 0) ||
		    (mb->size.height == 0))
		{
			/* Mutter sends an empty bitmap for a hidden pointer */
			const BYTE transparent[4] = WINPR_C_ARRAY_INIT;
			mutter_cursor_remember(mutter, transparent, 1, 1, 0, 0);
			mutter_cursor_send_shape(mutter, transparent, 1, 1, 0, 0);
		}
		else
		{
			const UINT32 width = mb->size.width;
			const UINT32 height = mb->size.height;
			const UINT32 stride = (mb->stride > 0) ? (UINT32)mb->stride : width * 4;
			if ((mb->format != SPA_VIDEO_FORMAT_RGBA) || (width > MUTTER_CURSOR_META_MAX) ||
			    (height > MUTTER_CURSOR_META_MAX) || (stride < width * 4) ||
			    ((size_t)mc->bitmap_offset + mb->offset + (size_t)stride * height > meta->size))
			{
				WLog_DBG(TAG,
				         "unusable pointer bitmap (format %" PRIu32 ", %" PRIu32 "x%" PRIu32 ")",
				         mb->format, width, height);
			}
			else
			{
				const BYTE* src = SPA_PTROFF(mb, mb->offset, const BYTE);

				/* a pointer larger than the clients take is shrunk, nearest pixel */
				const UINT32 side = MAX(width, height);
				const UINT32 scaled = MIN(side, MUTTER_SHADOW_CURSOR_MAX);
				const UINT32 outW = MAX(1, width * scaled / side);
				const UINT32 outH = MAX(1, height * scaled / side);
				BYTE* pixels = calloc(4ull * outW, outH);
				if (pixels)
				{
					for (UINT32 y = 0; y < outH; y++)
					{
						const BYTE* row = src + (size_t)(y * side / scaled) * stride;
						for (UINT32 x = 0; x < outW; x++)
							memcpy(&pixels[4ull * (y * outW + x)], &row[4ull * (x * side / scaled)],
							       4);
					}
					const UINT32 xHot =
					    MIN((UINT32)MAX(mc->hotspot.x, 0) * scaled / side, outW - 1);
					const UINT32 yHot =
					    MIN((UINT32)MAX(mc->hotspot.y, 0) * scaled / side, outH - 1);
					mutter_cursor_remember(mutter, pixels, outW, outH, xHot, yHot);
					mutter_cursor_send_shape(mutter, pixels, outW, outH, xHot, yHot);
					free(pixels);
				}
			}
		}
	}

	/* the position is the output's: the clients have the desktop */
	mutter_cursor_send_position(mutter, output->x + mc->position.x, output->y + mc->position.y);
}

/* ------------------------------------------------------------------------ */
/* PipeWire                                                                  */
/* ------------------------------------------------------------------------ */

static void mutter_set_monitor_size(mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

	rdpShadowSubsystem* subsystem = &mutter->common;

	/* Virtual monitors made for a client's monitors are this server's monitors: each output
	 * with a picture, the client's primary flagged. The Reset Graphics PDU lists them
	 * (allMonitors), so a /multimon client sees its own layout again and shows each monitor on
	 * its own screen; with the whole desktop as one monitor it showed all of it on one screen.
	 * /monitors:<index> keeps one monitor, the whole desktop, as before. */
	const rdpShadowServer* server = subsystem->server;
	const BOOL one = server && (server->monitorsChoice == SHADOW_MONITORS_CHOICE_ONE);
	if (mutter->virtualMonitor)
	{
		/* shadow_layout.c, where the tests reach it */
		SHADOW_LAYOUT_OUTPUT outputs[MUTTER_SHADOW_MAX_MONITORS] = WINPR_C_ARRAY_INIT;
		const UINT32 count = MIN(mutter->outputCount, MUTTER_SHADOW_MAX_MONITORS);
		for (UINT32 i = 0; i < count; i++)
		{
			const mutterOutput* output = &mutter->outputs[i];
			outputs[i] = (SHADOW_LAYOUT_OUTPUT){ .x = output->x,
				                                 .y = output->y,
				                                 .width = output->width,
				                                 .height = output->height,
				                                 .primary = output->primary,
				                                 .ready = output->used && output->haveFormat };
		}
		subsystem->numMonitors =
		    shadow_layout_output_monitors(outputs, count, one, mutter->width, mutter->height,
		                                  subsystem->monitors, ARRAYSIZE(subsystem->monitors));
		subsystem->selectedMonitor = 0;
	}
	else
	{
		/* GNOME's monitors keep their places; each recorded one has the size of its frames */
		for (UINT32 i = 0; i < mutter->outputCount; i++)
		{
			const mutterOutput* output = &mutter->outputs[i];
			if (!output->used || !output->haveFormat ||
			    (output->monitor >= MIN(subsystem->numMonitors, ARRAYSIZE(subsystem->monitors))))
				continue;
			MONITOR_DEF* monitor = &subsystem->monitors[output->monitor];
			monitor->right = monitor->left + (INT32)output->width - 1;
			monitor->bottom = monitor->top + (INT32)output->height - 1;
		}
	}

	MONITOR_DEF* virtualScreen = &subsystem->virtualScreen;
	*virtualScreen = subsystem->monitors[0];
	for (UINT32 x = 1; x < subsystem->numMonitors; x++)
	{
		const MONITOR_DEF* m = &subsystem->monitors[x];
		virtualScreen->left = MIN(virtualScreen->left, m->left);
		virtualScreen->top = MIN(virtualScreen->top, m->top);
		virtualScreen->right = MAX(virtualScreen->right, m->right);
		virtualScreen->bottom = MAX(virtualScreen->bottom, m->bottom);
	}
	virtualScreen->flags = 1;
}

/* The desktop is the box around the outputs that have a format; TRUE when its size changed */
static BOOL mutter_update_desktop(mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

	UINT32 width = 0;
	UINT32 height = 0;
	for (UINT32 i = 0; i < mutter->outputCount; i++)
	{
		const mutterOutput* output = &mutter->outputs[i];
		if (!output->used || !output->haveFormat)
			continue;
		width = MAX(width, (UINT32)output->x + output->width);
		height = MAX(height, (UINT32)output->y + output->height);
	}
	const BOOL changed = (width != mutter->width) || (height != mutter->height);
	mutter->width = width;
	mutter->height = height;
	return changed;
}

static void mutter_on_param_changed(void* data, uint32_t id, const struct spa_pod* param)
{
	mutterOutput* output = (mutterOutput*)data;
	WINPR_ASSERT(output);
	mutterShadowSubsystem* mutter = output->mutter;
	WINPR_ASSERT(mutter);

	struct spa_video_info_raw info = WINPR_C_ARRAY_INIT;
	uint8_t podBuffer[1024] = WINPR_C_ARRAY_INIT;
	struct spa_pod_builder b = SPA_POD_BUILDER_INIT(podBuffer, sizeof(podBuffer));
	const struct spa_pod* params[4] = WINPR_C_ARRAY_INIT;

	if (!param || (id != SPA_PARAM_Format))
		return;
	if (spa_format_video_raw_parse(param, &info) < 0)
	{
		WLog_ERR(TAG, "cannot parse the stream format");
		return;
	}

	/* the first format of the first output sizes the surface the server starts with */
	const BOOL sized = (mutter->width > 0) && (mutter->height > 0);
	/* the client threads map the pointer with it */
	EnterCriticalSection(&mutter->eiLock);
	output->width = info.size.width;
	output->height = info.size.height;
	output->haveFormat = TRUE;
	LeaveCriticalSection(&mutter->eiLock);
	output->format =
	    (info.format == SPA_VIDEO_FORMAT_BGRA) ? PIXEL_FORMAT_BGRA32 : PIXEL_FORMAT_BGRX32;
	output->fullPaint = TRUE;
	const BOOL changed = mutter_update_desktop(mutter);
	if (mutter->outputCount > 1)
		WLog_INFO(TAG,
		          "stream of output %" PRIu32 " at %" PRId32 ",%" PRId32 ": %" PRIu32 "x%" PRIu32
		          " %s, desktop %" PRIu32 "x%" PRIu32,
		          output->index, output->x, output->y, output->width, output->height,
		          (info.format == SPA_VIDEO_FORMAT_BGRA) ? "BGRA" : "BGRx", mutter->width,
		          mutter->height);
	else
		WLog_INFO(TAG, "stream: %" PRIu32 "x%" PRIu32 " %s", output->width, output->height,
		          (info.format == SPA_VIDEO_FORMAT_BGRA) ? "BGRA" : "BGRx");

	/* with several monitors one of them may change in a desktop of the same size */
	if (sized && (changed || (mutter->outputCount > 1)))
	{
		/* the monitor changed its mode: the clients get the new size */
		mutter_set_monitor_size(mutter);
		if (!shadow_screen_resize(mutter->common.server->screen))
			WLog_ERR(TAG, "cannot resize the screen to %" PRIu32 "x%" PRIu32, mutter->width,
			         mutter->height);
	}

	WINPR_PRAGMA_DIAG_PUSH
	WINPR_PRAGMA_DIAG("-Wgnu-statement-expression-from-macro-expansion")
	/* shared memory only (no dma-buf), with the damage and the cursor */
	const int32_t stride = (int32_t)output->width * 4;
	params[0] = spa_pod_builder_add_object(
	    &b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers, SPA_PARAM_BUFFERS_buffers,
	    SPA_POD_CHOICE_RANGE_Int(4, 2, 16), SPA_PARAM_BUFFERS_blocks, SPA_POD_Int(1),
	    SPA_PARAM_BUFFERS_size, SPA_POD_Int(stride * (int32_t)output->height),
	    SPA_PARAM_BUFFERS_stride, SPA_POD_Int(stride), SPA_PARAM_BUFFERS_dataType,
	    SPA_POD_CHOICE_FLAGS_Int((1 << SPA_DATA_MemFd) | (1 << SPA_DATA_MemPtr)));
	params[1] = spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
	                                       SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Header),
	                                       SPA_PARAM_META_size,
	                                       SPA_POD_Int(sizeof(struct spa_meta_header)));
	params[2] = spa_pod_builder_add_object(
	    &b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta, SPA_PARAM_META_type,
	    SPA_POD_Id(SPA_META_VideoDamage), SPA_PARAM_META_size,
	    SPA_POD_CHOICE_RANGE_Int(sizeof(struct spa_meta_region) * MUTTER_MAX_DAMAGE,
	                             sizeof(struct spa_meta_region),
	                             sizeof(struct spa_meta_region) * MUTTER_MAX_DAMAGE));
	params[3] = spa_pod_builder_add_object(
	    &b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta, SPA_PARAM_META_type,
	    SPA_POD_Id(SPA_META_Cursor), SPA_PARAM_META_size,
	    SPA_POD_CHOICE_RANGE_Int(
	        MUTTER_CURSOR_META_SIZE(64, 64), MUTTER_CURSOR_META_SIZE(1, 1),
	        MUTTER_CURSOR_META_SIZE(MUTTER_CURSOR_META_MAX, MUTTER_CURSOR_META_MAX)));
	WINPR_PRAGMA_DIAG_POP

	    (void)
	pw_stream_update_params(output->stream, params, ARRAYSIZE(params));
}

/* Copies one rectangle of an output's frame (in the output's coordinates) to its place in the
 * surface and marks it changed */
/* the part of the output's picture at x, y (output coordinates) into dst, a buffer the surface's
 * size and layout, and into region */
static void mutter_copy_rect(mutterOutput* output, const rdpShadowSurface* surface, BYTE* dst,
                             REGION16* region, const BYTE* src, UINT32 stride, INT32 x, INT32 y,
                             INT32 width, INT32 height)
{
	WINPR_ASSERT(output);
	WINPR_ASSERT(surface);
	WINPR_ASSERT(dst);
	WINPR_ASSERT(region);
	WINPR_ASSERT(src);

	const INT32 ox = output->x;
	const INT32 oy = output->y;
	const INT32 maxW = MIN((INT32)output->width, (INT32)surface->width - ox);
	const INT32 maxH = MIN((INT32)output->height, (INT32)surface->height - oy);
	const INT32 left = MAX(x, 0);
	const INT32 top = MAX(y, 0);
	const INT32 right = MIN(x + width, maxW);
	const INT32 bottom = MIN(y + height, maxH);
	if ((right <= left) || (bottom <= top))
		return;

	if (!freerdp_image_copy_no_overlap(dst, surface->format, surface->scanline, (UINT32)(left + ox),
	                                   (UINT32)(top + oy), (UINT32)(right - left),
	                                   (UINT32)(bottom - top), src, output->format, stride,
	                                   (UINT32)left, (UINT32)top, nullptr, FREERDP_FLIP_NONE))
	{
		WLog_ERR(TAG, "cannot copy the frame to the surface");
		return;
	}
	const RECTANGLE_16 rect = { (UINT16)(left + ox), (UINT16)(top + oy), (UINT16)(right + ox),
		                        (UINT16)(bottom + oy) };
	if (!region16_union_rect(region, region, &rect))
		WLog_ERR(TAG, "cannot mark the changed region");
}

/* Mutter's damage metadata now and then leaves out a change: a window that opens or closes, the
 * clock in the top bar. Nothing repaints it later, so the client kept the old picture there.
 * Compare the buffer with the surface in tiles after the damage was copied, and copy the tiles that
 * still differ. When the damage was right, every tile is equal and nothing is copied. Returns the
 * tiles copied. */
static UINT32 mutter_repair_missed_damage(mutterOutput* output, const rdpShadowSurface* surface,
                                          const BYTE* current, BYTE* dst, REGION16* region,
                                          const BYTE* src, UINT32 stride)
{
	WINPR_ASSERT(output);
	WINPR_ASSERT(surface);
	WINPR_ASSERT(src);

	const UINT32 ox = (UINT32)output->x;
	const UINT32 oy = (UINT32)output->y;
	if ((ox >= surface->width) || (oy >= surface->height))
		return 0;
	const UINT32 width = MIN(output->width, surface->width - ox);
	const UINT32 height = MIN(output->height, surface->height - oy);
	/* the same format is copied byte for byte; otherwise compare the colour (alpha is undefined
	 * in BGRx) */
	const BOOL sameFormat = (output->format == surface->format);
	UINT32 tiles = 0;

	for (UINT32 ty = 0; ty < height; ty += MUTTER_CHECK_TILE)
	{
		const UINT32 th = MIN(MUTTER_CHECK_TILE, height - ty);
		for (UINT32 tx = 0; tx < width; tx += MUTTER_CHECK_TILE)
		{
			const UINT32 tw = MIN(MUTTER_CHECK_TILE, width - tx);
			BOOL dirty = FALSE;
			for (UINT32 y = ty; (y < ty + th) && !dirty; y++)
			{
				const BYTE* a = &src[1ull * y * stride + 4ull * tx];
				const BYTE* b = &current[1ull * (oy + y) * surface->scanline + 4ull * (ox + tx)];
				if (sameFormat)
					dirty = (memcmp(a, b, 4ull * tw) != 0);
				else
				{
					for (UINT32 x = 0; (x < tw) && !dirty; x++)
						dirty = (memcmp(&a[4ull * x], &b[4ull * x], 3) != 0);
				}
			}
			if (dirty)
			{
				mutter_copy_rect(output, surface, dst, region, src, stride, (INT32)tx, (INT32)ty,
				                 (INT32)tw, (INT32)th);
				tiles++;
			}
		}
	}
	return tiles;
}

/* counts and logs what mutter_repair_missed_damage found */
static void mutter_damage_stats(mutterOutput* output, UINT32 tiles)
{
	WINPR_ASSERT(output);

	output->damageFrames++;
	output->damageTiles += tiles;
	if ((tiles > 0) && !output->damageMissSeen)
	{
		output->damageMissSeen = TRUE;
		WLog_INFO(TAG,
		          "Mutter left changes out of its damage: %" PRIu32
		          " tile(s) copied, the check stays on (" MUTTER_DAMAGE_CHECK_ENV
		          "=0 turns it off)",
		          tiles);
	}
	const UINT64 now = GetTickCount64();
	if (now - output->damageLogged >= 5000)
	{
		WLog_DBG(TAG,
		         "damage check, output %" PRIu32 ": %" PRIu64
		         " tile(s) Mutter left out, in %" PRIu64 " frame(s)",
		         output->index, output->damageTiles, output->damageFrames);
		output->damageTiles = 0;
		output->damageFrames = 0;
		output->damageLogged = now;
	}
}

/* The staging buffer at the surface's size (its content outside backPending is of no use) */
WINPR_ATTR_NODISCARD
static BOOL mutter_back_ready(mutterShadowSubsystem* mutter, const rdpShadowSurface* surface)
{
	WINPR_ASSERT(mutter);
	WINPR_ASSERT(surface);

	if (mutter->back && (mutter->backWidth == surface->width) &&
	    (mutter->backHeight == surface->height) && (mutter->backScanline == surface->scanline))
		return TRUE;

	free(mutter->back);
	mutter->back = calloc(1ull * surface->height + 1, surface->scanline);
	if (!mutter->back)
	{
		mutter->backWidth = 0;
		return FALSE;
	}
	mutter->backWidth = surface->width;
	mutter->backHeight = surface->height;
	mutter->backScanline = surface->scanline;
	region16_clear(&mutter->backPending);
	return TRUE;
}

static void mutter_memory_returned(mutterShadowSubsystem* mutter, mutterOutput* output);

/* A capture's cost at DEBUG under shadow.frames (where the client's "encode timing" is): the
 * PipeWire buffers taken, their copy into the back frame, the compare for damage Mutter did not
 * tell (FREERDP_SHADOW_MUTTER_DAMAGE_CHECK), the wait for the clients to take the frame before (not
 * capture time), the store of the changed rectangles into the surface, and all of it from the
 * start. */
static void mutter_capture_timing(UINT32 buffers, UINT64 copyNs, UINT64 checkNs, UINT64 waitNs,
                                  UINT64 storeNs, UINT64 start)
{
	static wLog* frames = nullptr;
	if (!frames)
		frames = WLog_Get(SERVER_TAG("shadow.frames"));
	if (!WLog_IsLevelActive(frames, WLOG_DEBUG))
		return;
	WLog_Print(frames, WLOG_DEBUG,
	           "capture timing: buffers %" PRIu32 ", copy %.1f ms, check %.1f ms, wait %.1f ms, "
	           "store %.1f ms, all %.1f ms",
	           buffers, (double)copyNs / 1000000.0, (double)checkNs / 1000000.0,
	           (double)waitNs / 1000000.0, (double)storeNs / 1000000.0,
	           (double)(winpr_GetTickCount64NS() - start) / 1000000.0);
}

static void mutter_on_process(void* data)
{
	const UINT64 captureStart = winpr_GetTickCount64NS();
	mutterOutput* output = (mutterOutput*)data;
	WINPR_ASSERT(output);
	mutterShadowSubsystem* mutter = output->mutter;
	WINPR_ASSERT(mutter);

	rdpShadowServer* server = mutter->common.server;
	if (!server || !server->surface)
		return;
	rdpShadowSurface* surface = server->surface;
	BOOL painted = FALSE;
	BOOL ready = FALSE;
	struct pw_buffer* pb = nullptr;
	UINT32 buffers = 0;
	UINT64 copyNs = 0;  /* PipeWire's buffers into the back frame */
	UINT64 checkNs = 0; /* the compare for damage Mutter did not tell */

	/* every queued buffer: no damage is lost when frames come faster */
	while ((pb = pw_stream_dequeue_buffer(output->stream)) != nullptr)
	{
		struct spa_buffer* buf = pb->buffer;
		struct spa_data* d = &buf->datas[0]; // codespell:ignore datas

		mutter_cursor_update(mutter, output, buf);

		const struct spa_meta_header* h =
		    spa_buffer_find_meta_data(buf, SPA_META_Header, sizeof(struct spa_meta_header));
		/* frames Mutter recorded and that never came here: their damage is lost */
		if (h)
		{
			if (output->haveSeq && (h->seq > output->lastSeq + 1))
			{
				output->gapPending = TRUE;
				output->gapAt = GetTickCount64();
				output->gapFrom = output->lastSeq;
				output->gapTo = h->seq;
			}
			output->lastSeq = h->seq;
			output->haveSeq = TRUE;
		}
		if ((h && (h->flags & SPA_META_HEADER_FLAG_CORRUPTED)) || !d->data || !d->chunk ||
		    (d->chunk->size == 0))
		{
			/* no picture in this buffer (only the cursor moved) */
			(void)pw_stream_queue_buffer(output->stream, pb);
			continue;
		}

		const BYTE* src = (const BYTE*)d->data + d->chunk->offset;
		const UINT32 stride = (d->chunk->stride > 0) ? (UINT32)d->chunk->stride : output->width * 4;

		/* the picture is read at the output's size: a buffer that is smaller (one of the old
		 * size, still queued when the stream grew) is skipped, and the next one goes whole */
		const size_t need = (output->height == 0)
		                        ? 0
		                        : (size_t)stride * (output->height - 1) + 4ull * output->width;
		if ((stride < 4ull * output->width) || (d->chunk->offset > d->maxsize) ||
		    (d->chunk->size < need) || (d->maxsize - d->chunk->offset < need))
		{
			WLog_DBG(TAG,
			         "output %" PRIu32 ": a buffer of %" PRIu32 " bytes (stride %" PRIu32
			         ") is smaller than %" PRIu32 "x%" PRIu32 ", skipped",
			         output->index, d->chunk->size, stride, output->width, output->height);
			output->fullPaint = TRUE;
			(void)pw_stream_queue_buffer(output->stream, pb);
			continue;
		}

		/* staged, no lock: the clients encode the surface meanwhile, which is only read here */
		if (!ready && !(ready = mutter_back_ready(mutter, surface)))
		{
			WLog_ERR(TAG, "no memory for the next frame");
			(void)pw_stream_queue_buffer(output->stream, pb);
			continue;
		}
		BYTE* dst = mutter->back;
		REGION16* changed = &mutter->backPending;
		struct spa_meta* dm = spa_buffer_find_meta(buf, SPA_META_VideoDamage);
		const UINT64 copyStart = winpr_GetTickCount64NS();
		buffers++;
		if (!dm || output->fullPaint)
		{
			mutter_copy_rect(output, surface, dst, changed, src, stride, 0, 0, (INT32)output->width,
			                 (INT32)output->height);
			output->fullPaint = FALSE;
			output->gapPending = FALSE;
			copyNs += winpr_GetTickCount64NS() - copyStart;
		}
		else
		{
			struct spa_meta_region* r = nullptr;
			spa_meta_for_each(r, dm)
			{
				if (!spa_meta_region_is_valid(r))
					break;
				mutter_copy_rect(output, surface, dst, changed, src, stride, r->region.position.x,
				                 r->region.position.y, (INT32)r->region.size.width,
				                 (INT32)r->region.size.height);
			}
			/* a whole picture after lost frames: what they changed is found by comparing (on
			 * by default; after a gap also when the check is off) */
			if (mutter->damageCheck || output->gapPending)
			{
				const UINT64 checkStart = winpr_GetTickCount64NS();
				copyNs += checkStart - copyStart;
				mutter_damage_stats(output,
				                    mutter_repair_missed_damage(output, surface, surface->data, dst,
				                                                changed, src, stride));
				checkNs += winpr_GetTickCount64NS() - checkStart;
			}
			else
				copyNs += winpr_GetTickCount64NS() - copyStart;
			output->gapPending = FALSE;
		}
		painted = TRUE;
		(void)pw_stream_queue_buffer(output->stream, pb);
	}

	if (!painted)
		return;
	if (output->returning)
		mutter_memory_returned(mutter, output);

	/* Not under the clients list lock: the frame update waits until every client has encoded
	 * the frame (an AV2 frame takes 40 to 120 ms, a key frame up to 800 ms), and the sound
	 * thread needs the lock for each chunk it hands to the clients; it stalled, and PipeWire
	 * dropped the sound. The update has a subscriber list of its own (see win_shadow.c). */
	/* the clients are done with the surface's frame: the staged rectangles go into it, and only
	 * they; the surface stays the one picture */
	const UINT64 waitStart = winpr_GetTickCount64NS();
	shadow_subsystem_frame_wait(&mutter->common);
	const UINT64 waited = winpr_GetTickCount64NS() - waitStart;
	const UINT64 storeStart = waitStart + waited;
	EnterCriticalSection(&surface->lock);
	UINT32 count = 0;
	const RECTANGLE_16* rects = region16_rects(&mutter->backPending, &count);
	for (UINT32 i = 0; i < count; i++)
	{
		const RECTANGLE_16* r = &rects[i];
		const UINT32 right = MIN(r->right, surface->width);
		const UINT32 bottom = MIN(r->bottom, surface->height);
		for (UINT32 y = r->top; (y < bottom) && (r->left < right); y++)
		{
			const size_t at = 1ull * y * surface->scanline + 4ull * r->left;
			memcpy(&surface->data[at], &mutter->back[at], 4ull * (right - r->left));
		}
	}
	/* the clients took the region of the round before: this round's is the staged one */
	if (!region16_copy(&surface->invalidRegion, &mutter->backPending))
		WLog_ERR(TAG, "cannot mark the changed region");
	LeaveCriticalSection(&surface->lock);
	region16_clear(&mutter->backPending);
	mutter_capture_timing(buffers, copyNs, checkNs, waited, winpr_GetTickCount64NS() - storeStart,
	                      captureStart);

	if (ArrayList_Count(server->clients) > 0)
	{
		/* the capture: from PipeWire's buffer to the surface, without the wait */
		mutter->common.captureStartNs = captureStart;
		mutter->common.captureNs = winpr_GetTickCount64NS() - captureStart - waited;
		/* the next frame is copied while they encode this one */
		shadow_subsystem_frame_publish(&mutter->common);
	}
}

/* Frames Mutter recorded were lost and only pointer buffers came after them. Mutter's damage is
 * spent, so it records nothing more until something else changes: a closed full-screen window
 * left its last frame for good (#459; Mutter sends one picture of the desktop, then pointer
 * buffers). A stream that is paused and streams again makes Mutter redraw the whole stage (its
 * virtual stream's enable queues a redraw with no clip), so a whole frame comes. Subsystem
 * thread, as mutter_on_process. */
#define MUTTER_GAP_WAIT_MS 100
#define MUTTER_WHOLE_FRAME_PAUSE_MS 30
#define MUTTER_WHOLE_FRAME_MIN_MS 500
/* the pointer's replacement by the resume: the clients' mouse waits for it, a few ms */
#define MUTTER_POINTER_REPLACE_MS 200
/* the same once Mutter was seen to replace it: a slow GNOME takes longer, the wait is for the new
 * pointer and not for the clock */
#define MUTTER_POINTER_REPLACE_MAX_MS 2000
/* a press waits so long for a new libei connection */
#define MUTTER_INPUT_RENEW_MS 2000
/* and so long after it: where ours are the only pointer and keyboard, the seat was without them,
 * and the programs have to take the new ones first. What is pressed before that they never see. */
#define MUTTER_INPUT_SETTLE_MS 100
/* a release GNOME has not confirmed for so long is not waited for any more */
#define MUTTER_RELEASE_CONFIRM_MS 1000
/* a client that connects waits so long for it: a GNOME that does not hang answers in a few ms */
#define MUTTER_CONNECT_CONFIRM_MS 200

/* the streams connected again after their memory was given back: the clients' mouse waits so long
 * for the first pictures at most */
#define MUTTER_RETURN_MAX_MS 2000

static void mutter_release_pointer_buttons(mutterShadowSubsystem* mutter);
#if defined(WITH_LIBEI_PING)
static BOOL mutter_release_waits(const mutterRelease* release);
#endif

static UINT64 mutter_pointer_replace_time(const mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);
	return mutter->pointerReplaces ? MUTTER_POINTER_REPLACE_MAX_MS : MUTTER_POINTER_REPLACE_MS;
}

/* Asked before Mutter is made to replace the pointer: FALSE while a button is down, or its release
 * is still on its way (Mutter may take the PipeWire stream's change first). With TRUE no button is
 * pressed any more until the new pointer is there. */
static BOOL mutter_pointer_hold_buttons(mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

	const UINT64 now = GetTickCount64();
	BOOL free = TRUE;
	EnterCriticalSection(&mutter->eiLock);
	if (mutter->ei && mutter->pointer && mutter->pointerReady)
	{
		free = mutter->pointerButtons == 0;
#if defined(WITH_LIBEI_PING)
		if (mutter_release_waits(&mutter->buttonRelease))
			free = FALSE;
#endif
		if (free)
			mutter->pointerPressUntil =
			    now + MUTTER_WHOLE_FRAME_PAUSE_MS + mutter_pointer_replace_time(mutter);
	}
	LeaveCriticalSection(&mutter->eiLock);
	return free;
}

static DWORD mutter_whole_frame_timeout(const mutterOutput* output, DWORD timeout)
{
	WINPR_ASSERT(output);
	if (output->wholeFrameResumeAt || output->gapPending || output->returning)
		return MIN(timeout, 20);
	return timeout;
}

static void mutter_whole_frame_check(mutterOutput* output)
{
	WINPR_ASSERT(output);

	const UINT64 now = GetTickCount64();
	if (output->wholeFrameResumeAt)
	{
		if (now < output->wholeFrameResumeAt)
			return;
		output->wholeFrameResumeAt = 0;
		/* No button is down here: a press waited since the pause (below), unless this thread came
		 * very late. What is lost then is found when the new pointer comes. */
		mutter_release_pointer_buttons(output->mutter);
		EnterCriticalSection(&output->mutter->eiLock);
		if (output->mutter->pointerReady)
			output->mutter->pointerReplaceUntil = now + mutter_pointer_replace_time(output->mutter);
		LeaveCriticalSection(&output->mutter->eiLock);
		if (output->stream && (pw_stream_set_active(output->stream, true) < 0))
			WLog_WARN(TAG, "output %" PRIu32 ": the stream does not stream again", output->index);
		return;
	}
	/* A stream that came back streams, and its first picture, the only whole one, was lost: GNOME
	 * recorded it before this end could take it. The new stream's numbers show no gap for that. */
	if (output->returning && !output->gapPending && output->streamingAt &&
	    (now - output->streamingAt >= MUTTER_GAP_WAIT_MS))
	{
		output->gapPending = TRUE;
		output->gapAt = output->streamingAt;
	}
	if (output->wholeFrameWaits && !output->gapPending)
	{
		WLog_INFO(TAG,
		          "output %" PRIu32 ": the whole frame that waited for the mouse buttons is not "
		          "needed any more: a picture came",
		          output->index);
		output->wholeFrameWaits = FALSE;
	}
	if (!output->gapPending || !output->stream || (now - output->gapAt < MUTTER_GAP_WAIT_MS))
		return;
	if (output->wholeFrameAt && (now - output->wholeFrameAt < MUTTER_WHOLE_FRAME_MIN_MS))
		return;

	/* The stream streaming again makes Mutter replace the libei pointer (its virtual source
	 * tells the viewports changed), and Mutter removes the old one without releasing what it
	 * holds: a button down on it stays down in GNOME's seat, which then drops every later press
	 * of that button as a repeat, and clicks die until our libei connection closes. So the
	 * whole frame waits for the button-up (the client's, or the release when it leaves). */
	if (!mutter_pointer_hold_buttons(output->mutter))
	{
		if (!output->wholeFrameWaits)
			WLog_INFO(TAG,
			          "output %" PRIu32 ": a whole frame waits until the mouse buttons are up "
			          "(asking for one replaces Mutter's pointer)",
			          output->index);
		output->wholeFrameWaits = TRUE;
		return;
	}

	output->gapPending = FALSE;
	output->wholeFrameAt = now;
	if (output->returning)
		WLog_INFO(TAG,
		          "output %" PRIu32 ": the first picture after the memory was given back did not "
		          "come: asking Mutter for a whole frame",
		          output->index);
	else
		WLog_INFO(TAG,
		          "output %" PRIu32 ": frames Mutter recorded were lost (%" PRIu64 " to %" PRIu64
		          ") and no picture came after them: asking Mutter for a whole frame%s",
		          output->index, output->gapFrom, output->gapTo,
		          output->wholeFrameWaits ? " (it waited for the mouse buttons to be up)" : "");
	output->wholeFrameWaits = FALSE;
	if (pw_stream_set_active(output->stream, false) < 0)
	{
		WLog_WARN(TAG, "output %" PRIu32 ": the stream cannot be paused", output->index);
		EnterCriticalSection(&output->mutter->eiLock);
		output->mutter->pointerPressUntil = 0;
		LeaveCriticalSection(&output->mutter->eiLock);
		return;
	}
	output->wholeFrameResumeAt = now + MUTTER_WHOLE_FRAME_PAUSE_MS;
}

static void mutter_on_state_changed(void* data, WINPR_ATTR_UNUSED enum pw_stream_state old,
                                    enum pw_stream_state state, const char* error)
{
	mutterOutput* output = (mutterOutput*)data;
	WINPR_ASSERT(output);

	output->streamingAt = (state == PW_STREAM_STATE_STREAMING) ? GetTickCount64() : 0;
	WLog_DBG(TAG, "stream %s%s%s", pw_stream_state_as_string(state), error ? ": " : "",
	         error ? error : "");
}

static const struct pw_stream_events mutter_stream_events = {
	PW_VERSION_STREAM_EVENTS,
	.state_changed = mutter_on_state_changed,
	.param_changed = mutter_on_param_changed,
	.process = mutter_on_process,
};

static void mutter_on_core_error(WINPR_ATTR_UNUSED void* data, uint32_t id,
                                 WINPR_ATTR_UNUSED int seq, WINPR_ATTR_UNUSED int res,
                                 const char* message)
{
	WLog_ERR(TAG, "PipeWire error on %" PRIu32 ": %s", id, message);
}

static const struct pw_core_events mutter_core_events = {
	PW_VERSION_CORE_EVENTS,
	.error = mutter_on_core_error,
};

/* Mutter ends a monitor's stream when the monitor's layout changes (its scale,
 * its rotation, its position): it removes the node, and the session goes on
 * without a picture. No D-Bus signal says so; PipeWire's registry does. */
static void mutter_on_global_remove(void* data, uint32_t id)
{
	mutterShadowSubsystem* mutter = (mutterShadowSubsystem*)data;
	WINPR_ASSERT(mutter);

	for (UINT32 i = 0; i < mutter->outputCount; i++)
	{
		mutterOutput* output = &mutter->outputs[i];
		if (output->used && output->haveNode && (id == output->nodeId))
		{
			output->haveNode = FALSE;
			output->streamGone = TRUE;
			output->streamGoneAt = GetTickCount64();
		}
	}
}

static const struct pw_registry_events mutter_registry_events = {
	PW_VERSION_REGISTRY_EVENTS,
	.global_remove = mutter_on_global_remove,
};

WINPR_ATTR_NODISCARD
static BOOL mutter_stream_connect_node(mutterShadowSubsystem* mutter, mutterOutput* output);

WINPR_ATTR_NODISCARD
static BOOL mutter_connect_stream(mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

	pw_init(nullptr, nullptr);
	mutter->loop = pw_loop_new(nullptr);
	if (!mutter->loop)
		return FALSE;
	mutter->context = pw_context_new(mutter->loop, nullptr, 0);
	if (!mutter->context)
		return FALSE;
	/* the session's PipeWire daemon, through XDG_RUNTIME_DIR */
	mutter->core = pw_context_connect(mutter->context, nullptr, 0);
	if (!mutter->core)
	{
		char buffer[128] = WINPR_C_ARRAY_INIT;
		WLog_ERR(TAG, "cannot connect to PipeWire: %s",
		         winpr_strerror(errno, buffer, sizeof(buffer)));
		return FALSE;
	}
	pw_core_add_listener(mutter->core, &mutter->coreListener, &mutter_core_events, mutter);

	mutter->registry = pw_core_get_registry(mutter->core, PW_VERSION_REGISTRY, 0);
	if (!mutter->registry)
		return FALSE;
	pw_registry_add_listener(mutter->registry, &mutter->registryListener, &mutter_registry_events,
	                         mutter);

	mutterOutput* output = &mutter->outputs[0];
	if (!mutter_stream_connect_node(mutter, output))
		return FALSE;

	/* the surface needs the stream's size before the server starts */
	const UINT64 start = GetTickCount64();
	while (!output->haveFormat)
	{
		if (GetTickCount64() - start > MUTTER_FORMAT_TIMEOUT_MS)
		{
			WLog_ERR(TAG, "the stream got no format");
			return FALSE;
		}
		pw_loop_enter(mutter->loop);
		(void)pw_loop_iterate(mutter->loop, 100);
		pw_loop_leave(mutter->loop);
	}
	return TRUE;
}

/* The most frames per second asked of Mutter: /framerate, else 60 */
WINPR_ATTR_NODISCARD
static UINT32 mutter_stream_max_rate(const mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);
	const rdpShadowServer* server = mutter->common.server;
	return (server && (server->maxFrameRate > 0)) ? server->maxFrameRate : 60;
}

/* The format the stream asks for, size being what a virtual monitor takes, at most fps frames
 * per second */
WINPR_ATTR_NODISCARD
static const struct spa_pod* mutter_stream_format(struct spa_pod_builder* b,
                                                  const struct spa_rectangle* size, UINT32 fps)
{
	const struct spa_rectangle minSize = SPA_RECTANGLE(1, 1);
	const struct spa_rectangle maxSize = SPA_RECTANGLE(8192, 8192);
	const struct spa_fraction rate = SPA_FRACTION(0, 1);
	const struct spa_fraction maxRate = SPA_FRACTION(fps, 1);
	const struct spa_fraction minRate = SPA_FRACTION(1, 1);

	WINPR_PRAGMA_DIAG_PUSH
	WINPR_PRAGMA_DIAG("-Wgnu-statement-expression-from-macro-expansion")

	/* no modifiers offered: Mutter sends frames in shared memory */
	WINPR_PRAGMA_DIAG_PUSH
	WINPR_PRAGMA_DIAG("-Wgnu-statement-expression-from-macro-expansion")
	return spa_pod_builder_add_object(
	    b, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat, SPA_FORMAT_mediaType,
	    SPA_POD_Id(SPA_MEDIA_TYPE_video), SPA_FORMAT_mediaSubtype,
	    SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw), SPA_FORMAT_VIDEO_format,
	    SPA_POD_CHOICE_ENUM_Id(3, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRx,
	                           SPA_VIDEO_FORMAT_BGRA),
	    SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(size, &minSize, &maxSize),
	    SPA_FORMAT_VIDEO_framerate, SPA_POD_Fraction(&rate), SPA_FORMAT_VIDEO_maxFramerate,
	    SPA_POD_CHOICE_RANGE_Fraction(&maxRate, &minRate, &maxRate));
	WINPR_PRAGMA_DIAG_POP
}

/* The client's scale for a virtual monitor: a Tag param, org.gnome.preferred-scale, which
 * Mutter 50 and newer take as the monitor's preferred scale (GNOME's default scale for it, also
 * when GNOME lays the monitors out again itself); older ones leave it. nullptr for none. */
static const struct spa_pod* mutter_stream_scale_tag(struct spa_pod_builder* b,
                                                     const mutterOutput* output)
{
	WINPR_ASSERT(b);
	WINPR_ASSERT(output);
	WINPR_ASSERT(output->mutter);

#if defined(MUTTER_STREAM_TAGS)
	const double scale = shadow_layout_client_scale(output->scaleFactor);
	if (!output->mutter->virtualMonitor || (scale == 1.0))
		return nullptr;

	/* g_ascii_strtod on Mutter's side: a '.' whatever the locale */
	char value[16] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(value, sizeof(value), "%" PRIu32 ".%02" PRIu32, output->scaleFactor / 100,
	                output->scaleFactor % 100);
	const struct spa_dict_item items[] = { SPA_DICT_ITEM_INIT("org.gnome.preferred-scale", value) };
	const struct spa_dict dict = SPA_DICT_INIT(items, ARRAYSIZE(items));
	struct spa_pod_frame frame = WINPR_C_ARRAY_INIT;
	spa_tag_build_start(b, &frame, SPA_PARAM_Tag, SPA_DIRECTION_INPUT);
	spa_tag_build_add_dict(b, &dict);
	return spa_tag_build_end(b, &frame);
#else
	return nullptr;
#endif
}

/* the params a virtual monitor's stream asks with: its format, and its scale when it has one */
static UINT32 mutter_stream_params(struct spa_pod_builder* b, const mutterOutput* output,
                                   const struct spa_rectangle* size, const struct spa_pod** params)
{
	WINPR_ASSERT(output);
	UINT32 n = 0;
	params[n++] = mutter_stream_format(b, size, mutter_stream_max_rate(output->mutter));
	const struct spa_pod* tag = mutter_stream_scale_tag(b, output);
	if (tag)
		params[n++] = tag;
	return n;
}

/* A new stream, connected to Mutter's node output->nodeId. Each node gets a
 * stream of its own: a stream connected again keeps its first target. */
WINPR_ATTR_NODISCARD
static BOOL mutter_stream_connect_node(mutterShadowSubsystem* mutter, mutterOutput* output)
{
	WINPR_ASSERT(mutter);
	WINPR_ASSERT(output);
	WINPR_ASSERT(mutter->core);

	if (output->stream)
		pw_stream_destroy(output->stream);
	output->stream =
	    pw_stream_new(mutter->core, "FreeRDP shadow server",
	                  pw_properties_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY,
	                                    "Capture", PW_KEY_MEDIA_ROLE, "Screen", nullptr));
	if (!output->stream)
		return FALSE;
	pw_stream_add_listener(output->stream, &output->streamListener, &mutter_stream_events, output);

	uint8_t podBuffer[1024] = WINPR_C_ARRAY_INIT;
	struct spa_pod_builder b = SPA_POD_BUILDER_INIT(podBuffer, sizeof(podBuffer));
	/* a virtual monitor takes the size the stream asks for */
	const struct spa_rectangle size = mutter->virtualMonitor
	                                      ? SPA_RECTANGLE(output->wantWidth, output->wantHeight)
	                                      : SPA_RECTANGLE(1920, 1080);
	const struct spa_pod* params[2] = WINPR_C_ARRAY_INIT;
	const UINT32 nparams = mutter_stream_params(&b, output, &size, params);

	if (pw_stream_connect(
	        output->stream, PW_DIRECTION_INPUT, output->nodeId,
	        (enum pw_stream_flags)(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS), params,
	        nparams) < 0)
	{
		WLog_ERR(TAG, "pw_stream_connect failed");
		return FALSE;
	}
	return TRUE;
}

/* Subsystem thread: ask for another size, Mutter resizes the virtual monitor and
 * mutter_on_param_changed takes it from there */
static void mutter_output_resize(mutterOutput* output, UINT32 width, UINT32 height)
{
	WINPR_ASSERT(output);

	output->wantWidth = width;
	output->wantHeight = height;
	if (!output->stream)
		return;

	uint8_t podBuffer[1024] = WINPR_C_ARRAY_INIT;
	struct spa_pod_builder b = SPA_POD_BUILDER_INIT(podBuffer, sizeof(podBuffer));
	const struct spa_rectangle size = SPA_RECTANGLE(width, height);
	const struct spa_pod* params[2] = WINPR_C_ARRAY_INIT;
	const UINT32 nparams = mutter_stream_params(&b, output, &size, params);
	if (pw_stream_update_params(output->stream, params, nparams) < 0)
		WLog_WARN(TAG, "output %" PRIu32 ": cannot ask for %" PRIu32 "x%" PRIu32, output->index,
		          width, height);
}

static void mutter_virtual_resize(mutterShadowSubsystem* mutter, UINT32 width, UINT32 height)
{
	WINPR_ASSERT(mutter);

	mutter->virtualWidth = width;
	mutter->virtualHeight = height;
	mutter_output_resize(&mutter->outputs[0], width, height);
}

/* ------------------------------------------------------------------------ */
/* several monitors: a virtual monitor per client monitor                    */
/* ------------------------------------------------------------------------ */

static UINT32 mutter_virtual_side(UINT32 side, UINT32 least);

/* GetCurrentState: the config's serial, each monitor's connector and current mode, the logical
 * monitors */
WINPR_ATTR_NODISCARD
static BOOL mutter_get_state(sd_bus* bus, uint32_t* serial, MUTTER_MODE* modes, size_t* nmodes,
                             MUTTER_LOGICAL* logical, size_t* nlogical)
{
	WINPR_ASSERT(bus);

	sd_bus_error err = SD_BUS_ERROR_NULL;
	sd_bus_message* reply = nullptr;
	uint32_t layoutMode = 1;
	const int called =
	    sd_bus_call_method(bus, DC_NAME, DC_PATH, DC_NAME, "GetCurrentState", &err, &reply, "");
	if (called < 0)
	{
		WLog_WARN(TAG, "GetCurrentState failed: %s", err.message ? err.message : strerror(-called));
		sd_bus_error_free(&err);
		return FALSE;
	}
	const BOOL parsed =
	    mutter_read_state(reply, modes, nmodes, logical, nlogical, &layoutMode, serial);
	sd_bus_message_unref(reply);
	if (!parsed)
		WLog_WARN(TAG, "GetCurrentState: unexpected reply");
	return parsed;
}

/* Before the first virtual monitor: the monitors GNOME has of its own (a desktop with a real
 * screen, or a headless GNOME started with one). A layout of ours would turn them off. */
static void mutter_note_foreign_monitors(mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

	MUTTER_MODE modes[MUTTER_SHADOW_MAX_MONITORS] = WINPR_C_ARRAY_INIT;
	MUTTER_LOGICAL logical[MUTTER_SHADOW_MAX_MONITORS] = WINPR_C_ARRAY_INIT;
	size_t nmodes = 0;
	size_t nlogical = 0;
	if (!mutter_get_state(mutter->bus, nullptr, modes, &nmodes, logical, &nlogical))
		return;

	mutter->foreignCount = 0;
	for (size_t i = 0; (i < nlogical) && (i < MUTTER_SHADOW_MAX_MONITORS); i++)
		(void)_snprintf(mutter->foreign[mutter->foreignCount++], MUTTER_SHADOW_CONNECTOR_SIZE, "%s",
		                logical[i].connector);
	mutter->foreignKnown = TRUE;
	if (mutter->foreignCount > 0)
		WLog_INFO(TAG,
		          "GNOME has %" PRIu32 " monitor(s) of its own (%s ...): it keeps its layout with "
		          "the virtual monitors",
		          mutter->foreignCount, mutter->foreign[0]);
}

/* Subsystem thread: how many virtual monitors the session has, for the client threads */
static void mutter_note_outputs_in_use(mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

	LONG used = 0;
	for (UINT32 k = 0; k < MUTTER_SHADOW_MAX_MONITORS; k++)
	{
		if (mutter->outputs[k].used)
			used++;
	}
	const LONG before = InterlockedExchange(&mutter->outputsInUse, used);
	if (before != used)
		WLog_DBG(TAG, "%" PRId32 " virtual monitor(s), %" PRId32 " before", used, before);
}

static void mutter_output_stop(mutterShadowSubsystem* mutter, mutterOutput* output)
{
	WINPR_ASSERT(mutter);
	WINPR_ASSERT(output);

	if (mutter->bus && output->streamPath)
		(void)sd_bus_call_method(mutter->bus, SC_NAME, output->streamPath, SC_STREAM_IFACE, "Stop",
		                         nullptr, nullptr, "");
	if (output->stream)
		pw_stream_destroy(output->stream);
	output->stream = nullptr;
	output->streamAddedSlot = sd_bus_slot_unref(output->streamAddedSlot);
	free(output->streamPath);
	output->streamPath = nullptr;

	EnterCriticalSection(&mutter->eiLock);
	free(output->mappingId);
	output->mappingId = nullptr;
	output->used = FALSE;
	output->haveFormat = FALSE;
	LeaveCriticalSection(&mutter->eiLock);

	output->haveNode = FALSE;
	output->awaitNode = FALSE;
	output->reconnect = FALSE;
	output->streamGone = FALSE;
	output->connector[0] = '\0';
	mutter_note_outputs_in_use(mutter);
	if (mutter->virtualMonitor)
		WLog_INFO(TAG, "output %" PRIu32 ": its virtual monitor is gone", output->index);
	else
		WLog_INFO(TAG, "output %" PRIu32 ": no longer records %s", output->index,
		          mutter->connectors[MIN(output->monitor, MUTTER_SHADOW_MAX_MONITORS - 1)]);
}

/* A new virtual monitor in the running session; its PipeWire node comes later and the
 * subsystem thread connects to it (output->reconnect) */
WINPR_ATTR_NODISCARD
static BOOL mutter_output_start(mutterShadowSubsystem* mutter, mutterOutput* output, UINT32 width,
                                UINT32 height)
{
	WINPR_ASSERT(mutter);
	WINPR_ASSERT(output);

	output->wantWidth = width;
	output->wantHeight = height;
	output->haveNode = FALSE;
	output->reconnect = FALSE;
	output->streamGone = FALSE;
	output->fullPaint = TRUE;
	output->connector[0] = '\0';
	output->createdSeq = ++mutter->outputSeq;
	EnterCriticalSection(&mutter->eiLock);
	output->used = TRUE;
	output->haveFormat = FALSE;
	LeaveCriticalSection(&mutter->eiLock);
	mutter_note_outputs_in_use(mutter);

	/* a virtual monitor of its own, or one of GNOME's by its connector */
	const char* connector =
	    mutter->virtualMonitor
	        ? ""
	        : mutter->connectors[MIN(output->monitor, MUTTER_SHADOW_MAX_MONITORS - 1)];
	if (!mutter_record_monitor(mutter, output, connector))
	{
		mutter_output_stop(mutter, output);
		return FALSE;
	}
	output->awaitNode = TRUE;

	sd_bus_error err = SD_BUS_ERROR_NULL;
	const int started = sd_bus_call_method(mutter->bus, SC_NAME, output->streamPath,
	                                       SC_STREAM_IFACE, "Start", &err, nullptr, "");
	if (started < 0)
	{
		WLog_WARN(TAG, "output %" PRIu32 ": ScreenCast.Stream.Start failed: %s", output->index,
		          err.message ? err.message : strerror(-started));
		sd_bus_error_free(&err);
		mutter_output_stop(mutter, output);
		return FALSE;
	}
	sd_bus_error_free(&err);
	if (mutter->virtualMonitor)
		WLog_INFO(TAG,
		          "output %" PRIu32 ": a virtual monitor of %" PRIu32 "x%" PRIu32 " at %" PRId32
		          ",%" PRId32 "%s",
		          output->index, width, height, output->x, output->y,
		          output->primary ? ", primary" : "");
	else
		WLog_INFO(TAG, "output %" PRIu32 ": records %s", output->index, connector);
	return TRUE;
}

/* ------------------------------------------------------------------------ */
/* the last layout, for the next server                                      */
/* ------------------------------------------------------------------------ */

/* A server started again (an update replaced it, GNOME restarted) would begin on one monitor of
 * the default size until a client sends its own, ~5 s later, and GNOME moves every window onto
 * that one monitor and back. The last client's layout stays in the user's runtime directory (it
 * goes with the user's last session), and the next server begins with it. */
#define MUTTER_LAYOUT_FILE "freerdp-shadow-mutter-layout"
#define MUTTER_LAYOUT_FILE_SIZE 2048

WINPR_ATTR_NODISCARD
static BOOL mutter_layout_file(char* path, size_t size, const char* suffix)
{
	WINPR_ASSERT(path);
	WINPR_ASSERT(suffix);

	// NOLINTNEXTLINE(concurrency-mt-unsafe)
	const char* dir = getenv("XDG_RUNTIME_DIR");
	if (!dir || (dir[0] != '/'))
		return FALSE;
	const int n = snprintf(path, size, "%s/" MUTTER_LAYOUT_FILE "%s", dir, suffix);
	return (n > 0) && ((size_t)n < size);
}

/* The GNOME Shell this server shares: the bus name and process of its remote desktop service.
 * A new GNOME session (a logout and a login, GNOME Shell started again) has others; a server
 * started again in the same session has the same. */
static void mutter_note_shell(mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

	mutter->shell[0] = '\0';
	sd_bus_creds* creds = nullptr;
	const char* unique = nullptr;
	pid_t pid = 0;
	if ((sd_bus_get_name_creds(mutter->bus, RD_NAME, SD_BUS_CREDS_UNIQUE_NAME | SD_BUS_CREDS_PID,
	                           &creds) >= 0) &&
	    (sd_bus_creds_get_unique_name(creds, &unique) >= 0) &&
	    (sd_bus_creds_get_pid(creds, &pid) >= 0) && unique)
		(void)_snprintf(mutter->shell, sizeof(mutter->shell), "%s %" PRId32, unique, (INT32)pid);
	sd_bus_creds_unref(creds);
	if (!mutter->shell[0])
		WLog_WARN(TAG, "no owner of %s: the next server begins without this layout", RD_NAME);
}

/* Subsystem thread: the layout GNOME was given, for the next server of the same GNOME session
 * (no file, no harm) */
static void mutter_layout_save(const char* shell, const rdpMonitor* monitors, UINT32 count)
{
	WINPR_ASSERT(shell);

	char text[MUTTER_LAYOUT_FILE_SIZE] = WINPR_C_ARRAY_INIT;
	char path[PATH_MAX] = WINPR_C_ARRAY_INIT;
	char temp[PATH_MAX] = WINPR_C_ARRAY_INIT;
	if (!shadow_layout_format_owned(shell, monitors, count, text, sizeof(text)) ||
	    !mutter_layout_file(path, sizeof(path), "") ||
	    !mutter_layout_file(temp, sizeof(temp), ".new"))
		return;

	const int fd = open(temp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd < 0)
	{
		WLog_DBG(TAG, "the layout for the next server: %s: %s", temp, strerror(errno));
		return;
	}
	const size_t length = strlen(text);
	const ssize_t written = write(fd, text, length);
	const BOOL closed = (close(fd) == 0);
	if ((written < 0) || ((size_t)written != length) || !closed || (rename(temp, path) != 0))
	{
		WLog_DBG(TAG, "the layout for the next server: cannot write %s", path);
		(void)unlink(temp);
	}
}

/* The last client's layout, when there is one, it is whole and it was given to this GNOME session:
 * a new session begins with its client's own monitors, so a user who moved to one screen gets
 * one screen at the next login (a client with fewer monitors keeps the session's, see
 * mutter_apply_layout) */
WINPR_ATTR_NODISCARD
static BOOL mutter_layout_load(const char* shell, MUTTER_LAYOUT* layout)
{
	WINPR_ASSERT(shell);
	WINPR_ASSERT(layout);

	char path[PATH_MAX] = WINPR_C_ARRAY_INIT;
	if (!mutter_layout_file(path, sizeof(path), ""))
		return FALSE;
	const int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0)
		return FALSE;
	char text[MUTTER_LAYOUT_FILE_SIZE] = WINPR_C_ARRAY_INIT;
	const ssize_t got = read(fd, text, sizeof(text) - 1);
	(void)close(fd);
	if (got <= 0)
		return FALSE;
	text[got] = '\0';

	const char* mine = shadow_layout_owned(text, shell);
	if (!mine)
	{
		WLog_INFO(TAG, "the last client's layout was another GNOME session's: the server begins "
		               "with its default size");
		return FALSE;
	}
	UINT32 count = 0;
	if (!shadow_layout_parse(mine, layout->monitors,
	                         MIN(MUTTER_SHADOW_MAX_MONITORS, SHADOW_LAYOUT_FILE_MAX_MONITORS),
	                         &count))
	{
		WLog_WARN(TAG, "%s is not a layout: the server begins with its default size", path);
		return FALSE;
	}
	layout->count = count;
	return TRUE;
}

/* Subsystem thread: a virtual monitor per client monitor. A new layout keeps the output of each
 * monitor that stays (by size and place), resizes one that changed, stops the ones that went
 * away and starts one for each new monitor; any output may hold the client's primary (in a
 * remote desktop session a stopped stream ends only itself, not the session). The rects move
 * into the desktop (no negative positions), each output copies to its rect. */
static void mutter_apply_layout(mutterShadowSubsystem* mutter, const MUTTER_LAYOUT* layout)
{
	WINPR_ASSERT(mutter);
	WINPR_ASSERT(layout);

	if (!mutter->virtualMonitor || (layout->count == 0))
		return;
	const UINT32 count = MIN(layout->count, MUTTER_SHADOW_MAX_MONITORS);

	for (UINT32 i = 0; i < count; i++)
	{
		const rdpMonitor* m = &layout->monitors[i];
		WLog_INFO(TAG,
		          "the client's monitor %" PRIu32 ": %" PRId32 "x%" PRId32 " at %" PRId32
		          ",%" PRId32 " scale %" PRIu32 "%%%s",
		          i, m->width, m->height, m->x, m->y, m->attributes.desktopScaleFactor,
		          m->is_primary ? ", primary" : "");
	}

	/* A client with fewer monitors (a laptop on its own, one window) leaves the session's
	 * monitors as they are and shows them scaled: a virtual monitor stopped here would take its
	 * windows to the primary for good, since the one made again later is new to GNOME (a new
	 * serial), and no window goes back to it. */
	const LONG inUse = InterlockedCompareExchange(&mutter->outputsInUse, 0, 0);
	if (mutter->keepMonitors && (inUse > 1) && (count < (UINT32)inUse))
	{
		if (!layout->follow)
		{
			WLog_INFO(TAG,
			          "the client's layout: %" PRIu32 " monitor(s) for the session's %" PRId32
			          ": they all stay, the client shows them scaled (" MUTTER_KEEP_MONITORS_ENV
			          "=0 follows the client)",
			          count, inUse);
			return;
		}
		/* a screen the user unplugged while connected: like a monitor taken off a desktop,
		 * its windows go to the others */
		WLog_INFO(TAG,
		          "the client's layout: a screen of its own unplugged, %" PRIu32
		          " monitor(s): the session follows",
		          count);
	}

	UINT32 primary = 0;
	for (UINT32 i = 0; i < count; i++)
	{
		if (layout->monitors[i].is_primary)
		{
			primary = i;
			break;
		}
	}

	INT32 minX = INT32_MAX;
	INT32 minY = INT32_MAX;
	for (UINT32 i = 0; i < count; i++)
	{
		minX = MIN(minX, layout->monitors[i].x);
		minY = MIN(minY, layout->monitors[i].y);
	}

	/* each monitor that stays keeps its output, its virtual monitor (its windows) and its
	 * stream; one that went away is the one stopped (shadow_layout_match_slots) */
	SHADOW_LAYOUT_SLOT slots[MUTTER_SHADOW_MAX_MONITORS] = WINPR_C_ARRAY_INIT;
	SHADOW_LAYOUT_SLOT wanted[MUTTER_SHADOW_MAX_MONITORS] = WINPR_C_ARRAY_INIT;
	UINT32 oldPrimary = MUTTER_SHADOW_MAX_MONITORS;
	for (UINT32 k = 0; k < MUTTER_SHADOW_MAX_MONITORS; k++)
	{
		const mutterOutput* output = &mutter->outputs[k];
		const BOOL used = (k < mutter->outputCount) && output->used;
		slots[k] = (SHADOW_LAYOUT_SLOT){ .x = output->x,
			                             .y = output->y,
			                             .width = output->wantWidth,
			                             .height = output->wantHeight,
			                             .used = used };
		if (used && output->primary && (oldPrimary == MUTTER_SHADOW_MAX_MONITORS))
			oldPrimary = k;
	}
	for (UINT32 i = 0; i < count; i++)
	{
		const rdpMonitor* m = &layout->monitors[i];
		wanted[i] =
		    (SHADOW_LAYOUT_SLOT){ .x = m->x - minX,
			                      .y = m->y - minY,
			                      .width = mutter_virtual_side((UINT32)MAX(m->width, 0), 320),
			                      .height = mutter_virtual_side((UINT32)MAX(m->height, 0), 200),
			                      .used = TRUE };
	}
	UINT32 slotOf[MUTTER_SHADOW_MAX_MONITORS] = WINPR_C_ARRAY_INIT;
	if (!shadow_layout_match_slots(slots, MUTTER_SHADOW_MAX_MONITORS, oldPrimary, wanted, count,
	                               primary, slotOf))
	{
		WLog_WARN(TAG, "the client's layout: no output for each of its %" PRIu32 " monitor(s)",
		          count);
		return;
	}
	BOOL kept[MUTTER_SHADOW_MAX_MONITORS] = WINPR_C_ARRAY_INIT;
	for (UINT32 i = 0; i < count; i++)
		kept[slotOf[i]] = TRUE;

	/* the layout the session has already (a reconnect, or the layout PDU that follows the
	 * connect): nothing to stop, start, resize or move; only GNOME's side is checked */
	BOOL changed = FALSE;
	BOOL anyScale = FALSE;
	for (UINT32 k = 0; k < MUTTER_SHADOW_MAX_MONITORS; k++)
		changed |= (slots[k].used && !kept[k]);
	for (UINT32 i = 0; i < count; i++)
	{
		const mutterOutput* output = &mutter->outputs[slotOf[i]];
		const double scale =
		    shadow_layout_client_scale(layout->monitors[i].attributes.desktopScaleFactor);
		anyScale |= (scale != 1.0);
		changed |= !output->used || (output->x != wanted[i].x) || (output->y != wanted[i].y) ||
		           (!output->primary != (i != primary)) || (output->wantWidth != wanted[i].width) ||
		           (output->wantHeight != wanted[i].height) ||
		           (scale != shadow_layout_client_scale(output->scaleFactor));
	}
	if (!changed)
	{
		if ((count > 1) || anyScale)
		{
			mutter->layoutPending = TRUE;
			mutter->layoutAt = GetTickCount64();
		}
		for (UINT32 i = 0; i < count; i++)
			WLog_INFO(TAG, "output %" PRIu32 ": kept for the client's monitor %" PRIu32, slotOf[i],
			          i);
		WLog_INFO(TAG, "the client's layout: the session's already, every output kept");
		return;
	}
	mutter_release_pointer_buttons(mutter);

	/* the client threads map the pointer with the outputs' places */
	EnterCriticalSection(&mutter->eiLock);
	for (UINT32 i = 0; i < count; i++)
	{
		mutterOutput* output = &mutter->outputs[slotOf[i]];
		output->x = wanted[i].x;
		output->y = wanted[i].y;
		output->primary = (i == primary);
	}
	LeaveCriticalSection(&mutter->eiLock);

	/* the monitors that went away first: Mutter moves their windows to the others */
	for (UINT32 k = 0; k < MUTTER_SHADOW_MAX_MONITORS; k++)
	{
		if (slots[k].used && !kept[k])
			mutter_output_stop(mutter, &mutter->outputs[k]);
	}
	UINT32 last = 0;
	BOOL scaled = FALSE;
	for (UINT32 i = 0; i < count; i++)
	{
		mutterOutput* output = &mutter->outputs[slotOf[i]];
		const UINT32 width = wanted[i].width;
		const UINT32 height = wanted[i].height;
		/* a new scale goes with the stream's params (mutter_stream_scale_tag) */
		const UINT32 scaleFactor = layout->monitors[i].attributes.desktopScaleFactor;
		const BOOL rescaled = output->used && (shadow_layout_client_scale(scaleFactor) !=
		                                       shadow_layout_client_scale(output->scaleFactor));
		output->scaleFactor = scaleFactor;
		scaled |= (shadow_layout_client_scale(scaleFactor) != 1.0);
		if (!output->used)
		{
			if (!mutter_output_start(mutter, output, width, height))
				WLog_WARN(TAG, "output %" PRIu32 ": no virtual monitor for the client's monitor",
				          output->index);
		}
		else if ((width != output->wantWidth) || (height != output->wantHeight) || rescaled)
			mutter_output_resize(output, width, height);
		else
			WLog_INFO(TAG, "output %" PRIu32 ": kept for the client's monitor %" PRIu32,
			          output->index, i);
		if (i == primary)
		{
			mutter->virtualWidth = width;
			mutter->virtualHeight = height;
		}
		last = MAX(last, slotOf[i] + 1);
	}
	mutter->outputCount = last;

	/* the outputs may have moved: the desktop, the clients' size and a whole picture; the
	 * monitors may have changed in a desktop of the same size, and the clients get them too (the
	 * screen counts a new layout version only for a change) */
	const BOOL resized = mutter_update_desktop(mutter);
	if (resized || ((mutter->width > 0) && (mutter->height > 0)))
	{
		mutter_set_monitor_size(mutter);
		if (mutter->common.server && !shadow_screen_resize(mutter->common.server->screen))
			WLog_ERR(TAG, "cannot resize the screen to %" PRIu32 "x%" PRIu32, mutter->width,
			         mutter->height);
	}
	for (UINT32 k = 0; k < mutter->outputCount; k++)
		mutter->outputs[k].fullPaint = TRUE;

	/* GNOME gets the layout for several monitors, or for one with a scale */
	if ((count > 1) || scaled)
		mutter->layoutPending = TRUE;
	mutter->layoutAt = GetTickCount64();
	mutter_note_outputs_in_use(mutter);
	WLog_INFO(TAG, "the client's layout: %" PRIu32 " monitor(s), its primary is output %" PRIu32,
	          count, slotOf[primary]);
	mutter_layout_save(mutter->shell, layout->monitors, count);
}

/* the number in Meta-<n>, or a large one */
static UINT32 mutter_meta_number(const char* connector)
{
	WINPR_ASSERT(connector);
	if (strncmp(connector, "Meta-", 5) != 0)
		return UINT32_MAX;
	return (UINT32)strtoul(&connector[5], nullptr, 10);
}

/* the monitors of one ApplyMonitorsConfig (mutter_monitors_config_call) */
typedef struct
{
	mutterShadowSubsystem* mutter;
	uint32_t serial;
	UINT32 count;
	const mutterOutput* outputs[MUTTER_SHADOW_MAX_MONITORS];
	const char* modeIds[MUTTER_SHADOW_MAX_MONITORS];
	/* GNOME's layout before the call (GetCurrentState of the same serial) */
	const MUTTER_LOGICAL* current;
	size_t ncurrent;
	BOOL same; /* GNOME had the layout already: nothing was sent */
} MUTTER_CONFIG_CALL;

/* DisplayConfig.ApplyMonitorsConfig for this session only: method 0 verifies, 1 applies (as
 * temporary); a SHADOW_LAYOUT_CONFIG_FN */
WINPR_ATTR_NODISCARD
static BOOL mutter_monitors_config_call(void* context, UINT32 method, const INT32* x,
                                        const INT32* y, const double* scales, UINT32 count)
{
	MUTTER_CONFIG_CALL* config = context;
	WINPR_ASSERT(config);
	WINPR_ASSERT(config->mutter);
	WINPR_ASSERT(count == config->count);
	mutterShadowSubsystem* mutter = config->mutter;

	/* GNOME has this layout already: a new ApplyMonitorsConfig would only rebuild its logical
	 * monitors and swap the input devices (a client sends the same layout at its connect and
	 * again with its first layout PDU, and every reconnect sends it once more) */
	SHADOW_LAYOUT_LOGICAL current[MUTTER_SHADOW_MAX_MONITORS] = WINPR_C_ARRAY_INIT;
	SHADOW_LAYOUT_LOGICAL wanted[MUTTER_SHADOW_MAX_MONITORS] = WINPR_C_ARRAY_INIT;
	const UINT32 ncurrent = (UINT32)MIN(config->ncurrent, MUTTER_SHADOW_MAX_MONITORS);
	for (UINT32 i = 0; i < ncurrent; i++)
	{
		const MUTTER_LOGICAL* l = &config->current[i];
		current[i] = (SHADOW_LAYOUT_LOGICAL){ .connector = l->connector,
			                                  .x = l->x,
			                                  .y = l->y,
			                                  .scale = l->scale,
			                                  .transform = l->transform,
			                                  .primary = (l->primary != 0) };
	}
	for (UINT32 i = 0; (i < count) && (i < MUTTER_SHADOW_MAX_MONITORS); i++)
		wanted[i] = (SHADOW_LAYOUT_LOGICAL){ .connector = config->outputs[i]->connector,
			                                 .x = x[i],
			                                 .y = y[i],
			                                 .scale = scales[i],
			                                 .transform = 0,
			                                 .primary = config->outputs[i]->primary };
	if ((count <= MUTTER_SHADOW_MAX_MONITORS) &&
	    shadow_layout_config_same(current, ncurrent, wanted, count))
	{
		config->same = TRUE;
		return TRUE;
	}

	sd_bus_message* call = nullptr;
	sd_bus_message* reply = nullptr;
	sd_bus_error err = SD_BUS_ERROR_NULL;
	BOOL ok = (sd_bus_message_new_method_call(mutter->bus, &call, DC_NAME, DC_PATH, DC_NAME,
	                                          "ApplyMonitorsConfig") >= 0) &&
	          (sd_bus_message_append(call, "uu", config->serial, (uint32_t)method) >= 0) &&
	          (sd_bus_message_open_container(call, 'a', "(iiduba(ssa{sv}))") >= 0);
	for (UINT32 i = 0; ok && (i < count); i++)
	{
		const mutterOutput* output = config->outputs[i];
		ok = (sd_bus_message_open_container(call, 'r', "iiduba(ssa{sv})") >= 0) &&
		     (sd_bus_message_append(call, "iidub", x[i], y[i], scales[i], (uint32_t)0,
		                            output->primary ? 1 : 0) >= 0) &&
		     (sd_bus_message_open_container(call, 'a', "(ssa{sv})") >= 0) &&
		     (sd_bus_message_open_container(call, 'r', "ssa{sv}") >= 0) &&
		     (sd_bus_message_append(call, "ss", output->connector, config->modeIds[i]) >= 0) &&
		     (sd_bus_message_open_container(call, 'a', "{sv}") >= 0) &&
		     (sd_bus_message_close_container(call) >= 0) &&
		     (sd_bus_message_close_container(call) >= 0) &&
		     (sd_bus_message_close_container(call) >= 0) &&
		     (sd_bus_message_close_container(call) >= 0);
	}
	ok = ok && (sd_bus_message_close_container(call) >= 0) &&
	     (sd_bus_message_open_container(call, 'a', "{sv}") >= 0) &&
	     (sd_bus_message_close_container(call) >= 0);
	if (!ok)
	{
		WLog_WARN(TAG, "GNOME's layout: cannot build ApplyMonitorsConfig");
		sd_bus_message_unref(call);
		return FALSE;
	}
	const int applied = sd_bus_call(mutter->bus, call, 0, &err, &reply);
	if (applied < 0)
		WLog_WARN(TAG, "ApplyMonitorsConfig (%s) failed: %s", (method == 0) ? "verify" : "apply",
		          err.message ? err.message : strerror(-applied));
	else if (method != 0)
	{
		for (UINT32 i = 0; i < count; i++)
		{
			const mutterOutput* output = config->outputs[i];
			WLog_INFO(TAG,
			          "GNOME's monitor %s is output %" PRIu32 ": %" PRIu32 "x%" PRIu32
			          " at %" PRId32 ",%" PRId32 " scale %.2f%s",
			          output->connector, output->index, output->width, output->height, x[i], y[i],
			          scales[i], output->primary ? ", primary" : "");
		}
	}
	sd_bus_error_free(&err);
	sd_bus_message_unref(reply);
	sd_bus_message_unref(call);
	return applied >= 0;
}

/* Subsystem thread, once the outputs have their streams: GNOME gets the client's layout, each
 * virtual monitor at its place and the client's primary as its primary (the top bar), for this
 * session only (method 1, temporary) */
static void mutter_apply_monitors_config(mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

	mutter->layoutPending = FALSE;
	if (!mutter->foreignKnown || (mutter->foreignCount > 0))
		return;
	mutter_release_pointer_buttons(mutter);

	uint32_t serial = 0;
	MUTTER_MODE modes[MUTTER_SHADOW_MAX_MONITORS] = WINPR_C_ARRAY_INIT;
	MUTTER_LOGICAL logical[MUTTER_SHADOW_MAX_MONITORS] = WINPR_C_ARRAY_INIT;
	size_t nmodes = 0;
	size_t nlogical = 0;
	if (!mutter_get_state(mutter->bus, &serial, modes, &nmodes, logical, &nlogical))
		return;

	/* each output's monitor: the ones it had if they are still there; for the others the
	 * monitors nobody has, Meta-<n> counting up as they were made, of the same size */
	BOOL taken[MUTTER_SHADOW_MAX_MONITORS] = WINPR_C_ARRAY_INIT;
	for (UINT32 k = 0; k < mutter->outputCount; k++)
	{
		mutterOutput* output = &mutter->outputs[k];
		BOOL found = FALSE;
		for (size_t m = 0; output->used && output->connector[0] && (m < nmodes); m++)
		{
			if (strcmp(modes[m].connector, output->connector) == 0)
			{
				taken[m] = TRUE;
				found = TRUE;
			}
		}
		if (!found)
			output->connector[0] = '\0';
	}
	for (;;)
	{
		mutterOutput* next = nullptr;
		for (UINT32 k = 0; k < mutter->outputCount; k++)
		{
			mutterOutput* output = &mutter->outputs[k];
			if (output->used && output->haveFormat && !output->connector[0] &&
			    (!next || (output->createdSeq < next->createdSeq)))
				next = output;
		}
		if (!next)
			break;
		size_t best = SIZE_MAX;
		for (int sameSize = 1; (sameSize >= 0) && (best == SIZE_MAX); sameSize--)
		{
			for (size_t m = 0; m < nmodes; m++)
			{
				if (taken[m] || (mutter_meta_number(modes[m].connector) == UINT32_MAX))
					continue;
				if (sameSize && (((UINT32)modes[m].width != next->width) ||
				                 ((UINT32)modes[m].height != next->height)))
					continue;
				if ((best == SIZE_MAX) || (mutter_meta_number(modes[m].connector) <
				                           mutter_meta_number(modes[best].connector)))
					best = m;
			}
		}
		if (best == SIZE_MAX)
		{
			WLog_WARN(TAG, "output %" PRIu32 ": no monitor of GNOME's is its", next->index);
			next->connector[0] = '-';
			next->connector[1] = '\0';
			continue;
		}
		taken[best] = TRUE;
		(void)_snprintf(next->connector, sizeof(next->connector), "%s", modes[best].connector);
	}

	/* GNOME's positions: the client's, with gaps and overlaps of a few pixels closed */
	INT32 gx[MUTTER_SHADOW_MAX_MONITORS] = WINPR_C_ARRAY_INIT;
	INT32 gy[MUTTER_SHADOW_MAX_MONITORS] = WINPR_C_ARRAY_INIT;
	for (UINT32 k = 0; k < mutter->outputCount; k++)
	{
		gx[k] = mutter->outputs[k].x;
		gy[k] = mutter->outputs[k].y;
	}
	for (UINT32 a = 0; a < mutter->outputCount; a++)
	{
		const mutterOutput* oa = &mutter->outputs[a];
		if (abs(gx[a]) <= MUTTER_LAYOUT_SNAP)
			gx[a] = 0;
		if (abs(gy[a]) <= MUTTER_LAYOUT_SNAP)
			gy[a] = 0;
		for (UINT32 b = 0; b < mutter->outputCount; b++)
		{
			const mutterOutput* ob = &mutter->outputs[b];
			if ((a == b) || !oa->used || !ob->used)
				continue;
			const BOOL rowsMeet =
			    (oa->y < ob->y + (INT32)ob->height) && (ob->y < oa->y + (INT32)oa->height);
			const BOOL colsMeet =
			    (oa->x < ob->x + (INT32)ob->width) && (ob->x < oa->x + (INT32)oa->width);
			const INT32 right = gx[b] + (INT32)ob->width;
			const INT32 bottom = gy[b] + (INT32)ob->height;
			if (rowsMeet && (gx[a] != right) && (abs(gx[a] - right) <= MUTTER_LAYOUT_SNAP))
				gx[a] = right;
			if (colsMeet && (gy[a] != bottom) && (abs(gy[a] - bottom) <= MUTTER_LAYOUT_SNAP))
				gy[a] = bottom;
		}
	}

	/* each output GNOME has a monitor for, at its place in pixels, at the scale GNOME takes
	 * nearest to the client's */
	MUTTER_CONFIG_CALL config = {
		.mutter = mutter, .serial = serial, .current = logical, .ncurrent = nlogical
	};
	SHADOW_LAYOUT_SLOT rects[MUTTER_SHADOW_MAX_MONITORS] = WINPR_C_ARRAY_INIT;
	double scales[MUTTER_SHADOW_MAX_MONITORS] = WINPR_C_ARRAY_INIT;
	for (UINT32 k = 0; k < mutter->outputCount; k++)
	{
		const mutterOutput* output = &mutter->outputs[k];
		const MUTTER_MODE* mode = nullptr;
		for (size_t m = 0; m < nmodes; m++)
		{
			if (strcmp(modes[m].connector, output->connector) == 0)
				mode = &modes[m];
		}
		if (!output->used || !mode || !mode->modeId[0])
			continue;
		const UINT32 n = config.count++;
		config.outputs[n] = output;
		config.modeIds[n] = mode->modeId;
		rects[n] = (SHADOW_LAYOUT_SLOT){
			.x = gx[k], .y = gy[k], .width = output->width, .height = output->height, .used = TRUE
		};
		scales[n] = shadow_layout_closest_scale(shadow_layout_client_scale(output->scaleFactor),
		                                        mode->scales, mode->nscales);
	}
	if (config.count == 0)
	{
		WLog_WARN(TAG, "GNOME's layout: nothing to give");
		return;
	}
	/* GNOME takes only the scales that give its monitor a whole logical size (150 % of 2560x1600
	 * is not one): say so, or the client's 150 % and GNOME's 1.33 look like a mistake */
	for (UINT32 n = 0; n < config.count; n++)
	{
		const mutterOutput* output = config.outputs[n];
		const double want = shadow_layout_client_scale(output->scaleFactor);
		const double diff = (scales[n] > want) ? (scales[n] - want) : (want - scales[n]);
		if (diff > 0.005)
			WLog_INFO(TAG,
			          "output %" PRIu32 ": the client asks for scale %.2f; GNOME has none for "
			          "%" PRIu32 "x%" PRIu32 ", its nearest is %.2f",
			          output->index, want, output->width, output->height, scales[n]);
	}
	const SHADOW_LAYOUT_CONFIG_RESULT result = shadow_layout_apply_config(
	    mutter_monitors_config_call, &config, rects, scales, config.count);
	if (config.same)
	{
		for (UINT32 n = 0; n < config.count; n++)
		{
			const mutterOutput* output = config.outputs[n];
			WLog_INFO(TAG,
			          "GNOME's monitor %s is output %" PRIu32 ": %" PRIu32 "x%" PRIu32
			          " at %" PRId32 ",%" PRId32 " scale %.2f%s, as it was",
			          output->connector, output->index, output->width, output->height, rects[n].x,
			          rects[n].y, scales[n], output->primary ? ", primary" : "");
		}
		WLog_INFO(TAG, "GNOME's layout is the client's already: nothing applied");
		return;
	}
	switch (result)
	{
		case SHADOW_LAYOUT_CONFIG_SCALED:
			WLog_INFO(TAG, "GNOME's layout: the client's scales");
			break;
		case SHADOW_LAYOUT_CONFIG_FALLBACK:
			WLog_WARN(TAG, "GNOME's layout: the client's scales refused, every monitor at 1.0");
			break;
		case SHADOW_LAYOUT_CONFIG_PLAIN:
			break;
		case SHADOW_LAYOUT_CONFIG_FAILED:
		default:
			WLog_WARN(TAG, "GNOME's layout: not applied");
			break;
	}
}

/* the layout for GNOME waits for every output's stream, a while at most */
static BOOL mutter_layout_ready(const mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

	if (GetTickCount64() - mutter->layoutAt >= MUTTER_LAYOUT_WAIT_MS)
		return TRUE;
	for (UINT32 k = 0; k < mutter->outputCount; k++)
	{
		const mutterOutput* output = &mutter->outputs[k];
		/* a resized output keeps its old format until the new one comes: GNOME's monitors
		 * would be placed with the sizes they are leaving */
		if (output->used && (!output->haveFormat || (output->width != output->wantWidth) ||
		                     (output->height != output->wantHeight)))
			return FALSE;
	}
	return TRUE;
}

static void mutter_layout_message_free(wMessage* message)
{
	WINPR_ASSERT(message);
	free(message->context);
	message->context = nullptr;
}

/* ------------------------------------------------------------------------ */
/* sound                                                                     */
/* ------------------------------------------------------------------------ */

/* ------------------------------------------------------------------------ */
/* libei                                                                     */
/* ------------------------------------------------------------------------ */

/* a libei device and its regions, at debug level */
static void mutter_log_ei_device(const char* what, struct ei_device* dev)
{
	if (!dev || !WLog_IsLevelActive(WLog_Get(TAG), WLOG_DEBUG))
		return;
	char regions[512] = WINPR_C_ARRAY_INIT;
	size_t used = 0;
	for (size_t index = 0; used < sizeof(regions) - 64; index++)
	{
		struct ei_region* r = ei_device_get_region(dev, index);
		if (!r)
			break;
		const char* id = ei_region_get_mapping_id(r);
		const int n =
		    _snprintf(&regions[used], sizeof(regions) - used,
		              "%s[%.8s %" PRIu32 ",%" PRIu32 " %" PRIu32 "x%" PRIu32 "]", index ? " " : "",
		              id ? id : "-", ei_region_get_x(r), ei_region_get_y(r), ei_region_get_width(r),
		              ei_region_get_height(r));
		if (n < 0)
			break;
		used += (size_t)n;
	}
	WLog_DBG(TAG, "libei %s %p '%s': %s", what, (void*)dev, ei_device_get_name(dev),
	         used ? regions : "no regions");
}

/* Mutter gives a new keyboard with each new keymap, and a new pointer when the monitors change. The
 * old device lives on in Mutter with what was pressed on it, and GNOME counts a key over all of the
 * seat's devices: neither a release nor another press on the new device brings it up. Closing the
 * libei connection does, GNOME then releases what all of its devices hold. */

/* Under eiLock: an event waits outside ei_dispatch: what was sent last could not be sent, and libei
 * closed the connection within that call. Nothing else of libei's tells. (While the events are
 * processed others may wait too.) */
WINPR_ATTR_NODISCARD
static BOOL mutter_ei_closed(const mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

	struct ei_event* e = ei_peek_event(mutter->ei);
	const BOOL closed = (e != nullptr);
	ei_event_unref(e);
	return closed;
}

/* Under eiLock: GNOME is asked to say when it has the releases sent so far. Not over a connection
 * that just closed: libei's other calls do nothing then, its ei_ping() reads a null pointer. While
 * other events wait it is not asked yet, mutter_process_ei_events() does it after them. */
static void mutter_ask_releases(mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

#if defined(WITH_LIBEI_PING)
	mutterRelease* releases[] = { &mutter->keyRelease, &mutter->buttonRelease };
	for (size_t i = 0; i < ARRAYSIZE(releases); i++)
	{
		if (!releases[i]->ask)
			continue;
		if (!mutter->ei || mutter->inputGone || mutter_ei_closed(mutter))
			return;
		struct ei_ping* ping = ei_new_ping(mutter->ei);
		if (!ping)
			return;
		releases[i]->ask = FALSE;
		releases[i]->ping = ei_ping_get_id(ping);
		ei_ping(ping);
		ei_ping_unref(ping);
	}
#endif
}

/* under eiLock: GNOME gets a release, and is asked to say when it has it */
static void mutter_confirm_release(mutterShadowSubsystem* mutter, mutterRelease* release)
{
	WINPR_ASSERT(mutter);
	WINPR_ASSERT(release);

	release->at = GetTickCount64();
	release->ping = 0; /* an older answer says nothing about this release */
	release->ask = TRUE;
	mutter_ask_releases(mutter);
}

static BOOL mutter_release_waits(const mutterRelease* release)
{
	WINPR_ASSERT(release);
	return release->at && (GetTickCount64() - release->at < MUTTER_RELEASE_CONFIRM_MS);
}

/* under eiLock: a key is down in GNOME, or may be, as its release is not confirmed */
static BOOL mutter_keys_held(const mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

	for (size_t i = 0; i < ARRAYSIZE(mutter->keysDown); i++)
	{
		if (mutter->keysDown[i])
			return TRUE;
	}
	return mutter_release_waits(&mutter->keyRelease);
}

/* under eiLock: the same for the mouse buttons */
static BOOL mutter_buttons_held(const mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);
	return (mutter->pointerButtons != 0) || mutter_release_waits(&mutter->buttonRelease);
}

#if defined(WITH_LIBEI_PING)
static void mutter_process_ei_events(mutterShadowSubsystem* mutter);

/* under eiLock: a release GNOME has not confirmed, however old it is, unlike above, where a press
 * waits for it: a GNOME that hangs has not taken it yet */
static BOOL mutter_release_open(const mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);
	return mutter->keyRelease.at || mutter->buttonRelease.at;
}
#endif

/* under eiLock: why GNOME holds something of ours, or may; nullptr when it does not */
static const char* mutter_input_may_hold(const mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

	if (mutter->pointerButtons != 0)
		return "a mouse button is down";
	for (size_t i = 0; i < ARRAYSIZE(mutter->keysDown); i++)
	{
		if (mutter->keysDown[i] != 0)
			return "a key is down";
	}
#if defined(WITH_LIBEI_PING)
	return mutter_release_open(mutter) ? "GNOME has not confirmed a release" : nullptr;
#else
	return "this libei confirms no release";
#endif
}

/* under eiLock: the subsystem thread closes the libei connection and makes a new one */
static void mutter_input_renew(mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

	mutter->inputRenew = TRUE;
	mutter->inputRenewUntil = GetTickCount64() + MUTTER_INPUT_RENEW_MS;
	mutter->pointerReplaceUntil = 0;
	mutter->pointerPressUntil = 0;
}

/* A client connects, and starts with no key or button down in GNOME. Only when something is or may
 * be held that takes a new libei connection: the seat is without a pointer meanwhile. GNOME hides
 * the pointer for that time and sends an empty shape, and later, as the shape is the same as
 * before, only its position. The clients would see none until the shape changes.
 * TRUE: the subsystem thread has work. */
static BOOL mutter_input_client_connects(mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

	const UINT64 until = GetTickCount64() + MUTTER_CONNECT_CONFIRM_MS;
	EnterCriticalSection(&mutter->eiLock);
#if defined(WITH_LIBEI_PING)
	/* Released a moment ago, by another client or by the server for one whose line died: the answer
	 * comes at once. It is read here too, as in mutter_input_lock. No picture waits for this
	 * client, it is not active yet. */
	while (mutter->ei && !mutter->inputRenew && !mutter->inputGone && mutter_release_open(mutter) &&
	       (GetTickCount64() < until))
	{
		mutter_process_ei_events(mutter);
		LeaveCriticalSection(&mutter->eiLock);
		Sleep(2);
		EnterCriticalSection(&mutter->eiLock);
	}
#else
	WINPR_UNUSED(until);
#endif
	const char* why = mutter->ei ? mutter_input_may_hold(mutter) : nullptr;
	if (why)
	{
		const UINT64 now = GetTickCount64();
		const UINT64 key = mutter->keyRelease.at;
		const UINT64 button = mutter->buttonRelease.at;
		WLog_DBG(TAG,
		         "a client connects, the libei connection is renewed: %s (released and not "
		         "confirmed, 0 for none: a key for %" PRIu64 " ms, a button for %" PRIu64 " ms)",
		         why, key ? now - key : 0, button ? now - button : 0);
		mutter_input_renew(mutter);
	}
	else
		WLog_DBG(TAG, "a client connects, the libei connection stays: no key or button is known "
		              "to be held");
	const BOOL work = mutter->inputRenew || mutter->inputGone;
	LeaveCriticalSection(&mutter->eiLock);
	return work;
}

/* under eiLock: nothing is held any more, GNOME lets go of it with the connection */
static void mutter_input_forget_held(mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

	ZeroMemory(mutter->keysDown, sizeof(mutter->keysDown));
	ZeroMemory(mutter->keysLate, sizeof(mutter->keysLate));
	mutter->pointerButtons = 0;
	mutter->buttonsLate = 0;
	ZeroMemory(&mutter->keyRelease, sizeof(mutter->keyRelease));
	ZeroMemory(&mutter->buttonRelease, sizeof(mutter->buttonRelease));
}

static BOOL mutter_key_is_modifier(uint32_t code)
{
	switch (code)
	{
		case KEY_LEFTCTRL:
		case KEY_RIGHTCTRL:
		case KEY_LEFTSHIFT:
		case KEY_RIGHTSHIFT:
		case KEY_LEFTALT:
		case KEY_RIGHTALT:
		case KEY_LEFTMETA:
		case KEY_RIGHTMETA:
			return TRUE;
		default:
			return FALSE;
	}
}

/* Says that something was released late, and of what kind: never which key, it may be a part of
 * what somebody typed */
static void mutter_log_late(const BYTE* keys, size_t size, uint32_t buttons, const char* why)
{
	UINT32 modifiers = 0;
	UINT32 others = 0;
	UINT32 count = 0;
	for (uint32_t code = 0; code < size * 8; code++)
	{
		if ((keys[code / 8] & (1u << (code % 8))) == 0)
			continue;
		if (mutter_key_is_modifier(code))
			modifiers++;
		else
			others++;
	}
	for (; buttons; buttons &= buttons - 1)
		count++;
	if (modifiers || others || count)
		WLog_WARN(TAG,
		          "released late: %" PRIu32 " modifier key(s), %" PRIu32 " other key(s), %" PRIu32
		          " mouse button(s): %s",
		          modifiers, others, count, why);
}

static void mutter_key(mutterShadowSubsystem* mutter, uint32_t code, BOOL down);
static void mutter_pointer_button(mutterShadowSubsystem* mutter, uint32_t button, BOOL down);
static void mutter_synchronize(mutterShadowSubsystem* mutter);

/* under eiLock: the device takes input again, the releases that waited for it go out */
static void mutter_send_late(mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

	BYTE keys[ARRAYSIZE(mutter->keysLate)] = WINPR_C_ARRAY_INIT;
	uint32_t buttons = 0;

	if (mutter->inputRenew)
		return;
	if (mutter->keyboard && mutter->keyboardReady)
	{
		CopyMemory(keys, mutter->keysLate, sizeof(keys));
		for (uint32_t code = 0; code < ARRAYSIZE(keys) * 8; code++)
		{
			if (keys[code / 8] & (1u << (code % 8)))
				mutter_key(mutter, code, FALSE);
		}
	}
	if (mutter->pointer && mutter->pointerReady)
	{
		buttons = mutter->buttonsLate;
		for (uint32_t i = 0; i < 32; i++)
		{
			if (buttons & (1u << i))
				mutter_pointer_button(mutter, BTN_LEFT + i, FALSE);
		}
	}
	mutter_log_late(keys, sizeof(keys), buttons, "GNOME had paused the device");
}

/* under eiLock */
static void mutter_process_ei_events(mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

	struct ei_event* e = nullptr;

	ei_dispatch(mutter->ei);
	while ((e = ei_get_event(mutter->ei)) != nullptr)
	{
		struct ei_device* dev = ei_event_get_device(e);

		switch (ei_event_get_type(e))
		{
			case EI_EVENT_DEVICE_ADDED:
			case EI_EVENT_DEVICE_RESUMED:
			case EI_EVENT_DEVICE_PAUSED:
			case EI_EVENT_DEVICE_REMOVED:
				if (dev && ei_device_has_capability(dev, EI_DEVICE_CAP_POINTER_ABSOLUTE))
					mutter_log_ei_device(ei_event_type_to_string(ei_event_get_type(e)), dev);
				break;
			default:
				break;
		}

		switch (ei_event_get_type(e))
		{
			case EI_EVENT_SEAT_ADDED:
				ei_seat_bind_capabilities(ei_event_get_seat(e), EI_DEVICE_CAP_POINTER_ABSOLUTE,
				                          EI_DEVICE_CAP_KEYBOARD, EI_DEVICE_CAP_BUTTON,
				                          EI_DEVICE_CAP_SCROLL, nullptr);
				break;
			case EI_EVENT_DEVICE_ADDED:
				if (ei_device_has_capability(dev, EI_DEVICE_CAP_KEYBOARD) && !mutter->keyboard)
				{
					mutter->keyboard = ei_device_ref(dev);
					WLog_DBG(TAG, "libei keyboard '%s'", ei_device_get_name(dev));
				}
				/* Mutter gives a new pointer when the monitors change, with their regions; the
				 * older one may still be there, and GNOME clamps what it sends to the old layout
				 * (a move to the second monitor stopped at the first one's edge) */
				if (ei_device_has_capability(dev, EI_DEVICE_CAP_POINTER_ABSOLUTE) &&
				    (dev != mutter->pointer))
				{
					if (mutter->pointer)
						mutter->pointer = ei_device_unref(mutter->pointer);
					mutter->pointerReady = FALSE;
					if (mutter->pointerReplaceUntil)
						mutter->pointerReplaces = TRUE;
					if (mutter_buttons_held(mutter))
						mutter_input_renew(mutter);
					mutter->pointer = ei_device_ref(dev);
					WLog_DBG(TAG, "libei pointer '%s'", ei_device_get_name(dev));
				}
				break;
			case EI_EVENT_DEVICE_RESUMED:
				ei_device_start_emulating(dev, ++mutter->sequence);
				if (dev == mutter->keyboard)
					mutter->keyboardReady = TRUE;
				if (dev == mutter->pointer)
				{
					mutter->pointerReady = TRUE;
					mutter->pointerReplaceUntil = 0;
					mutter->pointerPressUntil = 0;
				}
				if (mutter->keyboardReady && mutter->pointerReady && !mutter->inputRenew)
					mutter->inputRenewUntil =
					    MIN(mutter->inputRenewUntil, GetTickCount64() + MUTTER_INPUT_SETTLE_MS);
				mutter_send_late(mutter);
				mutter_synchronize(mutter);
				break;
			case EI_EVENT_DEVICE_PAUSED:
				if (dev == mutter->keyboard)
					mutter->keyboardReady = FALSE;
				if (dev == mutter->pointer)
					mutter->pointerReady = FALSE;
				break;
			case EI_EVENT_DEVICE_REMOVED:
				if (((dev == mutter->keyboard) && mutter_keys_held(mutter)) ||
				    ((dev == mutter->pointer) && mutter_buttons_held(mutter)))
					mutter_input_renew(mutter);
				if (dev == mutter->keyboard)
				{
					mutter->keyboard = ei_device_unref(mutter->keyboard);
					mutter->keyboardReady = FALSE;
				}
				if (dev == mutter->pointer)
				{
					mutter->pointer = ei_device_unref(mutter->pointer);
					mutter->pointerReady = FALSE;
				}
				break;
			case EI_EVENT_KEYBOARD_MODIFIERS:
				mutter->lockedMods = ei_event_keyboard_get_xkb_mods_locked(e);
				mutter->lockedModsKnown = TRUE;
				WLog_DBG(TAG, "keyboard: locked modifiers 0x%08" PRIx32, mutter->lockedMods);
				mutter_synchronize(mutter);
				break;
#if defined(WITH_LIBEI_PING)
			case EI_EVENT_PONG:
			{
				const uint64_t id = ei_ping_get_id(ei_event_pong_get_ping(e));
				if (id == mutter->keyRelease.ping)
					mutter->keyRelease.at = 0;
				if (id == mutter->buttonRelease.ping)
					mutter->buttonRelease.at = 0;
			}
			break;
#endif
			case EI_EVENT_DISCONNECT:
				mutter->inputGone = TRUE;
				break;
			default:
				break;
		}
		ei_event_unref(e);
	}
	mutter_ask_releases(mutter);
}

/* under eiLock */
static void mutter_key(mutterShadowSubsystem* mutter, uint32_t code, BOOL down)
{
	WINPR_ASSERT(mutter);

	const size_t index = code / 8;
	const BYTE bit = (BYTE)(1u << (code % 8));
	if (index >= ARRAYSIZE(mutter->keysDown))
		return;

	if (!mutter->ei || !mutter->keyboard || !mutter->keyboardReady)
	{
		/* the release of a key GNOME has down waits for the keyboard (mutter_send_late); a press
		 * does not, nobody wants to see it typed later */
		if (!down)
			mutter->keysLate[index] |= (BYTE)(mutter->keysDown[index] & bit);
		return;
	}
	/* Mutter keeps the modifier state itself, as for a real keyboard */
	ei_device_keyboard_key(mutter->keyboard, code, down);
	ei_device_frame(mutter->keyboard, ei_now(mutter->ei));
	if (down)
		mutter->keysDown[index] |= bit;
	else if (mutter->keysDown[index] & bit)
	{
		mutter->keysDown[index] &= (BYTE)~bit;
		mutter_confirm_release(mutter, &mutter->keyRelease);
	}
	/* else it was not down, nothing can stay held: clients send such releases on each focus */
	mutter->keysLate[index] &= (BYTE)~bit;

	/* Mutter reports the new locks later, through libei: until then, follow the
	 * lock keys pressed here, or a Synchronize that comes first (clients send one
	 * on each focus) would tap them again and undo them */
	if (down && (code == KEY_CAPSLOCK))
		mutter->lockedMods ^= MUTTER_MOD_LOCK;
	if (down && (code == KEY_NUMLOCK))
		mutter->lockedMods ^= MUTTER_MOD_NUM;
	if (down && ((code == KEY_CAPSLOCK) || (code == KEY_NUMLOCK)))
		mutter->syncPending = FALSE; /* older than this press */
}

/* under eiLock: the client's lock keys win, each one that differs is tapped. Without a keyboard
 * that takes it, or before GNOME told its locks, it waits: a client sends it once, as it connects,
 * and the libei connection may just be a new one (mutter_shadow_client_connect). */
static void mutter_synchronize(mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

	if (!mutter->syncPending || !mutter->ei || !mutter->keyboard || !mutter->keyboardReady ||
	    !mutter->lockedModsKnown || mutter->inputRenew)
		return;
	mutter->syncPending = FALSE;

	const BOOL caps = (mutter->syncFlags & KBD_SYNC_CAPS_LOCK) != 0;
	const BOOL num = (mutter->syncFlags & KBD_SYNC_NUM_LOCK) != 0;
	WLog_DBG(TAG, "synchronize: client caps %d num %d, session locked 0x%08" PRIx32, caps, num,
	         mutter->lockedMods);
	if (caps != ((mutter->lockedMods & MUTTER_MOD_LOCK) != 0))
	{
		mutter_key(mutter, KEY_CAPSLOCK, TRUE);
		mutter_key(mutter, KEY_CAPSLOCK, FALSE);
	}
	if (num != ((mutter->lockedMods & MUTTER_MOD_NUM) != 0))
	{
		mutter_key(mutter, KEY_NUMLOCK, TRUE);
		mutter_key(mutter, KEY_NUMLOCK, FALSE);
	}
}

/* A client's thread, before and after it posts input. Mutter takes a device away in several
 * messages (its pointer, button and scroll parts, then the device), and libei 1.5 closes the
 * whole connection without a word when a motion is sent between two of them: no input any more
 * (mutter_input_check connects again). So the mouse waits while a pointer is replaced that the
 * server knows of (mutter_whole_frame_check), a few ms. A press waits from before that on: what is
 * pressed on the old pointer stays down in GNOME. */
static void mutter_input_lock(mutterShadowSubsystem* mutter, BOOL mouse, BOOL press)
{
	WINPR_ASSERT(mutter);

	BOOL renew = FALSE;
	EnterCriticalSection(&mutter->eiLock);
	while (1)
	{
		const UINT64 now = GetTickCount64();
		if ((press && (now < mutter->inputRenewUntil)) ||
		    (mouse && (now < mutter->pointerReplaceUntil)) ||
		    (mouse && (now < mutter->returnUntil)) ||
		    (mouse && press && (now < mutter->pointerPressUntil)))
		{
			LeaveCriticalSection(&mutter->eiLock);
			if (renew && !MessageQueue_Post(mutter->common.MsgPipe->In, nullptr,
			                                MUTTER_MSG_INPUT_GONE, nullptr, nullptr))
				WLog_WARN(TAG, "cannot wake the subsystem's thread");
			renew = FALSE;
			Sleep(2);
			EnterCriticalSection(&mutter->eiLock);
			/* What this thread waits for is read here too: with a new picture the subsystem
			 * thread waits for this very client to take it, up to a second. */
			if (mutter->ei && !mutter->inputRenew && !mutter->inputGone)
			{
				mutter_process_ei_events(mutter);
				renew = mutter->inputRenew || mutter->inputGone;
			}
			continue;
		}
		if (!mouse || !press || !mutter->ei || !mutter->pointerReplaces ||
		    !(mutter->pointerReplaceUntil || mutter->pointerPressUntil))
			break;
		/* The new pointer never came. Pressed on the old one the button could stay down: with a
		 * new connection the click goes out, and to a pointer that is there. */
		WLog_WARN(TAG, "GNOME's new pointer did not come: connecting the input again");
		mutter_input_renew(mutter);
		renew = TRUE;
	}
	if (renew && !MessageQueue_Post(mutter->common.MsgPipe->In, nullptr, MUTTER_MSG_INPUT_GONE,
	                                nullptr, nullptr))
		WLog_WARN(TAG, "cannot wake the subsystem's thread");
}

static void mutter_input_unlock(mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

	/* nothing on libei's fd tells the subsystem thread, which may sleep for a second */
	const BOOL gone = mutter->ei && !mutter->inputGone && mutter_ei_closed(mutter);
	if (gone)
		mutter->inputGone = TRUE;
	LeaveCriticalSection(&mutter->eiLock);
	if (gone && !MessageQueue_Post(mutter->common.MsgPipe->In, nullptr, MUTTER_MSG_INPUT_GONE,
	                               nullptr, nullptr))
		WLog_WARN(TAG, "cannot wake the subsystem's thread");
}

WINPR_ATTR_NODISCARD
static BOOL mutter_shadow_input_synchronize_event(rdpShadowSubsystem* subsystem,
                                                  rdpShadowClient* client, UINT32 flags)
{
	mutterShadowSubsystem* mutter = (mutterShadowSubsystem*)subsystem;
	if (!mutter || !client)
		return FALSE;

	mutter_input_lock(mutter, FALSE, FALSE);
	mutter->syncFlags = flags;
	mutter->syncPending = TRUE;
	mutter_synchronize(mutter);
	mutter_input_unlock(mutter);
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL mutter_shadow_input_keyboard_event(rdpShadowSubsystem* subsystem,
                                               rdpShadowClient* client, UINT16 flags, UINT8 code)
{
	mutterShadowSubsystem* mutter = (mutterShadowSubsystem*)subsystem;
	if (!mutter || !client)
		return FALSE;

	DWORD scancode = code;
	if (flags & KBD_FLAGS_EXTENDED)
		scancode |= KBDEXT;

	DWORD vkcode = GetVirtualKeyCodeFromVirtualScanCode(scancode, WINPR_KBD_TYPE_IBM_ENHANCED);
	if (flags & KBD_FLAGS_EXTENDED)
		vkcode |= KBDEXT;
	/* WinPR's evdev table is indexed by the Linux input codes libei takes */
	const DWORD keycode = GetKeycodeFromVirtualKeyCode(vkcode, WINPR_KEYCODE_TYPE_EVDEV);
	if (keycode == 0)
	{
		WLog_DBG(TAG, "no key for scancode 0x%04" PRIx32, scancode);
		return TRUE;
	}

	/* a key is pressed unless the release flag is set (KBD_FLAGS_DOWN marks a repeat) */
	const BOOL down = (flags & KBD_FLAGS_RELEASE) == 0;

	mutter_input_lock(mutter, FALSE, down);
	mutter_key(mutter, keycode, down);
	mutter_input_unlock(mutter);
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL mutter_shadow_input_unicode_keyboard_event(rdpShadowSubsystem* subsystem,
                                                       rdpShadowClient* client, UINT16 flags,
                                                       UINT16 code)
{
	if (!subsystem || !client)
		return FALSE;

	/* libei sends key codes only; typing a character needs a key in the keymap */
	WLog_DBG(TAG, "unicode key U+%04" PRIX16 " (flags 0x%04" PRIx16 ") not supported", code, flags);
	return TRUE;
}

/* under eiLock: the client's surface position into Mutter's layout, in the
 * libei region of the shared monitor */
/* The output under a desktop position, or the nearest one; under eiLock */
static const mutterOutput* mutter_output_at(const mutterShadowSubsystem* mutter, INT32 x, INT32 y)
{
	WINPR_ASSERT(mutter);

	const mutterOutput* best = nullptr;
	INT64 bestDistance = INT64_MAX;
	for (UINT32 i = 0; i < mutter->outputCount; i++)
	{
		const mutterOutput* output = &mutter->outputs[i];
		if (!output->used || !output->haveFormat)
			continue;
		const INT64 dx = (x < output->x) ? output->x - x
		                 : (x >= output->x + (INT32)output->width)
		                     ? x - (output->x + (INT32)output->width - 1)
		                     : 0;
		const INT64 dy = (y < output->y) ? output->y - y
		                 : (y >= output->y + (INT32)output->height)
		                     ? y - (output->y + (INT32)output->height - 1)
		                     : 0;
		const INT64 distance = dx * dx + dy * dy;
		if (distance < bestDistance)
		{
			bestDistance = distance;
			best = output;
		}
	}
	return best ? best : &mutter->outputs[0];
}

/* under eiLock */
static void mutter_pointer_move(mutterShadowSubsystem* mutter, UINT16 x, UINT16 y)
{
	WINPR_ASSERT(mutter);

	struct ei_region* region = nullptr;
	struct ei_region* first = nullptr;
	const mutterOutput* output = mutter_output_at(mutter, x, y);
	const INT32 lx = MIN(MAX((INT32)x - output->x, 0), (INT32)MAX(output->width, 1u) - 1);
	const INT32 ly = MIN(MAX((INT32)y - output->y, 0), (INT32)MAX(output->height, 1u) - 1);

	for (size_t index = 0;; index++)
	{
		struct ei_region* r = ei_device_get_region(mutter->pointer, index);
		if (!r)
			break;
		if (!first)
			first = r;
		const char* id = ei_region_get_mapping_id(r);
		if (output->mappingId && id && (strcmp(id, output->mappingId) == 0))
		{
			region = r;
			break;
		}
	}
	if (!region)
		region = first;

	mutter->pointerInput = GetTickCount64();
	double px = x;
	double py = y;
	if (region && (output->width > 0) && (output->height > 0))
	{
		px = ei_region_get_x(region) + (double)lx * ei_region_get_width(region) / output->width;
		py = ei_region_get_y(region) + (double)ly * ei_region_get_height(region) / output->height;
	}
	WLog_VRB(TAG,
	         "pointer %" PRIu16 ",%" PRIu16 " -> %.1f,%.1f on %p (region %s %" PRIu32 ",%" PRIu32
	         " %" PRIu32 "x%" PRIu32 ")",
	         x, y, px, py, (void*)mutter->pointer,
	         region ? (ei_region_get_mapping_id(region) ? ei_region_get_mapping_id(region) : "-")
	                : "none",
	         region ? ei_region_get_x(region) : 0, region ? ei_region_get_y(region) : 0,
	         region ? ei_region_get_width(region) : 0, region ? ei_region_get_height(region) : 0);
	ei_device_pointer_motion_absolute(mutter->pointer, px, py);
	ei_device_frame(mutter->pointer, ei_now(mutter->ei));
}

/* under eiLock */
static void mutter_pointer_button(mutterShadowSubsystem* mutter, uint32_t button, BOOL down)
{
	WINPR_ASSERT(mutter);

	WINPR_ASSERT((button >= BTN_LEFT) && (button < BTN_LEFT + 32));
	const uint32_t bit = 1u << (button - BTN_LEFT);
	if (!mutter->ei || !mutter->pointer || !mutter->pointerReady)
	{
		/* as in mutter_key */
		if (!down)
			mutter->buttonsLate |= mutter->pointerButtons & bit;
		return;
	}

	if (!ei_device_has_capability(mutter->pointer, EI_DEVICE_CAP_BUTTON))
		return;
	ei_device_button_button(mutter->pointer, button, down);
	ei_device_frame(mutter->pointer, ei_now(mutter->ei));
	if (down)
		mutter->pointerButtons |= bit;
	else if (mutter->pointerButtons & bit) /* as in mutter_key */
	{
		mutter->pointerButtons &= ~bit;
		mutter_confirm_release(mutter, &mutter->buttonRelease);
	}
	mutter->buttonsLate &= ~bit;
}

/* Releases the buttons pressed on the pointer before a monitor change or a stream that streams
 * again: Mutter then replaces the pointer, a button-up sent to the new one does not release what
 * the old one pressed, and the button stays down in GNOME (a drag that never ends; a run showed
 * it). A drag across a layout change ends there. */
static void mutter_release_pointer_buttons(mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

	EnterCriticalSection(&mutter->eiLock);
	const uint32_t pressed = mutter->pointerButtons;
	for (uint32_t i = 0; i < 32; i++)
	{
		if ((pressed & (1u << i)) == 0)
			continue;
		WLog_DBG(TAG, "button 0x%" PRIx32 " released before Mutter replaces the pointer",
		         BTN_LEFT + i);
		mutter_pointer_button(mutter, BTN_LEFT + i, FALSE);
	}
	LeaveCriticalSection(&mutter->eiLock);
}

/* under eiLock; 120 is one notch, as in RDP */
static void mutter_pointer_wheel(mutterShadowSubsystem* mutter, UINT16 flags, BOOL horizontal)
{
	WINPR_ASSERT(mutter);

	if (!ei_device_has_capability(mutter->pointer, EI_DEVICE_CAP_SCROLL))
		return;

	INT32 value = flags & 0xFF;
	if (flags & PTR_FLAGS_WHEEL_NEGATIVE)
		value -= 0x100;

	/* RDP: positive turns away from the user (up) or to the right; libei:
	 * positive scrolls down or to the right */
	if (horizontal)
		ei_device_scroll_discrete(mutter->pointer, value, 0);
	else
		ei_device_scroll_discrete(mutter->pointer, 0, -value);
	ei_device_frame(mutter->pointer, ei_now(mutter->ei));
}

WINPR_ATTR_NODISCARD
static BOOL mutter_shadow_input_mouse_event(rdpShadowSubsystem* subsystem, rdpShadowClient* client,
                                            UINT16 flags, UINT16 x, UINT16 y)
{
	mutterShadowSubsystem* mutter = (mutterShadowSubsystem*)subsystem;
	if (!mutter || !client)
		return FALSE;

	const BOOL wheel = (flags & (PTR_FLAGS_WHEEL | PTR_FLAGS_HWHEEL)) != 0;
	const BOOL down = !wheel && ((flags & PTR_FLAGS_DOWN) != 0);
	mutter_input_lock(mutter, TRUE, down);
	const BOOL ready = mutter->ei && mutter->pointer && mutter->pointerReady;
	if (wheel)
	{
		if (ready)
			mutter_pointer_wheel(mutter, flags, (flags & PTR_FLAGS_WHEEL) == 0);
	}
	else
	{
		/* button events carry the position too */
		if (ready)
			mutter_pointer_move(mutter, x, y);

		if (flags & PTR_FLAGS_BUTTON1)
			mutter_pointer_button(mutter, BTN_LEFT, down);
		else if (flags & PTR_FLAGS_BUTTON2)
			mutter_pointer_button(mutter, BTN_RIGHT, down);
		else if (flags & PTR_FLAGS_BUTTON3)
			mutter_pointer_button(mutter, BTN_MIDDLE, down);
	}
	mutter_input_unlock(mutter);
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL mutter_shadow_input_extended_mouse_event(rdpShadowSubsystem* subsystem,
                                                     rdpShadowClient* client, UINT16 flags,
                                                     UINT16 x, UINT16 y)
{
	mutterShadowSubsystem* mutter = (mutterShadowSubsystem*)subsystem;
	if (!mutter || !client)
		return FALSE;

	const BOOL down = (flags & PTR_XFLAGS_DOWN) != 0;
	mutter_input_lock(mutter, TRUE, down);
	if (mutter->ei && mutter->pointer && mutter->pointerReady)
		mutter_pointer_move(mutter, x, y);

	if ((flags & PTR_XFLAGS_BUTTON1) != 0)
		mutter_pointer_button(mutter, BTN_SIDE, down);
	else if ((flags & PTR_XFLAGS_BUTTON2) != 0)
		mutter_pointer_button(mutter, BTN_EXTRA, down);
	mutter_input_unlock(mutter);
	return TRUE;
}

/* ------------------------------------------------------------------------ */
/* login                                                                     */
/* ------------------------------------------------------------------------ */

/* the session's own user with their account's password: this client may unlock it */
static void mutter_shadow_client_logged_in(rdpShadowSubsystem* subsystem, rdpShadowClient* client)
{
	mutterShadowSubsystem* mutter = (mutterShadowSubsystem*)subsystem;
	WINPR_ASSERT(mutter);

	void* older = nullptr;
	do
	{
		older = mutter->pamClient;
	} while (InterlockedCompareExchangePointer(&mutter->pamClient, client, older) != older);
}

#ifdef WITH_PAM
WINPR_ATTR_NODISCARD
static int mutter_shadow_pam_authenticate(WINPR_ATTR_UNUSED rdpShadowSubsystem* subsystem,
                                          WINPR_ATTR_UNUSED rdpShadowClient* client,
                                          const char* user, WINPR_ATTR_UNUSED const char* domain,
                                          const char* password)
{
	return shadow_login_check(user, password);
}
#endif

/* ------------------------------------------------------------------------ */
/* the subsystem                                                             */
/* ------------------------------------------------------------------------ */

/* an output's first picture after its memory was given back is still to come */
WINPR_ATTR_NODISCARD
static BOOL mutter_memory_returning(const mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

	for (UINT32 i = 0; i < mutter->outputCount; i++)
	{
		if (mutter->outputs[i].used && mutter->outputs[i].returning)
			return TRUE;
	}
	return FALSE;
}

static void mutter_shadow_refresh(mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

	/* The surface has the picture of the day the memory was given back, a whole new one is on its
	 * way. And this thread would wait until the client took the old one, while the client's thread
	 * may wait for the new pointer, that is for this one (mutter_input_lock). */
	if (mutter->memoryFree || mutter_memory_returning(mutter))
	{
		mutter->refreshWaits = TRUE;
		return;
	}
	mutter->refreshWaits = FALSE;

	/* the next frame goes out whole; Mutter sends one when asked for nothing
	 * else only once something changes, so ask the clients' surface again */
	for (UINT32 i = 0; i < mutter->outputCount; i++)
		mutter->outputs[i].fullPaint = TRUE;
	mutter->cursorResend = TRUE;

	/* the picture carries the cursor: the clients hide their own pointer */
	if (!mutter->virtualMonitor)
	{
		static const BYTE clear[4] = { 0 };
		mutter_cursor_send_shape(mutter, clear, 1, 1, 0, 0);
	}
	else if (mutter->cursorPixels)
		mutter_cursor_send_shape(mutter, mutter->cursorPixels, mutter->cursorWidth,
		                         mutter->cursorHeight, mutter->cursorXHot, mutter->cursorYHot);
	else
		mutter_cursor_send_default(mutter);

	rdpShadowServer* server = mutter->common.server;
	rdpShadowSurface* surface = server ? server->surface : nullptr;
	if (!surface)
		return;

	EnterCriticalSection(&surface->lock);
	const RECTANGLE_16 all = { 0, 0, (UINT16)surface->width, (UINT16)surface->height };
	if (!region16_union_rect(&surface->invalidRegion, &surface->invalidRegion, &all))
		WLog_ERR(TAG, "cannot mark the screen changed");
	LeaveCriticalSection(&surface->lock);

	/* not under the clients list lock, as in mutter_on_process */
	if (ArrayList_Count(server->clients) > 0)
	{
		/* the same picture again, no capture */
		mutter->common.captureStartNs = 0;
		mutter->common.captureNs = 0;
		shadow_subsystem_frame_update(&mutter->common);
	}

	EnterCriticalSection(&surface->lock);
	region16_clear(&surface->invalidRegion);
	LeaveCriticalSection(&surface->lock);
}

/* ------------------------------------------------------------------------- */
/* Clipboard: the session's side of shadow_cliprdr.c, through the selection    */
/* calls of RemoteDesktop.Session. Mutter hands out a pipe for each transfer.  */
/* ------------------------------------------------------------------------- */

/* A transfer that Mutter gave its pipe to before the data exists */
typedef struct
{
	UINT32 serial;
	int fd;
} mutterClipboardPipe;

typedef struct
{
	char** mimes; /* nullptr terminated */
	char* mime;
	UINT32 serial;
	BYTE* data;
	size_t size;
	BOOL ok;
	int fd;
} mutterClipboardJob;

static void mutter_clipboard_job_free(mutterClipboardJob* job)
{
	if (!job)
		return;
	if (job->mimes)
	{
		for (char** mime = job->mimes; *mime; mime++)
			free(*mime);
	}
	free((void*)job->mimes);
	free(job->mime);
	free(job->data);
	if (job->fd >= 0)
		(void)close(job->fd);
	free(job);
}

WINPR_ATTR_MALLOC(mutter_clipboard_job_free, 1)
static mutterClipboardJob* mutter_clipboard_job_new(void)
{
	mutterClipboardJob* job = calloc(1, sizeof(mutterClipboardJob));
	if (job)
		job->fd = -1;
	return job;
}

static void mutter_clipboard_message_free(wMessage* message)
{
	WINPR_ASSERT(message);
	mutter_clipboard_job_free(message->context);
}

WINPR_ATTR_NODISCARD
static BOOL mutter_clipboard_post(wMessageQueue* queue, UINT32 id, mutterClipboardJob* job)
{
	WINPR_ASSERT(queue);
	WINPR_ASSERT(job);

	wMessage message = WINPR_C_ARRAY_INIT;
	message.context = job;
	message.id = id;
	message.Free = mutter_clipboard_message_free;
	if (MessageQueue_Dispatch(queue, &message))
		return TRUE;
	mutter_clipboard_job_free(job);
	return FALSE;
}

/* The hooks of shadow_cliprdr.c: any thread, so the work goes to the subsystem's */
WINPR_ATTR_NODISCARD
static BOOL mutter_clipboard_offer(rdpShadowSubsystem* subsystem, const char* const* mimeTypes,
                                   size_t count)
{
	WINPR_ASSERT(subsystem);
	WINPR_ASSERT(subsystem->MsgPipe);

	mutterClipboardJob* job = mutter_clipboard_job_new();
	if (!job)
		return FALSE;

	job->mimes = (char**)calloc(count + 1, sizeof(char*));
	if (!job->mimes)
		goto fail;
	for (size_t x = 0; x < count; x++)
	{
		job->mimes[x] = _strdup(mimeTypes[x]);
		if (!job->mimes[x])
			goto fail;
	}
	return mutter_clipboard_post(subsystem->MsgPipe->In, MUTTER_MSG_CLIPBOARD_OFFER, job);

fail:
	mutter_clipboard_job_free(job);
	return FALSE;
}

WINPR_ATTR_NODISCARD
static BOOL mutter_clipboard_read(rdpShadowSubsystem* subsystem, const char* mimeType)
{
	WINPR_ASSERT(subsystem);
	WINPR_ASSERT(subsystem->MsgPipe);
	WINPR_ASSERT(mimeType);

	mutterClipboardJob* job = mutter_clipboard_job_new();
	if (!job)
		return FALSE;

	job->mime = _strdup(mimeType);
	if (!job->mime)
	{
		mutter_clipboard_job_free(job);
		return FALSE;
	}
	return mutter_clipboard_post(subsystem->MsgPipe->In, MUTTER_MSG_CLIPBOARD_READ, job);
}

WINPR_ATTR_NODISCARD
static BOOL mutter_clipboard_provide(rdpShadowSubsystem* subsystem, UINT32 request,
                                     const BYTE* data, size_t size)
{
	WINPR_ASSERT(subsystem);
	WINPR_ASSERT(subsystem->MsgPipe);

	mutterClipboardJob* job = mutter_clipboard_job_new();
	if (!job)
		return FALSE;

	job->serial = request;
	if (data)
	{
		job->data = malloc(size);
		if (!job->data)
		{
			mutter_clipboard_job_free(job);
			return FALSE;
		}
		memcpy(job->data, data, size);
		job->size = size;
		job->ok = TRUE;
	}
	return mutter_clipboard_post(subsystem->MsgPipe->In, MUTTER_MSG_CLIPBOARD_PROVIDE, job);
}

/* @return the pipe Mutter answers with, ours to close, or -1 */
WINPR_ATTR_NODISCARD
static int mutter_clipboard_call_for_fd(mutterShadowSubsystem* mutter, const char* method,
                                        const char* types, ...)
{
	WINPR_ASSERT(mutter);

	sd_bus_error err = SD_BUS_ERROR_NULL;
	sd_bus_message* call = nullptr;
	sd_bus_message* reply = nullptr;
	int fd = -1;

	if (sd_bus_message_new_method_call(mutter->bus, &call, RD_NAME, mutter->rdSessionPath,
	                                   RD_SESSION_IFACE, method) < 0)
		return -1;

	va_list ap = WINPR_C_ARRAY_INIT;
	va_start(ap, types);
	const int appended = sd_bus_message_appendv(call, types, ap);
	va_end(ap);

	if ((appended >= 0) &&
	    (sd_bus_call(mutter->bus, call, MUTTER_CLIPBOARD_CALL_USEC, &err, &reply) >= 0) &&
	    (sd_bus_message_read(reply, "h", &fd) >= 0))
		fd = fcntl(fd, F_DUPFD_CLOEXEC, 3); /* the reply owns the fd */
	else
	{
		WLog_WARN(TAG, "clipboard: %s failed: %s", method, err.message ? err.message : "bad reply");
		fd = -1;
	}

	sd_bus_error_free(&err);
	sd_bus_message_unref(reply);
	sd_bus_message_unref(call);
	return fd;
}

static void mutter_clipboard_write_done(mutterShadowSubsystem* mutter, UINT32 serial, BOOL ok)
{
	WINPR_ASSERT(mutter);

	const int rc =
	    sd_bus_call_method(mutter->bus, RD_NAME, mutter->rdSessionPath, RD_SESSION_IFACE,
	                       "SelectionWriteDone", nullptr, nullptr, "ub", serial, ok ? 1 : 0);
	if (rc < 0)
	{
		char buffer[128] = WINPR_C_ARRAY_INIT;
		WLog_WARN(TAG, "clipboard: SelectionWriteDone failed: %s",
		          winpr_strerror(-rc, buffer, sizeof(buffer)));
	}
}

static void mutter_clipboard_pipe_free(void* obj)
{
	mutterClipboardPipe* pipe = obj;
	if (!pipe)
		return;
	if (pipe->fd >= 0)
		(void)close(pipe->fd);
	free(pipe);
}

/* subsystem thread. @return the pipe of a transfer, ours to close, or -1 */
WINPR_ATTR_NODISCARD
static int mutter_clipboard_take_pipe(mutterShadowSubsystem* mutter, UINT32 serial)
{
	WINPR_ASSERT(mutter);

	if (!mutter->clipboardPipes)
		return -1;

	const size_t count = ArrayList_Count(mutter->clipboardPipes);
	for (size_t x = 0; x < count; x++)
	{
		mutterClipboardPipe* pipe = ArrayList_GetItem(mutter->clipboardPipes, x);
		if (pipe && (pipe->serial == serial))
		{
			const int fd = pipe->fd;
			pipe->fd = -1;
			if (!ArrayList_RemoveAt(mutter->clipboardPipes, x))
				WLog_WARN(TAG, "clipboard: cannot drop a pipe");
			return fd;
		}
	}
	return -1;
}

/* subsystem thread: a client's clipboard becomes the session's selection */
static void mutter_clipboard_set_selection(mutterShadowSubsystem* mutter,
                                           const mutterClipboardJob* job)
{
	WINPR_ASSERT(mutter);
	WINPR_ASSERT(job);
	WINPR_ASSERT(job->mimes);

	sd_bus_error err = SD_BUS_ERROR_NULL;
	sd_bus_message* call = nullptr;

	/* without mime types, Mutter ends the session's ownership */
	int rc = sd_bus_message_new_method_call(mutter->bus, &call, RD_NAME, mutter->rdSessionPath,
	                                        RD_SESSION_IFACE, "SetSelection");
	if (rc >= 0)
		rc = sd_bus_message_open_container(call, 'a', "{sv}");
	if ((rc >= 0) && job->mimes[0])
	{
		rc = sd_bus_message_open_container(call, 'e', "sv");
		if (rc >= 0)
			rc = sd_bus_message_append(call, "s", "mime-types");
		if (rc >= 0)
			rc = sd_bus_message_open_container(call, 'v', "as");
		if (rc >= 0)
			rc = sd_bus_message_append_strv(call, job->mimes);
		if (rc >= 0)
			rc = sd_bus_message_close_container(call);
		if (rc >= 0)
			rc = sd_bus_message_close_container(call);
	}
	if (rc >= 0)
		rc = sd_bus_message_close_container(call);
	if (rc >= 0)
		rc = sd_bus_call(mutter->bus, call, MUTTER_CLIPBOARD_CALL_USEC, &err, nullptr);
	if (rc < 0)
	{
		char buffer[128] = WINPR_C_ARRAY_INIT;
		WLog_WARN(TAG, "clipboard: SetSelection failed: %s",
		          err.message ? err.message : winpr_strerror(-rc, buffer, sizeof(buffer)));
	}

	sd_bus_error_free(&err);
	sd_bus_message_unref(call);
}

/* subsystem thread: a client pastes */
static void mutter_clipboard_start_read(mutterShadowSubsystem* mutter, wMessage* message)
{
	WINPR_ASSERT(mutter);
	WINPR_ASSERT(message);

	mutterClipboardJob* job = message->context;
	WINPR_ASSERT(job);

	job->fd = mutter_clipboard_call_for_fd(mutter, "SelectionRead", "s", job->mime);
	if ((job->fd >= 0) && mutter->clipboardJobs)
	{
		message->Free = nullptr; /* the data thread has it now */
		if (mutter_clipboard_post(mutter->clipboardJobs, MUTTER_MSG_CLIPBOARD_READ, job))
			return;
	}
	if (!shadow_clipboard_session_data(mutter->common.server, nullptr, 0))
		WLog_DBG(TAG, "clipboard: no read was waiting");
}

/* subsystem thread: the session pastes, here is the client's data */
static void mutter_clipboard_start_write(mutterShadowSubsystem* mutter, wMessage* message)
{
	WINPR_ASSERT(mutter);
	WINPR_ASSERT(message);

	mutterClipboardJob* job = message->context;
	WINPR_ASSERT(job);

	const int early = mutter_clipboard_take_pipe(mutter, job->serial);
	if (!job->ok && (early >= 0))
		(void)close(early);

	if (job->ok)
	{
		job->fd = early;
		if (job->fd < 0)
			job->fd = mutter_clipboard_call_for_fd(mutter, "SelectionWrite", "u", job->serial);
		if ((job->fd >= 0) && mutter->clipboardJobs)
		{
			const UINT32 serial = job->serial;
			message->Free = nullptr; /* the data thread has it now */
			if (mutter_clipboard_post(mutter->clipboardJobs, MUTTER_MSG_CLIPBOARD_PROVIDE, job))
				return;
			mutter_clipboard_write_done(mutter, serial, FALSE);
			return;
		}
	}
	mutter_clipboard_write_done(mutter, job->serial, FALSE);
}

/* @return the revents of fd, 0 on a stall or a stop */
WINPR_ATTR_NODISCARD
static short mutter_clipboard_wait(mutterShadowSubsystem* mutter, int fd, short events)
{
	WINPR_ASSERT(mutter);

	struct pollfd fds[2] = { { fd, events, 0 },
		                     { GetEventFileDescriptor(mutter->stopEvent), POLLIN, 0 } };
	int ready = 0;
	do
	{
		ready = poll(fds, ARRAYSIZE(fds), MUTTER_CLIPBOARD_STALL_MS);
	} while ((ready < 0) && (errno == EINTR));

	if ((ready <= 0) || (fds[1].revents != 0))
		return 0;
	return fds[0].revents;
}

/* data thread: everything the session's application writes to the pipe */
WINPR_ATTR_NODISCARD
static BOOL mutter_clipboard_read_all(mutterShadowSubsystem* mutter, mutterClipboardJob* job)
{
	WINPR_ASSERT(mutter);
	WINPR_ASSERT(job);

	if (fcntl(job->fd, F_SETFL, fcntl(job->fd, F_GETFL) | O_NONBLOCK) < 0)
		return FALSE;

	size_t capacity = 0;
	while (1)
	{
		if (job->size + 4096 > capacity)
		{
			const size_t wanted = capacity ? capacity * 2 : 64ull * 1024ull;
			if (wanted > SHADOW_CLIPBOARD_MAX_SIZE)
			{
				WLog_WARN(TAG, "clipboard: the selection is too large");
				return FALSE;
			}
			BYTE* grown = realloc(job->data, wanted);
			if (!grown)
				return FALSE;
			job->data = grown;
			capacity = wanted;
		}

		if (mutter_clipboard_wait(mutter, job->fd, POLLIN) == 0)
			return FALSE;

		const ssize_t got = read(job->fd, &job->data[job->size], capacity - job->size);
		if (got == 0)
			return TRUE;
		if (got > 0)
			job->size += (size_t)got;
		else if ((errno != EAGAIN) && (errno != EINTR))
			return FALSE;
	}
}

/* data thread: all of the client's data into the pipe to the session's application */
WINPR_ATTR_NODISCARD
static BOOL mutter_clipboard_write_all(mutterShadowSubsystem* mutter, mutterClipboardJob* job)
{
	WINPR_ASSERT(mutter);
	WINPR_ASSERT(job);

	if (fcntl(job->fd, F_SETFL, fcntl(job->fd, F_GETFL) | O_NONBLOCK) < 0)
		return FALSE;

	size_t done = 0;
	while (done < job->size)
	{
		if (mutter_clipboard_wait(mutter, job->fd, POLLOUT) == 0)
			return FALSE;

		const ssize_t put = write(job->fd, &job->data[done], job->size - done); /* SIGPIPE: off */
		if (put > 0)
			done += (size_t)put;
		else if ((errno != EAGAIN) && (errno != EINTR))
			return FALSE;
	}
	return TRUE;
}

WINPR_ATTR_NODISCARD
static DWORD WINAPI mutter_clipboard_thread(LPVOID arg)
{
	mutterShadowSubsystem* mutter = arg;
	WINPR_ASSERT(mutter);

	while (MessageQueue_Wait(mutter->clipboardJobs))
	{
		wMessage message = WINPR_C_ARRAY_INIT;
		if (!MessageQueue_Peek(mutter->clipboardJobs, &message, TRUE))
			continue;
		if (message.id == WMQ_QUIT)
			break;

		mutterClipboardJob* job = message.context;
		WINPR_ASSERT(job);

		if (message.id == MUTTER_MSG_CLIPBOARD_READ)
		{
			const BOOL ok = mutter_clipboard_read_all(mutter, job);
			if (!ok)
				WLog_WARN(TAG, "clipboard: reading %s failed", job->mime);
			if (!shadow_clipboard_session_data(mutter->common.server, ok ? job->data : nullptr,
			                                   job->size))
				WLog_DBG(TAG, "clipboard: no read was waiting");
			mutter_clipboard_job_free(job);
		}
		else
		{
			job->ok = mutter_clipboard_write_all(mutter, job);
			if (!job->ok)
				WLog_WARN(TAG, "clipboard: writing to the session failed");
			(void)close(job->fd); /* the end of the data to the application */
			job->fd = -1;
			if (!mutter_clipboard_post(mutter->common.MsgPipe->In, MUTTER_MSG_CLIPBOARD_WRITE_DONE,
			                           job))
				WLog_WARN(TAG, "clipboard: cannot finish a transfer");
		}
	}

	ExitThread(0);
	return 0;
}

/* The mime types are documented as "as"; GNOME Shell 50 sends "(as)". */
WINPR_ATTR_NODISCARD
static size_t mutter_clipboard_read_mimes(sd_bus_message* msg,
                                          const char* mimes[MUTTER_CLIPBOARD_MAX_MIMES])
{
	WINPR_ASSERT(msg);

	const char* contents = nullptr;
	char type = 0;
	if ((sd_bus_message_peek_type(msg, &type, &contents) <= 0) || !contents)
		return 0;

	const BOOL inStruct = contents[0] == '(';
	if ((strcmp(contents, "as") != 0) && (strcmp(contents, "(as)") != 0))
	{
		(void)sd_bus_message_skip(msg, "v");
		return 0;
	}

	size_t count = 0;
	if (sd_bus_message_enter_container(msg, 'v', contents) <= 0)
		return 0;
	if (inStruct && (sd_bus_message_enter_container(msg, 'r', "as") <= 0))
		return 0;
	if (sd_bus_message_enter_container(msg, 'a', "s") > 0)
	{
		const char* mime = nullptr;
		while (sd_bus_message_read(msg, "s", &mime) > 0)
		{
			if (count < MUTTER_CLIPBOARD_MAX_MIMES)
				mimes[count++] = mime;
		}
		(void)sd_bus_message_exit_container(msg);
	}
	if (inStruct)
		(void)sd_bus_message_exit_container(msg);
	(void)sd_bus_message_exit_container(msg);
	return count;
}

WINPR_ATTR_NODISCARD
static int mutter_on_selection_owner_changed(sd_bus_message* msg, void* data,
                                             WINPR_ATTR_UNUSED sd_bus_error* err)
{
	mutterShadowSubsystem* mutter = data;
	WINPR_ASSERT(mutter);

	const char* mimes[MUTTER_CLIPBOARD_MAX_MIMES] = WINPR_C_ARRAY_INIT;
	size_t count = 0;
	int sessionIsOwner = 0;

	if (sd_bus_message_enter_container(msg, 'a', "{sv}") <= 0)
		return 0;
	while (sd_bus_message_enter_container(msg, 'e', "sv") > 0)
	{
		const char* key = nullptr;
		if (sd_bus_message_read(msg, "s", &key) < 0)
			break;

		if (strcmp(key, "mime-types") == 0)
			count = mutter_clipboard_read_mimes(msg, mimes);
		else if (strcmp(key, "session-is-owner") == 0)
			(void)sd_bus_message_read(msg, "v", "b", &sessionIsOwner);
		else
			(void)sd_bus_message_skip(msg, "v");
		(void)sd_bus_message_exit_container(msg);
	}

	/* that is what a client copied, coming back */
	if (sessionIsOwner)
		return 0;

	WLog_DBG(TAG, "clipboard: the session offers %" PRIuz " mime types", count);
	if (!shadow_clipboard_session_changed(mutter->common.server, mimes, count))
		WLog_WARN(TAG, "clipboard: cannot announce the session's clipboard");
	return 0;
}

WINPR_ATTR_NODISCARD
static int mutter_on_selection_transfer(sd_bus_message* msg, void* data,
                                        WINPR_ATTR_UNUSED sd_bus_error* err)
{
	mutterShadowSubsystem* mutter = data;
	WINPR_ASSERT(mutter);

	const char* mime = nullptr;
	uint32_t serial = 0;
	if (sd_bus_message_read(msg, "su", &mime, &serial) < 0)
		return 0;

	/* Mutter cancels a transfer without a pipe after 15 s, and files may take longer.
	 * With its pipe, the application just waits for the data. */
	if ((strcmp(mime, SHADOW_CLIPBOARD_MIME_URI_LIST) == 0) ||
	    (strcmp(mime, SHADOW_CLIPBOARD_MIME_GNOME_FILES) == 0))
	{
		mutterClipboardPipe* pipe = calloc(1, sizeof(mutterClipboardPipe));
		if (!pipe)
		{
			mutter_clipboard_write_done(mutter, serial, FALSE);
			return 0;
		}
		pipe->serial = serial;
		pipe->fd = mutter_clipboard_call_for_fd(mutter, "SelectionWrite", "u", serial);
		if ((pipe->fd < 0) || !ArrayList_Append(mutter->clipboardPipes, pipe))
		{
			mutter_clipboard_pipe_free(pipe);
			mutter_clipboard_write_done(mutter, serial, FALSE);
			return 0;
		}
	}

	if (!shadow_clipboard_session_request(mutter->common.server, serial, mime))
	{
		const int fd = mutter_clipboard_take_pipe(mutter, serial);
		if (fd >= 0)
			(void)close(fd);
		mutter_clipboard_write_done(mutter, serial, FALSE);
	}
	return 0;
}

/* Without it the rest works: the clients simply get no clipboard channel. */
static void mutter_clipboard_enable(mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

	sd_bus_error err = SD_BUS_ERROR_NULL;
	if ((sd_bus_match_signal(mutter->bus, &mutter->selectionOwnerSlot, RD_NAME,
	                         mutter->rdSessionPath, RD_SESSION_IFACE, "SelectionOwnerChanged",
	                         mutter_on_selection_owner_changed, mutter) < 0) ||
	    (sd_bus_match_signal(mutter->bus, &mutter->selectionTransferSlot, RD_NAME,
	                         mutter->rdSessionPath, RD_SESSION_IFACE, "SelectionTransfer",
	                         mutter_on_selection_transfer, mutter) < 0))
		WLog_WARN(TAG, "cannot watch the session's clipboard: no clipboard");
	else
	{
		/* Mutter answers with a SelectionOwnerChanged for what the session holds now */
		const int enabled =
		    sd_bus_call_method(mutter->bus, RD_NAME, mutter->rdSessionPath, RD_SESSION_IFACE,
		                       "EnableClipboard", &err, nullptr, "a{sv}", 0);
		if (enabled < 0)
		{
			char buffer[128] = WINPR_C_ARRAY_INIT;
			WLog_WARN(TAG, "EnableClipboard failed: %s: no clipboard",
			          err.message ? err.message : winpr_strerror(-enabled, buffer, sizeof(buffer)));
		}
		else
		{
			mutter->clipboardEnabled = TRUE;
			mutter->clipboardPipes = ArrayList_New(FALSE);
			if (mutter->clipboardPipes)
				ArrayList_Object(mutter->clipboardPipes)->fnObjectFree = mutter_clipboard_pipe_free;
			mutter->common.ClipboardOffer = mutter_clipboard_offer;
			mutter->common.ClipboardRead = mutter_clipboard_read;
			mutter->common.ClipboardProvide = mutter_clipboard_provide;
			mutter->common.ClipboardFiles = mutter->clipboardPipes != nullptr;
		}
	}
	sd_bus_error_free(&err);
}

/* subsystem thread: a Lock was sent, and GNOME does not show its lock screen yet */
WINPR_ATTR_NODISCARD
static BOOL mutter_lock_pending(const mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);
	return (mutter->lockAskedAt != 0) &&
	       (GetTickCount64() - mutter->lockAskedAt < SCREEN_SAVER_LOCK_MS);
}

/* subsystem thread, in sd_bus_process: GNOME's lock screen is up, or gone */
static int mutter_on_lock_changed(sd_bus_message* message, void* userdata,
                                  WINPR_ATTR_UNUSED sd_bus_error* error)
{
	mutterShadowSubsystem* mutter = (mutterShadowSubsystem*)userdata;
	WINPR_ASSERT(mutter);

	int locked = 0;
	const BOOL known = sd_bus_message_read(message, "b", &locked) >= 0;
	const BOOL asked = mutter_lock_pending(mutter);
	if (!known || (!asked && (mutter->lockOwner == SHADOW_LOCK_ASKED)))
		mutter->lockOwner = SHADOW_LOCK_OTHERS;
	else
		mutter->lockOwner = shadow_lock_changed(mutter->lockOwner, locked != 0);
	if (!known || !locked)
		return 0;

	const BOOL unlock = asked && mutter->unlockAfterLock;
	mutter->lockAskedAt = 0;
	mutter->unlockAfterLock = FALSE;
	if (asked)
		WLog_INFO(TAG, "the session is locked again");
	if (unlock && !MessageQueue_Post(mutter->common.MsgPipe->In, nullptr, MUTTER_MSG_UNLOCK,
	                                 mutter->unlockCameBack ? mutter : nullptr, nullptr))
		WLog_WARN(TAG, "cannot ask for the session to unlock");
	return 0;
}

/* an answer to GetActive: is GNOME's lock screen up? < 0: GNOME does not say */
WINPR_ATTR_NODISCARD
static int mutter_read_locked(sd_bus_message* message, BOOL* locked)
{
	WINPR_ASSERT(locked);
	int active = 0;
	int rc = -sd_bus_message_get_errno(message);
	if (rc >= 0)
		rc = sd_bus_message_read(message, "b", &active);
	*locked = (rc >= 0) && (active != 0);
	return rc;
}

/* subsystem thread: ask whether GNOME's lock screen is up; answer hears it. No answer comes after
 * *slot is let go */
WINPR_ATTR_NODISCARD
static int mutter_ask_locked(mutterShadowSubsystem* mutter, sd_bus_slot** slot,
                             sd_bus_message_handler_t answer)
{
	WINPR_ASSERT(mutter);
	WINPR_ASSERT(slot);
	*slot = sd_bus_slot_unref(*slot);
	return sd_bus_call_method_async(mutter->bus, slot, SCREEN_SAVER_NAME, SCREEN_SAVER_PATH,
	                                SCREEN_SAVER_NAME, "GetActive", answer, mutter, "");
}

static int mutter_on_screen_saver_there(WINPR_ATTR_UNUSED sd_bus_message* message, void* userdata,
                                        WINPR_ATTR_UNUSED sd_bus_error* error)
{
	mutterShadowSubsystem* mutter = (mutterShadowSubsystem*)userdata;
	WINPR_ASSERT(mutter);
	mutter->relockSlot = sd_bus_slot_unref(mutter->relockSlot);
	return 0;
}

static void mutter_warm_screen_saver(mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);
	if (mutter_ask_locked(mutter, &mutter->relockSlot, mutter_on_screen_saver_there) < 0)
		WLog_DBG(TAG, "cannot ask for GNOME's lock screen");
}

/* subsystem thread, in sd_bus_process: what became of SetActive(false), or of Lock. GNOME Shell
 * (51) answers Lock when its lock screen comes up. It never does when the lock screen is up
 * already, nor when it may not lock (org.gnome.desktop.lockdown disable-lock-screen): then
 * lockAskedAt says that no lock screen came */
static int mutter_on_tell_answer(sd_bus_message* message, void* userdata,
                                 WINPR_ATTR_UNUSED sd_bus_error* error)
{
	mutterShadowSubsystem* mutter = (mutterShadowSubsystem*)userdata;
	WINPR_ASSERT(mutter);
	mutter->tellSlot = sd_bus_slot_unref(mutter->tellSlot);

	const sd_bus_error* err = sd_bus_message_get_error(message);
	if (!err)
		return 0;

	const BOOL silent = sd_bus_error_has_name(err, SD_BUS_ERROR_NO_REPLY) ||
	                    sd_bus_error_has_name(err, SD_BUS_ERROR_TIMEOUT);
	const char* why = err->message ? err->message : err->name;
	if (!mutter->toldLock)
	{
		WLog_WARN(TAG, "the login asked for the session to unlock, but GNOME did not: %s", why);
		return 0;
	}
	if (silent && (mutter->lockAskedAt == 0))
		return 0;
	mutter->lockAskedAt = 0;
	mutter->unlockAfterLock = FALSE;
	/* a lock that comes later is not known to be this one */
	mutter->lockOwner = SHADOW_LOCK_OTHERS;
	WLog_WARN(TAG, "the last client left, but the session is not locked again: %s",
	          silent ? "GNOME shows no lock screen" : why);
	return 0;
}

/* subsystem thread: SetActive(false), or Lock. Nothing waits for the answer
 * (mutter_on_tell_answer) */
WINPR_ATTR_NODISCARD
static int mutter_screen_tell(mutterShadowSubsystem* mutter, BOOL lock)
{
	WINPR_ASSERT(mutter);

	sd_bus_message* call = nullptr;
	int rc =
	    sd_bus_message_new_method_call(mutter->bus, &call, SCREEN_SAVER_NAME, SCREEN_SAVER_PATH,
	                                   SCREEN_SAVER_NAME, lock ? "Lock" : "SetActive");
	if ((rc >= 0) && !lock)
		rc = sd_bus_message_append(call, "b", 0);
	mutter->tellSlot = sd_bus_slot_unref(mutter->tellSlot);
	mutter->toldLock = lock;
	if (rc >= 0)
		rc = sd_bus_call_async(mutter->bus, &mutter->tellSlot, call, mutter_on_tell_answer, mutter,
		                       1000ull * SCREEN_SAVER_LOCK_MS);
	if (rc >= 0)
		rc = sd_bus_flush(mutter->bus);
	sd_bus_message_unref(call);
	return rc;
}

/* subsystem thread, in sd_bus_process: is the session a login wants to unlock locked? */
static int mutter_on_unlock_answer(sd_bus_message* message, void* userdata,
                                   WINPR_ATTR_UNUSED sd_bus_error* error)
{
	mutterShadowSubsystem* mutter = (mutterShadowSubsystem*)userdata;
	WINPR_ASSERT(mutter);
	mutter->unlockSlot = sd_bus_slot_unref(mutter->unlockSlot);

	/* it left before the answer: MUTTER_MSG_RELOCK comes */
	if (InterlockedCompareExchange(&mutter->clients, 0, 0) == 0)
		return 0;

	BOOL locked = FALSE;
	int rc = mutter_read_locked(message, &locked);
	const char* why = nullptr;
	if (rc < 0)
	{
		const sd_bus_error* err = sd_bus_message_get_error(message);
		why = err ? err->message : nullptr;
		/* GNOME Shell makes its screen shield (org.gnome.Shell.ScreenShield, which
		 * org.gnome.ScreenSaver forwards to) only with GDM on the system bus (gnome-shell
		 * js/ui/main.js, LoginManager.canLock()): without GDM nothing can lock, so there is
		 * nothing to unlock. Said once at INFO, then at DEBUG: no warning on every login. */
		if (sd_bus_error_has_name(err, SD_BUS_ERROR_SERVICE_UNKNOWN) ||
		    (why && strstr(why, "org.gnome.Shell.ScreenShield")))
		{
			if (!mutter->noShieldSaid)
				WLog_INFO(TAG, "this GNOME can't lock (no GDM): nothing to unlock (%s)",
				          why ? why : "");
			else
				WLog_DBG(TAG, "this GNOME can't lock (no GDM): nothing to unlock");
			mutter->noShieldSaid = TRUE;
			return 0;
		}
	}
	else if (locked && !shadow_lock_opens(mutter->lockOwner, mutter->unlockCameBack))
	{
		WLog_INFO(TAG, "an automatic reconnect: the session's lock stays as it is");
		/* opened at the lock screen later, it is locked again with the last client all the same */
		if (!mutter->virtualMonitor)
			mutter->unlockedByLogin = TRUE;
	}
	else if (locked)
	{
		mutter->lockOwner = SHADOW_LOCK_OTHERS;
		mutter->lockAskedAt = 0;
		mutter->unlockAfterLock = FALSE;
		rc = mutter_screen_tell(mutter, FALSE);
		if (rc >= 0)
		{
			WLog_INFO(TAG, "the login unlocked the session");
			/* a real screen goes back to its lock screen with the last client */
			if (!mutter->virtualMonitor)
				mutter->unlockedByLogin = TRUE;
		}
	}
	if (rc < 0)
	{
		char buffer[128] = WINPR_C_ARRAY_INIT;
		WLog_WARN(TAG, "the screen stays as it is: %s",
		          why ? why : winpr_strerror(-rc, buffer, sizeof(buffer)));
	}
	return 0;
}

/* subsystem thread. A client gets here with the user's password: a lock screen would only ask
 * for the same password again. On a real screen the desktop is then unlocked there too, for
 * anyone at the computer, while the client is connected (the owner, 2026-11-30: "yes, RDP login
 * unlocks it"; the README says so). */
static void mutter_unlock_screen(mutterShadowSubsystem* mutter, BOOL cameBack)
{
	WINPR_ASSERT(mutter);

	/* a login that waits for its answer counts on */
	const BOOL waits = mutter->unlockSlot || mutter->unlockAfterLock;
	mutter->unlockCameBack = cameBack && (!waits || mutter->unlockCameBack);
	/* the lock of the client before is still on its way: this one's unlock follows it */
	mutter->unlockAfterLock = mutter_lock_pending(mutter);
	const int rc = mutter_ask_locked(mutter, &mutter->unlockSlot, mutter_on_unlock_answer);
	if (rc < 0)
	{
		char buffer[128] = WINPR_C_ARRAY_INIT;
		WLog_WARN(TAG, "the screen stays as it is: %s",
		          winpr_strerror(-rc, buffer, sizeof(buffer)));
	}
}

/* subsystem thread, in sd_bus_process: was the session locked before mutter_relock_screen()? */
static int mutter_on_relock_answer(sd_bus_message* message, void* userdata,
                                   WINPR_ATTR_UNUSED sd_bus_error* error)
{
	mutterShadowSubsystem* mutter = (mutterShadowSubsystem*)userdata;
	WINPR_ASSERT(mutter);
	mutter->relockSlot = sd_bus_slot_unref(mutter->relockSlot);

	BOOL locked = FALSE;
	if ((mutter_read_locked(message, &locked) < 0) || !locked)
		return 0;
	mutter->lockAskedAt = 0;
	mutter->lockOwner = SHADOW_LOCK_OTHERS;
	WLog_INFO(TAG, "the session was locked already");
	return 0;
}

/* subsystem thread: the last client went (or the server ends). A real screen that a client's
 * login unlocked is locked again: anyone at the computer saw the desktop only while a client was
 * connected. Only when the login unlocked it; a session with a monitor of its own stays as it
 * is. Lock, not SetActive: it locks whatever the lock-enabled setting says. */
static void mutter_relock_screen(mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

	mutter->unlockAfterLock = FALSE;
	mutter->unlockSlot = sd_bus_slot_unref(mutter->unlockSlot);
	if (!mutter->unlockedByLogin)
		return;
	mutter->unlockedByLogin = FALSE;
	if (!mutter->bus)
		return;

	/* The question goes first, so its answer is from before the lock. Lock all the same when the
	 * lock screen is up already: "active" can be a dark screen that is not locked yet */
	mutter->lockAskedAt = GetTickCount64();
	mutter->lockOwner = SHADOW_LOCK_ASKED;
	int rc = mutter_ask_locked(mutter, &mutter->relockSlot, mutter_on_relock_answer);
	if (rc < 0)
	{
		WLog_DBG(TAG, "cannot ask whether the session is locked");
		mutter->lockOwner = SHADOW_LOCK_OTHERS;
	}
	rc = mutter_screen_tell(mutter, TRUE);
	if (rc < 0)
	{
		mutter->lockAskedAt = 0;
		mutter->lockOwner = SHADOW_LOCK_OTHERS;
		char buffer[128] = WINPR_C_ARRAY_INIT;
		WLog_WARN(TAG, "the last client left, but the session could not be locked again: %s",
		          winpr_strerror(-rc, buffer, sizeof(buffer)));
		return;
	}
	WLog_INFO(TAG, "the last client left: GNOME is asked to lock the session (a login had "
	               "unlocked it)");
}

static void mutter_shadow_process_message(mutterShadowSubsystem* mutter, wMessage* message)
{
	WINPR_ASSERT(mutter);
	WINPR_ASSERT(message);

	switch (message->id)
	{
		case SHADOW_MSG_IN_REFRESH_REQUEST_ID:
			mutter_shadow_refresh(mutter);
			break;

		case MUTTER_MSG_VIRTUAL_SIZE:
		{
			const UINT32 width = (UINT32)(size_t)message->wParam;
			const UINT32 height = (UINT32)(size_t)message->lParam;
			mutter_virtual_resize(mutter, width, height);
			/* one monitor for the next server too (with several, only output 0 changed) */
			if (mutter->outputCount <= 1)
			{
				const rdpMonitor one = { .width = (INT32)width,
					                     .height = (INT32)height,
					                     .is_primary = 1,
					                     .attributes = { .desktopScaleFactor =
					                                         mutter->outputs[0].scaleFactor } };
				mutter_layout_save(mutter->shell, &one, 1);
			}
		}
		break;

		case MUTTER_MSG_LAYOUT:
			mutter_apply_layout(mutter, (const MUTTER_LAYOUT*)message->context);
			(void)InterlockedIncrement(&mutter->layoutsTaken);
			break;

		case MUTTER_MSG_INPUT_GONE:
		case MUTTER_MSG_RETURN:
			/* only wakes the thread: mutter_input_check and mutter_memory_check do the work */
			break;

		case MUTTER_MSG_UNLOCK:
			mutter_unlock_screen(mutter, message->wParam != nullptr);
			break;

		case MUTTER_MSG_RELOCK:
			/* another client came meanwhile: the session is locked when that one leaves */
			if (InterlockedCompareExchange(&mutter->clients, 0, 0) == 0)
				mutter_relock_screen(mutter);
			break;

		case MUTTER_MSG_CLIPBOARD_OFFER:
			mutter_clipboard_set_selection(mutter, message->context);
			break;

		case MUTTER_MSG_CLIPBOARD_READ:
			mutter_clipboard_start_read(mutter, message);
			break;

		case MUTTER_MSG_CLIPBOARD_PROVIDE:
			mutter_clipboard_start_write(mutter, message);
			break;

		case MUTTER_MSG_CLIPBOARD_WRITE_DONE:
		{
			const mutterClipboardJob* job = message->context;
			WINPR_ASSERT(job);
			mutter_clipboard_write_done(mutter, job->serial, job->ok);
		}
		break;

		default:
			WLog_ERR(TAG, "Unknown message id: %" PRIu32 "", message->id);
			break;
	}

	if (message->Free)
		message->Free(message);
}

/* Mutter ended the stream: record the same monitor again in the running
 * session. Its node comes with PipeWireStreamAdded (see mutter_reconnect). */
static void mutter_record_again(mutterShadowSubsystem* mutter, mutterOutput* output)
{
	WINPR_ASSERT(mutter);
	WINPR_ASSERT(output);

	output->streamGone = FALSE;
	const char* connector =
	    mutter->connectors[mutter->virtualMonitor
	                           ? mutter->common.selectedMonitor
	                           : MIN(output->monitor, MUTTER_SHADOW_MAX_MONITORS - 1)];
	if (mutter->virtualMonitor)
		WLog_INFO(TAG, "Mutter ended the stream of output %" PRIu32 ": recording it again",
		          output->index);
	else
		WLog_INFO(TAG, "Mutter ended the stream of %s (its layout changed): recording it again",
		          connector[0] ? connector : "the primary monitor");

	output->streamAddedSlot = sd_bus_slot_unref(output->streamAddedSlot);
	free(output->streamPath);
	output->streamPath = nullptr;
	output->connector[0] = '\0';
	if (mutter->outputCount > 1)
	{
		mutter->layoutPending = TRUE;
		mutter->layoutAt = GetTickCount64();
	}

	sd_bus_error err = SD_BUS_ERROR_NULL;
	int started = -1;
	if (mutter_record_monitor(mutter, output, connector))
	{
		output->awaitNode = TRUE;
		started = sd_bus_call_method(mutter->bus, SC_NAME, output->streamPath, SC_STREAM_IFACE,
		                             "Start", &err, nullptr, "");
		if (started < 0)
		{
			char buffer[128] = WINPR_C_ARRAY_INIT;
			WLog_ERR(TAG, "ScreenCast.Stream.Start failed: %s",
			         err.message ? err.message : winpr_strerror(-started, buffer, sizeof(buffer)));
		}
	}
	sd_bus_error_free(&err);

	if (started < 0)
	{
		/* the session closed meanwhile, or the monitor is gone (unplugged, or
		 * disabled): nothing left to share either way */
		output->awaitNode = FALSE;
		while (sd_bus_process(mutter->bus, nullptr) > 0)
		{
		}
		if (!mutter->closed)
			mutter->monitorGone = TRUE;
		mutter->closed = TRUE;
	}
}

/* The recorded outputs' places in the desktop: their monitors' places in GNOME's layout, from
 * the top left of the box around them */
static void mutter_place_outputs(mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);
	const rdpShadowSubsystem* subsystem = &mutter->common;
	const UINT32 monitors = MIN(subsystem->numMonitors, ARRAYSIZE(subsystem->monitors));

	INT32 left = INT32_MAX;
	INT32 top = INT32_MAX;
	for (UINT32 i = 0; i < mutter->outputCount; i++)
	{
		const mutterOutput* output = &mutter->outputs[i];
		if (!output->used || (output->monitor >= monitors))
			continue;
		left = MIN(left, subsystem->monitors[output->monitor].left);
		top = MIN(top, subsystem->monitors[output->monitor].top);
	}
	/* the client threads map the pointer with the outputs' places */
	EnterCriticalSection(&mutter->eiLock);
	for (UINT32 i = 0; i < mutter->outputCount; i++)
	{
		mutterOutput* output = &mutter->outputs[i];
		if (!output->used || (output->monitor >= monitors))
			continue;
		output->x = subsystem->monitors[output->monitor].left - left;
		output->y = subsystem->monitors[output->monitor].top - top;
		output->fullPaint = TRUE;
	}
	LeaveCriticalSection(&mutter->eiLock);
}

static void mutter_count_outputs(mutterShadowSubsystem* mutter)
{
	UINT32 last = 0;
	for (UINT32 i = 0; i < MUTTER_SHADOW_MAX_MONITORS; i++)
	{
		if (mutter->outputs[i].used)
			last = i + 1;
	}
	mutter->outputCount = last;
}

/* A client picked GNOME's monitors, or the last client left and the monitors of the server's
 * start come back (shadow_subsystem_apply_pick(): the server's selected monitor, or monitorsMask
 * with SHADOW_MONITORS_CHOICE_SOME; the caller logs which): one stream per monitor in the
 * running session. A monitor newly picked gets an output of its own and its stream is started
 * first; only once every one started are the streams of the monitors left out stopped, so a
 * monitor that cannot be recorded leaves what was shared as it was. Each node comes with
 * PipeWireStreamAdded (mutter_reconnect), then its size (mutter_on_param_changed sizes the
 * monitor and resizes the screen if the picture differs). */
WINPR_ATTR_NODISCARD
static BOOL mutter_shadow_pick_screens(rdpShadowSubsystem* subsystem, UINT32 selected, BOOL all)
{
	mutterShadowSubsystem* mutter = (mutterShadowSubsystem*)subsystem;
	WINPR_ASSERT(mutter);
	const UINT32 monitors = MIN(subsystem->numMonitors, MUTTER_SHADOW_MAX_MONITORS);
	if (mutter->virtualMonitor || mutter->closed || all || (selected >= monitors))
		return FALSE;
	const rdpShadowServer* server = subsystem->server;
	const UINT32 valid = (monitors >= 32) ? UINT32_MAX : ((1u << monitors) - 1u);
	const UINT32 wanted =
	    ((server && (server->monitorsChoice == SHADOW_MONITORS_CHOICE_SOME)) ? server->monitorsMask
	                                                                         : (1u << selected)) &
	    valid;
	if (wanted == 0)
		return FALSE;
	const BOOL one = (wanted & (wanted - 1)) == 0;

	UINT32 have = 0;
	for (UINT32 i = 0; i < mutter->outputCount; i++)
	{
		if (mutter->outputs[i].used && (mutter->outputs[i].monitor < 32))
			have |= 1u << mutter->outputs[i].monitor;
	}

	BOOL started[MUTTER_SHADOW_MAX_MONITORS] = WINPR_C_ARRAY_INIT;
	BOOL ok = TRUE;
	for (UINT32 m = 0; ok && (m < monitors); m++)
	{
		if (((wanted & ~have) & (1u << m)) == 0)
			continue;
		UINT32 k = 0;
		while ((k < MUTTER_SHADOW_MAX_MONITORS) && mutter->outputs[k].used)
			k++;
		const char* connector = mutter->connectors[m];
		if (k == MUTTER_SHADOW_MAX_MONITORS)
		{
			WLog_WARN(TAG, "no output left to record %s: kept what was shared", connector);
			ok = FALSE;
			break;
		}
		mutterOutput* output = &mutter->outputs[k];
		output->monitor = m;
		output->primary = FALSE;
		/* a place in the desktop once its node and size are there (mutter_place_outputs) */
		output->x = 0;
		output->y = 0;
		const MONITOR_DEF* def = &subsystem->monitors[m];
		if (!mutter_output_start(mutter, output, (UINT32)(def->right - def->left + 1),
		                         (UINT32)(def->bottom - def->top + 1)))
		{
			WLog_WARN(TAG, "%s cannot be recorded: kept what was shared",
			          connector[0] ? connector : "the primary monitor");
			ok = FALSE;
			break;
		}
		started[k] = TRUE;
		mutter->outputCount = MAX(mutter->outputCount, k + 1);
		WLog_INFO(TAG, "recording %s %s", connector[0] ? connector : "the primary monitor",
		          one ? "instead" : "too");
	}

	for (UINT32 i = 0; i < MUTTER_SHADOW_MAX_MONITORS; i++)
	{
		mutterOutput* output = &mutter->outputs[i];
		if (!output->used)
			continue;
		/* a failed pick undoes what it started; a pick taken stops the monitors left out */
		const BOOL drop = ok ? (!started[i] && ((output->monitor >= 32) ||
		                                        ((wanted & (1u << output->monitor)) == 0)))
		                     : started[i];
		if (drop)
			mutter_output_stop(mutter, output);
	}
	mutter_count_outputs(mutter);
	mutter_place_outputs(mutter);
	/* the desktop keeps its last size until the new streams have theirs: their first format
	 * compares with it (mutter_on_param_changed) */
	return ok;
}

#define MUTTER_INPUT_RETRY_MIN_MS 100u
#define MUTTER_INPUT_RETRY_MAX_MS 5000u
#define MUTTER_INPUT_TELL_MS 3000u
#define MUTTER_INPUT_LOST_TEXT                                                                \
	"The desktop does not take the mouse and keyboard right now; the server keeps trying to " \
	"connect them again."

/* Subsystem thread. GNOME closes the libei connection with the session going on when it cannot
 * add a device (12-13 and 12-15: after a stream that streamed again), and nothing brought it
 * back: the picture went on and no key or click of any client arrived, reconnects included. So
 * the devices go, and a new connection is made, at once the first time, then with longer waits.
 * GNOME releases what the old connection's devices held when it drops it. The clients are told
 * when it takes longer, and when it is over. */
static void mutter_input_check(mutterShadowSubsystem* mutter, HANDLE* eiEvent)
{
	WINPR_ASSERT(mutter);
	WINPR_ASSERT(eiEvent);

	if (mutter->closed || mutter->inputOff)
		return;

	const UINT64 now = GetTickCount64();
	EnterCriticalSection(&mutter->eiLock);
	/* also a new connection GNOME gives no devices */
	const BOOL gone =
	    mutter->ei && (mutter->inputGone ||
	                   (mutter->inputLostAt && !(mutter->pointerReady && mutter->keyboardReady) &&
	                    (now - mutter->inputConnectAt > MUTTER_INPUT_RETRY_MAX_MS)));
	/* A new connection is a call that waits for GNOME, up to MUTTER_INPUT_CALL_TIMEOUT_US: not
	 * while it ends, this thread has to see that. One that stays there gets it afterwards; what
	 * is connected goes on meanwhile. */
	const BOOL ends = session_end_bus_ends(mutter->sessionEnd);
	const BOOL renew = mutter->ei && !gone && mutter->inputRenew && !ends;
	const BOOL ready =
	    mutter->ei && !gone && !renew && mutter->pointerReady && mutter->keyboardReady;
	LeaveCriticalSection(&mutter->eiLock);

	if (ready)
	{
		if (mutter->inputLostAt)
		{
			WLog_INFO(TAG, "input works again after %" PRIu64 " ms", now - mutter->inputLostAt);
			if (InterlockedExchange(&mutter->inputTold, 0) != 0)
				shadow_subsystem_notice(&mutter->common, nullptr,
				                        "The desktop takes the mouse and keyboard again.");
			/* GNOME gives devices: no long wait if it closes this one soon */
			mutter->inputRetryDelay = MIN(mutter->inputRetryDelay, MUTTER_INPUT_RETRY_MIN_MS);
		}
		mutter->inputLostAt = 0;
		return;
	}

	if (gone || renew)
	{
		/* one that worked for a while: at once; one that went at once: later and later */
		const BOOL worked = now - mutter->inputConnectAt > MUTTER_INPUT_RETRY_MAX_MS;
		if (worked || renew)
			mutter->inputRetryDelay = 0;
		mutter->inputRetryAt = now + mutter->inputRetryDelay;
		if (!mutter->inputLostAt)
			mutter->inputLostAt = now;
		if (gone)
			WLog_WARN(TAG,
			          "GNOME closed the libei connection: connecting the input again in %" PRIu32
			          " ms",
			          mutter->inputRetryDelay);
		else
			WLog_DBG(TAG, "a new libei connection, so that GNOME holds no key or button");

		if (*eiEvent)
			(void)CloseHandle(*eiEvent);
		*eiEvent = nullptr;
		EnterCriticalSection(&mutter->eiLock);
		mutter->keyboard = ei_device_unref(mutter->keyboard);
		mutter->pointer = ei_device_unref(mutter->pointer);
		mutter->keyboardReady = FALSE;
		mutter->pointerReady = FALSE;
		mutter_log_late(mutter->keysDown, sizeof(mutter->keysDown), mutter->pointerButtons,
		                "with a new connection to GNOME");
		mutter_input_forget_held(mutter);
		mutter->inputRenew = FALSE;
		mutter->pointerReplaceUntil = 0;
		mutter->pointerPressUntil = 0;
		mutter->lockedModsKnown = FALSE;
		mutter->ei = ei_unref(mutter->ei);
		mutter->inputGone = FALSE;
		LeaveCriticalSection(&mutter->eiLock);
	}

	if (!mutter->ei && !ends && (now >= mutter->inputRetryAt))
	{
		mutter->inputRetryDelay = MIN(MAX(2 * mutter->inputRetryDelay, MUTTER_INPUT_RETRY_MIN_MS),
		                              MUTTER_INPUT_RETRY_MAX_MS);
		if (mutter_input_connect(mutter))
			*eiEvent = CreateFileDescriptorEventA(nullptr, FALSE, FALSE, ei_get_fd(mutter->ei),
			                                      WINPR_FD_READ);
		else
			mutter->inputRetryAt = GetTickCount64() + mutter->inputRetryDelay;
	}

	if (mutter->inputLostAt && (now - mutter->inputLostAt >= MUTTER_INPUT_TELL_MS) &&
	    (InterlockedExchange(&mutter->inputTold, 1) == 0))
	{
		WLog_WARN(TAG, "no input for %" PRIu64 " ms: the clients are told",
		          now - mutter->inputLostAt);
		shadow_subsystem_notice(&mutter->common, nullptr, MUTTER_INPUT_LOST_TEXT);
	}
}

/* The new node is there: the same PipeWire stream connects to it */
static void mutter_reconnect(mutterShadowSubsystem* mutter, mutterOutput* output)
{
	WINPR_ASSERT(mutter);
	WINPR_ASSERT(output);

	output->reconnect = FALSE;
	if (!mutter_stream_connect_node(mutter, output))
	{
		mutter->monitorGone = TRUE;
		mutter->closed = TRUE;
		return;
	}
	mutter_read_stream_parameters(mutter, output);
	output->fullPaint = TRUE;
	WLog_INFO(TAG, "output %" PRIu32 ": sharing again from PipeWire node %" PRIu32, output->index,
	          output->nodeId);
}

/* ------------------------------------------------------------------------ */
/* the picture's memory while nobody is connected (/free-memory-after)        */
/* ------------------------------------------------------------------------ */

/* Subsystem thread, nobody is connected. PipeWire's buffers (up to 16 whole pictures for each
 * output) are shared by GNOME and this server, and go on both sides with our end of the stream.
 * GNOME's screen cast session, its node and with it the virtual monitor with its windows stay, and
 * so do the keyboard, the mouse and the sound: never end the session for this. FALSE: a client
 * came meanwhile. */
WINPR_ATTR_NODISCARD
static BOOL mutter_memory_free(mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

	/* A client counts itself first and looks at memoryFree then (mutter_shadow_client_connect):
	 * either it is seen here, or it sees this and holds its mouse. */
	EnterCriticalSection(&mutter->eiLock);
	const BOOL idle = InterlockedCompareExchange(&mutter->clients, 0, 0) == 0;
	if (idle)
		mutter->memoryFree = TRUE;
	LeaveCriticalSection(&mutter->eiLock);
	if (!idle)
		return FALSE;

	for (UINT32 i = 0; i < mutter->outputCount; i++)
	{
		mutterOutput* output = &mutter->outputs[i];
		if (output->stream)
			pw_stream_destroy(output->stream);
		output->stream = nullptr;
		/* the next stream counts its buffers anew */
		output->haveSeq = FALSE;
		output->gapPending = FALSE;
		output->wholeFrameResumeAt = 0;
		output->wholeFrameWaits = FALSE;
		output->returning = FALSE;
	}
	/* the staged picture (mutter_back_ready makes a new one); each staged change is in the surface
	 */
	free(mutter->back);
	mutter->back = nullptr;
	WLog_INFO(TAG,
	          "nobody was connected for %" PRIu32 " s: the picture's memory is given back, the "
	          "desktop goes on",
	          mutter->common.server->freeMemoryAfter);
	return TRUE;
}

/* Subsystem thread: a client is there, or comes. Its size or its layout was taken first
 * (mutter_output_resize keeps them for this), so the streams ask for them at once. */
static void mutter_memory_return(mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

	EnterCriticalSection(&mutter->eiLock);
	mutter->memoryFree = FALSE;
	LeaveCriticalSection(&mutter->eiLock);

	BOOL any = FALSE;
	for (UINT32 i = 0; i < mutter->outputCount; i++)
	{
		mutterOutput* output = &mutter->outputs[i];
		/* one without a node gets its stream once GNOME has made it (mutter_reconnect) */
		if (!output->used || !output->haveNode)
			continue;
		mutter_reconnect(mutter, output);
		if (mutter->closed)
			return;
		output->returning = TRUE;
		any = TRUE;
	}
	if (!any)
	{
		EnterCriticalSection(&mutter->eiLock);
		mutter->returnUntil = 0;
		LeaveCriticalSection(&mutter->eiLock);
	}
	WLog_INFO(TAG, "a client comes: the picture's memory is taken again");
}

/* Subsystem thread: the first picture of an output that came back. GNOME replaces the libei pointer
 * when a stream streams again, before it records a picture of it. So with the last output's first
 * picture the new pointer is there or on its way, and what is clicked now goes to that one. */
static void mutter_memory_returned(mutterShadowSubsystem* mutter, mutterOutput* output)
{
	WINPR_ASSERT(mutter);
	WINPR_ASSERT(output);

	output->returning = FALSE;
	if (mutter_memory_returning(mutter))
		return;

	const UINT64 now = GetTickCount64();
	EnterCriticalSection(&mutter->eiLock);
	if (mutter->ei && !mutter->inputGone && !mutter->inputRenew)
	{
		mutter_process_ei_events(mutter);
		if (!mutter->pointerReady)
			mutter->pointerReplaceUntil = now + MUTTER_POINTER_REPLACE_MAX_MS;
	}
	mutter->returnUntil = 0;
	LeaveCriticalSection(&mutter->eiLock);
	WLog_INFO(TAG, "the picture is back");
}

/* Subsystem thread, each round: is it time to give the memory back, or to take it again? */
static void mutter_memory_check(mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

	const rdpShadowServer* server = mutter->common.server;
	if (!server || (server->freeMemoryAfter == 0))
		return;

	const UINT64 now = GetTickCount64();
	if (InterlockedCompareExchange(&mutter->clients, 0, 0) > 0)
	{
		mutter->idleSince = 0;
		if (mutter->memoryFree)
			mutter_memory_return(mutter);
		if (mutter_memory_returning(mutter))
		{
			if (now < mutter->returnUntil)
				return;
			WLog_WARN(TAG, "GNOME sent no new picture: the clients get the last one");
			for (UINT32 i = 0; i < mutter->outputCount; i++)
				mutter->outputs[i].returning = FALSE;
		}
		/* what the client asked for meanwhile: its cursor too */
		if (mutter->refreshWaits)
			mutter_shadow_refresh(mutter);
		return;
	}
	if (mutter->idleSince == 0)
		mutter->idleSince = now;
	if (mutter->memoryFree || (now - mutter->idleSince < 1000ull * server->freeMemoryAfter))
		return;

	/* not in the middle of something GNOME still answers */
	if (mutter->layoutPending)
		return;
	for (UINT32 i = 0; i < mutter->outputCount; i++)
	{
		const mutterOutput* output = &mutter->outputs[i];
		if (output->used && (output->streamGone || output->awaitNode || output->reconnect ||
		                     output->wholeFrameResumeAt))
			return;
	}
	if (!mutter_memory_free(mutter))
		mutter->idleSince = 0;
}

WINPR_ATTR_NODISCARD
static DWORD WINAPI mutter_shadow_subsystem_thread(LPVOID arg)
{
	mutterShadowSubsystem* mutter = (mutterShadowSubsystem*)arg;
	WINPR_ASSERT(mutter);

	wMessagePipe* MsgPipe = mutter->common.MsgPipe;
	HANDLE events[5] = WINPR_C_ARRAY_INIT;
	DWORD count = 0;

	HANDLE busEvent = CreateFileDescriptorEventA(nullptr, FALSE, FALSE, sd_bus_get_fd(mutter->bus),
	                                             WINPR_FD_READ);
	HANDLE pwEvent = CreateFileDescriptorEventA(nullptr, FALSE, FALSE, pw_loop_get_fd(mutter->loop),
	                                            WINPR_FD_READ);
	HANDLE eiEvent = mutter->ei ? CreateFileDescriptorEventA(nullptr, FALSE, FALSE,
	                                                         ei_get_fd(mutter->ei), WINPR_FD_READ)
	                            : nullptr;
	if (!busEvent || !pwEvent || (mutter->ei && !eiEvent))
	{
		WLog_ERR(TAG, "cannot wait on the session's connections");
		goto out;
	}

	events[count++] = mutter->stopEvent;
	events[count++] = MessageQueue_Event(MsgPipe->In);
	events[count++] = busEvent;
	events[count++] = pwEvent;

	while (1)
	{
		/* libei's is the last: it comes and goes with the connection (mutter_input_check) */
		events[4] = eiEvent;
		/* sd-bus may want to run before its fd is readable (a queued message, a
		 * call's deadline): its timeout is an absolute CLOCK_MONOTONIC time */
		uint64_t usec = UINT64_MAX;
		DWORD timeout = 1000;
		if ((sd_bus_get_timeout(mutter->bus, &usec) >= 0) && (usec != UINT64_MAX))
		{
			struct timespec ts = WINPR_C_ARRAY_INIT;
			(void)clock_gettime(CLOCK_MONOTONIC, &ts);
			const uint64_t now = (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
			const uint64_t waitMs = (usec > now) ? (usec - now + 999) / 1000 : 0;
			timeout = (DWORD)MIN(waitMs, 1000);
		}
		for (UINT32 i = 0; i < mutter->outputCount; i++)
		{
			if (mutter->outputs[i].used && mutter->outputs[i].streamGone)
				timeout = MIN(timeout, 50);
		}
		if (mutter->layoutPending)
			timeout = MIN(timeout, 100);
		for (UINT32 i = 0; i < mutter->outputCount; i++)
		{
			if (mutter->outputs[i].used)
				timeout = mutter_whole_frame_timeout(&mutter->outputs[i], timeout);
		}

		/* input that is gone, also without a word on libei's fd (a client's thread found out) */
		if (mutter->inputLostAt || mutter->inputGone)
			timeout = MIN(timeout, 50);
		if (mutter->inputRenew && !session_end_bus_ends(mutter->sessionEnd))
			timeout = 0;

		const DWORD status =
		    WaitForMultipleObjects(eiEvent ? count + 1 : count, events, FALSE, timeout);
		if ((status == WAIT_FAILED) || (WaitForSingleObject(mutter->stopEvent, 0) == WAIT_OBJECT_0))
			break;

		while (sd_bus_process(mutter->bus, nullptr) > 0)
		{
		}
		(void)sd_bus_flush(mutter->bus);
		session_end_bus_process(mutter->sessionEnd);
		if (mutter->closed && !mutter->closedLogged)
		{
			/* The user stopped the sharing (GNOME's screen sharing indicator, or anything
			 * that inhibits remote access), or GNOME Shell is gone. The server ends with
			 * success, so a service restarted on failure does not share the screen again
			 * against the user's choice. */
			if (mutter->shellGone)
				WLog_WARN(TAG, "GNOME Shell left the session: the server ends");
			else if (mutter->monitorGone)
				WLog_WARN(TAG, "the shared monitor is gone: the server ends");
			else
				WLog_WARN(TAG, "the GNOME session stopped the sharing (its user did, or GNOME "
				               "Shell is ending): the server ends");
			mutter->closedLogged = TRUE;
			/* GNOME's own word: mutter_shadow_end_reason() finds out whether its user meant it */
			mutter->sharingClosed =
			    !mutter->shellGone && !mutter->monitorGone && (mutter->closedBy[0] != '\0');
			if (mutter->common.server && mutter->sharingClosed)
				shadow_server_sharing_closed(mutter->common.server);
			else if (mutter->common.server)
				(void)SetEvent(mutter->common.server->StopEvent);
		}

		/* A new picture waits until the clients took it, and a client may be waiting to press on a
		 * new libei connection: that comes first. */
		if (mutter->inputRenew && !mutter->closed)
			mutter_input_check(mutter, &eiEvent);

		pw_loop_enter(mutter->loop);
		(void)pw_loop_iterate(mutter->loop, 0);
		pw_loop_leave(mutter->loop);

		/* a client's pick of another monitor, between two frames */
		if (!mutter->virtualMonitor && !mutter->closed)
			shadow_subsystem_apply_pick(&mutter->common);

		/* a Closed that follows the node's end (the user stopped the sharing)
		 * wins over recording the monitor again; so does the desktop's end */
		const BOOL ends = session_end_bus_ends(mutter->sessionEnd);
		for (UINT32 i = 0; i < mutter->outputCount; i++)
		{
			mutterOutput* output = &mutter->outputs[i];
			if (!output->used)
				continue;
			if (output->streamGone && !mutter->closed && !ends &&
			    (GetTickCount64() - output->streamGoneAt >= MUTTER_STREAM_GONE_GRACE_MS))
				mutter_record_again(mutter, output);
			/* (not while the memory is given back: once a client comes) */
			if (output->reconnect && !mutter->memoryFree && !mutter->closed && !ends)
				mutter_reconnect(mutter, output);
			if (!output->streamGone && !mutter->closed)
				mutter_whole_frame_check(output);
		}
		if (mutter->layoutPending && !mutter->closed && !ends && mutter_layout_ready(mutter))
			mutter_apply_monitors_config(mutter);

		if (mutter->ei)
		{
			EnterCriticalSection(&mutter->eiLock);
			mutter_process_ei_events(mutter);
			LeaveCriticalSection(&mutter->eiLock);
		}
		mutter_input_check(mutter, &eiEvent);

		wMessage message = WINPR_C_ARRAY_INIT;
		while (MessageQueue_Peek(MsgPipe->In, &message, TRUE))
		{
			if (message.id == WMQ_QUIT)
				goto out;
			mutter_shadow_process_message(mutter, &message);
		}
		/* after a client's size or layout, so its streams come back with them */
		if (!mutter->closed && !session_end_bus_ends(mutter->sessionEnd))
			mutter_memory_check(mutter);
	}

out:
	/* the server ends: a real screen a login unlocked does not stay unlocked */
	mutter_relock_screen(mutter);
	if (busEvent)
		(void)CloseHandle(busEvent);
	if (pwEvent)
		(void)CloseHandle(pwEvent);
	if (eiEvent)
		(void)CloseHandle(eiEvent);
	ExitThread(0);
	return 0;
}

WINPR_ATTR_NODISCARD
static BOOL mutter_shadow_client_resize(rdpShadowSubsystem* subsystem, rdpShadowClient* client,
                                        UINT32 width, UINT32 height);
WINPR_ATTR_NODISCARD
static BOOL mutter_shadow_client_layout(rdpShadowSubsystem* subsystem, rdpShadowClient* client,
                                        const rdpMonitor* monitors, UINT32 count);
WINPR_ATTR_NODISCARD
static BOOL mutter_layout_request(mutterShadowSubsystem* mutter, MUTTER_LAYOUT* layout);

WINPR_ATTR_NODISCARD
static int mutter_shadow_subsystem_init(rdpShadowSubsystem* subsystem)
{
	mutterShadowSubsystem* mutter = (mutterShadowSubsystem*)subsystem;
	WINPR_ASSERT(mutter);

	/* what the clients see of this host (General Capability Set) */
	WINPR_ASSERT(subsystem->server);
	if (!freerdp_settings_set_uint32(subsystem->server->settings, FreeRDP_OsMajorType,
	                                 OSMAJORTYPE_UNIX) ||
	    !freerdp_settings_set_uint32(subsystem->server->settings, FreeRDP_OsMinorType,
	                                 OSMINORTYPE_NATIVE_WAYLAND))
		return -1;

	const int opened = sd_bus_open_user(&mutter->bus);
	if (opened < 0)
	{
		char buffer[128] = WINPR_C_ARRAY_INIT;
		WLog_ERR(TAG,
		         "cannot connect to the session bus: %s (start the server inside the GNOME "
		         "session, as its user)",
		         winpr_strerror(-opened, buffer, sizeof(buffer)));
		return -1;
	}

	if (!mutter_wait_for_name(mutter->bus, RD_NAME, MUTTER_NAME_TIMEOUT_MS))
	{
		WLog_ERR(TAG, "%s is not on the session bus: is this a GNOME session?", RD_NAME);
		return -1;
	}

	UINT32 count = 0;
	mutter->virtualMonitor = mutter_virtual_size(&mutter->virtualWidth, &mutter->virtualHeight);
	/* the last client's layout wins over the default size: the monitors come back as they were */
	MUTTER_LAYOUT last = WINPR_C_ARRAY_INIT;
	mutter_note_shell(mutter);
	const BOOL haveLast = mutter->virtualMonitor && mutter_layout_load(mutter->shell, &last);
	(void)InterlockedExchange(&mutter->hadClient, haveLast ? 1 : 0);
	for (UINT32 i = 0; haveLast && (i < last.count); i++)
	{
		const rdpMonitor* m = &last.monitors[i];
		if (!m->is_primary)
			continue;
		mutter->virtualWidth = mutter_virtual_side((UINT32)m->width, 320);
		mutter->virtualHeight = mutter_virtual_side((UINT32)m->height, 200);
		mutter->outputs[0].scaleFactor = m->attributes.desktopScaleFactor;
	}
	mutter->outputs[0].wantWidth = mutter->virtualWidth;
	mutter->outputs[0].wantHeight = mutter->virtualHeight;
	{
		/* on unless "0" */
		// NOLINTNEXTLINE(concurrency-mt-unsafe)
		const char* check = getenv(MUTTER_DAMAGE_CHECK_ENV);
		mutter->damageCheck = !check || (strcmp(check, "0") != 0);
		if (!mutter->damageCheck)
			WLog_INFO(TAG, "the check for changes Mutter left out of its damage is off");
		/* on unless "0" */
		// NOLINTNEXTLINE(concurrency-mt-unsafe)
		const char* keep = getenv(MUTTER_KEEP_MONITORS_ENV);
		mutter->keepMonitors = !keep || (strcmp(keep, "0") != 0);
		if (!mutter->keepMonitors)
			WLog_INFO(
			    TAG, "a client with fewer monitors takes the others away (" MUTTER_KEEP_MONITORS_ENV
			         "=0)");
	}
	if (mutter->virtualMonitor)
	{
		mutter->common.ClientResize = mutter_shadow_client_resize;
		mutter->common.ClientLayout = mutter_shadow_client_layout;
		/* the virtual monitors made for a client's monitors are all shared, each one listed
		 * (mutter_set_monitor_size) */
		subsystem->allMonitors = SHADOW_ALL_MONITORS_DEFAULT;
		/* one monitor, this server's own */
		subsystem->monitors[0] = (MONITOR_DEF){ 0, 0, (INT32)mutter->virtualWidth - 1,
			                                    (INT32)mutter->virtualHeight - 1, 1 };
		mutter->connectors[0][0] = '\0';
		count = 1;
	}
	else
	{
		WLog_DBG(TAG, "DisplayConfig.GetCurrentState");
		count = mutter_list_monitors(mutter->bus, subsystem->monitors, mutter->connectors,
		                             MUTTER_SHADOW_MAX_MONITORS);
		/* one of GNOME's monitors, recorded by its connector: a client may pick others while
		 * connected (mutter_shadow_pick_screens), one stream each */
		subsystem->LivePick = SHADOW_LIVE_PICK_ONE | SHADOW_LIVE_PICK_SOME;
		subsystem->PickScreens = mutter_shadow_pick_screens;
	}
	if (count == 0)
	{
		/* no layout: the primary monitor, sized by its stream */
		WLog_WARN(TAG, "no monitor layout from Mutter: sharing the primary monitor");
		subsystem->monitors[0] = (MONITOR_DEF){ 0, 0, 0, 0, 1 };
		mutter->connectors[0][0] = '\0';
		count = 1;
	}
	subsystem->numMonitors = count;
	if (subsystem->selectedMonitor >= count)
		subsystem->selectedMonitor = 0;
	mutter->outputs[0].monitor = subsystem->selectedMonitor;

	const char* connector = mutter->connectors[subsystem->selectedMonitor];
	if (!mutter_setup_sessions(mutter, connector))
		return -1;
	if (!mutter_connect_stream(mutter))
		return -1;

	mutter_set_monitor_size(mutter);

	mutter->audio = shadow_pipewire_audio_new(subsystem);

	/* mirrored monitors carry the cursor in their frames and the clients get a
	 * transparent shape; a virtual monitor sends the cursor's shapes. Either way
	 * shapes go out, which needs ShowMouseCursor (otherwise only set by
	 * /server-side-cursor) */
	if (subsystem->server)
		subsystem->server->ShowMouseCursor = TRUE;

	if (mutter->virtualMonitor)
	{
		WLog_INFO(TAG, "sharing a virtual monitor of its own: %" PRIu32 "x%" PRIu32 ", input %s%s",
		          mutter->width, mutter->height, mutter->ei ? "through libei" : "off",
		          haveLast ? ", the last client's layout" : "");
		/* the other monitors of that layout, and GNOME's places and scales, before any client */
		if (haveLast)
		{
			MUTTER_LAYOUT* layout = calloc(1, sizeof(MUTTER_LAYOUT));
			if (layout)
				*layout = last;
			if (!layout || !mutter_layout_request(mutter, layout))
			{
				free(layout);
				WLog_WARN(TAG, "the last client's layout: only its primary monitor");
			}
			else
				WLog_INFO(TAG, "the last client's layout: %" PRIu32 " monitor(s)", last.count);
		}
	}
	else
		WLog_INFO(TAG,
		          "sharing monitor %s (%" PRIu32 " of %" PRIu32 "): %" PRIu32 "x%" PRIu32
		          ", input %s",
		          connector[0] ? connector : "(primary)", subsystem->selectedMonitor, count,
		          mutter->width, mutter->height, mutter->ei ? "through libei" : "off");
	return 1;
}

WINPR_ATTR_NODISCARD
static int mutter_shadow_subsystem_uninit(rdpShadowSubsystem* subsystem)
{
	mutterShadowSubsystem* mutter = (mutterShadowSubsystem*)subsystem;
	if (!mutter)
		return -1;

	shadow_pipewire_audio_free(mutter->audio);
	mutter->audio = nullptr;
	for (UINT32 i = 0; i < mutter->outputCount; i++)
	{
		mutterOutput* output = &mutter->outputs[i];
		if (output->stream)
			pw_stream_destroy(output->stream);
		output->stream = nullptr;
		output->haveFormat = FALSE;
		output->haveNode = FALSE;
	}
	if (mutter->registry)
	{
		spa_hook_remove(&mutter->registryListener);
		pw_proxy_destroy((struct pw_proxy*)mutter->registry);
	}
	mutter->registry = nullptr;
	if (mutter->core)
		pw_core_disconnect(mutter->core);
	mutter->core = nullptr;
	if (mutter->context)
		pw_context_destroy(mutter->context);
	mutter->context = nullptr;
	if (mutter->loop)
		pw_loop_destroy(mutter->loop);
	mutter->loop = nullptr;

	EnterCriticalSection(&mutter->eiLock);
	mutter->keyboard = ei_device_unref(mutter->keyboard);
	mutter->pointer = ei_device_unref(mutter->pointer);
	mutter->ei = ei_unref(mutter->ei);
	mutter->keyboardReady = FALSE;
	mutter->pointerReady = FALSE;
	LeaveCriticalSection(&mutter->eiLock);

	if (mutter->bus)
	{
		if (mutter->started && !mutter->closed && mutter->rdSessionPath)
			(void)sd_bus_call_method(mutter->bus, RD_NAME, mutter->rdSessionPath, RD_SESSION_IFACE,
			                         "Stop", nullptr, nullptr, "");
		for (UINT32 i = 0; i < mutter->outputCount; i++)
			mutter->outputs[i].streamAddedSlot =
			    sd_bus_slot_unref(mutter->outputs[i].streamAddedSlot);
		mutter->closedSlot = sd_bus_slot_unref(mutter->closedSlot);
		mutter->ownerSlot = sd_bus_slot_unref(mutter->ownerSlot);
		mutter->lockSlot = sd_bus_slot_unref(mutter->lockSlot);
		mutter->unlockSlot = sd_bus_slot_unref(mutter->unlockSlot);
		mutter->relockSlot = sd_bus_slot_unref(mutter->relockSlot);
		mutter->tellSlot = sd_bus_slot_unref(mutter->tellSlot);
		mutter->lockAskedAt = 0;
		mutter->unlockAfterLock = FALSE;
		mutter->selectionOwnerSlot = sd_bus_slot_unref(mutter->selectionOwnerSlot);
		mutter->selectionTransferSlot = sd_bus_slot_unref(mutter->selectionTransferSlot);
		mutter->bus = sd_bus_flush_close_unref(mutter->bus);
	}
	mutter->started = FALSE;

	free(mutter->rdSessionPath);
	mutter->rdSessionPath = nullptr;
	free(mutter->scSessionPath);
	mutter->scSessionPath = nullptr;
	for (UINT32 i = 0; i < mutter->outputCount; i++)
	{
		mutterOutput* output = &mutter->outputs[i];
		free(output->streamPath);
		output->streamPath = nullptr;
		EnterCriticalSection(&mutter->eiLock);
		free(output->mappingId);
		output->mappingId = nullptr;
		LeaveCriticalSection(&mutter->eiLock);
	}
	return 1;
}

/* the server ends: its user logged off or stopped the sharing, or no reason (the client connects
 * again) */
WINPR_ATTR_NODISCARD
static UINT32 mutter_shadow_end_reason(rdpShadowSubsystem* subsystem)
{
	mutterShadowSubsystem* mutter = (mutterShadowSubsystem*)subsystem;
	WINPR_ASSERT(mutter);
	if (session_end_bus_is_logoff(mutter->sessionEnd))
		return ERRINFO_LOGOFF_BY_USER;
	/* a server that is stopped asks GNOME nothing, not even when the sharing is closed just then:
	 * its clients still wait for this answer with their sessions running */
	if (!mutter->sharingClosed || (InterlockedCompareExchange(&mutter->common.server->endReason, 0,
	                                                          0) != SHADOW_END_REASON_PENDING))
		return ERRINFO_SUCCESS;

	const SHARING_END end = { .gnome = mutter->closedBy,
		                      .closedAt = mutter->closedAt,
		                      .session = mutter->sessionEnd };
	const char* doubt = sharing_end_doubt(&end);
	const UINT64 took = GetTickCount64() - mutter->closedAt;
	if (!doubt)
	{
		WLog_INFO(TAG, "the user stopped the sharing (sure after %" PRIu64 " ms)", took);
		return ERRINFO_RPC_INITIATED_DISCONNECT_BY_USER;
	}
	WLog_INFO(TAG,
	          "not sure that the user stopped the sharing (%s, after %" PRIu64
	          " ms): the clients may connect again",
	          doubt, took);
	/* its word may have come meanwhile */
	return session_end_bus_is_logoff(mutter->sessionEnd) ? ERRINFO_LOGOFF_BY_USER : ERRINFO_SUCCESS;
}

static void mutter_desktop_ends(void* context, BOOL ends)
{
	const mutterShadowSubsystem* mutter = (const mutterShadowSubsystem*)context;
	WINPR_ASSERT(mutter);
	shadow_server_desktop_ends(mutter->common.server, ends);
}

WINPR_ATTR_NODISCARD
static int mutter_shadow_subsystem_start(rdpShadowSubsystem* subsystem)
{
	mutterShadowSubsystem* mutter = (mutterShadowSubsystem*)subsystem;
	if (!mutter || !mutter->bus || !mutter->loop)
		return -1;

	(void)ResetEvent(mutter->stopEvent);
	if (mutter->clipboardEnabled)
	{
		mutter->clipboardJobs = MessageQueue_New(nullptr);
		if (mutter->clipboardJobs)
			mutter->clipboardThread =
			    CreateThread(nullptr, 0, mutter_clipboard_thread, mutter, 0, nullptr);
		if (!mutter->clipboardThread)
		{
			WLog_ERR(TAG, "Failed to create the clipboard thread");
			return -1;
		}
	}

	mutter->sessionEnd = session_end_bus_new(SESSION_END_GNOME);
	(void)session_end_bus_watch(mutter->sessionEnd, mutter_desktop_ends, mutter);
	mutter->thread = CreateThread(nullptr, 0, mutter_shadow_subsystem_thread, mutter, 0, nullptr);
	if (!mutter->thread)
	{
		session_end_bus_free(mutter->sessionEnd);
		mutter->sessionEnd = nullptr;
		WLog_ERR(TAG, "Failed to create thread");
		return -1;
	}
	return 1;
}

WINPR_ATTR_NODISCARD
static int mutter_shadow_subsystem_stop(rdpShadowSubsystem* subsystem)
{
	mutterShadowSubsystem* mutter = (mutterShadowSubsystem*)subsystem;
	if (!mutter)
		return -1;

	if (mutter->thread)
	{
		(void)SetEvent(mutter->stopEvent);
		(void)WaitForSingleObject(mutter->thread, INFINITE);
		(void)CloseHandle(mutter->thread);
		mutter->thread = nullptr;
	}
	session_end_bus_free(mutter->sessionEnd);
	mutter->sessionEnd = nullptr;

	if (mutter->clipboardThread)
	{
		(void)SetEvent(mutter->stopEvent); /* a transfer ends at once */
		if (!MessageQueue_PostQuit(mutter->clipboardJobs, 0))
			WLog_WARN(TAG, "cannot stop the clipboard thread");
		(void)WaitForSingleObject(mutter->clipboardThread, INFINITE);
		(void)CloseHandle(mutter->clipboardThread);
		mutter->clipboardThread = nullptr;
	}
	MessageQueue_Free(mutter->clipboardJobs);
	mutter->clipboardJobs = nullptr;
	if (mutter->clipboardPipes)
		ArrayList_Clear(mutter->clipboardPipes);
	return 1;
}

/* A virtual monitor is nobody else's: it takes the size the client asked for, before
 * the client is activated, so it does not get a window of the old size first. On a
 * timeout the client is resized when Mutter answers, or stays with the size it has. */
/* even sizes: the 4:2:0 encoders need them */
static UINT32 mutter_virtual_side(UINT32 side, UINT32 least)
{
	return MIN(MAX(side, least), 8192) & ~1u;
}

/* the layout goes to the subsystem thread, which frees it */
WINPR_ATTR_NODISCARD
static BOOL mutter_layout_request(mutterShadowSubsystem* mutter, MUTTER_LAYOUT* layout)
{
	WINPR_ASSERT(mutter);
	WINPR_ASSERT(mutter->common.MsgPipe);
	WINPR_ASSERT(layout);

	wMessage message = WINPR_C_ARRAY_INIT;
	message.id = MUTTER_MSG_LAYOUT;
	message.context = layout;
	message.Free = mutter_layout_message_free;
	return MessageQueue_Dispatch(mutter->common.MsgPipe->In, &message);
}

WINPR_ATTR_NODISCARD
static BOOL mutter_virtual_request(mutterShadowSubsystem* mutter, UINT32 width, UINT32 height)
{
	WINPR_ASSERT(mutter);
	WINPR_ASSERT(mutter->common.MsgPipe);
	return MessageQueue_Post(mutter->common.MsgPipe->In, nullptr, MUTTER_MSG_VIRTUAL_SIZE,
	                         (void*)(size_t)width, (void*)(size_t)height);
}

/* May this client change the session's monitors (shadow_subsystem_ask_screens: they belong to the
 * client that made them)? With "Make new screens" the layout takes the extra ones away, too. */
WINPR_ATTR_NODISCARD
static BOOL mutter_may_make_screens(mutterShadowSubsystem* mutter, rdpShadowClient* client,
                                    MUTTER_LAYOUT* layout, BOOL connecting)
{
	WINPR_ASSERT(mutter);
	WINPR_ASSERT(client);
	WINPR_ASSERT(layout);

	const LONG inUse = InterlockedCompareExchange(&mutter->outputsInUse, 0, 0);
	const BOOL keeps =
	    mutter->keepMonitors && (inUse > 1) && (layout->count < (UINT32)inUse) && !layout->follow;
	const BOOL had = InterlockedCompareExchange(&mutter->hadClient, 0, 0) != 0;
	const SHADOW_SCREENS_ACT act = shadow_subsystem_ask_screens(
	    &mutter->common, client, layout->monitors, layout->count, had, keeps, connecting);
	if (act == SHADOW_SCREENS_ACT_KEEP)
		return FALSE;
	if (act == SHADOW_SCREENS_ACT_MAKE)
		layout->follow = TRUE;
	(void)InterlockedExchange(&mutter->hadClient, 1);
	return TRUE;
}

static void mutter_virtual_follow_client(mutterShadowSubsystem* mutter, rdpShadowClient* client)
{
	WINPR_ASSERT(mutter);
	WINPR_ASSERT(client);

	const rdpSettings* settings = client->context.settings;
	UINT32 width =
	    mutter_virtual_side(freerdp_settings_get_uint32(settings, FreeRDP_DesktopWidth), 320);
	UINT32 height =
	    mutter_virtual_side(freerdp_settings_get_uint32(settings, FreeRDP_DesktopHeight), 200);

	/* a client with several monitors gets a virtual monitor for each */
	const UINT32 count = MIN(freerdp_settings_get_uint32(settings, FreeRDP_MonitorCount),
	                         MUTTER_SHADOW_MAX_MONITORS);
	/* the client's scale: each monitor's (Client Monitor Extended Data), else the core data's */
	const UINT32 scaleFactor = freerdp_settings_get_uint32(settings, FreeRDP_DesktopScaleFactor);
	MUTTER_LAYOUT* layout = calloc(1, sizeof(MUTTER_LAYOUT));
	if (!layout)
		return;
	if (count > 1)
	{
		INT32 minX = INT32_MAX;
		INT32 minY = INT32_MAX;
		INT32 maxX = INT32_MIN;
		INT32 maxY = INT32_MIN;
		for (UINT32 i = 0; i < count; i++)
		{
			const rdpMonitor* m =
			    freerdp_settings_get_pointer_array(settings, FreeRDP_MonitorDefArray, i);
			if (!m)
				continue;
			rdpMonitor* monitor = &layout->monitors[layout->count++];
			*monitor = *m;
			if (monitor->attributes.desktopScaleFactor == 0)
				monitor->attributes.desktopScaleFactor = scaleFactor;
			minX = MIN(minX, m->x);
			minY = MIN(minY, m->y);
			maxX = MAX(maxX, m->x + m->width);
			maxY = MAX(maxY, m->y + m->height);
		}
		if (layout->count > 1)
		{
			width = (UINT32)(maxX - minX);
			height = (UINT32)(maxY - minY);
		}
	}
	if (layout->count <= 1)
	{
		layout->count = 1;
		layout->monitors[0] = (rdpMonitor){ .x = 0,
			                                .y = 0,
			                                .width = (INT32)width,
			                                .height = (INT32)height,
			                                .is_primary = 1,
			                                .attributes = { .desktopScaleFactor = scaleFactor } };
	}
	client->screensAsked = layout->count;
	/* a client with fewer monitors leaves the session's as they are (mutter_apply_layout), and
	 * so does one that may not change them: nothing to wait for */
	const LONG inUse = InterlockedCompareExchange(&mutter->outputsInUse, 0, 0);
	if (!mutter_may_make_screens(mutter, client, layout, TRUE))
	{
		WLog_INFO(TAG,
		          "a client with %" PRIu32 " monitor(s) sees the session's %" PRId32
		          " as they are: %" PRIu32 "x%" PRIu32,
		          layout->count, inUse, mutter->width, mutter->height);
		free(layout);
		return;
	}
	/* (the output's scale is the subsystem thread's: only a hint here, as the size) */
	const BOOL same = (layout->count == 1) && (mutter->outputCount == 1) &&
	                  (width == mutter->width) && (height == mutter->height) &&
	                  (shadow_layout_client_scale(scaleFactor) ==
	                   shadow_layout_client_scale(mutter->outputs[0].scaleFactor));
	const UINT32 posted = layout->count; /* the subsystem thread owns the layout */
	const LONG taken = InterlockedCompareExchange(&mutter->layoutsTaken, 0, 0);
	if (same || !mutter_layout_request(mutter, layout))
	{
		free(layout);
		return;
	}

	/* The client's first Reset Graphics lists the server's monitors (it goes with the first
	 * frame, after this): wait for this layout, the desktop's size and, for several monitors,
	 * each one with a picture, so it does not list the desktop as one monitor first. The size
	 * alone is there a moment before the monitors, or at once on a reconnect. */
	const rdpShadowServer* server = mutter->common.server;
	const BOOL one = server && (server->monitorsChoice == SHADOW_MONITORS_CHOICE_ONE);
	const UINT32 monitors = ((posted > 1) && !one) ? posted : 1;
	/* new virtual monitors take longer than a new size */
	const UINT64 end = GetTickCount64() + ((posted > 1) ? 3 * MUTTER_VIRTUAL_SIZE_WAIT_MS
	                                                    : MUTTER_VIRTUAL_SIZE_WAIT_MS);
	while ((GetTickCount64() < end) &&
	       ((InterlockedCompareExchange(&mutter->layoutsTaken, 0, 0) == taken) ||
	        (mutter->width != width) || (mutter->height != height) ||
	        (mutter->common.numMonitors != monitors)))
		Sleep(10);
	WLog_INFO(TAG,
	          "the virtual monitor for a %" PRIu32 "x%" PRIu32 " client is %" PRIu32 "x%" PRIu32
	          ", %" PRIu32 " monitor(s)",
	          width, height, mutter->width, mutter->height, mutter->common.numMonitors);
}

/* The client's own screens changed: its monitors go to the subsystem thread (mutter_apply_layout)
 * when the session's are its own, or nobody's */
WINPR_ATTR_NODISCARD
static BOOL mutter_shadow_client_layout(rdpShadowSubsystem* subsystem, rdpShadowClient* client,
                                        const rdpMonitor* monitors, UINT32 count)
{
	mutterShadowSubsystem* mutter = (mutterShadowSubsystem*)subsystem;
	WINPR_ASSERT(mutter);
	WINPR_ASSERT(monitors || (count == 0));

	if (count == 0)
		return TRUE;

	MUTTER_LAYOUT* layout = calloc(1, sizeof(MUTTER_LAYOUT));
	if (!layout)
		return FALSE;
	layout->count = MIN(count, MUTTER_SHADOW_MAX_MONITORS);
	memcpy(layout->monitors, monitors, layout->count * sizeof(rdpMonitor));
	/* another number from the same client is its own screens changing (one unplugged or plugged
	 * in while connected), and the session follows it */
	const UINT32 before = client->screensAsked;
	client->screensAsked = layout->count;
	layout->follow = (before > 0) && (before != layout->count);
	const BOOL changed = layout->follow;
	const BOOL may = mutter_may_make_screens(mutter, client, layout, FALSE);
	WLog_INFO(TAG, "the client asks for %" PRIu32 " monitor(s)%s%s", layout->count,
	          changed ? ", its own screens changed" : "", may ? "" : ": the session's stay");
	if (may && mutter_layout_request(mutter, layout))
		return TRUE; /* the subsystem thread has the layout */
	free(layout);
	return !may;
}

/* one size only: as a layout of one monitor */
WINPR_ATTR_NODISCARD
static BOOL mutter_shadow_client_resize(rdpShadowSubsystem* subsystem, rdpShadowClient* client,
                                        UINT32 width, UINT32 height)
{
	mutterShadowSubsystem* mutter = (mutterShadowSubsystem*)subsystem;
	WINPR_ASSERT(mutter);

	MUTTER_LAYOUT one = { .count = 1 };
	one.monitors[0].width = (INT32)MIN(width, 8192u);
	one.monitors[0].height = (INT32)MIN(height, 8192u);
	one.monitors[0].is_primary = 1;
	if (!mutter_may_make_screens(mutter, client, &one, FALSE))
		return TRUE;

	WLog_INFO(TAG, "the client asks for %" PRIu32 "x%" PRIu32, width, height);
	return mutter_virtual_request(mutter, mutter_virtual_side(width, 320),
	                              mutter_virtual_side(height, 200));
}

/* An idle session blanks its screen (and locks it): a client that connects would see black until
 * its first key or mouse move. A scroll by nothing counts as activity for GNOME, and it does not
 * need to know where the pointer is: GNOME tells that only while it shows a cursor, and a move to
 * a wrong place takes the pointer away from whoever uses the desktop. */
static void mutter_wake_screen(mutterShadowSubsystem* mutter)
{
	WINPR_ASSERT(mutter);

	EnterCriticalSection(&mutter->eiLock);
	if (mutter->ei && mutter->pointer && mutter->pointerReady &&
	    ei_device_has_capability(mutter->pointer, EI_DEVICE_CAP_SCROLL))
	{
		ei_device_scroll_delta(mutter->pointer, 0.0, 0.0);
		ei_device_frame(mutter->pointer, ei_now(mutter->ei));
	}
	LeaveCriticalSection(&mutter->eiLock);
}

WINPR_ATTR_NODISCARD
static BOOL mutter_shadow_client_connect(rdpShadowSubsystem* subsystem, rdpShadowClient* client)
{
	mutterShadowSubsystem* mutter = (mutterShadowSubsystem*)subsystem;
	WINPR_ASSERT(mutter);

	/* a new client gets the cursor shape with the next one seen */
	mutter->cursorResend = TRUE;
	const LONG clients = InterlockedIncrement(&mutter->clients);
	if (InterlockedCompareExchange(&mutter->inputTold, 0, 0) != 0)
		shadow_subsystem_notice(subsystem, client, MUTTER_INPUT_LOST_TEXT);
	shadow_pipewire_audio_clients(mutter->audio, WINPR_ASSERTING_INT_CAST(size_t, clients));
	/* the picture's memory was given back: it comes again, and so does GNOME's pointer */
	EnterCriticalSection(&mutter->eiLock);
	const BOOL returns = mutter->memoryFree;
	if (returns)
		mutter->returnUntil = GetTickCount64() + MUTTER_RETURN_MAX_MS;
	LeaveCriticalSection(&mutter->eiLock);
	/* (a new size or layout wakes the thread too, and it is taken before the streams come back) */
	if (mutter->virtualMonitor)
		mutter_virtual_follow_client(mutter, client);
	if (returns && !MessageQueue_Post(mutter->common.MsgPipe->In, nullptr, MUTTER_MSG_RETURN,
	                                  nullptr, nullptr))
		WLog_WARN(TAG, "cannot wake the subsystem's thread");
	/* PAM took this client's login as the session's own user, with that account's password: it
	 * marked this client, and this connection went that way (shadow_client_post_connect asks
	 * the subsystem only with authentication on and neither NLA nor extended security; it
	 * refuses a failed one). Both, so a mark left by a client that went away before this point
	 * counts for nobody else. */
	const rdpSettings* settings = client->context.settings;
	const BOOL viaPam = mutter->common.server->authentication &&
	                    !freerdp_settings_get_bool(settings, FreeRDP_NlaSecurity) &&
	                    !freerdp_settings_get_bool(settings, FreeRDP_ExtSecurity);
	const BOOL marked =
	    InterlockedCompareExchangePointer(&mutter->pamClient, nullptr, client) == client;
	const BOOL ownPassword = viaPam && marked;
	if (client->mayInteract)
	{
		mutter_wake_screen(mutter);
		/* before the client is active, so no input waits */
		if (mutter_input_client_connects(mutter) &&
		    !MessageQueue_Post(mutter->common.MsgPipe->In, nullptr, MUTTER_MSG_INPUT_GONE, nullptr,
		                       nullptr))
			WLog_WARN(TAG, "cannot wake the subsystem's thread");
		/* A login with the session's own password unlocks it, on a real screen too. A session
		 * with a monitor of its own (headless: nobody sits at it) with any login the server
		 * checked, as before. Not a login of NLA's SAM file for a real screen: that is not the
		 * account's own password. */
		const BOOL unlock =
		    ownPassword || (mutter->virtualMonitor && mutter->common.server->authentication);
		void* cameBack = shadow_client_came_back(client) ? client : nullptr;
		if (unlock && !MessageQueue_Post(mutter->common.MsgPipe->In, nullptr, MUTTER_MSG_UNLOCK,
		                                 cameBack, nullptr))
			WLog_WARN(TAG, "cannot ask for the session to unlock");
	}
	return TRUE;
}

static void mutter_shadow_client_disconnect(rdpShadowSubsystem* subsystem, rdpShadowClient* client)
{
	mutterShadowSubsystem* mutter = (mutterShadowSubsystem*)subsystem;
	WINPR_ASSERT(mutter);

	/* the pointer is cleared only when it names this client: what it named is not needed (a
	 * (void) cast does not quiet gcc's warn_unused_result) */
	const void* pamWas = InterlockedCompareExchangePointer(&mutter->pamClient, nullptr, client);
	WINPR_UNUSED(pamWas);
	const LONG clients = InterlockedDecrement(&mutter->clients);
	shadow_pipewire_audio_clients(mutter->audio, WINPR_ASSERTING_INT_CAST(size_t, clients));
	/* the last one: a real screen its login unlocked is locked again (mutter_relock_screen) */
	if ((clients == 0) && mutter->common.MsgPipe &&
	    !MessageQueue_Post(mutter->common.MsgPipe->In, nullptr, MUTTER_MSG_RELOCK, nullptr,
	                       nullptr))
		WLog_WARN(TAG, "cannot ask for the session to be locked again");
}

WINPR_ATTR_NODISCARD
static BOOL mutter_shadow_microphone(rdpShadowSubsystem* subsystem, rdpShadowClient* client,
                                     const AUDIO_FORMAT* format, wStream* samples)
{
	mutterShadowSubsystem* mutter = (mutterShadowSubsystem*)subsystem;
	WINPR_ASSERT(mutter);

	return shadow_pipewire_audio_microphone(mutter->audio, client, format, samples);
}

static void mutter_shadow_subsystem_free(rdpShadowSubsystem* subsystem)
{
	mutterShadowSubsystem* mutter = (mutterShadowSubsystem*)subsystem;
	if (!mutter)
		return;

	if (mutter_shadow_subsystem_stop(subsystem) < 0)
		WLog_WARN(TAG, "the subsystem thread did not stop");
	if (mutter_shadow_subsystem_uninit(subsystem) < 0)
		WLog_WARN(TAG, "the subsystem was not uninitialized");
	ArrayList_Free(mutter->clipboardPipes);
	DeleteCriticalSection(&mutter->eiLock);
	if (mutter->stopEvent)
		(void)CloseHandle(mutter->stopEvent);
	free(mutter->cursorPixels);
	free(mutter->back);
	region16_uninit(&mutter->backPending);
	free(mutter);
}

WINPR_ATTR_NODISCARD
static rdpShadowSubsystem* mutter_shadow_subsystem_new(void)
{
	mutterShadowSubsystem* mutter = calloc(1, sizeof(mutterShadowSubsystem));
	if (!mutter)
		return nullptr;
	region16_init(&mutter->backPending);

	for (UINT32 i = 0; i < MUTTER_SHADOW_MAX_MONITORS; i++)
	{
		mutter->outputs[i].mutter = mutter;
		mutter->outputs[i].index = i;
	}
	mutter->outputs[0].used = TRUE;
	mutter->outputCount = 1;
	mutter->outputsInUse = 1;

	if (!InitializeCriticalSectionAndSpinCount(&mutter->eiLock, 4000))
	{
		free(mutter);
		return nullptr;
	}

	mutter->stopEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	/* manual reset: WinPR has no auto-reset events (it creates a manual-reset one and
	 * logs an error), so the thread resets it */
	if (!mutter->stopEvent)
	{
		mutter_shadow_subsystem_free(&mutter->common);
		return nullptr;
	}

	mutter->cursorX = -1;
	mutter->cursorY = -1;
	mutter->common.SynchronizeEvent = mutter_shadow_input_synchronize_event;
	mutter->common.KeyboardEvent = mutter_shadow_input_keyboard_event;
	mutter->common.UnicodeKeyboardEvent = mutter_shadow_input_unicode_keyboard_event;
	mutter->common.MouseEvent = mutter_shadow_input_mouse_event;
	mutter->common.ExtendedMouseEvent = mutter_shadow_input_extended_mouse_event;
	mutter->common.EndReason = mutter_shadow_end_reason;
	mutter->common.ClientConnect = mutter_shadow_client_connect;
	mutter->common.ClientDisconnect = mutter_shadow_client_disconnect;
	mutter->common.AudinServerReceiveSamples = mutter_shadow_microphone;
#ifdef WITH_PAM
	mutter->common.Authenticate = mutter_shadow_pam_authenticate;
#endif
	mutter->common.ClientLoggedIn = mutter_shadow_client_logged_in;
	return &mutter->common;
}

FREERDP_ENTRY_POINT(WINPR_ATTR_NODISCARD const char* MutterShadowSubsystemName(void))
{
	return "Mutter";
}

FREERDP_ENTRY_POINT(
    WINPR_ATTR_NODISCARD int MutterShadowSubsystemEntry(RDP_SHADOW_ENTRY_POINTS* pEntryPoints))
{
	WINPR_ASSERT(pEntryPoints);

	pEntryPoints->New = mutter_shadow_subsystem_new;
	pEntryPoints->Free = mutter_shadow_subsystem_free;
	pEntryPoints->Init = mutter_shadow_subsystem_init;
	pEntryPoints->Uninit = mutter_shadow_subsystem_uninit;
	pEntryPoints->Start = mutter_shadow_subsystem_start;
	pEntryPoints->Stop = mutter_shadow_subsystem_stop;
	pEntryPoints->EnumMonitors = mutter_shadow_enum_monitors;
	return 1;
}
