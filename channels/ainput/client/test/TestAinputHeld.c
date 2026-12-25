/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The mouse over the advanced input channel while input is held back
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
#include "../ainput_main.c"

static char s_log[1024] = WINPR_C_ARRAY_INIT;

/* type (2), time (8), flags (8), x (4), y (4) */
static UINT on_write(WINPR_ATTR_UNUSED IWTSVirtualChannel* channel, ULONG size, const BYTE* data,
                     WINPR_ATTR_UNUSED void* reserved)
{
	wStream sbuffer = WINPR_C_ARRAY_INIT;
	wStream* s = Stream_StaticConstInit(&sbuffer, data, size);
	if (size != 26)
		return ERROR_BAD_LENGTH;
	Stream_Seek(s, 10);
	const UINT64 flags = Stream_Get_UINT64(s);
	const INT32 x = Stream_Get_INT32(s);
	const INT32 y = Stream_Get_INT32(s);
	const size_t len = strnlen(s_log, sizeof(s_log));
	(void)_snprintf(&s_log[len], sizeof(s_log) - len, "%" PRIx64 "@%" PRId32 ",%" PRId32 " ", flags,
	                x, y);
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

int TestAinputHeld(int argc, char* argv[])
{
	int rc = -1;
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	RDP_CLIENT_ENTRY_POINTS clientEntryPoints = WINPR_C_ARRAY_INIT;
	clientEntryPoints.Size = sizeof(RDP_CLIENT_ENTRY_POINTS);
	clientEntryPoints.Version = RDP_CLIENT_INTERFACE_VERSION;
	clientEntryPoints.ContextSize = sizeof(rdpClientContext);
	rdpContext* context = freerdp_client_context_new(&clientEntryPoints);
	if (!context)
		return -1;

	AINPUT_PLUGIN plugin = WINPR_C_ARRAY_INIT;
	GENERIC_LISTENER_CALLBACK listener = WINPR_C_ARRAY_INIT;
	IWTSVirtualChannel channel = WINPR_C_ARRAY_INIT;
	GENERIC_CHANNEL_CALLBACK* callback = calloc(1, sizeof(GENERIC_CHANNEL_CALLBACK));
	if (!callback || (init_plugin_cb(&plugin.base, context, context->settings) != CHANNEL_RC_OK))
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
	plugin.MajorVersion = AINPUT_VERSION_MAJOR;

	AInputClientContext* a = plugin.context;
	rdpInput* i = context->input;
	const UINT64 left = AINPUT_FLAGS_BUTTON1;
	const UINT64 down = AINPUT_FLAGS_DOWN;
	const UINT64 move = AINPUT_FLAGS_MOVE;

	/* off, held: OK and nothing arrives, off again */
	TEST(a->AInputSendInputEvent(a, move, 1, 2) == CHANNEL_RC_OK);
	ARRIVED("4@1,2 ");
	TEST(freerdp_input_hold(i, TRUE));
	TEST(a->AInputSendInputEvent(a, move, 3, 4) == CHANNEL_RC_OK);
	TEST(a->AInputSendInputEvent(a, AINPUT_FLAGS_WHEEL, 0, 0x10000) == CHANNEL_RC_OK);
	ARRIVED("");
	TEST(freerdp_input_hold(i, FALSE));
	TEST(a->AInputSendInputEvent(a, move, 5, 6) == CHANNEL_RC_OK);
	ARRIVED("4@5,6 ");

	/* a drag, let go while held: one release at the last place, before the next event */
	TEST(a->AInputSendInputEvent(a, left | down, 7, 8) == CHANNEL_RC_OK);
	TEST(a->AInputSendInputEvent(a, move, 9, 10) == CHANNEL_RC_OK);
	ARRIVED("1008@7,8 4@9,10 ");
	TEST(freerdp_input_hold(i, TRUE));
	TEST(a->AInputSendInputEvent(a, left, 11, 12) == CHANNEL_RC_OK);
	TEST(freerdp_input_hold(i, FALSE));
	TEST(a->AInputSendInputEvent(a, move, 13, 14) == CHANNEL_RC_OK);
	TEST(a->AInputSendInputEvent(a, move, 15, 16) == CHANNEL_RC_OK);
	ARRIVED("1000@9,10 4@13,14 4@15,16 ");

	/* the same with a relative mouse */
	TEST(a->AInputSendInputEvent(a, left | down | AINPUT_FLAGS_REL, 1, 1) == CHANNEL_RC_OK);
	TEST(freerdp_input_hold(i, TRUE));
	TEST(a->AInputSendInputEvent(a, left | AINPUT_FLAGS_REL, 1, 1) == CHANNEL_RC_OK);
	TEST(freerdp_input_hold(i, FALSE));
	TEST(a->AInputSendInputEvent(a, move | AINPUT_FLAGS_REL, 2, 2) == CHANNEL_RC_OK);
	ARRIVED("1018@1,1 1010@0,0 14@2,2 ");

	/* the channel closed: its successor's server knows of nothing pressed, and without a channel
	 * the caller learns that it has to go the ordinary way */
	TEST(a->AInputSendInputEvent(a, left | down, 7, 8) == CHANNEL_RC_OK);
	ARRIVED("1008@7,8 ");
	TEST(freerdp_input_hold(i, TRUE));
	TEST(a->AInputSendInputEvent(a, left, 7, 8) == CHANNEL_RC_OK);
	TEST(freerdp_input_hold(i, FALSE));
	TEST(ainput_on_close(&callback->iface) == CHANNEL_RC_OK);
	callback = nullptr;
	TEST(a->AInputSendInputEvent(a, move, 1, 1) == CHANNEL_RC_NOT_OPEN);
	callback = calloc(1, sizeof(GENERIC_CHANNEL_CALLBACK));
	TEST(callback);
	callback->plugin = &plugin.base.iface;
	callback->channel = &channel;
	listener.channel_callback = callback;
	TEST(a->AInputSendInputEvent(a, move, 1, 1) == CHANNEL_RC_OK);
	ARRIVED("4@1,1 ");

	printf("ainput: held, a drag, relative, another channel\n");
	rc = 0;
fail:
	free(callback);
	terminate_plugin_cb(&plugin.base);
	freerdp_client_context_free(context);
	return rc;
}
