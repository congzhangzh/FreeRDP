/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Fingers and pens while input is held back: the server is never left with one that is down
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

#include <stdio.h>

#include <winpr/crt.h>

#include <freerdp/client.h>
#include <freerdp/freerdp.h>
#include <freerdp/input.h>

// NOLINTNEXTLINE(bugprone-suspicious-include)
#include "../rdpei_main.c"

static char s_log[4096] = WINPR_C_ARRAY_INIT;

static void add(WINPR_FORMAT_ARG const char* fmt, ...) WINPR_ATTR_FORMAT_ARG(1, 2);
static void add(WINPR_FORMAT_ARG const char* fmt, ...)
{
	const size_t len = strnlen(s_log, sizeof(s_log));
	va_list ap = WINPR_C_ARRAY_INIT;
	va_start(ap, fmt);
	(void)vsnprintf(&s_log[len], sizeof(s_log) - len, fmt, ap);
	va_end(ap);
}

static const char* word(UINT32 flags)
{
	switch (flags)
	{
		case RDPINPUT_CONTACT_FLAG_DOWN | RDPINPUT_CONTACT_FLAG_INRANGE |
		    RDPINPUT_CONTACT_FLAG_INCONTACT:
			return "down";
		case RDPINPUT_CONTACT_FLAG_UPDATE | RDPINPUT_CONTACT_FLAG_INRANGE |
		    RDPINPUT_CONTACT_FLAG_INCONTACT:
			return "move";
		case RDPINPUT_CONTACT_FLAG_UPDATE | RDPINPUT_CONTACT_FLAG_INRANGE:
			return "hover";
		case RDPINPUT_CONTACT_FLAG_UP:
			return "up";
		case RDPINPUT_CONTACT_FLAG_UP | RDPINPUT_CONTACT_FLAG_INRANGE:
			return "lift";
		case RDPINPUT_CONTACT_FLAG_UP | RDPINPUT_CONTACT_FLAG_CANCELED:
			return "CANCEL";
		case RDPINPUT_CONTACT_FLAG_UPDATE | RDPINPUT_CONTACT_FLAG_CANCELED:
			return "GONE";
		default:
			return "?";
	}
}

/* one frame: f(inger) or p(en), its contacts with the id, the word and the place */
static UINT on_write(WINPR_ATTR_UNUSED IWTSVirtualChannel* channel, ULONG size, const BYTE* data,
                     WINPR_ATTR_UNUSED void* reserved)
{
	wStream sbuffer = WINPR_C_ARRAY_INIT;
	wStream* s = Stream_StaticConstInit(&sbuffer, data, size);
	UINT32 encodeTime = 0;
	UINT16 frames = 0;
	UINT16 contacts = 0;
	UINT64 offset = 0;

	if (!Stream_CheckAndLogRequiredLength(RDPEI_TAG, s, 6))
		return ERROR_BAD_LENGTH;
	const UINT16 event = Stream_Get_UINT16(s);
	Stream_Seek(s, 4);
	if (!rdpei_read_4byte_unsigned(s, &encodeTime) || !rdpei_read_2byte_unsigned(s, &frames) ||
	    !rdpei_read_2byte_unsigned(s, &contacts) || !rdpei_read_8byte_unsigned(s, &offset) ||
	    (frames != 1))
		return ERROR_BAD_LENGTH;
	add("%s", (event == EVENTID_PEN) ? "p" : "f");
	for (UINT16 i = 0; i < contacts; i++)
	{
		UINT16 fields = 0;
		INT32 x = 0;
		INT32 y = 0;
		UINT32 flags = 0;
		if (!Stream_CheckAndLogRequiredLength(RDPEI_TAG, s, 1))
			return ERROR_BAD_LENGTH;
		const UINT8 id = Stream_Get_UINT8(s);
		if (!rdpei_read_2byte_unsigned(s, &fields) || !rdpei_read_4byte_signed(s, &x) ||
		    !rdpei_read_4byte_signed(s, &y) || !rdpei_read_4byte_unsigned(s, &flags) ||
		    (fields != ((event == EVENTID_PEN) ? 0 : CONTACT_DATA_CONTACTRECT_PRESENT)))
			return ERROR_BAD_LENGTH;
		/* the channel adds a small rectangle to each finger */
		for (int n = 0; (event != EVENTID_PEN) && (n < 4); n++)
		{
			INT16 side = 0;
			if (!rdpei_read_2byte_signed(s, &side))
				return ERROR_BAD_LENGTH;
		}
		add(" %" PRIu8 "%s@%" PRId32 ",%" PRId32, id, word(flags), x, y);
	}
	add("; ");
	return CHANNEL_RC_OK;
}

