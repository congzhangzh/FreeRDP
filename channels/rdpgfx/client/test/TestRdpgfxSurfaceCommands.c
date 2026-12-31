/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Unit test for how the rdpgfx (graphics pipeline) client channel passes surface commands on
 *
 * The built-in rdpgfx DVC plugin is loaded through its DVCPluginEntry with a stub dynamic
 * channel manager, as TestFuzzChannelRdpgfx does. The test then plays a whole session as a
 * server would send it (caps confirm, reset graphics, create surface, start frame, surface
 * commands, end frame) and looks only at what the channel hands to the RdpgfxClientContext
 * callbacks and at the frame acknowledgements it writes back.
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

#include <stdio.h>
#include <string.h>

#include <winpr/crt.h>
#include <winpr/stream.h>
#include <winpr/wlog.h>

#include <freerdp/addin.h>
#include <freerdp/client.h>
#include <freerdp/client/channels.h>
#include <freerdp/client/rdpgfx.h>
#include <freerdp/channels/rdpgfx.h>
#include <freerdp/utils/gfx.h>
#include <freerdp/codec/zgfx.h>
#include <freerdp/codec/color.h>
#include <freerdp/codecs.h>
#include <freerdp/dvc.h>

#define TEST_CHECK(cond)                                                             \
	do                                                                               \
	{                                                                                \
		if (!(cond))                                                                 \
		{                                                                            \
			(void)fprintf(stderr, "%s:%d: failed: %s\n", __func__, __LINE__, #cond); \
			return FALSE;                                                            \
		}                                                                            \
	} while (0)

/* a codec ID that no version of the protocol defines */
#define TEST_CODECID_UNKNOWN 0x0007
/* AV2's codec ID before the merged wire form */
#define TEST_CODECID_AV2_PRE_MERGE 0x0002
/* the Reset Graphics PDU always has this size, padding included */
#define TEST_RESET_GRAPHICS_SIZE 340
#define TEST_MAX_COMMANDS 16

/* What the channel handed on, as the client's callbacks saw it */
typedef struct
{
	UINT32 commands;
	UINT32 codecIds[TEST_MAX_COMMANDS];
	UINT32 endFrames;
	UINT32 lastEndFrame;
	UINT32 acks;
	UINT32 lastAckFrame;
	UINT32 capsVersions[32]; /* of the caps advertise, in its order */
	UINT32 capsFlags[32];
	UINT32 capsCount;
} test_seen;

/* FreeRDP_GfxCodecOrder for the next test_open() */
static UINT32 testCodecOrder = 0;

/* FreeRDP_GfxCodecAV1Profile and FreeRDP_GfxCodecAV2Profile for the next test_open() */
static UINT32 testAvProfile = 1;

/* FreeRDP_GfxCodecHEVC and FreeRDP_GfxCodecHEVC444 for the next test_open() */
static BOOL testHevc = FALSE;
static BOOL testHevc444 = FALSE;
/* FreeRDP_GfxHEVCBitDepth for the next test_open(): 0 the best, 8 (HEVC:...:8) */
static UINT32 testHevcDepth = 0;

/* FreeRDP_GfxCodecStrict and FreeRDP_GfxCodecChromaNamed for the next test_open() */
static BOOL testStrict = FALSE;
static UINT32 testChromaNamed = 0;

/* FreeRDP_GfxH264 and FreeRDP_GfxAVC444 for the next test_open(), unless left at -1 */
static int testH264 = -1;
static int testAvc444 = -1;

static test_seen seen = WINPR_C_ARRAY_INIT;

typedef struct
{
	IDRDYNVC_ENTRY_POINTS iface;
	rdpContext* context;
	IWTSPlugin* plugin;
} test_entry_points;

typedef struct
{
	IWTSVirtualChannelManager iface;
	IWTSListener listener;
	IWTSListenerCallback* listenerCallback;
} test_channel_manager;

/* One channel, open, with everything needed to close it again */
typedef struct
{
	rdpContext* context;
	IWTSPlugin* plugin;
	test_channel_manager mgr;
	IWTSVirtualChannel channel;
	IWTSVirtualChannelCallback* callback;
} test_session;

static UINT test_register_plugin(IDRDYNVC_ENTRY_POINTS* pEntryPoints,
                                 WINPR_ATTR_UNUSED const char* name, IWTSPlugin* pPlugin)
{
	test_entry_points* ep = (test_entry_points*)pEntryPoints;
	if (ep->plugin)
		return CHANNEL_RC_ALREADY_INITIALIZED;
	ep->plugin = pPlugin;
	return CHANNEL_RC_OK;
}

static IWTSPlugin* test_get_plugin(WINPR_ATTR_UNUSED IDRDYNVC_ENTRY_POINTS* pEntryPoints,
                                   WINPR_ATTR_UNUSED const char* name)
{
	return nullptr;
}

static const ADDIN_ARGV* test_get_plugin_data(WINPR_ATTR_UNUSED IDRDYNVC_ENTRY_POINTS* pEntryPoints)
{
	return nullptr;
}

static rdpSettings* test_get_rdp_settings(IDRDYNVC_ENTRY_POINTS* pEntryPoints)
{
	return ((test_entry_points*)pEntryPoints)->context->settings;
}

static rdpContext* test_get_rdp_context(IDRDYNVC_ENTRY_POINTS* pEntryPoints)
{
	return ((test_entry_points*)pEntryPoints)->context;
}

static UINT test_create_listener(IWTSVirtualChannelManager* pChannelMgr,
                                 WINPR_ATTR_UNUSED const char* pszChannelName,
                                 WINPR_ATTR_UNUSED ULONG ulFlags,
                                 IWTSListenerCallback* pListenerCallback, IWTSListener** ppListener)
{
	test_channel_manager* mgr = (test_channel_manager*)pChannelMgr;
	mgr->listenerCallback = pListenerCallback;
	if (ppListener)
		*ppListener = &mgr->listener;
	return CHANNEL_RC_OK;
}

static UINT test_destroy_listener(IWTSVirtualChannelManager* pChannelMgr,
                                  WINPR_ATTR_UNUSED IWTSListener* pListener)
{
	((test_channel_manager*)pChannelMgr)->listenerCallback = nullptr;
	return CHANNEL_RC_OK;
}

static UINT32 test_get_channel_id(WINPR_ATTR_UNUSED IWTSVirtualChannel* channel)
{
	return 1;
}

static const char* test_get_channel_name(WINPR_ATTR_UNUSED IWTSVirtualChannel* channel)
{
	return RDPGFX_DVC_CHANNEL_NAME;
}

static IWTSVirtualChannel* test_find_channel_by_id(WINPR_ATTR_UNUSED IWTSVirtualChannelManager* mgr,
                                                   WINPR_ATTR_UNUSED UINT32 ChannelId)
{
	return nullptr;
}

/* What the client sends: count the frame acknowledgements */
static UINT test_channel_write(WINPR_ATTR_UNUSED IWTSVirtualChannel* pChannel, ULONG cbSize,
                               const BYTE* pBuffer, WINPR_ATTR_UNUSED void* pReserved)
{
	wStream buffer = WINPR_C_ARRAY_INIT;
	wStream* s = Stream_StaticConstInit(&buffer, pBuffer, cbSize);
	if (!Stream_CheckAndLogRequiredLength("test", s, RDPGFX_HEADER_SIZE))
		return CHANNEL_RC_OK;

	const UINT16 cmdId = Stream_Get_UINT16(s);
	Stream_Seek(s, 6); /* flags, pduLength */
	if ((cmdId == RDPGFX_CMDID_CAPSADVERTISE) && Stream_CheckAndLogRequiredLength("test", s, 2))
	{
		const UINT16 count = Stream_Get_UINT16(s);
		for (UINT16 x = 0; (x < count) && (x < ARRAYSIZE(seen.capsVersions)); x++)
		{
			if (!Stream_CheckAndLogRequiredLength("test", s, 8))
				break;
			seen.capsVersions[x] = Stream_Get_UINT32(s);
			const UINT32 length = Stream_Get_UINT32(s);
			if ((length >= 4) && Stream_CheckAndLogRequiredLength("test", s, 4))
				seen.capsFlags[x] = Stream_Get_UINT32(s);
			else if (!Stream_SafeSeek(s, length))
				break;
			if ((length > 4) && !Stream_SafeSeek(s, length - 4))
				break;
			seen.capsCount = x + 1u;
		}
	}
	if ((cmdId == RDPGFX_CMDID_FRAMEACKNOWLEDGE) && Stream_CheckAndLogRequiredLength("test", s, 8))
	{
		Stream_Seek_UINT32(s); /* queueDepth */
		seen.lastAckFrame = Stream_Get_UINT32(s);
		seen.acks++;
	}
	return CHANNEL_RC_OK;
}

static UINT test_channel_close(WINPR_ATTR_UNUSED IWTSVirtualChannel* pChannel)
{
	return CHANNEL_RC_OK;
}

/* The client's callbacks: a surface command with a planar bitstream stands for one the
 * decoder refuses */
static UINT test_surface_command(WINPR_ATTR_UNUSED RdpgfxClientContext* context,
                                 const RDPGFX_SURFACE_COMMAND* cmd)
{
	if (seen.commands < TEST_MAX_COMMANDS)
		seen.codecIds[seen.commands] = cmd->codecId;
	seen.commands++;
	if (cmd->codecId == RDPGFX_CODECID_PLANAR)
		return ERROR_INVALID_DATA;
	return CHANNEL_RC_OK;
}

static UINT test_end_frame(WINPR_ATTR_UNUSED RdpgfxClientContext* context,
                           const RDPGFX_END_FRAME_PDU* endFrame)
{
	seen.lastEndFrame = endFrame->frameId;
	seen.endFrames++;
	return CHANNEL_RC_OK;
}

/* A message from the server: the PDUs in s, in an uncompressed ZGFX segment */
static UINT test_send(test_session* session, wStream* s)
{
	const size_t length = Stream_GetPosition(s);
	wStream* msg = Stream_New(nullptr, length + 2);
	if (!msg)
		return CHANNEL_RC_NO_MEMORY;
	Stream_Write_UINT8(msg, ZGFX_SEGMENTED_SINGLE);
	Stream_Write_UINT8(msg, ZGFX_PACKET_COMPR_TYPE_RDP8);
	Stream_Write(msg, Stream_Buffer(s), length);
	Stream_SealLength(msg);
	Stream_ResetPosition(msg);

	const UINT rc = session->callback->OnDataReceived(session->callback, msg);
	Stream_Free(msg, TRUE);
	Stream_ResetPosition(s);
	return rc;
}

static BOOL test_header(wStream* s, UINT16 cmdId, size_t payload)
{
	if (!Stream_EnsureRemainingCapacity(s, RDPGFX_HEADER_SIZE + payload))
		return FALSE;
	Stream_Write_UINT16(s, cmdId);
	Stream_Write_UINT16(s, 0); /* flags */
	Stream_Write_UINT32(s, (UINT32)(RDPGFX_HEADER_SIZE + payload));
	return TRUE;
}

static BOOL test_caps_confirm(wStream* s, UINT32 version)
{
	if (!test_header(s, RDPGFX_CMDID_CAPSCONFIRM, 12))
		return FALSE;
	Stream_Write_UINT32(s, version);
	Stream_Write_UINT32(s, 4); /* capsDataLength */
	Stream_Write_UINT32(s, 0); /* flags */
	return TRUE;
}

static BOOL test_reset_graphics(wStream* s)
{
	if (!test_header(s, RDPGFX_CMDID_RESETGRAPHICS, TEST_RESET_GRAPHICS_SIZE - RDPGFX_HEADER_SIZE))
		return FALSE;
	Stream_Write_UINT32(s, 64); /* width */
	Stream_Write_UINT32(s, 64); /* height */
	Stream_Write_UINT32(s, 1);  /* monitorCount */
	Stream_Write_INT32(s, 0);   /* left */
	Stream_Write_INT32(s, 0);   /* top */
	Stream_Write_INT32(s, 63);  /* right */
	Stream_Write_INT32(s, 63);  /* bottom */
	Stream_Write_UINT32(s, 1);  /* flags: primary */
	Stream_Zero(s, TEST_RESET_GRAPHICS_SIZE - RDPGFX_HEADER_SIZE - 12 - 20);
	return TRUE;
}

static BOOL test_create_surface(wStream* s)
{
	if (!test_header(s, RDPGFX_CMDID_CREATESURFACE, 7))
		return FALSE;
	Stream_Write_UINT16(s, 1);  /* surfaceId */
	Stream_Write_UINT16(s, 64); /* width */
	Stream_Write_UINT16(s, 64); /* height */
	Stream_Write_UINT8(s, GFX_PIXEL_FORMAT_XRGB_8888);
	return TRUE;
}

static BOOL test_frame(wStream* s, UINT16 cmdId, UINT32 frameId)
{
	if (cmdId == RDPGFX_CMDID_STARTFRAME)
	{
		if (!test_header(s, cmdId, RDPGFX_START_FRAME_PDU_SIZE))
			return FALSE;
		Stream_Write_UINT32(s, 0); /* timestamp */
	}
	else if (!test_header(s, cmdId, 4))
		return FALSE;
	Stream_Write_UINT32(s, frameId);
	return TRUE;
}

/* A Wire To Surface 1 PDU of a 16x16 area. The codecs that carry an AVC420 metablock (AVC420,
 * AV1, AV2) get one with that rect, then a few bytes the stub never decodes. */
static BOOL test_wire_to_surface_1(wStream* s, UINT16 codecId, BOOL metablock)
{
	const size_t length = metablock ? (4 + 8 + 2 + 4) : 16;
	if (!test_header(s, RDPGFX_CMDID_WIRETOSURFACE_1, RDPGFX_WIRE_TO_SURFACE_PDU_1_SIZE + length))
		return FALSE;
	Stream_Write_UINT16(s, 1); /* surfaceId */
	Stream_Write_UINT16(s, codecId);
	Stream_Write_UINT8(s, GFX_PIXEL_FORMAT_XRGB_8888);
	Stream_Write_UINT16(s, 0);  /* destRect.left */
	Stream_Write_UINT16(s, 0);  /* destRect.top */
	Stream_Write_UINT16(s, 16); /* destRect.right */
	Stream_Write_UINT16(s, 16); /* destRect.bottom */
	Stream_Write_UINT32(s, (UINT32)length);
	if (metablock)
	{
		Stream_Write_UINT32(s, 1);  /* numRegionRects */
		Stream_Write_UINT16(s, 0);  /* left */
		Stream_Write_UINT16(s, 0);  /* top */
		Stream_Write_UINT16(s, 16); /* right */
		Stream_Write_UINT16(s, 16); /* bottom */
		Stream_Write_UINT8(s, 22);  /* qpVal */
		Stream_Write_UINT8(s, 100); /* qualityVal */
		Stream_Zero(s, 4);
	}
	else
		Stream_Zero(s, length);
	return TRUE;
}

static void test_close(test_session* session)
{
	if (session->callback)
		(void)session->callback->OnClose(session->callback); /* frees the channel callback */
	if (session->plugin)
		(void)session->plugin->Terminated(session->plugin); /* frees the plugin */
	freerdp_client_context_free(session->context);
	memset(session, 0, sizeof(*session));
}

/* Loads the plugin, opens its channel and plays the server's start of a session up to
 * frame 1: caps confirm with version, reset graphics, a 64x64 surface 1, start frame 1 */
static BOOL test_open(test_session* session, UINT32 version, wStream* s)
{
	memset(&seen, 0, sizeof(seen));

	RDP_CLIENT_ENTRY_POINTS entry = WINPR_C_ARRAY_INIT;
	entry.Version = RDP_CLIENT_INTERFACE_VERSION;
	entry.Size = sizeof(RDP_CLIENT_ENTRY_POINTS_V1);
	entry.ContextSize =
	    sizeof(rdpClientContext); /* the client API needs the whole client context */
	session->context = freerdp_client_context_new(&entry);
	TEST_CHECK(session->context);
	TEST_CHECK(freerdp_settings_set_uint32(session->context->settings, FreeRDP_GfxCodecOrder,
	                                       testCodecOrder));
	TEST_CHECK(freerdp_settings_set_uint32(session->context->settings, FreeRDP_GfxCodecAV1Profile,
	                                       testAvProfile));
	TEST_CHECK(freerdp_settings_set_uint32(session->context->settings, FreeRDP_GfxCodecAV2Profile,
	                                       testAvProfile));
	TEST_CHECK(
	    freerdp_settings_set_bool(session->context->settings, FreeRDP_GfxCodecStrict, testStrict));
	TEST_CHECK(freerdp_settings_set_uint32(session->context->settings, FreeRDP_GfxCodecChromaNamed,
	                                       testChromaNamed));
	if (testH264 >= 0)
		TEST_CHECK(
		    freerdp_settings_set_bool(session->context->settings, FreeRDP_GfxH264, testH264 != 0));
	if (testAvc444 >= 0)
		TEST_CHECK(freerdp_settings_set_bool(session->context->settings, FreeRDP_GfxAVC444,
		                                     testAvc444 != 0));
#if defined(WITH_GFX_AZURE)
	TEST_CHECK(
	    freerdp_settings_set_bool(session->context->settings, FreeRDP_GfxCodecHEVC, testHevc));
	TEST_CHECK(freerdp_settings_set_bool(session->context->settings, FreeRDP_GfxCodecHEVC444,
	                                     testHevc444));
	TEST_CHECK(freerdp_settings_set_uint32(session->context->settings, FreeRDP_GfxHEVCBitDepth,
	                                       testHevcDepth));
#endif

	PDVC_PLUGIN_ENTRY pluginEntry = WINPR_FUNC_PTR_CAST(
	    freerdp_channels_load_static_addin_entry(RDPGFX_CHANNEL_NAME, nullptr, nullptr,
	                                             FREERDP_ADDIN_CHANNEL_DYNAMIC),
	    PDVC_PLUGIN_ENTRY);
	TEST_CHECK(pluginEntry);

	test_entry_points ep = WINPR_C_ARRAY_INIT;
	ep.iface.RegisterPlugin = test_register_plugin;
	ep.iface.GetPlugin = test_get_plugin;
	ep.iface.GetPluginData = test_get_plugin_data;
	ep.iface.GetRdpSettings = test_get_rdp_settings;
	ep.iface.GetRdpContext = test_get_rdp_context;
	ep.context = session->context;
	TEST_CHECK(pluginEntry(&ep.iface) == CHANNEL_RC_OK);
	TEST_CHECK(ep.plugin);
	session->plugin = ep.plugin;

	RdpgfxClientContext* gfx = (RdpgfxClientContext*)session->plugin->pInterface;
	TEST_CHECK(gfx);
	gfx->SurfaceCommand = test_surface_command;
	gfx->EndFrame = test_end_frame;

	session->mgr.iface.CreateListener = test_create_listener;
	session->mgr.iface.DestroyListener = test_destroy_listener;
	session->mgr.iface.GetChannelId = test_get_channel_id;
	session->mgr.iface.GetChannelName = test_get_channel_name;
	session->mgr.iface.FindChannelById = test_find_channel_by_id;
	session->channel.Write = test_channel_write;
	session->channel.Close = test_channel_close;

	TEST_CHECK(session->plugin->Initialize(session->plugin, &session->mgr.iface) == CHANNEL_RC_OK);
	TEST_CHECK(session->mgr.listenerCallback);

	BOOL accept = TRUE;
	TEST_CHECK(session->mgr.listenerCallback->OnNewChannelConnection(
	               session->mgr.listenerCallback, &session->channel, nullptr, &accept,
	               &session->callback) == CHANNEL_RC_OK);
	TEST_CHECK(session->callback);
	TEST_CHECK(session->callback->OnOpen(session->callback) == CHANNEL_RC_OK);

	TEST_CHECK(test_caps_confirm(s, version));
	TEST_CHECK(test_send(session, s) == CHANNEL_RC_OK);
	TEST_CHECK(test_reset_graphics(s));
	TEST_CHECK(test_send(session, s) == CHANNEL_RC_OK);
	TEST_CHECK(test_create_surface(s));
	TEST_CHECK(test_send(session, s) == CHANNEL_RC_OK);
	TEST_CHECK(test_frame(s, RDPGFX_CMDID_STARTFRAME, 1));
	TEST_CHECK(test_send(session, s) == CHANNEL_RC_OK);
	return TRUE;
}

/* A surface command the client cannot decode costs that command only: in one message an
 * unknown codec, a good command, one the decoder refuses, a good one and the end of the frame.
 * The channel goes on after each of them, the frame ends and is acknowledged, and the next
 * frame works. */
static BOOL test_undecodable_commands(wStream* s)
{
	test_session session = WINPR_C_ARRAY_INIT;
	BOOL rc = FALSE;
	if (!test_open(&session, RDPGFX_CAPVERSION_107, s))
		goto out;

	if (!test_wire_to_surface_1(s, TEST_CODECID_UNKNOWN, FALSE) ||
	    !test_wire_to_surface_1(s, RDPGFX_CODECID_UNCOMPRESSED, FALSE) ||
	    !test_wire_to_surface_1(s, RDPGFX_CODECID_PLANAR, FALSE) ||
	    !test_wire_to_surface_1(s, RDPGFX_CODECID_UNCOMPRESSED, FALSE) ||
	    !test_frame(s, RDPGFX_CMDID_ENDFRAME, 1))
		goto out;
	{
		const UINT error = test_send(&session, s);
		if (error != CHANNEL_RC_OK)
		{
			(void)fprintf(stderr, "%s: the message with an unknown codec failed: %" PRIu32 "\n",
			              __func__, error);
			goto out;
		}
	}

	/* the unknown codec never reaches the client, the refused one does and costs nothing more */
	if ((seen.commands != 3) || (seen.codecIds[0] != RDPGFX_CODECID_UNCOMPRESSED) ||
	    (seen.codecIds[1] != RDPGFX_CODECID_PLANAR) ||
	    (seen.codecIds[2] != RDPGFX_CODECID_UNCOMPRESSED))
	{
		(void)fprintf(stderr, "%s: %" PRIu32 " surface commands reached the client, not 3\n",
		              __func__, seen.commands);
		goto out;
	}
	if ((seen.endFrames != 1) || (seen.lastEndFrame != 1) || (seen.acks != 1) ||
	    (seen.lastAckFrame != 1))
	{
		(void)fprintf(stderr, "%s: frame 1: %" PRIu32 " end(s), %" PRIu32 " ack(s)\n", __func__,
		              seen.endFrames, seen.acks);
		goto out;
	}

	if (!test_frame(s, RDPGFX_CMDID_STARTFRAME, 2) ||
	    !test_wire_to_surface_1(s, RDPGFX_CODECID_UNCOMPRESSED, FALSE) ||
	    !test_frame(s, RDPGFX_CMDID_ENDFRAME, 2) || (test_send(&session, s) != CHANNEL_RC_OK))
		goto out;
	if ((seen.commands != 4) || (seen.endFrames != 2) || (seen.acks != 2) ||
	    (seen.lastAckFrame != 2))
	{
		(void)fprintf(stderr, "%s: frame 2 did not end as it should\n", __func__);
		goto out;
	}
	rc = TRUE;
out:
	test_close(&session);
	return rc;
}

/* AV2's codec ID before the merged wire form (0x0002) is read as RDPGFX_CODECID_AV1, the
 * merged form, under RDPGFX_CAPVERSION_FRDP_2, and only there */
static BOOL test_av2_pre_merge_codec_id(wStream* s, UINT32 version, BOOL mapped)
{
	test_session session = WINPR_C_ARRAY_INIT;
	BOOL rc = FALSE;
	if (!test_open(&session, version, s))
		goto out;

	if (!test_wire_to_surface_1(s, TEST_CODECID_AV2_PRE_MERGE, TRUE) ||
	    !test_frame(s, RDPGFX_CMDID_ENDFRAME, 1))
		goto out;
	{
		const UINT error = test_send(&session, s);
		if (error != CHANNEL_RC_OK)
		{
			(void)fprintf(stderr, "%s: caps 0x%08" PRIX32 ": codec ID 0x0002 failed: %" PRIu32 "\n",
			              __func__, version, error);
			goto out;
		}
	}

	if (mapped)
	{
#if defined(WITH_GFX_AV2)
		if ((seen.commands != 1) || (seen.codecIds[0] != RDPGFX_CODECID_AV1))
		{
			(void)fprintf(stderr,
			              "%s: caps 0x%08" PRIX32 ": codec ID 0x0002 reached the client %" PRIu32
			              " time(s), not once as RDPGFX_CODECID_AV1\n",
			              __func__, version, seen.commands);
			goto out;
		}
#endif
	}
	else if (seen.commands != 0)
	{
		(void)fprintf(stderr, "%s: caps 0x%08" PRIX32 ": codec ID 0x0002 reached the client\n",
		              __func__, version);
		goto out;
	}
	if ((seen.endFrames != 1) || (seen.acks != 1) || (seen.lastAckFrame != 1))
	{
		(void)fprintf(stderr, "%s: caps 0x%08" PRIX32 ": the frame did not end\n", __func__,
		              version);
		goto out;
	}
	rc = TRUE;
out:
	test_close(&session);
	return rc;
}

/* Where version stands in the last caps advertise, capsCount when it is not there */
static UINT32 caps_position(UINT32 version)
{
	for (UINT32 x = 0; x < seen.capsCount; x++)
	{
		if (seen.capsVersions[x] == version)
			return x;
	}
	return seen.capsCount;
}

/* The classic sets (8.0 to 10.7) keep their ascending order among themselves */
static BOOL classic_ascending(void)
{
	UINT32 last = 0;
	for (UINT32 x = 0; x < seen.capsCount; x++)
	{
		const UINT32 v = seen.capsVersions[x];
		if ((v < RDPGFX_CAPVERSION_8) || (v > RDPGFX_CAPVERSION_107))
			continue;
		if (v < last)
			return FALSE;
		last = v;
	}
	return TRUE;
}

/* The order of the caps advertise follows FreeRDP_GfxCodecOrder, the preferred set last, as a
 * server takes the last one it supports; without an order it is today's */
static BOOL test_codec_order(wStream* s)
{
	test_session session = WINPR_C_ARRAY_INIT;

	testCodecOrder = 0;
	TEST_CHECK(test_open(&session, RDPGFX_CAPVERSION_107, s));
	test_close(&session);
	TEST_CHECK(seen.capsCount > 0);
	TEST_CHECK(classic_ascending());
#if defined(WITH_GFX_AV1) && defined(WITH_GFX_AV2)
	/* today: AV1 then AV2, at the end */
	if ((caps_position(RDPGFX_CAPVERSION_FRDP_2) < seen.capsCount) &&
	    (caps_position(RDPGFX_CAPVERSION_FRDP_1) < seen.capsCount))
		TEST_CHECK(caps_position(RDPGFX_CAPVERSION_FRDP_2) == seen.capsCount - 1);
#endif

#if defined(WITH_GFX_AV1)
	/* AV1 then AV2: AV1 last */
	testCodecOrder = RDPGFX_CODEC_ORDER_AV1 | (RDPGFX_CODEC_ORDER_AV2 << 4);
	TEST_CHECK(test_open(&session, RDPGFX_CAPVERSION_107, s));
	test_close(&session);
	TEST_CHECK(classic_ascending());
	if (caps_position(RDPGFX_CAPVERSION_FRDP_1) < seen.capsCount)
	{
		TEST_CHECK(caps_position(RDPGFX_CAPVERSION_FRDP_1) == seen.capsCount - 1);
#if defined(WITH_GFX_AV2)
		if (caps_position(RDPGFX_CAPVERSION_FRDP_2) < seen.capsCount)
			TEST_CHECK(caps_position(RDPGFX_CAPVERSION_FRDP_2) == seen.capsCount - 2);
#endif
	}

	/* AVC444 then AV1: the classic sets last, AV1 before them */
	testCodecOrder = RDPGFX_CODEC_ORDER_AVC444 | (RDPGFX_CODEC_ORDER_AV1 << 4);
	TEST_CHECK(test_open(&session, RDPGFX_CAPVERSION_107, s));
	test_close(&session);
	TEST_CHECK(classic_ascending());
	TEST_CHECK(caps_position(RDPGFX_CAPVERSION_107) == seen.capsCount - 1);
	if (caps_position(RDPGFX_CAPVERSION_FRDP_1) < seen.capsCount)
		TEST_CHECK(caps_position(RDPGFX_CAPVERSION_FRDP_1) < caps_position(RDPGFX_CAPVERSION_8));
#endif
	testCodecOrder = 0;
	return TRUE;
}

#if defined(WITH_GFX_AV1) || defined(WITH_GFX_AV2)
/* The flags of the AV set version in the last caps advertise: TRUE when it is there */
static BOOL caps_flags(UINT32 version, UINT32* flags)
{
	for (UINT32 x = 0; x < seen.capsCount; x++)
	{
		if (seen.capsVersions[x] == version)
		{
			*flags = seen.capsFlags[x];
			return TRUE;
		}
	}
	return FALSE;
}

/* An AV set offers 4:4:4 only when 4:4:4 is wanted: one that asks for 4:2:0 (profile 0) says
 * I444_DISABLED and not I444_SUPPORTED, which a server set for 4:2:0 refuses. Either way it
 * carries the version 10 flags (small cache). */
static BOOL test_av_i444_offer(wStream* s)
{
	const UINT32 versions[] = {
#if defined(WITH_GFX_AV1)
		RDPGFX_CAPVERSION_FRDP_1,
#endif
#if defined(WITH_GFX_AV2)
		RDPGFX_CAPVERSION_FRDP_2,
#endif
	};

	for (UINT32 profile = 0; profile <= 1; profile++)
	{
		test_session session = WINPR_C_ARRAY_INIT;
		testAvProfile = profile;
		TEST_CHECK(test_open(&session, RDPGFX_CAPVERSION_107, s));
		test_close(&session);

		for (size_t x = 0; x < ARRAYSIZE(versions); x++)
		{
			UINT32 flags = 0;
			if (!caps_flags(versions[x], &flags))
				continue; /* the build cannot decode it */
			TEST_CHECK((flags & RDPGFX_CAPS_FLAG_SMALL_CACHE) != 0);
			const BOOL supported = (flags & RDPGFX_CAPS_FLAG_AV1_I444_SUPPORTED) != 0;
			const BOOL disabled = (flags & RDPGFX_CAPS_FLAG_AV1_I444_DISABLED) != 0;
			TEST_CHECK(supported != disabled);
			if (profile == 0)
				TEST_CHECK(disabled);
		}
	}
	testAvProfile = 1;
	return TRUE;
}
#endif

/* With the strict check on the client offers only sets that keep what /gfx named (the owner,
 * 2026-12-02: "once specified, no fallback"): a server confirms one set and may send any codec it
 * allows. AVC420 without AVC444 named: 8.1 with AVC420_ENABLED, and every 10.x and 11.x set has
 * AVC_DISABLED (10.1, which has no flags, not offered), since there AVC420 comes with AVC444;
 * next92's kit round 46839151397: /gfx:AVC420 offered 10.7 with AVC on, the shadow server sent
 * AVC444v2 and the session ended. Each offered set carries a named codec. */
static BOOL test_strict_offer(wStream* s)
{
	const struct
	{
		const char* gfx;
		UINT32 order;
		BOOL h264;
		BOOL avc444;
		BOOL hevc;
		UINT32 chroma;
	} cases[] = {
		{ "AVC420", RDPGFX_CODEC_ORDER_AVC420, TRUE, FALSE, FALSE, 0 },
		{ "AVC444,AVC420", RDPGFX_CODEC_ORDER_AVC444 | (RDPGFX_CODEC_ORDER_AVC420 << 4), TRUE, TRUE,
		  FALSE, 0 },
		{ "AVC444", RDPGFX_CODEC_ORDER_AVC444, TRUE, TRUE, FALSE, 0 },
#if defined(WITH_GFX_AZURE)
		{ "HEVC:i420,AVC420", RDPGFX_CODEC_ORDER_HEVC | (RDPGFX_CODEC_ORDER_AVC420 << 4), TRUE,
		  FALSE, TRUE, 1u << RDPGFX_CODEC_ORDER_HEVC },
#endif
#if defined(WITH_GFX_AV1)
		{ "AV1:i420,AVC420", RDPGFX_CODEC_ORDER_AV1 | (RDPGFX_CODEC_ORDER_AVC420 << 4), TRUE, FALSE,
		  FALSE, 1u << RDPGFX_CODEC_ORDER_AV1 },
#endif
	};
	for (size_t c = 0; c < ARRAYSIZE(cases); c++)
	{
		test_session session = WINPR_C_ARRAY_INIT;
		testStrict = TRUE;
		testCodecOrder = cases[c].order;
		testChromaNamed = cases[c].chroma;
		testAvProfile = (cases[c].chroma != 0) ? 0 : 1;
		testH264 = cases[c].h264;
		testAvc444 = cases[c].avc444;
#if defined(WITH_GFX_AZURE)
		testHevc = cases[c].hevc;
		testHevc444 = FALSE;
#endif
		/* a build without an H.264 decoder refuses to open (the named refusal) */
		const BOOL opened = test_open(&session, RDPGFX_CAPVERSION_107, s);
		const BOOL avc420Decodable =
		    session.context &&
		    freerdp_codec_supported(session.context, FREERDP_CODEC_AVC420, FALSE);
		const BOOL avc444Decodable =
		    session.context &&
		    freerdp_codec_supported(session.context, FREERDP_CODEC_AVC444, FALSE);
		test_close(&session);
		TEST_CHECK(opened || !avc420Decodable);

		char offered[512] = WINPR_C_ARRAY_INIT;
		for (UINT32 x = 0; x < seen.capsCount; x++)
		{
			char one[48] = WINPR_C_ARRAY_INIT;
			(void)_snprintf(one, sizeof(one), " %s/0x%" PRIx32,
			                rdpgfx_caps_version_str(seen.capsVersions[x]), seen.capsFlags[x]);
			(void)strncat(offered, one, sizeof(offered) - strlen(offered) - 1);
		}
		(void)fprintf(stderr, "strict /gfx:%s (H.264 decodes %s, AVC444 %s): offers%s\n",
		              cases[c].gfx, avc420Decodable ? "yes" : "no", avc444Decodable ? "yes" : "no",
		              offered);
		if (!avc420Decodable)
			continue; /* this build decodes no H.264: the named refusal's case */

		const BOOL named444 = cases[c].avc444;
		BOOL has81 = FALSE;
		for (UINT32 x = 0; x < seen.capsCount; x++)
		{
			const UINT32 v = seen.capsVersions[x];
			const UINT32 f = seen.capsFlags[x];
			if (v == RDPGFX_CAPVERSION_81)
				has81 = (f & RDPGFX_CAPS_FLAG_AVC420_ENABLED) != 0;
			const BOOL classic10 = (v >= RDPGFX_CAPVERSION_10) &&
#if defined(WITH_GFX_AZURE)
			                       (v <= RDPGFX_CAPVERSION_115);
#else
			                       (v <= RDPGFX_CAPVERSION_107);
#endif
			if (!named444 && classic10)
			{
				/* AVC there would let the server send AVC444 */
				TEST_CHECK(v != RDPGFX_CAPVERSION_101);
				TEST_CHECK((f & RDPGFX_CAPS_FLAG_AVC_DISABLED) != 0);
			}
			/* a set carrying no named codec: 8.0, and a 10.x one with AVC off and no HEVC */
			TEST_CHECK(v != RDPGFX_CAPVERSION_8);
			if (classic10 && ((f & RDPGFX_CAPS_FLAG_AVC_DISABLED) != 0))
			{
#if defined(WITH_GFX_AZURE)
				TEST_CHECK(cases[c].hevc && (v >= RDPGFX_CAPVERSION_112) &&
				           ((f & RDPGFX_CAPS_FLAG_HEVC_ENABLE) != 0));
#else
				TEST_CHECK(FALSE);
#endif
			}
		}
		/* AVC420 named: the 8.1 set says so, the one way to have AVC420 without AVC444 */
		if (!named444)
			TEST_CHECK(has81);
		if (named444 && !(cases[c].order & 0xF0))
			TEST_CHECK(!has81);
	}
	testStrict = FALSE;
	testCodecOrder = 0;
	testChromaNamed = 0;
	testAvProfile = 1;
	testH264 = -1;
	testAvc444 = -1;
#if defined(WITH_GFX_AZURE)
	testHevc = FALSE;
#endif
	return TRUE;
}

#if defined(WITH_GFX_AZURE)
/* The flags of a set in the last caps advertise: TRUE when it is there */
static BOOL offered_flags(UINT32 version, UINT32* flags)
{
	for (UINT32 x = 0; x < seen.capsCount; x++)
	{
		if (seen.capsVersions[x] == version)
		{
			*flags = seen.capsFlags[x];
			return TRUE;
		}
	}
	return FALSE;
}

/* HEVC comes only in the 11.x sets. A client that can scale images offers them as before; one
 * that cannot (FreeRDP Web: no swscale, no Cairo) offers them when HEVC is asked for and can be
 * decoded, with RDPGFX_CAPS_FLAG_SCALEDMAP_DISABLE, and otherwise not at all, as before. */
static BOOL test_hevc_offer(wStream* s)
{
	const BOOL scaling = freerdp_image_scaling_supported();
	const UINT32 azure[] = { RDPGFX_CAPVERSION_111, RDPGFX_CAPVERSION_112, RDPGFX_CAPVERSION_113,
		                     RDPGFX_CAPVERSION_115 };
	for (UINT32 hevc = 0; hevc <= 1; hevc++)
	{
		test_session session = WINPR_C_ARRAY_INIT;
		testHevc = hevc ? TRUE : FALSE;
		TEST_CHECK(test_open(&session, RDPGFX_CAPVERSION_107, s));
		const BOOL decodable =
		    freerdp_codec_supported(session.context, FREERDP_CODEC_HEVC_I420, FALSE);
		test_close(&session);

		UINT32 flags = 0;
		const BOOL has112 = offered_flags(RDPGFX_CAPVERSION_112, &flags);
		size_t azureSets = 0;
		for (size_t x = 0; x < ARRAYSIZE(azure); x++)
		{
			UINT32 f = 0;
			if (offered_flags(azure[x], &f))
				azureSets++;
		}
		(void)fprintf(stderr,
		              "HEVC %s, scaling %s, HEVC decoder %s: %" PRIuz
		              " 11.x sets, 11.2 %s flags 0x%08" PRIx32 "\n",
		              hevc ? "asked for" : "off", scaling ? "yes" : "no", decodable ? "yes" : "no",
		              azureSets, has112 ? "offered," : "not offered,", flags);

		if (hevc && decodable)
		{
			TEST_CHECK(has112);
			TEST_CHECK((flags & RDPGFX_CAPS_FLAG_HEVC_ENABLE) != 0);
			TEST_CHECK(((flags & RDPGFX_CAPS_FLAG_SCALEDMAP_DISABLE) != 0) == !scaling);
		}
		else if (!scaling)
			TEST_CHECK(azureSets == 0);
		else
		{
			TEST_CHECK(has112);
			TEST_CHECK((flags & RDPGFX_CAPS_FLAG_HEVC_ENABLE) == 0);
		}
	}
	testHevc = FALSE;
	return TRUE;
}

/* RDPGFX_CAPVERSION_FRDP_3 is sent whenever HEVC is offered, with RDPGFX_CAPS_FLAG_HEVC_NAMING
 * (its naming bits mean something); it says "HEVC 10-bit" when every HEVC form offered decodes
 * 10 bits, and "the depth was named" when a depth was set (8: then never 10-bit); always first
 * in the list (a server takes the last set it knows, and no server confirms this one), whatever
 * the codec order. */
static BOOL test_hevc_10bit_offer(wStream* s)
{
	const UINT32 orders[] = { 0, RDPGFX_CODEC_ORDER_HEVC | (RDPGFX_CODEC_ORDER_AVC444 << 4),
		                      RDPGFX_CODEC_ORDER_AVC444 | (RDPGFX_CODEC_ORDER_HEVC << 4) };
	const UINT32 depths[] = { 0, 8 }; /* the best, or 8-bit asked for: then never 10-bit */
	for (size_t dd = 0; dd < ARRAYSIZE(depths); dd++)
		for (UINT32 hevc = 0; hevc <= 1; hevc++)
		{
			for (UINT32 i444 = 0; i444 <= 1; i444++)
			{
				for (size_t o = 0; o < ARRAYSIZE(orders); o++)
				{
					test_session session = WINPR_C_ARRAY_INIT;
					testHevc = hevc ? TRUE : FALSE;
					testHevc444 = i444 ? TRUE : FALSE;
					testHevcDepth = depths[dd];
					testCodecOrder = orders[o];
					TEST_CHECK(test_open(&session, RDPGFX_CAPVERSION_107, s));
					rdpContext* ctx = session.context;
					const BOOL offered444 =
					    i444 && freerdp_codec_supported(ctx, FREERDP_CODEC_HEVC_I444, FALSE);
					const BOOL hevcOn =
					    hevc && freerdp_codec_supported(ctx, FREERDP_CODEC_HEVC_I420, FALSE);
					const BOOL tenBit =
					    (depths[dd] != 8) && hevcOn &&
					    freerdp_codec_supported(ctx, FREERDP_CODEC_HEVC_I420_10BIT, FALSE) &&
					    (!offered444 ||
					     freerdp_codec_supported(ctx, FREERDP_CODEC_HEVC_I444_10BIT, FALSE));
					const UINT32 wantFlags =
					    !hevcOn ? 0
					            : (RDPGFX_CAPS_FLAG_HEVC_NAMING |
					               (tenBit ? RDPGFX_CAPS_FLAG_HEVC_10BIT : 0) |
					               ((depths[dd] != 0) ? RDPGFX_CAPS_FLAG_HEVC_DEPTH_NAMED : 0));
					const BOOL want = (wantFlags != 0);
					test_close(&session);

					UINT32 flags = 0;
					const BOOL has = offered_flags(RDPGFX_CAPVERSION_FRDP_3, &flags);
					(void)fprintf(stderr,
					              "HEVC %s, 4:4:4 %s, depth %" PRIu32 ", order 0x%" PRIx32
					              ": FRDP_3 %s at %" PRIu32 " of %" PRIu32 ", flags 0x%08" PRIx32
					              "\n",
					              hevc ? "on" : "off", i444 ? "on" : "off", depths[dd], orders[o],
					              has ? "offered" : "not offered",
					              caps_position(RDPGFX_CAPVERSION_FRDP_3), seen.capsCount, flags);
					TEST_CHECK(has == want);
					if (has)
					{
						TEST_CHECK(caps_position(RDPGFX_CAPVERSION_FRDP_3) == 0);
						TEST_CHECK(flags == wantFlags);
					}
					TEST_CHECK(classic_ascending());
				}
			}
		}
	testHevc = FALSE;
	testHevc444 = FALSE;
	testHevcDepth = 0;
	testCodecOrder = 0;
	return TRUE;
}

/* /gfx:HEVC:<chroma>:10 with the strict check: the offer keeps FRDP_3 with HEVC_10BIT, first,
 * beside the HEVC sets it is about (the kit's .6 round: the strict filter dropped it as a set
 * without a named codec, the server sent 8-bit HEVC and the session ended) */
static BOOL test_hevc_10bit_strict(wStream* s)
{
	for (UINT32 i444 = 0; i444 <= 1; i444++)
	{
		test_session session = WINPR_C_ARRAY_INIT;
		testStrict = TRUE;
		testHevc = TRUE;
		testHevc444 = i444 ? TRUE : FALSE;
		testHevcDepth = 10;
		testChromaNamed = 1u << RDPGFX_CODEC_ORDER_HEVC;
		testCodecOrder = RDPGFX_CODEC_ORDER_HEVC | (RDPGFX_CODEC_ORDER_AVC420 << 4);
		/* a build that can't decode it refuses to start (test_hevc_10bit_asked) */
		const BOOL opened = test_open(&session, RDPGFX_CAPVERSION_107, s);
		const BOOL decodes =
		    session.context &&
		    freerdp_codec_supported(session.context, FREERDP_CODEC_HEVC_I420_10BIT, FALSE) &&
		    (!i444 ||
		     freerdp_codec_supported(session.context, FREERDP_CODEC_HEVC_I444_10BIT, FALSE));
		test_close(&session);

		UINT32 flags = 0;
		const BOOL has = offered_flags(RDPGFX_CAPVERSION_FRDP_3, &flags);
		(void)fprintf(stderr,
		              "strict /gfx:HEVC:%s:10, 10-bit decoder %s: %s, FRDP_3 %s, flags 0x%08" PRIx32
		              "\n",
		              i444 ? "i444" : "i420", decodes ? "yes" : "no", opened ? "opened" : "refused",
		              has ? "offered" : "not offered", flags);
		if (!decodes)
			continue;
		TEST_CHECK(opened);
		TEST_CHECK(has);
		TEST_CHECK(caps_position(RDPGFX_CAPVERSION_FRDP_3) == 0);
		TEST_CHECK(flags ==
		           (RDPGFX_CAPS_FLAG_HEVC_NAMING | RDPGFX_CAPS_FLAG_HEVC_10BIT |
		            RDPGFX_CAPS_FLAG_HEVC_CHROMA_NAMED | RDPGFX_CAPS_FLAG_HEVC_DEPTH_NAMED));
		UINT32 f = 0;
		TEST_CHECK(offered_flags(i444 ? RDPGFX_CAPVERSION_115 : RDPGFX_CAPVERSION_112, &f));
		TEST_CHECK((f & RDPGFX_CAPS_FLAG_HEVC_ENABLE) != 0);
	}
	testStrict = FALSE;
	testHevc = FALSE;
	testHevc444 = FALSE;
	testHevcDepth = 0;
	testChromaNamed = 0;
	testCodecOrder = 0;
	return TRUE;
}

/* /gfx:HEVC:<chroma> with the strict check: FRDP_3 says the chroma was named, so a server never
 * guesses it from the sets offered (a server that sent 4:2:0 to a client that named 4:4:4 would
 * end its session); /gfx:HEVC alone leaves the chroma open: FRDP_3 with the naming marker and
 * without the flag */
static BOOL test_hevc_chroma_named(wStream* s)
{
	for (UINT32 mode = 0; mode < 3; mode++) /* HEVC (open), HEVC:i420, HEVC:i444 */
	{
		test_session session = WINPR_C_ARRAY_INIT;
		testStrict = TRUE;
		testHevc = TRUE;
		testHevc444 = (mode != 1);
		testHevcDepth = 0;
		testChromaNamed = (mode == 0) ? 0 : (1u << RDPGFX_CODEC_ORDER_HEVC);
		testCodecOrder = RDPGFX_CODEC_ORDER_HEVC | (RDPGFX_CODEC_ORDER_AVC420 << 4);
		const BOOL opened = test_open(&session, RDPGFX_CAPVERSION_107, s);
		const BOOL decodes =
		    session.context &&
		    freerdp_codec_supported(session.context, FREERDP_CODEC_HEVC_I420, FALSE) &&
		    ((mode != 2) ||
		     freerdp_codec_supported(session.context, FREERDP_CODEC_HEVC_I444, FALSE));
		test_close(&session);

		UINT32 flags = 0;
		const BOOL has = offered_flags(RDPGFX_CAPVERSION_FRDP_3, &flags);
		UINT32 f115 = 0;
		const BOOL has115 = offered_flags(RDPGFX_CAPVERSION_115, &f115);
		(void)fprintf(stderr,
		              "strict /gfx:HEVC%s, decoder %s: %s, FRDP_3 %s, flags 0x%08" PRIx32
		              ", 11.5 0x%08" PRIx32 "\n",
		              (mode == 0) ? "" : ((mode == 1) ? ":i420" : ":i444"), decodes ? "yes" : "no",
		              opened ? "opened" : "refused", has ? "offered" : "not offered", flags, f115);
		if (!decodes)
			continue;
		TEST_CHECK(opened);
		/* every mode: FRDP_3 first, its naming bits meaningful */
		TEST_CHECK(has);
		TEST_CHECK(caps_position(RDPGFX_CAPVERSION_FRDP_3) == 0);
		TEST_CHECK((flags & RDPGFX_CAPS_FLAG_HEVC_NAMING) != 0);
		TEST_CHECK((flags & RDPGFX_CAPS_FLAG_HEVC_DEPTH_NAMED) == 0);
		if (mode == 0)
			TEST_CHECK((flags & RDPGFX_CAPS_FLAG_HEVC_CHROMA_NAMED) == 0);
		else
		{
			TEST_CHECK((flags & RDPGFX_CAPS_FLAG_HEVC_CHROMA_NAMED) != 0);
			/* the named chroma is in the HEVC sets: 4:4:4 offered in 11.5 only for :i444 */
			TEST_CHECK(has115 || (mode == 1));
			if (has115)
				TEST_CHECK(((f115 & RDPGFX_CAPS_FLAG_HEVC_I444) != 0) == (mode == 2));
		}
	}
	testStrict = FALSE;
	testHevc = FALSE;
	testHevc444 = FALSE;
	testHevcDepth = 0;
	testChromaNamed = 0;
	testCodecOrder = 0;
	return TRUE;
}

/* HEVC:<chroma>:10 where this computer can't decode 10 bits: the channel refuses to start the
 * session (the strict error), rather than the command line asking while parsing; where it can,
 * the session opens with FRDP_3 offered */
static BOOL test_hevc_10bit_asked(wStream* s)
{
	for (UINT32 i444 = 0; i444 <= 1; i444++)
	{
		test_session session = WINPR_C_ARRAY_INIT;
		testHevc = TRUE;
		testHevc444 = i444 ? TRUE : FALSE;
		testHevcDepth = 10;
		const BOOL opened = test_open(&session, RDPGFX_CAPVERSION_107, s);
		const BOOL decodable =
		    freerdp_codec_supported(session.context,
		                            i444 ? FREERDP_CODEC_HEVC_I444_10BIT
		                                 : FREERDP_CODEC_HEVC_I420_10BIT,
		                            FALSE);
		const UINT32 error = session.context ? freerdp_get_last_error(session.context) : 0;
		test_close(&session);
		(void)fprintf(stderr, "HEVC %s 10-bit asked: decodable %s, opened %s, error 0x%08" PRIx32 "\n",
		              i444 ? "4:4:4" : "4:2:0", decodable ? "yes" : "no", opened ? "yes" : "no",
		              error);
		TEST_CHECK(opened == decodable);
		if (!decodable)
			TEST_CHECK(error == FREERDP_ERROR_CONNECT_GFX_CODEC_STRICT);
	}
	testHevc = FALSE;
	testHevc444 = FALSE;
	testHevcDepth = 0;
	return TRUE;
}

/* A server that confirms the information only set is refused */
static BOOL test_frdp3_confirm_refused(wStream* s)
{
	test_session session = WINPR_C_ARRAY_INIT;
	testHevc = TRUE;
	(void)fprintf(stderr, "a confirm of RDPGFX_CAPVERSION_FRDP_3 must fail (errors expected):\n");
	const BOOL opened = test_open(&session, RDPGFX_CAPVERSION_FRDP_3, s);
	test_close(&session);
	testHevc = FALSE;
	TEST_CHECK(!opened);
	return TRUE;
}
#endif

static UINT32 s_confirmed[4] = WINPR_C_ARRAY_INIT;
static size_t s_confirms = 0;

static void test_confirming(WINPR_ATTR_UNUSED RdpgfxClientContext* context,
                            const RDPGFX_CAPSET* set)
{
	if (s_confirms < ARRAYSIZE(s_confirmed))
		s_confirmed[s_confirms] = set->version;
	s_confirms++;
}

/* The codec changed in the running session: Offer gives the sets a login with these settings
 * advertises and sends nothing; a named codec nobody decodes is an error and the session goes on;
 * a later confirm is told before its pictures, and what may come follows it */
static BOOL test_offer(wStream* s)
{
	test_session session = WINPR_C_ARRAY_INIT;
	TEST_CHECK(test_open(&session, RDPGFX_CAPVERSION_107, s));
	RdpgfxClientContext* gfx = (RdpgfxClientContext*)session.plugin->pInterface;
	TEST_CHECK(gfx->Offer);

	RDPGFX_CAPSET sets[32] = WINPR_C_ARRAY_INIT;
	size_t count = ARRAYSIZE(sets);
	const test_seen login = seen;
	TEST_CHECK(gfx->Offer(gfx, session.context->settings, sets, &count) == CHANNEL_RC_OK);
	TEST_CHECK((count > 0) && (count == login.capsCount));
	for (size_t x = 0; x < count; x++)
	{
		TEST_CHECK(sets[x].version == login.capsVersions[x]);
		/* 10.1 has reserved bytes, no flags */
		TEST_CHECK(sets[x].flags == login.capsFlags[x]);
	}
	count = 1;
	TEST_CHECK(gfx->Offer(gfx, session.context->settings, sets, &count) ==
	           ERROR_INSUFFICIENT_BUFFER);

	/* AV2 named and switched off: no set carries it */
	rdpSettings* named = freerdp_settings_clone(session.context->settings);
	TEST_CHECK(named);
	const BOOL set =
	    freerdp_settings_set_bool(named, FreeRDP_GfxCodecStrict, TRUE) &&
	    freerdp_settings_set_bool(named, FreeRDP_GfxCodecAV2, FALSE) &&
	    freerdp_settings_set_uint32(named, FreeRDP_GfxCodecOrder, RDPGFX_CODEC_ORDER_AV2);
	count = ARRAYSIZE(sets);
	const UINT rc = gfx->Offer(gfx, named, sets, &count);
	freerdp_settings_free(named);
	TEST_CHECK(set && (rc == ERROR_NOT_SUPPORTED));
	TEST_CHECK(freerdp_get_last_error(session.context) == FREERDP_ERROR_SUCCESS);
	TEST_CHECK(!freerdp_shall_disconnect_context(session.context));
	TEST_CHECK(seen.capsCount == login.capsCount);

	/* a second confirm, between two frames */
	gfx->Confirming = test_confirming;
	s_confirms = 0;
	TEST_CHECK(test_frame(s, RDPGFX_CMDID_ENDFRAME, 1));
	TEST_CHECK(test_caps_confirm(s, RDPGFX_CAPVERSION_8));
	TEST_CHECK(test_send(&session, s) == CHANNEL_RC_OK);
	TEST_CHECK((s_confirms == 1) && (s_confirmed[0] == RDPGFX_CAPVERSION_8));
	TEST_CHECK(gfx->ConfirmedCaps.version == RDPGFX_CAPVERSION_8);
	TEST_CHECK(test_frame(s, RDPGFX_CMDID_STARTFRAME, 2));
	TEST_CHECK(test_wire_to_surface_1(s, RDPGFX_CODECID_UNCOMPRESSED, FALSE));
	TEST_CHECK(test_frame(s, RDPGFX_CMDID_ENDFRAME, 2));
	TEST_CHECK(test_send(&session, s) == CHANNEL_RC_OK);
	TEST_CHECK((seen.commands == 1) && (seen.lastEndFrame == 2));
	test_close(&session);
	return TRUE;
}

/* What /gfx names is what the session gets, or it does not start (Boss Cong, 2026-12-02: "once
 * specified, no fallback"): with the strict check on, a named codec this computer can't decode in
 * the form named is not swapped for another one; the session opens when one of the named forms
 * decodes, and otherwise the channel refuses with the strict error. With the check off (the
 * setting alone: the command line turns it on whenever a codec is named) it opens. */
static BOOL test_named_refused(wStream* s)
{
	const struct
	{
		const char* gfx;
		BOOL strict;
		UINT32 order;
		UINT32 named;
		BOOL hevc444;
		UINT32 profile;
		FreeRDP_CodecFlags either[2]; /* the session opens when one of these decodes */
	} cases[] = {
#if defined(WITH_GFX_AV2)
		{ "AV2:i444",
		  TRUE,
		  RDPGFX_CODEC_ORDER_AV2,
		  1u << RDPGFX_CODEC_ORDER_AV2,
		  FALSE,
		  1,
		  { FREERDP_CODEC_AV2_I444, 0 } },
		{ "AV2:i420",
		  TRUE,
		  RDPGFX_CODEC_ORDER_AV2,
		  1u << RDPGFX_CODEC_ORDER_AV2,
		  FALSE,
		  0,
		  { FREERDP_CODEC_AV2_I420, 0 } },
#endif
#if defined(WITH_GFX_AV1)
		{ "AV1:i444",
		  TRUE,
		  RDPGFX_CODEC_ORDER_AV1,
		  1u << RDPGFX_CODEC_ORDER_AV1,
		  FALSE,
		  1,
		  { FREERDP_CODEC_AV1_I444, 0 } },
		{ "AV1", TRUE, RDPGFX_CODEC_ORDER_AV1, 0, FALSE, 1, { FREERDP_CODEC_AV1_I420, 0 } },
#endif
		{ "AVC420", TRUE, RDPGFX_CODEC_ORDER_AVC420, 0, FALSE, 1, { FREERDP_CODEC_AVC420, 0 } },
		{ "AVC444", TRUE, RDPGFX_CODEC_ORDER_AVC444, 0, FALSE, 1, { FREERDP_CODEC_AVC444, 0 } },
#if defined(WITH_GFX_AV2)
		{ "AV2:i444,AVC420",
		  TRUE,
		  RDPGFX_CODEC_ORDER_AV2 | (RDPGFX_CODEC_ORDER_AVC420 << 4),
		  1u << RDPGFX_CODEC_ORDER_AV2,
		  FALSE,
		  1,
		  { FREERDP_CODEC_AV2_I444, FREERDP_CODEC_AVC420 } },
#endif
#if defined(WITH_GFX_AZURE)
		{ "HEVC:i444",
		  TRUE,
		  RDPGFX_CODEC_ORDER_HEVC,
		  1u << RDPGFX_CODEC_ORDER_HEVC,
		  TRUE,
		  1,
		  { FREERDP_CODEC_HEVC_I444, 0 } },
		{ "HEVC", TRUE, RDPGFX_CODEC_ORDER_HEVC, 0, TRUE, 1, { FREERDP_CODEC_HEVC_I420, 0 } },
#endif
	};
	for (size_t x = 0; x < ARRAYSIZE(cases); x++)
	{
		test_session session = WINPR_C_ARRAY_INIT;
		testStrict = cases[x].strict;
		testCodecOrder = cases[x].order;
		testChromaNamed = cases[x].named;
		testAvProfile = cases[x].profile;
#if defined(WITH_GFX_AZURE)
		testHevc = (cases[x].order & 0x0F) == RDPGFX_CODEC_ORDER_HEVC;
		testHevc444 = cases[x].hevc444;
#endif
		const BOOL opened = test_open(&session, RDPGFX_CAPVERSION_107, s);
		BOOL decodable = FALSE;
		for (size_t y = 0; y < ARRAYSIZE(cases[x].either); y++)
			decodable |= (cases[x].either[y] != 0) && session.context &&
			             freerdp_codec_supported(session.context, cases[x].either[y], FALSE);
		const UINT32 error = session.context ? freerdp_get_last_error(session.context) : 0;
		test_close(&session);
		(void)fprintf(stderr, "/gfx:%s named: decodable %s, opened %s, error 0x%08" PRIx32 "\n",
		              cases[x].gfx, decodable ? "yes" : "no", opened ? "yes" : "no", error);
		TEST_CHECK(opened == decodable);
		if (!decodable)
			TEST_CHECK(error == FREERDP_ERROR_CONNECT_GFX_CODEC_STRICT);
	}

	/* the check off: AV2:i444 opens whatever this computer decodes */
	{
		test_session session = WINPR_C_ARRAY_INIT;
		testStrict = FALSE;
		testCodecOrder = RDPGFX_CODEC_ORDER_AV2;
		testChromaNamed = 1u << RDPGFX_CODEC_ORDER_AV2;
		testAvProfile = 1;
		const BOOL opened = test_open(&session, RDPGFX_CAPVERSION_107, s);
		test_close(&session);
		(void)fprintf(stderr, "AV2:i444, the check off: opened %s\n", opened ? "yes" : "no");
		TEST_CHECK(opened);
	}
	testStrict = FALSE;
	testCodecOrder = 0;
	testChromaNamed = 0;
	testAvProfile = 1;
#if defined(WITH_GFX_AZURE)
	testHevc = FALSE;
	testHevc444 = FALSE;
#endif
	return TRUE;
}

int TestRdpgfxSurfaceCommands(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	int rc = -1;
	wStream* s = Stream_New(nullptr, 1024);
	if (!s)
		return -1;

	if (!test_undecodable_commands(s))
		goto out;
	if (!test_codec_order(s))
		goto out;
	if (!test_offer(s))
		goto out;
	if (!test_strict_offer(s))
		goto out;
	if (!test_named_refused(s))
		goto out;
#if defined(WITH_GFX_AZURE)
	if (!test_hevc_offer(s) || !test_hevc_10bit_offer(s) || !test_hevc_10bit_asked(s) ||
	    !test_hevc_10bit_strict(s) || !test_hevc_chroma_named(s) || !test_frdp3_confirm_refused(s))
		goto out;
#endif
#if defined(WITH_GFX_AV1) || defined(WITH_GFX_AV2)
	if (!test_av_i444_offer(s))
		goto out;
#endif
#if defined(WITH_GFX_AV2)
	if (!test_av2_pre_merge_codec_id(s, RDPGFX_CAPVERSION_FRDP_2, TRUE))
		goto out;
#endif
	if (!test_av2_pre_merge_codec_id(s, RDPGFX_CAPVERSION_107, FALSE))
		goto out;
	rc = 0;
out:
	Stream_Free(s, TRUE);
	return rc;
}