static BOOL is(const char* what, int line)
{
	const BOOL rc = strcmp(s_log, what) == 0;
	if (!rc)
		(void)fprintf(stderr, "line %d: arrived \"%s\", expected \"%s\"\n", line, s_log, what);
	s_log[0] = '\0';
	return rc;
}

#define ARRIVED(what)            \
	do                           \
	{                            \
		if (!is(what, __LINE__)) \
			goto fail;           \
	} while (0)
#define TEST(cond)                                                          \
	do                                                                      \
	{                                                                       \
		if (!(cond))                                                        \
		{                                                                   \
			(void)fprintf(stderr, "line %d: %s failed\n", __LINE__, #cond); \
			goto fail;                                                      \
		}                                                                   \
	} while (0)
#define OK(call) TEST((call) == CHANNEL_RC_OK)
/* what the plugin does every 20 ms */
#define FRAME() OK(rdpei_update(plugin.base.log, plugin.context))
#define HOLD(on) TEST(freerdp_input_hold(context->input, (on)))

int TestRdpeiHeld(int argc, char* argv[])
{
	int rc = -1;
	INT32 id = 0;
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	RDP_CLIENT_ENTRY_POINTS clientEntryPoints = WINPR_C_ARRAY_INIT;
	clientEntryPoints.Size = sizeof(RDP_CLIENT_ENTRY_POINTS);
	clientEntryPoints.Version = RDP_CLIENT_INTERFACE_VERSION;
	clientEntryPoints.ContextSize = sizeof(rdpClientContext);
	rdpContext* context = freerdp_client_context_new(&clientEntryPoints);
	if (!context)
		return -1;

	static RDPEI_PLUGIN plugin = WINPR_C_ARRAY_INIT;
	GENERIC_LISTENER_CALLBACK listener = WINPR_C_ARRAY_INIT;
	IWTSVirtualChannel channel = WINPR_C_ARRAY_INIT;
	GENERIC_CHANNEL_CALLBACK* callback = calloc(1, sizeof(GENERIC_CHANNEL_CALLBACK));
	plugin.base.log = WLog_Get(RDPEI_TAG);
	/* no thread of its own: the test decides when there is a frame */
	if (!callback ||
	    !freerdp_settings_set_bool(context->settings, FreeRDP_SynchronousDynamicChannels, TRUE) ||
	    (init_plugin_cb(&plugin.base, context, context->settings) != CHANNEL_RC_OK))
	{
		free(callback);
		freerdp_client_context_free(context);
		return -1;
	}
	channel.Write = on_write;
	callback->plugin = &plugin.base.iface;
	callback->channel = &channel;
	listener.channel_callback = callback;
	plugin.base.listener_callback = &listener;
	RdpeiClientContext* t = plugin.context;

	/* never held */
	OK(t->TouchBegin(t, 7, 1, 1, &id));
	FRAME();
	FRAME();
	OK(t->TouchUpdate(t, 7, 2, 2, &id));
	FRAME();
	OK(t->TouchEnd(t, 7, 3, 3, &id));
	FRAME();
	FRAME();
	ARRIVED("f 0down@1,1; f 0move@1,1; f 0move@2,2; f 0move@3,3; f 0up@3,3; ");

	/* down, held, lifted, off: one cancel where the server saw it last, nothing else */
	OK(t->TouchBegin(t, 7, 1, 1, &id));
	FRAME();
	HOLD(TRUE);
	OK(t->TouchUpdate(t, 7, 5, 5, &id));
	OK(t->TouchEnd(t, 7, 6, 6, &id));
	FRAME();
	FRAME();
	ARRIVED("f 0down@1,1; ");
	HOLD(FALSE);
	FRAME();
	FRAME();
	ARRIVED("f 0CANCEL@1,1; ");

	/* down, held, off, still down and moving: one cancel, no move; its next touch counts */
	OK(t->TouchBegin(t, 7, 1, 1, &id));
	FRAME();
	HOLD(TRUE);
	FRAME();
	HOLD(FALSE);
	OK(t->TouchUpdate(t, 7, 2, 2, &id));
	FRAME();
	OK(t->TouchUpdate(t, 7, 3, 3, &id));
	FRAME();
	OK(t->TouchEnd(t, 7, 4, 4, &id));
	FRAME();
	ARRIVED("f 0down@1,1; f 0CANCEL@1,1; ");
	OK(t->TouchBegin(t, 7, 5, 5, &id));
	FRAME();
	OK(t->TouchEnd(t, 7, 5, 5, &id));
	FRAME();
	ARRIVED("f 0down@5,5; f 0move@5,5; f 0up@5,5; ");

	/* pressed only while held, lifted after it: the server hears nothing, no lone up */
	HOLD(TRUE);
	OK(t->TouchBegin(t, 7, 1, 1, &id));
	FRAME();
	HOLD(FALSE);
	FRAME();
	OK(t->TouchUpdate(t, 7, 2, 2, &id));
	FRAME();
	OK(t->TouchEnd(t, 7, 3, 3, &id));
	FRAME();
	ARRIVED("");

	/* two fingers, one lifted while held, and a new one right after: the cancels come first */
	OK(t->TouchBegin(t, 7, 1, 1, &id));
	OK(t->TouchBegin(t, 8, 2, 2, &id));
	FRAME();
	HOLD(TRUE);
	OK(t->TouchEnd(t, 7, 1, 1, &id));
	FRAME();
	HOLD(FALSE);
	OK(t->TouchBegin(t, 9, 3, 3, &id));
	FRAME();
	OK(t->TouchEnd(t, 8, 2, 2, &id));
	OK(t->TouchEnd(t, 9, 3, 3, &id));
	FRAME();
	ARRIVED("f 0down@1,1 1down@2,2; f 0CANCEL@1,1 1CANCEL@2,2; f 0down@3,3; f 0move@3,3; "
	        "f 0move@3,3; f 0up@3,3; ");

	/* on and off between two frames: nothing was dropped, nothing is cancelled */
	OK(t->TouchBegin(t, 7, 1, 1, &id));
	FRAME();
	HOLD(TRUE);
	HOLD(FALSE);
	OK(t->TouchEnd(t, 7, 2, 2, &id));
	FRAME();
	ARRIVED("f 0down@1,1; f 0move@2,2; f 0up@2,2; ");

	/* "watch only" is on when the hold ends: the cancel is sent once that is off */
	OK(t->TouchBegin(t, 7, 1, 1, &id));
	FRAME();
	HOLD(TRUE);
	OK(t->TouchEnd(t, 7, 1, 1, &id));
	FRAME();
	TEST(freerdp_settings_set_bool(context->settings, FreeRDP_SuspendInput, TRUE));
	HOLD(FALSE);
	FRAME();
	ARRIVED("f 0down@1,1; ");
	TEST(freerdp_settings_set_bool(context->settings, FreeRDP_SuspendInput, FALSE));
	FRAME();
	FRAME();
	ARRIVED("f 0CANCEL@1,1; ");

	/* a pen: writing, lifted and taken away while held */
	OK(t->PenBegin(t, 3, 0, 1, 1));
	FRAME();
	HOLD(TRUE);
	OK(t->PenEnd(t, 3, 0, 1, 1));
	FRAME();
	OK(t->PenHoverCancel(t, 3, 0, 1, 1));
	FRAME();
	HOLD(FALSE);
	FRAME();
	FRAME();
	ARRIVED("p 0down@1,1; p 0CANCEL@1,1; ");

	/* writing all the time: cancelled; lifted it says nothing, hovering it is there again */
	OK(t->PenBegin(t, 3, 0, 1, 1));
	FRAME();
	HOLD(TRUE);
	FRAME();
	HOLD(FALSE);
	OK(t->PenUpdate(t, 3, 0, 2, 2));
	FRAME();
	OK(t->PenEnd(t, 3, 0, 2, 2));
	FRAME();
	ARRIVED("p 0down@1,1; p 0CANCEL@1,1; ");
	OK(t->PenHoverUpdate(t, 3, 0, 3, 3));
	FRAME();
	ARRIVED("p 0hover@3,3; ");

	/* hovering when the hold begins */
	HOLD(TRUE);
	OK(t->PenHoverCancel(t, 3, 0, 3, 3));
	FRAME();
	HOLD(FALSE);
	FRAME();
	ARRIVED("p 0GONE@3,3; ");

	/* the channel closed while held: the next one's server knows of no finger and no pen */
	OK(t->TouchBegin(t, 7, 1, 1, &id));
	OK(t->PenBegin(t, 3, 0, 1, 1));
	FRAME();
	ARRIVED("f 0down@1,1; p 0down@1,1; ");
	HOLD(TRUE);
	FRAME();
	OK(rdpei_on_close(&callback->iface));
	callback = calloc(1, sizeof(GENERIC_CHANNEL_CALLBACK));
	TEST(callback);
	callback->plugin = &plugin.base.iface;
	callback->channel = &channel;
	listener.channel_callback = callback;
	HOLD(FALSE);
	FRAME();
	OK(t->TouchEnd(t, 7, 1, 1, &id));
	FRAME();
	ARRIVED("");

	printf("rdpei: fingers and pens held, lifted, pressed, watched only, another channel\n");
	rc = 0;
fail:
	free(callback);
	terminate_plugin_cb(&plugin.base);
	freerdp_client_context_free(context);
	return rc;
}
