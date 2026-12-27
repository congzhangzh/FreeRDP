/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 *
 * Copyright 2014 Marc-Andre Moreau <marcandre.moreau@gmail.com>
 * Copyright 2017 Armin Novak <armin.novak@thincast.com>
 * Copyright 2017 Thincast Technologies GmbH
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

#include <freerdp/config.h>

#include <winpr/crt.h>
#include <winpr/assert.h>
#include <winpr/cast.h>

#include <freerdp/session.h>
#include <winpr/file.h>
#include <winpr/path.h>
#include <winpr/synch.h>
#include <winpr/thread.h>
#include <winpr/sysinfo.h>
#include <winpr/interlocked.h>

#include <freerdp/log.h>
#include <freerdp/utils/gfx.h>
#include <freerdp/channels/drdynvc.h>
#if defined(WITH_RDPEUDP_SERVER)
#include <freerdp/server/udp.h>
#endif
#include "shadow_link_rate.h"
#if defined(WITH_SHADOW_SESMAN_UDP)
#include <unistd.h>
#include "shadow_sesman_udp.h"
#include "shadow_door.h"
#endif
#if defined(WITH_SHADOW_SESMAN_LIFE)
#include "shadow_sesman_life.h"
#endif

#include <winpr/winsock.h>
#if !defined(_WIN32)
#include <errno.h>
#include <poll.h>
#endif
/* __GLIBC__ is known with any of its headers in */
#if defined(__GLIBC__)
#include <malloc.h>
#endif

#include "shadow.h"
#include "shadow_layout.h"
#include "../../libfreerdp/core/listener_quic.h"
#include "shadow_rfx_dirty.h"
#include "shadow_autodetect.h"
#include "shadow_pacing.h"
#include "shadow_large.h"
#include "shadow_stats_ipc.h"
#include "shadow_caps_order.h"
#if defined(WITH_GFX_AV1)
#include "shadow_gfx_av1_caps.h"
#endif
#if defined(WITH_GFX_AZURE)
#include "shadow_gfx_caps.h"
#include "shadow_encoder_info.h"
#include "shadow_screens.h"
#endif
#if defined(WITH_SHADOW_CAMERA)
#include "camera/shadow_camera.h"
#endif
#if defined(WITH_SHADOW_USB)
#include "usb/shadow_usb.h"
#endif

#define TAG CLIENT_TAG("shadow")

#define SHADOW_CLIENT_MAX_INVALID_RECTS 256
#define SHADOW_CLIENT_THREAD_STACK_SIZE (8ull * 1024ull * 1024ull)

typedef struct
{
	BOOL gfxOpened;
	BOOL gfxSurfaceCreated;
} SHADOW_GFX_STATUS;

WINPR_ATTR_NODISCARD
static BOOL shadow_avc420_enabled(const rdpShadowClient* client);
WINPR_ATTR_NODISCARD
static BOOL shadow_avc444_enabled(const rdpShadowClient* client);

/* See https://github.com/FreeRDP/FreeRDP/issues/10413
 *
 * Microsoft ditched support for RFX and multiple rectangles in BitmapUpdate for
 * windows 11 24H2.
 *
 * So send all updates only with a single rectangle.
 */
#define BitmapUpdateProxy(client, bitmap) \
	BitmapUpdateProxyEx((client), (bitmap), __FILE__, __LINE__, __func__)
WINPR_ATTR_NODISCARD
static BOOL BitmapUpdateProxyEx(rdpShadowClient* client, const BITMAP_UPDATE* bitmap,
                                const char* file, size_t line, const char* fkt)
{
	WINPR_ASSERT(client);
	WINPR_ASSERT(bitmap);

	rdpShadowServer* server = client->server;
	WINPR_ASSERT(server);

	rdpContext* context = (rdpContext*)client;

	rdpUpdate* update = context->update;
	WINPR_ASSERT(update);

	if (server->SupportMultiRectBitmapUpdates)
	{
		const BOOL rc = IFCALLRESULT(FALSE, update->BitmapUpdate, context, bitmap);
		if (!rc)
		{
			const DWORD log_level = WLOG_ERROR;
			wLog* log = WLog_Get(TAG);
			if (WLog_IsLevelActive(log, log_level))
			{
				WLog_PrintTextMessage(log, log_level, line, file, fkt,
				                      "BitmapUpdate[count %" PRIu32 "] failed", bitmap->number);
			}
			return FALSE;
		}
	}
	else
	{
		for (UINT32 x = 0; x < bitmap->number; x++)
		{
			BITMAP_UPDATE cur = WINPR_C_ARRAY_INIT;
			BITMAP_DATA* bmp = &bitmap->rectangles[x];
			cur.rectangles = bmp;
			cur.number = 1;
			cur.skipCompression = bitmap->skipCompression;
			const BOOL rc = IFCALLRESULT(FALSE, update->BitmapUpdate, context, &cur);
			if (!rc)
			{
				const DWORD log_level = WLOG_ERROR;
				wLog* log = WLog_Get(TAG);
				if (WLog_IsLevelActive(log, log_level))
				{
					WLog_PrintTextMessage(log, log_level, line, file, fkt,
					                      "BitmapUpdate[count 1, at %" PRIu32 "] failed", x);
				}
				return FALSE;
			}
		}
	}

	return TRUE;
}

/* The GFX outputs of a client: with several monitors shared (shadow_screen_all_monitors: all, or
 * some a client picked), one per shared monitor, its rectangle in the shared surface, in the
 * order of the server's SCREENS list; else none, the one surface of the desktop.
 * Returns how many (0, or 2 and more). */
WINPR_ATTR_NODISCARD
static UINT32 shadow_client_gfx_layout(const rdpShadowClient* client, RECTANGLE_16* rects,
                                       UINT32 max)
{
	WINPR_ASSERT(client);
	const rdpShadowServer* server = client->server;
	WINPR_ASSERT(server);
	if (!shadow_screen_all_monitors(server) || !server->surface)
		return 0;

	const rdpShadowSurface* surface = server->surface;
	const rdpShadowSubsystem* subsystem = server->subsystem;
	WINPR_ASSERT(subsystem);

	UINT32 count = 0;
	MONITOR_DEF shared[ARRAYSIZE(subsystem->monitors)] = WINPR_C_ARRAY_INIT;
	const UINT32 monitors =
	    shadow_screen_shared_monitors(server, shared, ARRAYSIZE(shared), nullptr);
	for (UINT32 index = 0; (index < monitors) && (count < max); index++)
	{
		const MONITOR_DEF* monitor = &shared[index];
		const INT64 left = MAX(0, (INT64)monitor->left - surface->x);
		const INT64 top = MAX(0, (INT64)monitor->top - surface->y);
		const INT64 right = MIN((INT64)surface->width, (INT64)monitor->right + 1 - surface->x);
		const INT64 bottom = MIN((INT64)surface->height, (INT64)monitor->bottom + 1 - surface->y);
		if ((right <= left) || (bottom <= top))
			continue;
		rects[count].left = (UINT16)left;
		rects[count].top = (UINT16)top;
		rects[count].right = (UINT16)right;
		rects[count].bottom = (UINT16)bottom;
		count++;
	}
	return (count > 1) ? count : 0;
}

WINPR_ATTR_NODISCARD
static BOOL shadow_client_rdpgfx_create_surface(rdpShadowClient* client, UINT16 surfaceId,
                                                const RECTANGLE_16* rect)
{
	UINT error = CHANNEL_RC_OK;
	RDPGFX_CREATE_SURFACE_PDU createSurface = WINPR_C_ARRAY_INIT;
	RDPGFX_MAP_SURFACE_TO_OUTPUT_PDU surfaceToOutput = WINPR_C_ARRAY_INIT;

	WINPR_ASSERT(client);
	RdpgfxServerContext* context = client->rdpgfx;
	WINPR_ASSERT(context);
	WINPR_ASSERT(rect);

	createSurface.width = rect->right - rect->left;
	createSurface.height = rect->bottom - rect->top;
	createSurface.pixelFormat = GFX_PIXEL_FORMAT_XRGB_8888;
	createSurface.surfaceId = surfaceId;
	/* its place in the graphics output buffer, whose top left is 0,0 ([MS-RDPEGFX] 2.2.2.16) */
	surfaceToOutput.outputOriginX = rect->left;
	surfaceToOutput.outputOriginY = rect->top;
	surfaceToOutput.surfaceId = surfaceId;
	surfaceToOutput.reserved = 0;
	IFCALLRET(context->CreateSurface, error, context, &createSurface);

	if (error)
	{
		WLog_ERR(TAG, "CreateSurface failed with error %" PRIu32 "", error);
		return FALSE;
	}

	IFCALLRET(context->MapSurfaceToOutput, error, context, &surfaceToOutput);

	if (error)
	{
		WLog_ERR(TAG, "MapSurfaceToOutput failed with error %" PRIu32 "", error);
		return FALSE;
	}

	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL shadow_client_rdpgfx_delete_surface(rdpShadowClient* client, UINT16 surfaceId)
{
	UINT error = CHANNEL_RC_OK;
	RDPGFX_DELETE_SURFACE_PDU pdu = WINPR_C_ARRAY_INIT;

	WINPR_ASSERT(client);
	RdpgfxServerContext* context = client->rdpgfx;
	WINPR_ASSERT(context);

	pdu.surfaceId = surfaceId;
	IFCALLRET(context->DeleteSurface, error, context, &pdu);

	if (error)
	{
		WLog_ERR(TAG, "DeleteSurface failed with error %" PRIu32 "", error);
		return FALSE;
	}

	return TRUE;
}

/* The client's GFX surfaces: one of the desktop, or one per monitor (shadow_client_gfx_layout),
 * each with an encoder of its size */
WINPR_ATTR_NODISCARD
static inline BOOL shadow_client_rdpgfx_new_surface(rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	rdpSettings* settings = ((rdpContext*)client)->settings;
	WINPR_ASSERT(settings);
	rdpShadowEncoder* encoder = client->encoder;
	WINPR_ASSERT(encoder);

	RECTANGLE_16 rects[SHADOW_GFX_OUTPUTS_MAX] = WINPR_C_ARRAY_INIT;
	const UINT32 count = shadow_client_gfx_layout(client, rects, ARRAYSIZE(rects));
	if (count == 0)
	{
		WINPR_ASSERT(freerdp_settings_get_uint32(settings, FreeRDP_DesktopWidth) <= UINT16_MAX);
		WINPR_ASSERT(freerdp_settings_get_uint32(settings, FreeRDP_DesktopHeight) <= UINT16_MAX);
		const RECTANGLE_16 desktop = {
			.left = 0,
			.top = 0,
			.right = (UINT16)freerdp_settings_get_uint32(settings, FreeRDP_DesktopWidth),
			.bottom = (UINT16)freerdp_settings_get_uint32(settings, FreeRDP_DesktopHeight)
		};
		encoder->outputCount = 0;
		return shadow_client_rdpgfx_create_surface(client, client->surfaceId, &desktop);
	}

	for (UINT32 index = 0; index < count; index++)
	{
		SHADOW_GFX_OUTPUT* output = &encoder->outputs[index];
		output->surfaceId = (UINT16)(client->surfaceId + index);
		output->rect = rects[index];
		shadow_encoder_free(output->encoder);
		output->encoder = shadow_encoder_new_output(client, rects[index].right - rects[index].left,
		                                            rects[index].bottom - rects[index].top);
		encoder->outputCount = index + 1;
		if (!output->encoder ||
		    !shadow_client_rdpgfx_create_surface(client, output->surfaceId, &output->rect))
			return FALSE;
		WLog_DBG(TAG,
		         "GFX surface %" PRIu16 ": monitor %" PRIu32 ", %" PRIu16 ",%" PRIu16 " %" PRIu16
		         "x%" PRIu16,
		         output->surfaceId, index, output->rect.left, output->rect.top,
		         output->rect.right - output->rect.left, output->rect.bottom - output->rect.top);
	}
	return TRUE;
}

WINPR_ATTR_NODISCARD
static inline BOOL shadow_client_rdpgfx_release_surface(rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	rdpShadowEncoder* encoder = client->encoder;

	if (!encoder || (encoder->outputCount == 0))
		return shadow_client_rdpgfx_delete_surface(client, client->surfaceId++);

	BOOL rc = TRUE;
	for (UINT32 index = 0; index < encoder->outputCount; index++)
	{
		SHADOW_GFX_OUTPUT* output = &encoder->outputs[index];
		if (!shadow_client_rdpgfx_delete_surface(client, output->surfaceId))
			rc = FALSE;
		shadow_encoder_free(output->encoder);
		output->encoder = nullptr;
	}
	client->surfaceId = (UINT16)(client->surfaceId + encoder->outputCount);
	encoder->outputCount = 0;
	return rc;
}

/* The monitors of the Reset Graphics PDU ([MS-RDPEGFX] 2.2.2.14, TS_MONITOR_DEF): with all
 * monitors shared, every monitor, the primary's top left at 0,0 as in [MS-RDPBCGR]
 * 2.2.1.3.6.1 (others may be left of or above it); else the one shared, the whole desktop */
WINPR_ATTR_NODISCARD
static UINT32 shadow_client_gfx_monitors(const rdpShadowClient* client, MONITOR_DEF* monitors,
                                         UINT32 max, UINT32 width, UINT32 height)
{
	WINPR_ASSERT(client);
	WINPR_ASSERT(monitors);
	WINPR_ASSERT(max > 0);
	const rdpShadowServer* server = client->server;
	const rdpShadowSubsystem* subsystem = client->subsystem;
	WINPR_ASSERT(server);
	WINPR_ASSERT(subsystem);

	/* the shared monitors only, in their order; shadow_layout.c, where the tests reach it */
	MONITOR_DEF shared[ARRAYSIZE(subsystem->monitors)] = WINPR_C_ARRAY_INIT;
	UINT32 selected = 0;
	const UINT32 count =
	    shadow_screen_shared_monitors(server, shared, ARRAYSIZE(shared), &selected);
	return shadow_layout_gfx_monitors(shared, count, selected, shadow_screen_all_monitors(server),
	                                  width, height, monitors, max);
}

WINPR_ATTR_NODISCARD
static inline BOOL shadow_client_rdpgfx_reset_graphic(rdpShadowClient* client)
{
	UINT error = CHANNEL_RC_OK;
	RDPGFX_RESET_GRAPHICS_PDU pdu = WINPR_C_ARRAY_INIT;
	RdpgfxServerContext* context = nullptr;
	rdpSettings* settings = nullptr;
	/* the PDU holds at most 16 (rdpgfx_send_reset_graphics_pdu refuses 16 and more) */
	MONITOR_DEF monitors[15] = WINPR_C_ARRAY_INIT;

	WINPR_ASSERT(client);
	WINPR_ASSERT(client->rdpgfx);

	context = client->rdpgfx;
	WINPR_ASSERT(context);

	settings = client->context.settings;
	WINPR_ASSERT(settings);

	pdu.width = freerdp_settings_get_uint32(settings, FreeRDP_DesktopWidth);
	pdu.height = freerdp_settings_get_uint32(settings, FreeRDP_DesktopHeight);
	pdu.monitorCount =
	    shadow_client_gfx_monitors(client, monitors, ARRAYSIZE(monitors), pdu.width, pdu.height);
	pdu.monitorDefArray = monitors;
	IFCALLRET(context->ResetGraphics, error, context, &pdu);

	if (error)
	{
		WLog_ERR(TAG, "ResetGraphics failed with error %" PRIu32 "", error);
		return FALSE;
	}

	client->first_frame = TRUE;
	if (client->encoder && client->server->screen)
		client->encoder->layoutVersion = client->server->screen->layoutVersion;
	return TRUE;
}

/* The layout changed since this client's last Reset Graphics while the size did not: a monitor
 * moved, another primary, one more or less in the same box. Its monitors and per-monitor
 * surfaces are then out of date. */
WINPR_ATTR_NODISCARD
static BOOL shadow_client_gfx_layout_changed(const rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	const rdpShadowScreen* screen = client->server ? client->server->screen : nullptr;
	return screen && client->encoder && (client->encoder->layoutVersion != screen->layoutVersion);
}

static inline void shadow_client_free_queued_message(void* obj)
{
	wMessage* message = (wMessage*)obj;

	WINPR_ASSERT(message);
	if (message->Free)
	{
		message->Free(message);
		message->Free = nullptr;
	}
}

void shadow_client_notice(rdpShadowClient* client, BYTE area, const char* text)
{
	WINPR_ASSERT(client);
	WINPR_ASSERT(text);
#if defined(CHANNEL_ASTATS_SERVER)
	EnterCriticalSection(&client->vcmLock);
	rdpShadowEncoder* encoder = client->encoder;
	if (encoder && encoder->astats)
	{
		encoder->noticePending = !astats_server_context_notice(encoder->astats, area, text);
		if (encoder->noticePending)
		{
			encoder->noticeArea = area;
			(void)_snprintf(encoder->notice, sizeof(encoder->notice), "%s", text);
		}
	}
	LeaveCriticalSection(&client->vcmLock);
#else
	WINPR_UNUSED(area);
#endif
}

static void shadow_client_context_free(freerdp_peer* peer, rdpContext* context)
{
	rdpShadowClient* client = (rdpShadowClient*)context;
	rdpShadowServer* server = nullptr;

	WINPR_UNUSED(peer);
	if (!client)
		return;

	server = client->server;
	shadow_screens_owner_gone(server, client);
	if (server && server->clients)
	{
		ArrayList_Remove(server->clients, (void*)client);
		/* the last one gone: a pick does not outlive its client */
		shadow_screens_pick_client_gone(server);
	}

	shadow_client_autodetect_uninit(client);
	if (client->encoder && client->server)
		shadow_stats_ipc_client_gone(client->server->statsIpc, client->encoder->connectionId);
#if defined(CHANNEL_ASTATS_SERVER)
	if (client->encoder)
	{
		astats_server_context_free(client->encoder->astats);
		client->encoder->astats = nullptr;
	}
#endif
	shadow_encoder_free(client->encoder);
#if defined(WITH_SHADOW_SESMAN_UDP)
	if (client->sesmanUdpCtl >= 0)
		(void)close(client->sesmanUdpCtl); /* the session manager drops its relay */
#endif
	client->sesmanUdpCtl = -1;
#if defined(WITH_SHADOW_SESMAN_LIFE)
	shadow_sesman_life_free(client); /* a connection that ended before its loop */
#endif

	/* Clear queued messages and free resource */
	MessageQueue_Free(client->MsgQueue);
	MessageQueue_Free(client->SoundQueue);
	WTSCloseServer(client->vcm);
	region16_uninit(&(client->invalidRegion));
	DeleteCriticalSection(&(client->vcmLock));
	DeleteCriticalSection(&(client->lock));

	client->MsgQueue = nullptr;
	client->SoundQueue = nullptr;
	client->encoder = nullptr;
	client->vcm = nullptr;
}

WINPR_ATTR_NODISCARD
static BOOL shadow_client_context_new(freerdp_peer* peer, rdpContext* context)
{
	BOOL NSCodec = 0;
	const char bind_address[] = "bind-address,";
	rdpShadowClient* client = (rdpShadowClient*)context;
	rdpSettings* settings = nullptr;
	const rdpSettings* srvSettings = nullptr;
	rdpShadowServer* server = nullptr;
	const wObject cb = { nullptr, nullptr, nullptr, shadow_client_free_queued_message, nullptr };

	WINPR_ASSERT(client);
	/* before anything can fail: the context is zeroed, and 0 would name a descriptor */
	client->sesmanUdpCtl = -1;
	WINPR_ASSERT(peer);
	WINPR_ASSERT(peer->context);

	server = (rdpShadowServer*)peer->ContextExtra;
	WINPR_ASSERT(server);

	srvSettings = server->settings;
	WINPR_ASSERT(srvSettings);

	client->surfaceId = 1;
	client->server = server;
	client->subsystem = server->subsystem;
	WINPR_ASSERT(client->subsystem);

	settings = peer->context->settings;
	WINPR_ASSERT(settings);

	if (!freerdp_settings_set_uint32(settings, FreeRDP_ColorDepth,
	                                 freerdp_settings_get_uint32(srvSettings, FreeRDP_ColorDepth)))
		return FALSE;
	/* in every build: one without the UDP server must not offer it either */
	if (!freerdp_settings_set_uint32(
	        settings, FreeRDP_MultitransportFlags,
	        freerdp_settings_get_uint32(srvSettings, FreeRDP_MultitransportFlags)))
		return FALSE;
	NSCodec = freerdp_settings_get_bool(srvSettings, FreeRDP_NSCodec);
	if (!freerdp_settings_set_bool(settings, FreeRDP_NSCodec, NSCodec))
		return FALSE;
	if (!freerdp_settings_set_bool(settings, FreeRDP_RemoteFxCodec,
	                               freerdp_settings_get_bool(srvSettings, FreeRDP_RemoteFxCodec)))
		return FALSE;
	if (!freerdp_settings_set_uint32(
	        settings, FreeRDP_RemoteFxRlgrMode,
	        freerdp_settings_get_uint32(srvSettings, FreeRDP_RemoteFxRlgrMode)))
		return FALSE;
	if (!freerdp_settings_set_bool(settings, FreeRDP_BitmapCacheV3Enabled, TRUE))
		return FALSE;
	if (!freerdp_settings_set_bool(settings, FreeRDP_FrameMarkerCommandEnabled, TRUE))
		return FALSE;
	if (!freerdp_settings_set_bool(settings, FreeRDP_SurfaceFrameMarkerEnabled, TRUE))
		return FALSE;
	/* said in the server's capabilities: a client answers with its own (its Confirm Active is what
	 * counts then), and FreeRDP's says yes only to a server that does */
	if (!freerdp_settings_set_bool(settings, FreeRDP_AutoReconnectionPacketSupported, TRUE))
		return FALSE;
	if (!freerdp_settings_set_bool(
	        settings, FreeRDP_SupportGraphicsPipeline,
	        freerdp_settings_get_bool(srvSettings, FreeRDP_SupportGraphicsPipeline)))
		return FALSE;
	if (!freerdp_settings_set_bool(settings, FreeRDP_GfxH264,
	                               freerdp_settings_get_bool(srvSettings, FreeRDP_GfxH264)))
		return FALSE;
	if (!freerdp_settings_set_bool(settings, FreeRDP_DrawAllowSkipAlpha, TRUE))
		return FALSE;
	if (!freerdp_settings_set_bool(settings, FreeRDP_DrawAllowColorSubsampling, TRUE))
		return FALSE;
	if (!freerdp_settings_set_bool(settings, FreeRDP_DrawAllowDynamicColorFidelity, TRUE))
		return FALSE;
	if (!freerdp_settings_set_uint32(settings, FreeRDP_CompressionLevel, PACKET_COMPR_TYPE_RDP8))
		return FALSE;

	if (server->ipcSocket && (strncmp(bind_address, server->ipcSocket,
	                                  strnlen(bind_address, sizeof(bind_address))) != 0))
	{
		if (!freerdp_settings_set_bool(settings, FreeRDP_LyncRdpMode, TRUE))
			return FALSE;
		if (!freerdp_settings_set_bool(settings, FreeRDP_CompressionEnabled, FALSE))
			return FALSE;
	}

	client->inLobby = TRUE;
	client->mayView = server->mayView;
	client->mayInteract = server->mayInteract;

	if (!InitializeCriticalSectionAndSpinCount(&(client->lock), 4000))
		goto fail;

	if (!InitializeCriticalSectionAndSpinCount(&(client->vcmLock), 4000))
		goto fail;

	region16_init(&(client->invalidRegion));
	client->vcm = WTSOpenServerA((LPSTR)peer->context);

	if (!client->vcm || client->vcm == INVALID_HANDLE_VALUE)
		goto fail;
	if (!WTSVirtualChannelManagerSetLargeItems(client->vcm, SHADOW_LARGE_ITEM))
		goto fail;

	if (!(client->MsgQueue = MessageQueue_New(&cb)))
		goto fail;

	if (!(client->SoundQueue = MessageQueue_New(&cb)))
		goto fail;

	if (!(client->encoder = shadow_encoder_new(client)))
		goto fail;
#if defined(CHANNEL_ASTATS_SERVER)
	/* without it (no memory) the client gets no server statistics, nothing else changes */
	client->encoder->astats = astats_server_context_new(client->vcm, client->encoder->connectionId);
#endif

	if (!shadow_client_autodetect_init(client))
		goto fail;

	if (!ArrayList_Append(server->clients, (void*)client))
		goto fail;

	return TRUE;

fail:
	shadow_client_context_free(peer, context);
	return FALSE;
}

/**
 * Function description
 * Union a rectangle into the client invalid region. client->lock must be held.
 *
 * region16_union_rect copies the whole region on every call, so its cost grows
 * with the number of rectangles already in it. The rectangles come from the
 * peer (Refresh Rect, Suppress Output) and pile up while the peer receives no
 * graphics updates, so limit their number: the invalid region only tells what
 * has to be sent again, replacing a too fragmented one by its extents is safe.
 *
 * @return TRUE on success
 */
WINPR_ATTR_NODISCARD
static BOOL shadow_client_invalidate_rect(rdpShadowClient* client, const RECTANGLE_16* rect)
{
	WINPR_ASSERT(client);

	REGION16* region = &(client->invalidRegion);
	if (!region16_union_rect(region, region, rect))
		return FALSE;

	if (region16_n_rects(region) <= SHADOW_CLIENT_MAX_INVALID_RECTS)
		return TRUE;

	const RECTANGLE_16 extents = *region16_extents(region);
	region16_clear(region);
	return region16_union_rect(region, region, &extents);
}

static inline void shadow_client_mark_invalid(rdpShadowClient* client, UINT32 numRects,
                                              const RECTANGLE_16* rects)
{
	WINPR_ASSERT(client);
	WINPR_ASSERT(rects || (numRects == 0));

	rdpSettings* settings = client->context.settings;
	WINPR_ASSERT(settings);

	EnterCriticalSection(&(client->lock));

	/* Mark client invalid region. No rectangle means full screen */
	if (numRects > 0)
	{
		for (UINT32 index = 0; index < numRects; index++)
		{
			if (!shadow_client_invalidate_rect(client, &rects[index]))
				goto fail;
		}
	}
	else
	{
		RECTANGLE_16 screenRegion = WINPR_C_ARRAY_INIT;
		WINPR_ASSERT(freerdp_settings_get_uint32(settings, FreeRDP_DesktopWidth) <= UINT16_MAX);
		WINPR_ASSERT(freerdp_settings_get_uint32(settings, FreeRDP_DesktopHeight) <= UINT16_MAX);
		screenRegion.right = (UINT16)freerdp_settings_get_uint32(settings, FreeRDP_DesktopWidth);
		screenRegion.bottom = (UINT16)freerdp_settings_get_uint32(settings, FreeRDP_DesktopHeight);
		if (!shadow_client_invalidate_rect(client, &screenRegion))
			goto fail;
	}
fail:
	LeaveCriticalSection(&(client->lock));
}

/**
 * Function description
 * Recalculate client desktop size and update to rdpSettings
 *
 * @return TRUE if width/height changed.
 */
WINPR_ATTR_NODISCARD
static inline BOOL shadow_client_recalc_desktop_size(rdpShadowClient* client)
{
	INT32 width = 0;
	INT32 height = 0;
	rdpShadowServer* server = nullptr;
	rdpSettings* settings = nullptr;
	RECTANGLE_16 viewport = WINPR_C_ARRAY_INIT;

	WINPR_ASSERT(client);
	server = client->server;
	settings = client->context.settings;

	WINPR_ASSERT(server);
	WINPR_ASSERT(server->surface);
	WINPR_ASSERT(settings);

	WINPR_ASSERT(server->surface->width <= UINT16_MAX);
	WINPR_ASSERT(server->surface->height <= UINT16_MAX);
	viewport.right = (UINT16)server->surface->width;
	viewport.bottom = (UINT16)server->surface->height;

	if (server->shareSubRect)
	{
		if (!rectangles_intersection(&viewport, &(server->subRect), &viewport))
			return FALSE;
	}

	width = viewport.right - viewport.left;
	height = viewport.bottom - viewport.top;

	WINPR_ASSERT(width >= 0);
	WINPR_ASSERT(width <= UINT16_MAX);
	WINPR_ASSERT(height >= 0);
	WINPR_ASSERT(height <= UINT16_MAX);
	return (freerdp_settings_get_uint32(settings, FreeRDP_DesktopWidth) != (UINT32)width ||
	        freerdp_settings_get_uint32(settings, FreeRDP_DesktopHeight) != (UINT32)height);
}

WINPR_ATTR_NODISCARD
static BOOL shadow_client_capabilities(freerdp_peer* peer)
{
	rdpShadowSubsystem* subsystem = nullptr;
	rdpShadowClient* client = nullptr;
	BOOL ret = TRUE;

	WINPR_ASSERT(peer);

	client = (rdpShadowClient*)peer->context;
	WINPR_ASSERT(client);
	WINPR_ASSERT(client->server);

	subsystem = client->subsystem;
	WINPR_ASSERT(subsystem);

	IFCALLRET(subsystem->ClientCapabilities, ret, subsystem, client);

	if (!ret)
		WLog_WARN(TAG, "subsystem->ClientCapabilities failed");

	return ret;
}

static void shadow_reset_desktop_resize(rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	client->resizeRequested = FALSE;
}

/* shadow_client_drain_channels sends nothing while the channels are held. Under the drain's lock:
 * once this returns, no drain of another thread is still on its way. */
static void shadow_client_hold_channels(rdpShadowClient* client, BOOL hold)
{
	WINPR_ASSERT(client);
	EnterCriticalSection(&client->vcmLock);
	client->channelsHeld = hold;
	LeaveCriticalSection(&client->vcmLock);
}

WINPR_ATTR_NODISCARD
static BOOL shadow_send_desktop_resize(rdpShadowClient* client)
{
	BOOL rc = 0;
	rdpUpdate* update = nullptr;
	rdpSettings* settings = nullptr;
	const freerdp_peer* peer = nullptr;

	WINPR_ASSERT(client);

	settings = client->context.settings;
	peer = client->context.peer;
	WINPR_ASSERT(peer);
	WINPR_ASSERT(client->server);
	WINPR_ASSERT(client->server->surface);

	const UINT32 resizeWidth = client->server->surface->width;
	const UINT32 resizeHeight = client->server->surface->height;

	if (client->resizeRequested)
	{
		if ((resizeWidth == client->resizeWidth) && (resizeHeight == client->resizeHeight))
		{
			const UINT32 w = freerdp_settings_get_uint32(settings, FreeRDP_DesktopWidth);
			const UINT32 h = freerdp_settings_get_uint32(settings, FreeRDP_DesktopHeight);
			WLog_WARN(TAG,
			          "detected previous resize request for resolution %" PRIu32 "x%" PRIu32
			          ", still have %" PRIu32 "x%" PRIu32 ", disconnecting peer",
			          resizeWidth, resizeHeight, w, h);
			return FALSE;
		}
	}

	update = client->context.update;
	WINPR_ASSERT(update);
	WINPR_ASSERT(update->DesktopResize);

	// Update peer resolution, required so that during disconnect/reconnect the correct resolution
	// is sent to the client.
	if (!freerdp_settings_set_uint32(settings, FreeRDP_DesktopWidth, resizeWidth))
		return FALSE;
	if (!freerdp_settings_set_uint32(settings, FreeRDP_DesktopHeight, resizeHeight))
		return FALSE;
	client->resizeRequested = TRUE;
	client->resizeWidth = resizeWidth;
	client->resizeHeight = resizeHeight;

	/* Between the Deactivate All and the Demand Active a FreeRDP client ends the connection on
	 * channel data ("unexpected MCS channel id"). The sound thread sends on its own, so the
	 * channel data is held until shadow_client_activate. Not by resizeRequested:
	 * shadow_client_send_resize clears it as soon as the Deactivate All is out. */
	shadow_client_hold_channels(client, TRUE);
	rc = update->DesktopResize(update->context);
	WLog_INFO(TAG, "Client %s resize requested (%" PRIu32 "x%" PRIu32 "@%" PRIu32 ")",
	          peer->hostname, resizeWidth, resizeHeight,
	          freerdp_settings_get_uint32(settings, FreeRDP_ColorDepth));

	return rc;
}

/* how long a refused client may take to read why, at most */
#define SHADOW_REFUSED_LINGER_MS 3000
/* the same when the server ends: it waits 1500 ms for its clients (SHADOW_STOP_CLIENTS_MS) */
#define SHADOW_ENDED_LINGER_MS 1000
/* for a reason that is still looked for: more than any subsystem takes */
#define SHADOW_END_REASON_WAIT_MS 5000

static int shadow_socket_error(void)
{
#if defined(_WIN32)
	return WSAGetLastError();
#else
	return errno;
#endif
}

static BOOL shadow_socket_should_retry(void)
{
#if defined(_WIN32)
	const int error = WSAGetLastError();
	return (error == WSAEWOULDBLOCK) || (error == WSAEINTR);
#else
	return (errno == EAGAIN) || (errno == EWOULDBLOCK) || (errno == EINTR);
#endif
}

/* A refused client must read the reason before the socket goes: peer->Close queued Deactivate
 * All, the Set Error Info PDU and the Disconnect Provider Ultimatum. Closing a socket whose input
 * was not read sends RST, not FIN, and the client's next write then fails (connection reset): a
 * refusal before PAM (another account than the session's) comes while the client still sends its
 * post-connect PDUs, and the client took the failed write for a dropped connection before it read
 * the reason (CONNECT_TRANSPORT_FAILED, not the refusal). So:
 * everything queued is flushed to the socket (TLS records included: the buffered BIO under them
 * may hold them back), then our side is half-closed (FIN after the data), then whatever the client
 * still sends is read and dropped until it closes, at most SHADOW_REFUSED_LINGER_MS, or
 * SHADOW_ENDED_LINGER_MS for a client of a server that ends with a reason. The usual
 * teardown follows. Over QUIC the same: our side of the stream ends, then the client closes
 * (freerdp_peer_quic_linger). Runs on the client's own thread (PostConnect). */
static void shadow_client_linger(freerdp_peer* peer, int socketfd, BOOL refused);

/* A form the client named can't be sent (the owner: sent or refused, never lowered): said once at
 * WARN with the reason, then the client's own thread ends the connection with
 * ERRINFO_GRAPHICS_MODE_NOT_SUPPORTED (shadow_client_send_end_reason). Any thread. */
static void shadow_client_refuse(rdpShadowClient* client, const char* reason)
{
	WINPR_ASSERT(client);
	if (client->refusedReason[0])
		return;
	(void)_snprintf(client->refusedReason, sizeof(client->refusedReason), "%s",
	                reason ? reason : "a form the client named can't be sent");
	const freerdp_peer* peer = client->context.peer;
	WLog_WARN(TAG, "refusing %s: %s", (peer && peer->hostname[0]) ? peer->hostname : "a client",
	          client->refusedReason);
	if (!MessageQueue_PostQuit(client->MsgQueue, 0))
		WLog_WARN(TAG, "refusing a client: its thread could not be told");
}

/* The server ends: the reason, waited for while it is looked for (shadow_server_sharing_closed()).
 * The session is over by now, nothing is read from the client or sent to it meanwhile. */
WINPR_ATTR_NODISCARD
static LONG shadow_client_wait_end_reason(rdpShadowServer* server)
{
	WINPR_ASSERT(server);
	const UINT64 start = GetTickCount64();
	LONG reason = 0;
	while ((reason = InterlockedCompareExchange(&server->endReason, 0, 0)) ==
	       SHADOW_END_REASON_PENDING)
	{
		if (GetTickCount64() - start >= SHADOW_END_REASON_WAIT_MS)
			return 0;
		Sleep(10);
	}
	return reason;
}

/* the client's thread, at the end of a session that is refused or whose server ends with a reason:
 * the reason code, then the disconnect sequence, so the client says why instead of reconnecting */
static void shadow_client_send_end_reason(rdpShadowClient* client, freerdp_peer* peer)
{
	WINPR_ASSERT(client);
	WINPR_ASSERT(client->server);
	WINPR_ASSERT(peer);
	const BOOL refused = client->refusedReason[0] != '\0';
	if (!peer->connected)
		return;
	const LONG ended = refused ? 0 : shadow_client_wait_end_reason(client->server);
	if (!refused && (ended == 0))
		return;
	freerdp_set_error_info(peer->context->rdp, refused ? ERRINFO_GRAPHICS_MODE_NOT_SUPPORTED
	                                                   : WINPR_ASSERTING_INT_CAST(UINT32, ended));
	WINPR_ASSERT(peer->Close);
	if (!peer->Close(peer))
		WLog_WARN(TAG, "failed to send the disconnect sequence to the client");
	else
		shadow_client_linger(peer, client->sockfd, refused);
}

static void shadow_client_linger(freerdp_peer* peer, int socketfd, BOOL refused)
{
	WINPR_ASSERT(peer);
	const UINT32 ms = refused ? SHADOW_REFUSED_LINGER_MS : SHADOW_ENDED_LINGER_MS;
	const char* who = refused ? "refused client" : "server ends";
	const UINT64 start = GetTickCount64();
	const UINT64 deadline = start + ms;
	WLog_INFO(TAG, "%s: lingering up to %" PRIu32 " ms for the client to read why (socket %d)", who,
	          ms, socketfd);

	while (peer->IsWriteBlocked && peer->IsWriteBlocked(peer))
	{
		if (!peer->DrainOutputBuffer || (peer->DrainOutputBuffer(peer) < 0) ||
		    (GetTickCount64() >= deadline))
		{
			WLog_WARN(TAG, "%s: the reason could not be flushed to it", who);
			return;
		}
		Sleep(10);
	}

	/* not peer->sockfd: the transport took the socket over and set that to -1
	 * (freerdp_peer_context_new); shadow_client_accepted kept it */
	if (socketfd < 0)
	{
		size_t quicDropped = 0;
		const UINT64 now = GetTickCount64();
		const UINT32 rest = (now < deadline) ? (UINT32)(deadline - now) : 0;
		const int closed = freerdp_peer_quic_linger(peer, rest, &quicDropped);
		if (closed < 0)
			WLog_INFO(TAG, "%s: no socket to linger on", who);
		else if (closed > 0)
			WLog_INFO(TAG, "%s: it closed after %" PRIu64 " ms (QUIC, %" PRIuz " bytes dropped)",
			          who, GetTickCount64() - start, quicDropped);
		else
			WLog_INFO(TAG,
			          "%s: still connected after %" PRIu32 " ms (QUIC, %" PRIuz " bytes dropped)",
			          who, ms, quicDropped);
		return;
	}
#if defined(_WIN32)
	const SOCKET sock = (SOCKET)socketfd;
#else
	const int sock = socketfd; /* WinPR's SOCKET is wider than a POSIX descriptor */
#endif
	if (shutdown(sock, SD_SEND) != 0)
	{
		WLog_INFO(TAG, "%s: shutdown failed (error %d): it already went", who,
		          shadow_socket_error());
		return;
	}

	size_t dropped = 0;
	for (;;)
	{
		const UINT64 now = GetTickCount64();
		if (now >= deadline)
		{
			WLog_INFO(TAG, "%s: still connected after %" PRIu32 " ms (%" PRIuz " bytes dropped)",
			          who, ms, dropped);
			break;
		}
		const UINT64 left = deadline - now;
		const int wait = (left > 100) ? 100 : (int)left;
		/* poll, not select: a descriptor at or above FD_SETSIZE is fine */
#if defined(_WIN32)
		WSAPOLLFD readable = { sock, POLLRDNORM, 0 };
		const int ready = WSAPoll(&readable, 1, wait);
#else
		struct pollfd readable = { sock, POLLIN, 0 };
		const int ready = poll(&readable, 1, wait);
#endif
		if (ready < 0)
		{
			if (shadow_socket_should_retry())
				continue;
			WLog_INFO(TAG, "%s: poll failed (error %d) after %" PRIu64 " ms", who,
			          shadow_socket_error(), GetTickCount64() - start);
			break;
		}
		if (ready == 0)
			continue;
		char buffer[4096];
		const int got = (int)recv(sock, buffer, sizeof(buffer), 0);
		if (got == 0)
		{
			WLog_INFO(TAG, "%s: it closed after %" PRIu64 " ms (%" PRIuz " bytes dropped)", who,
			          GetTickCount64() - start, dropped);
			break;
		}
		if (got < 0)
		{
			if (shadow_socket_should_retry())
				continue;
			WLog_INFO(TAG, "%s: recv failed (error %d) after %" PRIu64 " ms", who,
			          shadow_socket_error(), GetTickCount64() - start);
			break;
		}
		dropped += (size_t)got;
	}
}

BOOL shadow_client_came_back(const rdpShadowClient* client)
{
	WINPR_ASSERT(client);

	const ARC_CS_PRIVATE_PACKET* cookie =
	    freerdp_settings_get_pointer(client->context.settings, FreeRDP_ClientAutoReconnectCookie);
	return cookie && (cookie->cbLen > 0);
}

/* The auto-reconnect cookie ([MS-RDPBCGR] 2.2.4.2): the client sends it at an automatic
 * reconnect. It is no credential here, the login is checked as ever: so its random bits are not
 * kept, and any cookie counts (shadow_client_came_back). */
WINPR_ATTR_NODISCARD
static BOOL shadow_client_send_reconnect_cookie(rdpShadowClient* client)
{
	WINPR_ASSERT(client);

	rdpContext* context = &client->context;
	if (!freerdp_settings_get_bool(context->settings, FreeRDP_AutoReconnectionPacketSupported) ||
	    !context->update->SaveSessionInfo)
		return TRUE;

	logon_info_ex info = WINPR_C_ARRAY_INIT;
	info.haveCookie = TRUE;
	info.LogonId = 1;
	if (winpr_RAND(info.ArcRandomBits, sizeof(info.ArcRandomBits)) < 0)
		return FALSE;
	return context->update->SaveSessionInfo(context, INFO_TYPE_LOGON_EXTENDED_INF, &info);
}

#if defined(WITH_SHADOW_SESMAN_UDP)
/* Logged in at a server without a desktop: it starts now, and the connection stays. FALSE when
 * there will be none: the client is told. */
WINPR_ATTR_NODISCARD
static BOOL shadow_client_wait_desktop(rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	rdpShadowServer* server = client->server;
	freerdp_peer* peer = client->context.peer;
	const UINT64 start = GetTickCount64();

	const SHADOW_DOOR_ANSWER answer =
	    shadow_door_wait(server->door, server->StopEvent, SHADOW_DOOR_DESKTOP_MS);
	if (answer == SHADOW_DOOR_OPEN)
	{
		client->subsystem = server->subsystem;
		WLog_INFO(TAG, "%s has its desktop %" PRIu64 " ms after the login", peer->hostname,
		          GetTickCount64() - start);
		return TRUE;
	}

	WLog_ERR(TAG, "no desktop for %s after %" PRIu64 " ms: %s", peer->hostname,
	         GetTickCount64() - start,
	         (answer == SHADOW_DOOR_ENDS) ? "the server ends" : "it did not start");
	freerdp_set_error_info(peer->context->rdp, ERRINFO_SERVER_DENIED_CONNECTION);
	WINPR_ASSERT(peer->Close);
	if (!peer->Close(peer))
		WLog_WARN(TAG, "failed to send the disconnect sequence to the client");
	else
		shadow_client_linger(peer, client->sockfd, TRUE);
	return FALSE;
}
#endif

WINPR_ATTR_NODISCARD
static BOOL shadow_client_post_connect(freerdp_peer* peer)
{
	int authStatus = 0;
	rdpSettings* settings = nullptr;
	rdpShadowClient* client = nullptr;
	rdpShadowServer* server = nullptr;
	rdpShadowSubsystem* subsystem = nullptr;

	WINPR_ASSERT(peer);

	client = (rdpShadowClient*)peer->context;
	WINPR_ASSERT(client);

	settings = peer->context->settings;
	WINPR_ASSERT(settings);

	server = client->server;
	WINPR_ASSERT(server);

	subsystem = client->subsystem;
	WINPR_ASSERT(subsystem);

	if (freerdp_settings_get_uint32(settings, FreeRDP_ColorDepth) == 24)
	{
		if (!freerdp_settings_set_uint32(settings, FreeRDP_ColorDepth, 16)) /* disable 24bpp */
			return FALSE;
	}

	const UINT32 MultifragMaxRequestSize =
	    freerdp_settings_get_uint32(settings, FreeRDP_MultifragMaxRequestSize);
	if (MultifragMaxRequestSize < 0x3F0000)
	{
		BOOL rc = freerdp_settings_set_bool(
		    settings, FreeRDP_NSCodec,
		    FALSE); /* NSCodec compressor does not support fragmentation yet */
		if (!rc)
			return FALSE;
	}

	WLog_INFO(TAG, "Client from %s is activated (%" PRIu32 "x%" PRIu32 "@%" PRIu32 ")",
	          peer->hostname, freerdp_settings_get_uint32(settings, FreeRDP_DesktopWidth),
	          freerdp_settings_get_uint32(settings, FreeRDP_DesktopHeight),
	          freerdp_settings_get_uint32(settings, FreeRDP_ColorDepth));

	shadow_client_mark_invalid(client, 0, nullptr);
	authStatus = -1;

	const char* Username = freerdp_settings_get_string(settings, FreeRDP_Username);
	const char* Domain = freerdp_settings_get_string(settings, FreeRDP_Domain);
	const char* Password = freerdp_settings_get_string(settings, FreeRDP_Password);

	if (Username && Password)
	{
		if (!freerdp_settings_set_bool(settings, FreeRDP_AutoLogonEnabled, TRUE))
			return FALSE;
	}

	BOOL refused = FALSE;
	if (server->authentication && !(freerdp_settings_get_bool(settings, FreeRDP_NlaSecurity) ||
	                                freerdp_settings_get_bool(settings, FreeRDP_ExtSecurity)))
	{
		if (subsystem->Authenticate)
		{
			authStatus = subsystem->Authenticate(subsystem, client, Username, Domain, Password);
		}
		refused = authStatus < 0;
	}
#if defined(WITH_SHADOW_SESMAN_UDP)
	/* a desktop is started only for a login that was checked here */
	if (server->door && !shadow_door_lets_in(server->door, authStatus))
		refused = TRUE;
#endif
	if (refused)
	{
		WLog_ERR(TAG, "client authentication failure: %d", authStatus);
		/* Say why before the connection goes, or the client takes it for a network
		 * failure and keeps reconnecting with the same wrong password. */
		freerdp_set_error_info(peer->context->rdp, ERRINFO_SERVER_INSUFFICIENT_PRIVILEGES);
		WINPR_ASSERT(peer->Close);
		if (!peer->Close(peer))
			WLog_WARN(TAG, "failed to send the disconnect sequence to the client");
		else
			shadow_client_linger(peer, client->sockfd, TRUE);
		return FALSE;
	}

#if defined(WITH_SHADOW_SESMAN_UDP)
	if (server->door)
	{
		client->loginBy = 0;
		if (!shadow_client_wait_desktop(client))
			return FALSE;
		subsystem = client->subsystem;
	}
#endif
	if ((authStatus >= 0) && subsystem->ClientLoggedIn)
		subsystem->ClientLoggedIn(subsystem, client);

	/* Not before the authentication check: the channels start threads and queue PDUs */
	if (shadow_client_channels_post_connect(client) != CHANNEL_RC_OK)
		return FALSE;

	/* logged on (or no login asked): said, as Windows does ([MS-RDPBCGR] 2.2.10.1); a client
	 * stores a certificate it accepted over QUIC only now */
	WINPR_ASSERT(peer->context->update);
	if (peer->context->update->SaveSessionInfo &&
	    !peer->context->update->SaveSessionInfo(peer->context, INFO_TYPE_LOGON_PLAIN_NOTIFY,
	                                            nullptr))
		WLog_WARN(TAG, "could not tell the client it is logged on");
	if (!shadow_client_send_reconnect_cookie(client))
		WLog_WARN(TAG, "could not give the client its auto-reconnect cookie");

	/* a subsystem that makes no screens: a client with a wish gets its answer here. The others ask
	 * themselves, with the client's monitors */
	if (!subsystem->ClientResize)
	{
		const SHADOW_SCREENS_ACT act =
		    shadow_subsystem_ask_screens(subsystem, client, nullptr, 0, TRUE, TRUE, TRUE);
		WINPR_ASSERT(act == SHADOW_SCREENS_ACT_KEEP);
		WINPR_UNUSED(act);
	}

	if (subsystem->ClientConnect)
	{
		return subsystem->ClientConnect(subsystem, client);
	}

	return TRUE;
}

/* Convert rects in sub rect coordinate to client/surface coordinate */
static inline void shadow_client_convert_rects(rdpShadowClient* client, RECTANGLE_16* dst,
                                               const RECTANGLE_16* src, UINT32 numRects)
{
	WINPR_ASSERT(client);
	WINPR_ASSERT(client->server);
	WINPR_ASSERT(dst);
	WINPR_ASSERT(src || (numRects == 0));

	if (client->server->shareSubRect)
	{
		UINT16 offsetX = client->server->subRect.left;
		UINT16 offsetY = client->server->subRect.top;

		for (UINT32 i = 0; i < numRects; i++)
		{
			const RECTANGLE_16* s = &src[i];
			RECTANGLE_16* d = &dst[i];

			d->left = s->left + offsetX;
			d->right = s->right + offsetX;
			d->top = s->top + offsetY;
			d->bottom = s->bottom + offsetY;
		}
	}
	else
	{
		if (src != dst)
		{
			CopyMemory(dst, src, numRects * sizeof(RECTANGLE_16));
		}
	}
}

WINPR_ATTR_NODISCARD
static BOOL shadow_client_refresh_request(rdpShadowClient* client)
{
	wMessage message = WINPR_C_ARRAY_INIT;
	wMessagePipe* MsgPipe = nullptr;

	WINPR_ASSERT(client);
	WINPR_ASSERT(client->subsystem);

	MsgPipe = client->subsystem->MsgPipe;
	WINPR_ASSERT(MsgPipe);

	message.id = SHADOW_MSG_IN_REFRESH_REQUEST_ID;
	message.wParam = nullptr;
	message.lParam = nullptr;
	message.context = (void*)client;
	message.Free = nullptr;
	return MessageQueue_Dispatch(MsgPipe->In, &message);
}

#if defined(WITH_RDPEUDP_SERVER)
/* UDP tunnel is unblocked. Skipped updates are sent with the next frame, but since
 * static screens don't produce frames, we request a refresh. */
static void shadow_client_udp_write_unblocked(void* custom)
{
	rdpShadowClient* client = custom;
	WINPR_ASSERT(client);
	if (!shadow_client_refresh_request(client))
		WLog_WARN(TAG, "unable to request a frame after the UDP tunnel regained capacity");
}
#endif

WINPR_ATTR_NODISCARD
static BOOL shadow_client_refresh_rect(rdpContext* context, BYTE count, const RECTANGLE_16* areas)
{
	rdpShadowClient* client = (rdpShadowClient*)context;
	RECTANGLE_16* rects = nullptr;

	/* It is invalid if we have area count but no actual area */
	if (count && !areas)
		return FALSE;

	if (count)
	{
		rects = (RECTANGLE_16*)calloc(count, sizeof(RECTANGLE_16));

		if (!rects)
		{
			return FALSE;
		}

		shadow_client_convert_rects(client, rects, areas, count);
		shadow_client_mark_invalid(client, count, rects);
		free(rects);
	}
	else
	{
		shadow_client_mark_invalid(client, 0, nullptr);
	}

	return shadow_client_refresh_request(client);
}

WINPR_ATTR_NODISCARD
static BOOL shadow_client_suppress_output(rdpContext* context, BYTE allow, const RECTANGLE_16* area)
{
	rdpShadowClient* client = (rdpShadowClient*)context;
	RECTANGLE_16 region;

	WINPR_ASSERT(client);

	client->suppressOutput = !(allow);

	if (allow)
	{
		if (area)
		{
			shadow_client_convert_rects(client, &region, area, 1);
			shadow_client_mark_invalid(client, 1, &region);
		}
		else
		{
			shadow_client_mark_invalid(client, 0, nullptr);
		}
	}

	return shadow_client_refresh_request(client);
}

/* The client's own refresh (Refresh Rect, Suppress Output on): besides the pixels, a key picture
 * of the whole surface, so a client whose decoder fell back mid-stream starts again (the next
 * decoder has none of the references). Repeats within a second take the pixels only. */
#define SHADOW_KEY_ASK_MS 1000u

static void shadow_client_key_asked(rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	rdpShadowEncoder* encoder = client->encoder;
	if (!encoder)
		return;
	const UINT64 now = GetTickCount64();
	if ((encoder->keyAskedTick != 0) && (now - encoder->keyAskedTick < SHADOW_KEY_ASK_MS))
		return;
	encoder->keyAskedTick = now;
	(void)InterlockedExchange(&encoder->keyNext, 1);
	shadow_client_mark_invalid(client, 0, nullptr);
}

WINPR_ATTR_NODISCARD
static BOOL shadow_client_refresh_rect_pdu(rdpContext* context, BYTE count,
                                           const RECTANGLE_16* areas)
{
	if (count && !areas)
		return FALSE;
	shadow_client_key_asked((rdpShadowClient*)context);
	return shadow_client_refresh_rect(context, count, areas);
}

WINPR_ATTR_NODISCARD
static BOOL shadow_client_suppress_output_pdu(rdpContext* context, BYTE allow,
                                              const RECTANGLE_16* area)
{
	if (allow)
		shadow_client_key_asked((rdpShadowClient*)context);
	return shadow_client_suppress_output(context, allow, area);
}

/* the key picture a refresh asked for: every video codec of the client's surfaces starts again
 * (a reset at the same size is a new stream on every backend), and names the whole picture */
static void shadow_client_key_now(rdpShadowClient* client)
{
	rdpShadowEncoder* main = client->encoder;
	if (!main || (InterlockedExchange(&main->keyNext, 0) == 0))
		return;
	rdpShadowEncoder* codecs[SHADOW_GFX_OUTPUTS_MAX + 1] = WINPR_C_ARRAY_INIT;
	size_t n = 0;
	codecs[n++] = main;
	for (UINT32 i = 0;
	     (main->outputCount > 1) && (i < main->outputCount) && (i < SHADOW_GFX_OUTPUTS_MAX); i++)
	{
		if (main->outputs[i].encoder && (main->outputs[i].encoder != main))
			codecs[n++] = main->outputs[i].encoder;
	}
	size_t reset = 0;
	for (size_t i = 0; i < n; i++)
	{
		rdpShadowEncoder* c = codecs[i];
		BOOL ok = TRUE;
#if defined(WITH_GFX_AV1)
		if (c->av1)
		{
			ok = ok && freerdp_av1_context_reset(c->av1, c->width, c->height);
			reset++;
		}
#endif
#if defined(WITH_GFX_AV2)
		if (c->av2)
		{
			ok = ok && freerdp_av2_context_reset(c->av2, c->width, c->height);
			reset++;
		}
#endif
#if defined(WITH_GFX_AZURE)
		if (c->hevc)
		{
			ok = ok && freerdp_hevc_context_reset(c->hevc, c->width, c->height);
			reset++;
		}
#endif
		if (c->h264)
		{
			ok = ok && h264_context_reset(c->h264, c->width, c->height);
			reset++;
		}
		c->avFullNext = TRUE;
		if (!ok)
			WLog_WARN(TAG, "gfx: a refresh's key picture: a codec did not start again");
	}
	shadow_client_mark_invalid(client, 0, nullptr);
	WLog_INFO(TAG, "gfx: the client asked for a refresh: a key picture (%" PRIuz " codecs)", reset);
}

WINPR_ATTR_NODISCARD
static BOOL shadow_client_activate(freerdp_peer* peer)
{
	WINPR_ASSERT(peer);

	rdpShadowClient* client = (rdpShadowClient*)peer->context;
	WINPR_ASSERT(client);

	/* Resize client if necessary */
	if (shadow_client_recalc_desktop_size(client))
		return shadow_send_desktop_resize(client);

	shadow_reset_desktop_resize(client);
	shadow_client_hold_channels(client, FALSE);
	client->activated = TRUE;
	client->inLobby = !(client->mayView);
#if defined(WITH_SHADOW_SESMAN_LIFE)
	shadow_sesman_life_ask(client);
#endif

	if (shadow_encoder_reset(client->encoder) < 0)
	{
		WLog_ERR(TAG, "Failed to reset encoder");
		return FALSE;
	}

	/* Update full screen in next update */
	return shadow_client_refresh_rect(&client->context, 0, nullptr);
}

WINPR_ATTR_NODISCARD
static BOOL shadow_client_logon(freerdp_peer* peer, const SEC_WINNT_AUTH_IDENTITY* identity,
                                BOOL automatic)
{
	BOOL rc = FALSE;
	char* user = nullptr;
	char* domain = nullptr;
	char* password = nullptr;
	rdpSettings* settings = nullptr;

	WINPR_UNUSED(automatic);

	WINPR_ASSERT(peer);
	WINPR_ASSERT(identity);

	WINPR_ASSERT(peer->context);

	settings = peer->context->settings;
	WINPR_ASSERT(settings);

	if (identity->Flags & SEC_WINNT_AUTH_IDENTITY_UNICODE)
	{
		if (identity->User)
			user = ConvertWCharNToUtf8Alloc(identity->User, identity->UserLength, nullptr);

		if (identity->Domain)
			domain = ConvertWCharNToUtf8Alloc(identity->Domain, identity->DomainLength, nullptr);

		if (identity->Password)
			password =
			    ConvertWCharNToUtf8Alloc(identity->Password, identity->PasswordLength, nullptr);
	}
	else
	{
		if (identity->User)
			user = _strdup((char*)identity->User);

		if (identity->Domain)
			domain = _strdup((char*)identity->Domain);

		if (identity->Password)
			password = _strdup((char*)identity->Password);
	}

	if ((identity->User && !user) || (identity->Domain && !domain) ||
	    (identity->Password && !password))
		goto fail;

	if (user)
	{
		if (!freerdp_settings_set_string(settings, FreeRDP_Username, user))
			goto fail;
	}

	if (domain)
	{
		if (!freerdp_settings_set_string(settings, FreeRDP_Domain, domain))
			goto fail;
	}
	if (password)
	{
		if (!freerdp_settings_set_string(settings, FreeRDP_Password, password))
			goto fail;
	}
	rc = TRUE;
fail:
	free(user);
	free(domain);
	free(password);
	return rc;
}

static wLog* shadow_client_frames_log(void);

static inline void shadow_client_common_frame_acknowledge(rdpShadowClient* client, UINT32 frameId)
{
	/*
	 * Record the last client acknowledged frame id to
	 * calculate how much frames are in progress.
	 * Some rdp clients (win7 mstsc) skips frame ACK if it is
	 * inactive, we should not expect ACK for each frame.
	 * So it is OK to calculate in-flight frame count according to
	 * a latest acknowledged frame id.
	 */
	WINPR_ASSERT(client);
	WINPR_ASSERT(client->encoder);
	client->encoder->lastAckframeId = frameId;
	client->encoder->lastAckTick = GetTickCount64();
	client->encoder->everAcked = TRUE;
	const UINT64 ackNs = winpr_GetTickCount64NS();
	const UINT64 delayNs = shadow_gfx_stats_frame_acked(&client->encoder->gfxStats, frameId, ackNs);
	shadow_encoder_ack_delay(client->encoder, delayNs);
	/* the frame's bytes before the pacer forgets them: a sample of the link's capacity */
	shadow_quality_acked(&client->encoder->quality,
	                     shadow_gfx_bytes_frame(&client->encoder->bytes, frameId), delayNs, ackNs);
	shadow_gfx_bytes_acked(&client->encoder->bytes, frameId, ackNs, delayNs);
	if (shadow_gfx_bytes_paced(&client->encoder->bytes, ackNs))
		shadow_quality_paced_rate(&client->encoder->quality,
		                          shadow_gfx_bytes_rate(&client->encoder->bytes), ackNs);
	/* each frame's acknowledgement delay (0: a frame id never sent, or acknowledged twice), for
	 * counting the frames a client waited long for (the QUIC/TCP comparison's "frozen moments") */
	if (delayNs > 0)
		WLog_Print(shadow_client_frames_log(), WLOG_DEBUG,
		           "frame %" PRIu32 " acknowledged after %" PRIu64 " ms", frameId,
		           delayNs / 1000000ULL);
}

WINPR_ATTR_NODISCARD
static BOOL shadow_client_surface_frame_acknowledge(rdpContext* context, UINT32 frameId)
{
	rdpShadowClient* client = (rdpShadowClient*)context;
	shadow_client_common_frame_acknowledge(client, frameId);
	/*
	 * Reset queueDepth for legacy none RDPGFX acknowledge
	 */
	WINPR_ASSERT(client);
	WINPR_ASSERT(client->encoder);
	client->encoder->queueDepth = QUEUE_DEPTH_UNAVAILABLE;
	return TRUE;
}

WINPR_ATTR_NODISCARD
static UINT
shadow_client_rdpgfx_frame_acknowledge(RdpgfxServerContext* context,
                                       const RDPGFX_FRAME_ACKNOWLEDGE_PDU* frameAcknowledge)
{
	rdpShadowClient* client = nullptr;

	WINPR_ASSERT(context);
	WINPR_ASSERT(frameAcknowledge);

	client = (rdpShadowClient*)context->custom;
	shadow_client_common_frame_acknowledge(client, frameAcknowledge->frameId);

	WINPR_ASSERT(client);
	WINPR_ASSERT(client->encoder);
	client->encoder->queueDepth = frameAcknowledge->queueDepth;
	return CHANNEL_RC_OK;
}

WINPR_ATTR_NODISCARD
static BOOL shadow_are_caps_filtered(const rdpSettings* settings, UINT32 caps)
{
	const UINT32 capList[] = {
#if defined(WITH_GFX_AV1)
		RDPGFX_CAPVERSION_FRDP_1,
#endif
#if defined(WITH_GFX_AV2)
		RDPGFX_CAPVERSION_FRDP_2,
#endif
		RDPGFX_CAPVERSION_8,
		RDPGFX_CAPVERSION_81,
		RDPGFX_CAPVERSION_10,
		RDPGFX_CAPVERSION_101,
		RDPGFX_CAPVERSION_102,
		RDPGFX_CAPVERSION_103,
		RDPGFX_CAPVERSION_104,
		RDPGFX_CAPVERSION_105,
		RDPGFX_CAPVERSION_106,
		RDPGFX_CAPVERSION_106_ERR,
		RDPGFX_CAPVERSION_107
#if defined(WITH_GFX_AZURE)
		,
		RDPGFX_CAPVERSION_111,
		RDPGFX_CAPVERSION_112,
		RDPGFX_CAPVERSION_113,
		RDPGFX_CAPVERSION_115
#endif
	};

	WINPR_ASSERT(settings);
	const UINT32 filter = freerdp_settings_get_uint32(settings, FreeRDP_GfxCapsFilter);

	for (UINT32 x = 0; x < ARRAYSIZE(capList); x++)
	{
		if (caps == capList[x])
			return (filter & (1u << x)) != 0;
	}

	return TRUE;
}

WINPR_ATTR_NODISCARD
static UINT shadow_client_send_caps_confirm(RdpgfxServerContext* context, rdpShadowClient* client,
                                            const RDPGFX_CAPS_CONFIRM_PDU* pdu)
{
	WINPR_ASSERT(context);
	WINPR_ASSERT(client);
	WINPR_ASSERT(pdu);

	WINPR_ASSERT(context->CapsConfirm);
	UINT rc = context->CapsConfirm(context, pdu);
	client->areGfxCapsReady = (rc == CHANNEL_RC_OK);
	client->confirmedCaps = *pdu->capsSet;

	char buffer[128] = WINPR_C_ARRAY_INIT;
	WLog_INFO(TAG, "selected GFX caps %s [0x%08" PRIx32 "] flags=%s",
	          rdpgfx_caps_version_str(pdu->capsSet->version), pdu->capsSet->version,
	          rdpgfx_caps_flags_str(pdu->capsSet->flags, buffer, sizeof(buffer)));

	return rc;
}

WINPR_ATTR_NODISCARD
static BOOL shadow_client_caps_test_version(RdpgfxServerContext* context, rdpShadowClient* client,
                                            BOOL h264, const RDPGFX_CAPSET* capsSets,
                                            UINT32 capsSetCount, UINT32 capsVersion, UINT* rc)
{
	WINPR_ASSERT(context);
	WINPR_ASSERT(client);
	WINPR_ASSERT(capsSets || (capsSetCount == 0));
	WINPR_ASSERT(rc);

	WINPR_ASSERT(context->rdpcontext);
	const rdpSettings* srvSettings = context->rdpcontext->settings;
	WINPR_ASSERT(srvSettings);

	rdpSettings* clientSettings = client->context.settings;
	WINPR_ASSERT(clientSettings);

	if (shadow_are_caps_filtered(srvSettings, capsVersion))
		return FALSE;

	for (UINT32 index = 0; index < capsSetCount; index++)
	{
		const RDPGFX_CAPSET* currentCaps = &capsSets[index];

		WLog_DBG(TAG, "testing  %s vs %s[0x%08" PRIx32 "]",
		         rdpgfx_caps_version_str(currentCaps->version),
		         rdpgfx_caps_version_str(capsVersion), capsVersion);
		if (currentCaps->version == capsVersion)
		{
			RDPGFX_CAPSET caps = *currentCaps;
			RDPGFX_CAPS_CONFIRM_PDU pdu = WINPR_C_ARRAY_INIT;
			pdu.capsSet = &caps;

			const UINT32 flags = pdu.capsSet->flags;

			if (!freerdp_settings_set_bool(clientSettings, FreeRDP_GfxSmallCache,
			                               (flags & RDPGFX_CAPS_FLAG_SMALL_CACHE) != 0))
				return FALSE;

			BOOL avc420 = TRUE;
			BOOL avc444 = !(flags & RDPGFX_CAPS_FLAG_AVC_DISABLED);
			BOOL avc444v2 = avc444;

			if (!freerdp_settings_get_bool(srvSettings, FreeRDP_GfxAVC444v2) || !h264)
				avc444v2 = FALSE;
			if (!freerdp_settings_set_bool(clientSettings, FreeRDP_GfxAVC444v2, avc444v2))
				return FALSE;
			if (!freerdp_settings_get_bool(srvSettings, FreeRDP_GfxAVC444) || !h264)
				avc444 = FALSE;
			if (!freerdp_settings_set_bool(clientSettings, FreeRDP_GfxAVC444, avc444))
				return FALSE;
			if (!freerdp_settings_get_bool(srvSettings, FreeRDP_GfxH264) || !h264)
				avc420 = FALSE;
			if (!freerdp_settings_set_bool(clientSettings, FreeRDP_GfxH264, avc420))
				return FALSE;
			if (!avc444v2 && !avc444 && !avc420)
				pdu.capsSet->flags |= RDPGFX_CAPS_FLAG_AVC_DISABLED;

			const BOOL progressive = freerdp_settings_get_bool(srvSettings, FreeRDP_GfxProgressive);
			if (!freerdp_settings_set_bool(clientSettings, FreeRDP_GfxProgressive, progressive))
				return FALSE;
			const BOOL progressivev2 =
			    freerdp_settings_get_bool(srvSettings, FreeRDP_GfxProgressiveV2);
			if (!freerdp_settings_set_bool(clientSettings, FreeRDP_GfxProgressiveV2, progressivev2))
				return FALSE;

			const BOOL rfx = freerdp_settings_get_bool(srvSettings, FreeRDP_RemoteFxCodec);
			if (!freerdp_settings_set_bool(clientSettings, FreeRDP_RemoteFxCodec, rfx))
				return FALSE;

			const BOOL planar = freerdp_settings_get_bool(srvSettings, FreeRDP_GfxPlanar);
			if (!freerdp_settings_set_bool(clientSettings, FreeRDP_GfxPlanar, planar))
				return FALSE;
#if defined(WITH_GFX_AV1)
			const BOOL av1 = freerdp_settings_get_bool(srvSettings, FreeRDP_GfxCodecAV1);
			if (!freerdp_settings_set_bool(clientSettings, FreeRDP_GfxCodecAV1, av1))
				return FALSE;
			const UINT32 av1Profile =
			    freerdp_settings_get_uint32(srvSettings, FreeRDP_GfxCodecAV1Profile);
			if (!freerdp_settings_set_uint32(clientSettings, FreeRDP_GfxCodecAV1Profile,
			                                 av1Profile))
				return FALSE;
#endif
#if defined(WITH_GFX_AV2)
			const BOOL av2 = freerdp_settings_get_bool(srvSettings, FreeRDP_GfxCodecAV2);
			if (!freerdp_settings_set_bool(clientSettings, FreeRDP_GfxCodecAV2, av2))
				return FALSE;
			const UINT32 av2Profile =
			    freerdp_settings_get_uint32(srvSettings, FreeRDP_GfxCodecAV2Profile);
			if (!freerdp_settings_set_uint32(clientSettings, FreeRDP_GfxCodecAV2Profile,
			                                 av2Profile))
				return FALSE;
#endif
#if defined(WITH_GFX_AZURE)
			/* the client's settings say whether this server takes HEVC: on, and an encoder
			 * (shadow_client_rdpgfx_caps_advertise); the confirm keeps only what the client
			 * offered as well */
			const BOOL hevc = freerdp_settings_get_bool(clientSettings, FreeRDP_GfxCodecHEVC);
			const BOOL hevc444 = freerdp_settings_get_bool(clientSettings, FreeRDP_GfxCodecHEVC444);
			pdu.capsSet->flags = shadow_gfx_hevc_confirm_flags(currentCaps->flags,
			                                                   pdu.capsSet->flags, hevc, hevc444);
#endif

#if defined(WITH_GFX_AV1)
			if (currentCaps->version == RDPGFX_CAPVERSION_FRDP_1)
			{
				if (!av1)
					return FALSE;

				pdu.capsSet->flags &=
				    ~(RDPGFX_CAPS_FLAG_AV1_I444_SUPPORTED | RDPGFX_CAPS_FLAG_AV1_I444_DISABLED);

				if ((currentCaps->flags & RDPGFX_CAPS_FLAG_AV1_I444_SUPPORTED) != 0)
				{
					if (av1Profile == 0)
						return FALSE;
				}

				if ((av1Profile == 0) ||
				    ((currentCaps->flags & RDPGFX_CAPS_FLAG_AV1_I444_SUPPORTED) == 0))
					pdu.capsSet->flags |= RDPGFX_CAPS_FLAG_AV1_I444_DISABLED;
				if ((currentCaps->flags & RDPGFX_CAPS_FLAG_AV1_I444_DISABLED) != 0)
					pdu.capsSet->flags |= RDPGFX_CAPS_FLAG_AV1_I444_DISABLED;

				/* the depth: CONFIRMED only from here, the client's own bits cleared */
				const BOOL i444 = (pdu.capsSet->flags & RDPGFX_CAPS_FLAG_AV1_I444_DISABLED) == 0;
				const BOOL encodes10 = freerdp_codec_supported(
				    nullptr, i444 ? FREERDP_CODEC_AV1_I444_10BIT : FREERDP_CODEC_AV1_I420_10BIT,
				    TRUE);
				const char* why = nullptr;
				pdu.capsSet->flags =
				    shadow_gfx_av1_confirm_flags(currentCaps->flags, pdu.capsSet->flags,
				                                 client->server->AV1BitDepth, encodes10, &why);
				const BOOL ten = (pdu.capsSet->flags & RDPGFX_CAPS_FLAG_AV1_10BIT_CONFIRMED) != 0;
				const BOOL named = (currentCaps->flags & RDPGFX_CAPS_FLAG_AV1_10BIT_NAMED) != 0;
				if (named && !ten)
				{
					shadow_client_refuse(client, why ? why : "the client named 10-bit AV1");
					*rc = CHANNEL_RC_OK; /* handled: no confirm, the client's thread ends it */
					return TRUE;
				}
				WLog_INFO(TAG, "AV1 to this client: %s %s (%s)", i444 ? "4:4:4" : "4:2:0",
				          ten ? "10-bit" : "8-bit", why ? why : "");
			}
#endif
#if defined(WITH_GFX_AV2)
			if (currentCaps->version == RDPGFX_CAPVERSION_FRDP_2)
			{
				if (!av2)
					return FALSE;

				pdu.capsSet->flags &=
				    ~(RDPGFX_CAPS_FLAG_AV1_I444_SUPPORTED | RDPGFX_CAPS_FLAG_AV1_I444_DISABLED);

				if ((currentCaps->flags & RDPGFX_CAPS_FLAG_AV1_I444_SUPPORTED) != 0)
				{
					if (av2Profile == 0)
						return FALSE;
				}

				if ((av2Profile == 0) ||
				    ((currentCaps->flags & RDPGFX_CAPS_FLAG_AV1_I444_SUPPORTED) == 0))
					pdu.capsSet->flags |= RDPGFX_CAPS_FLAG_AV1_I444_DISABLED;
				if ((currentCaps->flags & RDPGFX_CAPS_FLAG_AV1_I444_DISABLED) != 0)
					pdu.capsSet->flags |= RDPGFX_CAPS_FLAG_AV1_I444_DISABLED;

				/* the depth, as AV1's in its own set: CONFIRMED only from here */
				const BOOL i444 = (pdu.capsSet->flags & RDPGFX_CAPS_FLAG_AV1_I444_DISABLED) == 0;
				const BOOL encodes10 = freerdp_codec_supported(
				    nullptr, i444 ? FREERDP_CODEC_AV2_I444_10BIT : FREERDP_CODEC_AV2_I420_10BIT,
				    TRUE);
				const char* why = nullptr;
				pdu.capsSet->flags =
				    shadow_gfx_av2_confirm_flags(currentCaps->flags, pdu.capsSet->flags,
				                                 client->server->AV2BitDepth, encodes10, &why);
				const BOOL ten = (pdu.capsSet->flags & RDPGFX_CAPS_FLAG_AV1_10BIT_CONFIRMED) != 0;
				const BOOL named = (currentCaps->flags & RDPGFX_CAPS_FLAG_AV1_10BIT_NAMED) != 0;
				if (named && !ten)
				{
					shadow_client_refuse(client, why ? why : "the client named 10-bit AV2");
					*rc = CHANNEL_RC_OK; /* handled: no confirm, the client's thread ends it */
					return TRUE;
				}
				WLog_INFO(TAG, "AV2 to this client: %s %s (%s)", i444 ? "4:4:4" : "4:2:0",
				          ten ? "10-bit" : "8-bit", why ? why : "");
			}
#endif
			*rc = shadow_client_send_caps_confirm(context, client, &pdu);
			return TRUE;
		}
	}

	return FALSE;
}

/* The capability versions a client's caps are tried with, in the order of
 * rdpShadowServer::GfxCodecOrder: each codec's versions at its first place (AV2 FRDP_2, AV1
 * FRDP_1, HEVC 11x, the others 10x). The default order gives FRDP_2, FRDP_1, 11x, 10x. */
WINPR_ATTR_NODISCARD
static size_t shadow_client_caps_order(const rdpShadowServer* server, UINT32* versions, size_t size)
{
	WINPR_ASSERT(server);
	WINPR_ASSERT(versions);

#if defined(WITH_GFX_AV2)
	static const UINT32 av2[] = { RDPGFX_CAPVERSION_FRDP_2 };
#endif
#if defined(WITH_GFX_AV1)
	static const UINT32 av1[] = { RDPGFX_CAPVERSION_FRDP_1 };
#endif
#if defined(WITH_GFX_AZURE)
	static const UINT32 hevc[] = { RDPGFX_CAPVERSION_115, RDPGFX_CAPVERSION_113,
		                           RDPGFX_CAPVERSION_112, RDPGFX_CAPVERSION_111 };
#endif
	static const UINT32 v10[] = { RDPGFX_CAPVERSION_107,     RDPGFX_CAPVERSION_106,
		                          RDPGFX_CAPVERSION_106_ERR, RDPGFX_CAPVERSION_105,
		                          RDPGFX_CAPVERSION_104,     RDPGFX_CAPVERSION_103,
		                          RDPGFX_CAPVERSION_102,     RDPGFX_CAPVERSION_101,
		                          RDPGFX_CAPVERSION_10 };

	enum
	{
		GROUP_AV2,
		GROUP_AV1,
		GROUP_HEVC,
		GROUP_V10,
		GROUP_COUNT
	};
	BOOL added[GROUP_COUNT] = WINPR_C_ARRAY_INIT;
	size_t count = 0;

	for (size_t x = 0; x < ARRAYSIZE(server->GfxCodecOrder); x++)
	{
		const UINT32* group = nullptr;
		size_t groupSize = 0;
		size_t id = GROUP_COUNT;
		switch (server->GfxCodecOrder[x])
		{
#if defined(WITH_GFX_AV2)
			case SHADOW_GFX_CODEC_AV2:
				group = av2;
				groupSize = ARRAYSIZE(av2);
				id = GROUP_AV2;
				break;
#endif
#if defined(WITH_GFX_AV1)
			case SHADOW_GFX_CODEC_AV1:
				group = av1;
				groupSize = ARRAYSIZE(av1);
				id = GROUP_AV1;
				break;
#endif
#if defined(WITH_GFX_AZURE)
			case SHADOW_GFX_CODEC_HEVC:
				group = hevc;
				groupSize = ARRAYSIZE(hevc);
				id = GROUP_HEVC;
				break;
#endif
			case SHADOW_GFX_CODEC_AVC444:
			case SHADOW_GFX_CODEC_AVC420:
			case SHADOW_GFX_CODEC_RFX:
			case SHADOW_GFX_CODEC_PROGRESSIVE:
			case SHADOW_GFX_CODEC_PLANAR:
				group = v10;
				groupSize = ARRAYSIZE(v10);
				id = GROUP_V10;
				break;
			default:
				break;
		}
		if (!group || added[id])
			continue;
		added[id] = TRUE;
		for (size_t y = 0; (y < groupSize) && (count < size); y++)
			versions[count++] = group[y];
	}
	return count;
}

/**
 * Function description
 *
 * @return 0 on success, otherwise a Win32 error code
 */
WINPR_ATTR_NODISCARD
static UINT shadow_client_rdpgfx_caps_advertise(RdpgfxServerContext* context,
                                                const RDPGFX_CAPS_ADVERTISE_PDU* capsAdvertise)
{
	UINT rc = ERROR_INTERNAL_ERROR;

	UINT32 flags = 0;

	WINPR_ASSERT(context);
	WINPR_ASSERT(capsAdvertise);

	rdpShadowClient* client = (rdpShadowClient*)context->custom;
	WINPR_ASSERT(client);
	WINPR_ASSERT(context->rdpcontext);

	const rdpSettings* srvSettings = context->rdpcontext->settings;
	WINPR_ASSERT(srvSettings);

	rdpSettings* clientSettings = client->context.settings;
	WINPR_ASSERT(clientSettings);

	/* FreeRDP's HEVC information (10-bit decoding): read here, never confirmed */
	client->hevcFlags =
	    shadow_caps_hevc_flags(capsAdvertise->capsSets, capsAdvertise->capsSetCount);

	/* Request full screen update for new gfx channel */
	if (!shadow_client_refresh_rect(&client->context, 0, nullptr))
		return rc;

	UINT32 capsVersions[16] = WINPR_C_ARRAY_INIT;
	WINPR_ASSERT(client->server);
	size_t capsCount =
	    shadow_client_caps_order(client->server, capsVersions, ARRAYSIZE(capsVersions));

	const BOOL h264 = freerdp_codec_supported(&client->context, FREERDP_CODEC_AVC420, TRUE) ||
	                  freerdp_codec_supported(&client->context, FREERDP_CODEC_AVC444, TRUE);

#if defined(WITH_GFX_AV1)
	{
		BOOL av1 = freerdp_codec_supported(&client->context, FREERDP_CODEC_AV1_I420, TRUE) &&
		           freerdp_settings_get_bool(clientSettings, FreeRDP_GfxCodecAV1);
		if (av1)
		{
			const UINT32 profile =
			    freerdp_settings_get_uint32(clientSettings, FreeRDP_GfxCodecAV1Profile);
			switch (profile)
			{
				case 0:
				case 1:
					break;
				default:
					return ERROR_BAD_PROFILE;
			}
		}
		if (!freerdp_settings_set_bool(clientSettings, FreeRDP_GfxCodecAV1, av1))
			return ERROR_INTERNAL_ERROR;
	}
#endif
#if defined(WITH_GFX_AV2)
	{
		const BOOL encodesAv2 =
		    freerdp_codec_supported(&client->context, FREERDP_CODEC_AV2_I420, TRUE);
		BOOL av2 = encodesAv2 && freerdp_settings_get_bool(clientSettings, FreeRDP_GfxCodecAV2);
		if (!encodesAv2 && freerdp_settings_get_bool(clientSettings, FreeRDP_GfxCodecAV2))
			WLog_INFO(TAG, "AV2: the client offers it, this server has no AV2 encoder: the next "
			               "codec in the order");
		if (av2)
		{
			const UINT32 profile =
			    freerdp_settings_get_uint32(clientSettings, FreeRDP_GfxCodecAV2Profile);
			switch (profile)
			{
				case 0:
				case 1:
					break;
				default:
					return ERROR_BAD_PROFILE;
			}
		}
		if (!freerdp_settings_set_bool(clientSettings, FreeRDP_GfxCodecAV2, av2))
			return ERROR_INTERNAL_ERROR;
	}
#else
	/* built without AV2: the client's AV2 caps (RDPGFX_CAPVERSION_FRDP_2, 0x00020000, declared
	 * only in AV2 builds) are passed by as unknown; say so, as above */
	for (UINT32 x = 0; x < capsAdvertise->capsSetCount; x++)
	{
		if (capsAdvertise->capsSets[x].version == 0x00020000u)
		{
			WLog_INFO(TAG, "AV2: the client offers it, this server is built without AV2: the "
			               "next codec in the order");
			break;
		}
	}
#endif
#if defined(WITH_GFX_AZURE)
	{
		BOOL hevc = freerdp_codec_supported(&client->context, FREERDP_CODEC_HEVC_I420, TRUE) &&
		            freerdp_settings_get_bool(clientSettings, FreeRDP_GfxCodecHEVC);
		const BOOL wanted444 = freerdp_settings_get_bool(clientSettings, FreeRDP_GfxCodecHEVC444);
		/* the client's named form, the server's switches, the build, then hardware first for
		 * an open chroma (shadow_server_hevc_open_chroma, said at the start); a client that
		 * named 4:4:4 and gets 4:2:0 ends its session with the reason, as it must */
		SHADOW_HEVC_CHROMA_WHY why = SHADOW_HEVC_CHROMA_RUNTIME;
		BOOL fromFrdp3 = FALSE;
		const BOOL named444 = shadow_gfx_hevc_client_named_444(
		    capsAdvertise->capsSets, capsAdvertise->capsSetCount, &fromFrdp3);
		const BOOL hevc444 = shadow_gfx_hevc_chroma(
		    shadow_gfx_hevc_client_offers_444(capsAdvertise->capsSets, capsAdvertise->capsSetCount),
		    wanted444, client->server->GfxHevc444Named,
		    freerdp_codec_supported(&client->context, FREERDP_CODEC_HEVC_I444, TRUE), named444,
		    client->server->GfxHevcOpen444, &why);
		const char* refusal = shadow_gfx_hevc_named_refusal(
		    client->hevcFlags, named444, hevc444,
		    freerdp_codec_supported(&client->context, FREERDP_CODEC_HEVC_I420, TRUE),
		    client->server->HEVCBitDepth,
		    freerdp_codec_supported(
		        &client->context,
		        hevc444 ? FREERDP_CODEC_HEVC_I444_10BIT : FREERDP_CODEC_HEVC_I420_10BIT, TRUE));
		if (refusal)
		{
			shadow_client_refuse(client, refusal);
			return CHANNEL_RC_OK;
		}
		if (hevc)
		{
			const BOOL byClient =
			    (why == SHADOW_HEVC_CHROMA_CLIENT_NAMED) || (why == SHADOW_HEVC_CHROMA_RUNTIME);
			WLog_INFO(TAG, "HEVC chroma %s, %s%s", hevc444 ? "4:4:4" : "4:2:0",
			          shadow_gfx_hevc_chroma_why_str(why),
			          !byClient ? "" : (fromFrdp3 ? " (FRDP_3)" : " (inferred from its offer)"));
		}
		if (!freerdp_settings_set_bool(clientSettings, FreeRDP_GfxCodecHEVC, hevc))
			return ERROR_INTERNAL_ERROR;
		if (!freerdp_settings_set_bool(clientSettings, FreeRDP_GfxCodecHEVC444, hevc444))
			return ERROR_INTERNAL_ERROR;
	}
#endif

	/* the client's own order of the versions the server supports (shadow_caps_order.h), once
	 * the server knows which codecs it sends this client */
	if (client->server->GfxFollowClientCapsOrder)
	{
		UINT32 ordered[ARRAYSIZE(capsVersions)] = WINPR_C_ARRAY_INIT;
		capsCount = shadow_caps_client_order(
		    capsAdvertise->capsSets, capsAdvertise->capsSetCount, capsVersions, capsCount,
		    freerdp_settings_get_bool(clientSettings, FreeRDP_GfxCodecAV2),
		    freerdp_settings_get_bool(clientSettings, FreeRDP_GfxCodecAV1),
		    freerdp_settings_get_bool(clientSettings, FreeRDP_GfxCodecHEVC), ordered,
		    ARRAYSIZE(ordered));
		memcpy(capsVersions, ordered, sizeof(ordered));
	}

	/* a set with AVC off and nothing else this server sends goes after the client's 8.1 set
	 * with AVC420 (shadow_caps_81_first) */
	const BOOL avc81 = h264 && freerdp_settings_get_bool(srvSettings, FreeRDP_GfxH264) &&
	                   !shadow_are_caps_filtered(srvSettings, RDPGFX_CAPVERSION_81);
	for (size_t x = 0; x < capsCount; x++)
	{
		const UINT32 cur = capsVersions[x];
		if (avc81 &&
		    shadow_caps_81_first(capsAdvertise->capsSets, capsAdvertise->capsSetCount, cur,
		                         freerdp_settings_get_bool(clientSettings, FreeRDP_GfxCodecHEVC)))
			continue;
		if (shadow_client_caps_test_version(context, client, h264, capsAdvertise->capsSets,
		                                    capsAdvertise->capsSetCount, cur, &rc))
			return rc;
	}

	if (!shadow_are_caps_filtered(srvSettings, RDPGFX_CAPVERSION_81))
	{
		for (UINT32 index = 0; index < capsAdvertise->capsSetCount; index++)
		{
			const RDPGFX_CAPSET* currentCaps = &capsAdvertise->capsSets[index];

			if (currentCaps->version == RDPGFX_CAPVERSION_81)
			{
				RDPGFX_CAPSET caps = *currentCaps;
				RDPGFX_CAPS_CONFIRM_PDU pdu = WINPR_C_ARRAY_INIT;
				pdu.capsSet = &caps;

				flags = pdu.capsSet->flags;

				if (!freerdp_settings_set_bool(clientSettings, FreeRDP_GfxAVC444v2, FALSE))
					return rc;
				if (!freerdp_settings_set_bool(clientSettings, FreeRDP_GfxAVC444, FALSE))
					return rc;

				if (!freerdp_settings_set_bool(clientSettings, FreeRDP_GfxThinClient,
				                               (flags & RDPGFX_CAPS_FLAG_THINCLIENT) != 0))
					return rc;
				if (!freerdp_settings_set_bool(clientSettings, FreeRDP_GfxSmallCache,
				                               (flags & RDPGFX_CAPS_FLAG_SMALL_CACHE) != 0))
					return rc;

				if (!freerdp_codec_supported(&client->context, FREERDP_CODEC_AVC420, TRUE))
					pdu.capsSet->flags &= ~RDPGFX_CAPS_FLAG_AVC420_ENABLED;

				return shadow_client_send_caps_confirm(context, client, &pdu);
			}
		}
	}

	if (!shadow_are_caps_filtered(srvSettings, RDPGFX_CAPVERSION_8))
	{
		for (UINT32 index = 0; index < capsAdvertise->capsSetCount; index++)
		{
			const RDPGFX_CAPSET* currentCaps = &capsAdvertise->capsSets[index];

			if (currentCaps->version == RDPGFX_CAPVERSION_8)
			{
				RDPGFX_CAPSET caps = *currentCaps;
				RDPGFX_CAPS_CONFIRM_PDU pdu;
				pdu.capsSet = &caps;
				flags = pdu.capsSet->flags;

				if (!freerdp_settings_set_bool(clientSettings, FreeRDP_GfxAVC444v2, FALSE))
					return rc;
				if (!freerdp_settings_set_bool(clientSettings, FreeRDP_GfxAVC444, FALSE))
					return rc;
				if (!freerdp_settings_set_bool(clientSettings, FreeRDP_GfxH264, FALSE))
					return rc;

				if (!freerdp_settings_set_bool(clientSettings, FreeRDP_GfxThinClient,
				                               (flags & RDPGFX_CAPS_FLAG_THINCLIENT) != 0))
					return rc;
				if (!freerdp_settings_set_bool(clientSettings, FreeRDP_GfxSmallCache,
				                               (flags & RDPGFX_CAPS_FLAG_SMALL_CACHE) != 0))
					return rc;

				return shadow_client_send_caps_confirm(context, client, &pdu);
			}
		}
	}

	return CHANNEL_RC_UNSUPPORTED_VERSION;
}

WINPR_ATTR_NODISCARD
static UINT wrapRdpgfxSurfaceFrameCommand(rdpShadowEncoder* encoder, RdpgfxServerContext* context,
                                          const RDPGFX_SURFACE_COMMAND* cmd,
                                          const RDPGFX_START_FRAME_PDU* startFrame,
                                          const RDPGFX_END_FRAME_PDU* endFrame);

/* The encoder whose codecs encode the GFX surface being sent: an output's own while a frame over
 * the outputs (one surface per monitor) is sent, else the client's */
WINPR_ATTR_NODISCARD
static rdpShadowEncoder* shadow_client_codec(rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	rdpShadowEncoder* encoder = client->encoder;
	if (encoder && encoder->roundOpen && encoder->roundCodec)
		return encoder->roundCodec;
	return encoder;
}

/* shadow_client_gfx_frame_command, untimed */
WINPR_ATTR_NODISCARD
static UINT shadow_client_gfx_frame_command_send(rdpShadowClient* client,
                                                 const RDPGFX_SURFACE_COMMAND* cmd,
                                                 const RDPGFX_START_FRAME_PDU* cmdstart,
                                                 const RDPGFX_END_FRAME_PDU* cmdend)
{
	UINT error = CHANNEL_RC_OK;
	rdpShadowEncoder* encoder = client->encoder;
	/* the frame's size for the GFX flow control in bytes: the codec data is nearly all of it */
	encoder->frameBytes += shadow_gfx_command_bytes(cmd);
	if (encoder->roundOpen)
	{
		/* a frame over the outputs: one id for all its surface commands, taken with its
		 * StartFrame before the first of them; its EndFrame after the last
		 * (shadow_client_send_outputs_gfx) */
		if (!encoder->roundStarted)
		{
			RDPGFX_START_FRAME_PDU start = *cmdstart;
			encoder->roundFrameId = shadow_encoder_create_frame_id(encoder);
			start.frameId = encoder->roundFrameId;
			IFCALLRET(client->rdpgfx->StartFrame, error, client->rdpgfx, &start);
			if (error != CHANNEL_RC_OK)
				return error;
			encoder->roundStarted = TRUE;
		}
		IFCALLRET(client->rdpgfx->SurfaceCommand, error, client->rdpgfx, cmd);
		return error;
	}

	error = wrapRdpgfxSurfaceFrameCommand(encoder, client->rdpgfx, cmd, cmdstart, cmdend);
	if ((error == CHANNEL_RC_OK) && client->rdpgfx->SurfaceFrameCommand)
		encoder->gfxFrameOut = TRUE;
	return error;
}

/* every GFX frame goes out here, so the 5 s line knows which encodes sent one; the frame id is
 * taken when the frame is sent (wrapRdpgfxSurfaceFrameCommand, or a round's StartFrame); the time
 * the sends take is the encode timing line's "send" */
WINPR_ATTR_NODISCARD
static UINT shadow_client_gfx_frame_command(rdpShadowClient* client,
                                            const RDPGFX_SURFACE_COMMAND* cmd,
                                            const RDPGFX_START_FRAME_PDU* cmdstart,
                                            const RDPGFX_END_FRAME_PDU* cmdend)
{
	WINPR_ASSERT(client);
	WINPR_ASSERT(client->rdpgfx);
	WINPR_ASSERT(client->encoder);

	rdpShadowEncoder* encoder = client->encoder;
	const UINT64 start = winpr_GetTickCount64NS();
	const UINT error = shadow_client_gfx_frame_command_send(client, cmd, cmdstart, cmdend);
	encoder->gfxSendNs += winpr_GetTickCount64NS() - start;
	return error;
}

WINPR_ATTR_NODISCARD
static inline UINT32 rdpgfx_estimate_h264_avc420(RDPGFX_AVC420_BITMAP_STREAM* havc420)
{
	/* H264 metadata + H264 stream. See rdpgfx_write_h264_avc420 */
	WINPR_ASSERT(havc420);
	return sizeof(UINT32) /* numRegionRects */
	       + 10ULL        /* regionRects + quantQualityVals */
	             * havc420->meta.numRegionRects +
	       havc420->length;
}

/* A frame's damage as a region, for the codecs that encode the whole picture but tell the
 * client which part changed (AV1, AV2): region in the copy's coordinates, (dx, dy) the
 * surface's origin in them */
typedef struct
{
	const REGION16* region;
	INT32 dx;
	INT32 dy;
} SHADOW_AV_DAMAGE;

#if defined(WITH_GFX_AV1) || defined(WITH_GFX_AV2)
/* AV1 and AV2 encode the whole picture, and their encoders name all of it in the metablock: the
 * client then redraws the whole screen on every frame, which keeps a software client's drawing
 * busy (keys wait behind it) for a change of one letter. Name what changed instead: this frame's
 * damage with that of the frames before it (SHADOW_AV_DAMAGE_FRAMES), as the encoder goes on
 * sharpening a changed part over the next frames and the client must show that too. The whole
 * picture still goes out for a new client surface, the first frame of a stream, and every
 * SHADOW_AV_FULL_EVERY frames. */
WINPR_ATTR_NODISCARD
static BOOL shadow_client_av_region(rdpShadowEncoder* encoder, const SHADOW_AV_DAMAGE* damage,
                                    UINT16 width, UINT16 height, RDPGFX_H264_METABLOCK* meta)
{
	WINPR_ASSERT(encoder);
	WINPR_ASSERT(meta);

	const RECTANGLE_16 all = { .left = 0, .top = 0, .right = width, .bottom = height };
	REGION16* slot = &encoder->avDamage[encoder->avDamageNext];
	encoder->avDamageNext = (encoder->avDamageNext + 1) % ARRAYSIZE(encoder->avDamage);
	region16_clear(slot);

	/* a new picture (a new client surface, a stream's first frame) sharpens all over: the whole
	 * of it stays in the ring. The periodic whole picture only shows again what the client has:
	 * that frame alone names all of it, and the ring keeps its damage */
	const BOOL newPicture = !damage || !damage->region || encoder->avFullNext;
	const BOOL wholeOnce = !newPicture && (encoder->avFramesToFull == 0);
	if (newPicture)
	{
		encoder->avFullNext = FALSE;
		encoder->avFramesToFull = SHADOW_AV_FULL_EVERY;
		if (!region16_union_rect(slot, slot, &all))
			return FALSE;
	}
	else
	{
		if (wholeOnce)
			encoder->avFramesToFull = SHADOW_AV_FULL_EVERY;
		else
			encoder->avFramesToFull--;
		UINT32 count = 0;
		const RECTANGLE_16* rects = region16_rects(damage->region, &count);
		for (UINT32 x = 0; x < count; x++)
		{
			const INT32 left = MAX(0, rects[x].left - damage->dx);
			const INT32 top = MAX(0, rects[x].top - damage->dy);
			const INT32 right = MIN(width, rects[x].right - damage->dx);
			const INT32 bottom = MIN(height, rects[x].bottom - damage->dy);
			if ((left >= right) || (top >= bottom))
				continue;
			const RECTANGLE_16 rect = { .left = (UINT16)left,
				                        .top = (UINT16)top,
				                        .right = (UINT16)right,
				                        .bottom = (UINT16)bottom };
			if (!region16_union_rect(slot, slot, &rect))
				return FALSE;
		}
	}

	BOOL rc = FALSE;
	REGION16 named;
	region16_init(&named);
	if (wholeOnce && !region16_union_rect(&named, &named, &all))
		goto out;
	for (size_t index = 0; index < ARRAYSIZE(encoder->avDamage); index++)
	{
		UINT32 count = 0;
		const RECTANGLE_16* rects = region16_rects(&encoder->avDamage[index], &count);
		for (UINT32 x = 0; x < count; x++)
		{
			if (!region16_union_rect(&named, &named, &rects[x]))
				goto out;
		}
	}

	{
		UINT32 count = 0;
		const RECTANGLE_16* rects = region16_rects(&named, &count);
		if (count == 0)
		{
			rc = TRUE; /* nothing to name: the encoder's whole picture stays */
			goto out;
		}

		RECTANGLE_16* regionRects = calloc(count, sizeof(RECTANGLE_16));
		RDPGFX_H264_QUANT_QUALITY* quality = calloc(count, sizeof(RDPGFX_H264_QUANT_QUALITY));
		if (!regionRects || !quality)
		{
			free(regionRects);
			free(quality);
			goto out;
		}
		for (UINT32 x = 0; x < count; x++)
		{
			regionRects[x] = rects[x];
			if (meta->quantQualityVals && (meta->numRegionRects > 0))
				quality[x] = meta->quantQualityVals[0];
		}
		free(meta->regionRects);
		free(meta->quantQualityVals);
		meta->regionRects = regionRects;
		meta->quantQualityVals = quality;
		meta->numRegionRects = count;
		rc = TRUE;
	}

out:
	region16_uninit(&named);
	return rc;
}
#endif

#if defined(WITH_GFX_AV1)
WINPR_ATTR_NODISCARD
static BOOL shadow_client_av1_enabled(const rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	return freerdp_settings_get_bool(client->context.settings, FreeRDP_GfxCodecAV1) &&
	       (client->confirmedCaps.version == RDPGFX_CAPVERSION_FRDP_1);
}

WINPR_ATTR_NODISCARD
static BOOL shadow_client_send_av1(rdpShadowClient* client, const BYTE* pSrcData, UINT32 nSrcStep,
                                   UINT32 SrcFormat, UINT16 nWidth, UINT16 nHeight,
                                   const RECTANGLE_16* damage, const SHADOW_AV_DAMAGE* avDamage,
                                   RDPGFX_SURFACE_COMMAND* cmd,
                                   const RDPGFX_START_FRAME_PDU* cmdstart,
                                   const RDPGFX_END_FRAME_PDU* cmdend)
{
	WINPR_ASSERT(client);

	rdpShadowEncoder* encoder = shadow_client_codec(client);
	WINPR_ASSERT(encoder);

	UINT error = CHANNEL_RC_OK;
	INT32 rc = 0;
	RDPGFX_AVC420_BITMAP_STREAM avc420 = WINPR_C_ARRAY_INIT;

	/* the chroma and the depth this client's confirm said */
	const BOOL i444 = (client->confirmedCaps.flags & RDPGFX_CAPS_FLAG_AV1_I444_DISABLED) == 0;
	const BOOL ten = (client->confirmedCaps.flags & RDPGFX_CAPS_FLAG_AV1_10BIT_CONFIRMED) != 0;
	UINT32 flags = i444 ? FREERDP_CODEC_AV1_I444 : FREERDP_CODEC_AV1_I420;
	if (ten)
		flags = i444 ? FREERDP_CODEC_AV1_I444_10BIT : FREERDP_CODEC_AV1_I420_10BIT;

	if (shadow_encoder_prepare(encoder, flags) < 0)
	{
		WLog_ERR(TAG, "Failed to prepare encoder FREERDP_CODEC_AV1");
		return FALSE;
	}

	/* The whole surface is encoded, but only the damaged part needs converting to YUV. */
	WINPR_ASSERT(damage);
	rc = freerdp_av1_compress(encoder->av1, pSrcData, SrcFormat, nSrcStep, nWidth, nHeight, damage,
	                          &avc420.data, &avc420.length, &avc420.meta);
	if (rc < 0)
	{
		WLog_ERR(TAG, "freerdp_av1_compress failed");
		return FALSE;
	}

	/* rc > 0 means new data */
	if ((rc > 0) && !shadow_client_av_region(encoder, avDamage, nWidth, nHeight, &avc420.meta))
	{
		free_h264_metablock(&avc420.meta);
		return FALSE;
	}
	if (rc > 0)
	{
		cmd->codecId = RDPGFX_CODECID_AV1;
		cmd->extra = (void*)&avc420;

		error = shadow_client_gfx_frame_command(client, cmd, cmdstart, cmdend);
		cmd->extra = nullptr;
	}
	free_h264_metablock(&avc420.meta);

	if (error)
	{
		WLog_ERR(TAG, "SurfaceFrameCommand failed with error %" PRIu32 "", error);
		return FALSE;
	}
	return TRUE;
}
#endif

#if defined(WITH_GFX_AV2)
WINPR_ATTR_NODISCARD
static BOOL shadow_client_send_av2(rdpShadowClient* client, const BYTE* pSrcData, UINT32 nSrcStep,
                                   UINT32 SrcFormat, UINT16 nWidth, UINT16 nHeight,
                                   const SHADOW_AV_DAMAGE* avDamage, RDPGFX_SURFACE_COMMAND* cmd,
                                   const RDPGFX_START_FRAME_PDU* cmdstart,
                                   const RDPGFX_END_FRAME_PDU* cmdend)
{
	WINPR_ASSERT(client);

	rdpShadowEncoder* encoder = shadow_client_codec(client);
	WINPR_ASSERT(encoder);

	UINT error = CHANNEL_RC_OK;
	INT32 rc = 0;
	RDPGFX_AVC420_BITMAP_STREAM avc420 = WINPR_C_ARRAY_INIT;
	RECTANGLE_16 regionRect = WINPR_C_ARRAY_INIT;

	/* the chroma and the depth this client's confirm said */
	const BOOL i444 = (client->confirmedCaps.flags & RDPGFX_CAPS_FLAG_AV1_I444_DISABLED) == 0;
	const BOOL ten = (client->confirmedCaps.flags & RDPGFX_CAPS_FLAG_AV1_10BIT_CONFIRMED) != 0;
	UINT32 flags = i444 ? FREERDP_CODEC_AV2_I444 : FREERDP_CODEC_AV2_I420;
	if (ten)
		flags = i444 ? FREERDP_CODEC_AV2_I444_10BIT : FREERDP_CODEC_AV2_I420_10BIT;

	if (shadow_encoder_prepare(encoder, flags) < 0)
	{
		WLog_ERR(TAG, "Failed to prepare encoder FREERDP_CODEC_AV2");
		return FALSE;
	}

	WINPR_ASSERT(cmd->left <= UINT16_MAX);
	WINPR_ASSERT(cmd->top <= UINT16_MAX);
	WINPR_ASSERT(cmd->right <= UINT16_MAX);
	WINPR_ASSERT(cmd->bottom <= UINT16_MAX);
	regionRect.left = (UINT16)cmd->left;
	regionRect.top = (UINT16)cmd->top;
	regionRect.right = (UINT16)cmd->right;
	regionRect.bottom = (UINT16)cmd->bottom;
	rc = freerdp_av2_compress(encoder->av2, pSrcData, SrcFormat, nSrcStep, nWidth, nHeight,
	                          &regionRect, &avc420.data, &avc420.length, &avc420.meta);
	if (rc < 0)
	{
		WLog_ERR(TAG, "freerdp_av2_compress failed");
		return FALSE;
	}

	/* rc > 0 means new data */
	if ((rc > 0) && !shadow_client_av_region(encoder, avDamage, nWidth, nHeight, &avc420.meta))
	{
		free_h264_metablock(&avc420.meta);
		return FALSE;
	}
	if (rc > 0)
	{
		/* AV2 uses the AV1 codec ID, the RDPGFX_CAPVERSION_FRDP_2 caps tell them apart */
		cmd->codecId = RDPGFX_CODECID_AV1;
		cmd->extra = (void*)&avc420;

		error = shadow_client_gfx_frame_command(client, cmd, cmdstart, cmdend);
		cmd->extra = nullptr;
	}
	free_h264_metablock(&avc420.meta);

	if (error)
	{
		WLog_ERR(TAG, "SurfaceFrameCommand failed with error %" PRIu32 "", error);
		return FALSE;
	}
	return TRUE;
}
#endif

WINPR_ATTR_NODISCARD
static UINT wrapRdpgfxSurfaceFrameCommand(rdpShadowEncoder* encoder, RdpgfxServerContext* context,
                                          const RDPGFX_SURFACE_COMMAND* cmd,
                                          const RDPGFX_START_FRAME_PDU* startFrame,
                                          const RDPGFX_END_FRAME_PDU* endFrame)
{
	WINPR_ASSERT(encoder);
	WINPR_ASSERT(context);
	WINPR_ASSERT(cmd);
	WINPR_ASSERT(startFrame);
	WINPR_ASSERT(endFrame);

	/* the StartFrame and the EndFrame of one frame carry the same id: the client acknowledges
	 * the EndFrame's */
	RDPGFX_START_FRAME_PDU start = *startFrame;
	RDPGFX_END_FRAME_PDU end = *endFrame;
	start.frameId = shadow_encoder_create_frame_id(encoder);
	end.frameId = start.frameId;
	return IFCALLRESULT(CHANNEL_RC_OK, context->SurfaceFrameCommand, context, cmd, &start, &end);
}

#if defined(WITH_GFX_AZURE)
WINPR_ATTR_NODISCARD
static BOOL shadow_client_hevc_enabled(const rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	const BOOL hevc = freerdp_settings_get_bool(client->context.settings, FreeRDP_GfxCodecHEVC);
	const BOOL hevc444 =
	    freerdp_settings_get_bool(client->context.settings, FreeRDP_GfxCodecHEVC444);
	return shadow_gfx_hevc_used(client->confirmedCaps.version, client->confirmedCaps.flags, hevc,
	                            hevc444);
}
#endif

/* Quality within the form (shadow_quality.h). The client's encoder keeps the controller, each
 * encoder whose codecs make the pictures its blocks: the client's own with one surface, each
 * output's with a surface per monitor. area: the surface's part those pictures show, in the
 * shared surface's coordinates. */
#define SHADOW_QUALITY_LOG_MS 5000u

static UINT32 shadow_client_quality_grids(rdpShadowClient* client,
                                          SHADOW_QUALITY_GRID* grids[SHADOW_GFX_OUTPUTS_MAX],
                                          RECTANGLE_16 areas[SHADOW_GFX_OUTPUTS_MAX], BOOL resize)
{
	WINPR_ASSERT(client);
	rdpShadowEncoder* main = client->encoder;
	WINPR_ASSERT(main);
	UINT32 count = 0;
	if (main->outputCount > 1)
	{
		for (UINT32 i = 0; (i < main->outputCount) && (i < SHADOW_GFX_OUTPUTS_MAX); i++)
		{
			rdpShadowEncoder* codec = main->outputs[i].encoder;
			if (!codec)
				continue;
			grids[count] = &codec->qgrid;
			areas[count] = main->outputs[i].rect;
			count++;
		}
	}
	else
	{
		const rdpShadowServer* server = client->server;
		const UINT16 dx = (server && server->shareSubRect) ? server->subRect.left : 0;
		const UINT16 dy = (server && server->shareSubRect) ? server->subRect.top : 0;
		grids[0] = &main->qgrid;
		areas[0].left = dx;
		areas[0].top = dy;
		areas[0].right = (UINT16)MIN(dx + main->width, UINT16_MAX);
		areas[0].bottom = (UINT16)MIN(dy + main->height, UINT16_MAX);
		count = 1;
	}
	for (UINT32 i = 0; resize && (i < count); i++)
	{
		const UINT32 w = (UINT32)(areas[i].right - areas[i].left);
		const UINT32 h = (UINT32)(areas[i].bottom - areas[i].top);
		const UINT32 cols = (w + SHADOW_QUALITY_BLOCK - 1) / SHADOW_QUALITY_BLOCK;
		const UINT32 rows = (h + SHADOW_QUALITY_BLOCK - 1) / SHADOW_QUALITY_BLOCK;
		/* a new size is a new picture (a key frame): every block at the configured quality */
		if (((grids[i]->cols != cols) || (grids[i]->rows != rows)) &&
		    !shadow_quality_grid_resize(grids[i], w, h))
			WLog_WARN(TAG, "quality within the form: no memory for %" PRIu32 "x%" PRIu32, w, h);
	}
	return count;
}

/* whether some block went out coarser and waits to be sharpened */
static BOOL shadow_client_quality_coarse(rdpShadowClient* client)
{
	SHADOW_QUALITY_GRID* grids[SHADOW_GFX_OUTPUTS_MAX] = WINPR_C_ARRAY_INIT;
	RECTANGLE_16 areas[SHADOW_GFX_OUTPUTS_MAX] = WINPR_C_ARRAY_INIT;
	const UINT32 n = shadow_client_quality_grids(client, grids, areas, FALSE);
	for (UINT32 i = 0; i < n; i++)
	{
		if (grids[i]->coarse > 0)
			return TRUE;
	}
	return FALSE;
}

#if defined(WITH_GFX_AZURE)
/* the damage's rectangles on one area, in the area's coordinates; the caller frees them */
static RECTANGLE_16* shadow_client_quality_rects(const REGION16* region, const RECTANGLE_16* area,
                                                 UINT32* count)
{
	*count = 0;
	if (!region)
		return nullptr;
	REGION16 part;
	region16_init(&part);
	RECTANGLE_16* out = nullptr;
	if (region16_intersect_rect(&part, region, area))
	{
		UINT32 n = 0;
		const RECTANGLE_16* rects = region16_rects(&part, &n);
		if (n > 0)
			out = calloc(n, sizeof(RECTANGLE_16));
		for (UINT32 i = 0; out && (i < n); i++)
		{
			out[i].left = rects[i].left - area->left;
			out[i].top = rects[i].top - area->top;
			out[i].right = rects[i].right - area->left;
			out[i].bottom = rects[i].bottom - area->top;
		}
		if (out)
			*count = n;
	}
	region16_uninit(&part);
	return out;
}

/* the offsets of this frame, at its first HEVC picture: one offset for the change over every
 * surface, sized to the link (a refine frame's maps are picked already) */
static void shadow_client_quality_plan(rdpShadowClient* client)
{
	rdpShadowEncoder* main = client->encoder;
	main->roundPlanned = TRUE;
	SHADOW_QUALITY_GRID* grids[SHADOW_GFX_OUTPUTS_MAX] = WINPR_C_ARRAY_INIT;
	RECTANGLE_16 areas[SHADOW_GFX_OUTPUTS_MAX] = WINPR_C_ARRAY_INIT;
	const UINT32 n = shadow_client_quality_grids(client, grids, areas, TRUE);
	if (main->refineRound)
		return;

	RECTANGLE_16* rects[SHADOW_GFX_OUTPUTS_MAX] = WINPR_C_ARRAY_INIT;
	UINT32 counts[SHADOW_GFX_OUTPUTS_MAX] = WINPR_C_ARRAY_INIT;
	UINT32 blocks = 0;
	UINT32 total = 0;
	for (UINT32 i = 0; i < n; i++)
	{
		rects[i] = shadow_client_quality_rects(main->qRegion, &areas[i], &counts[i]);
		blocks += shadow_quality_grid_count(grids[i], rects[i], counts[i]);
		total += grids[i]->cols * grids[i]->rows;
	}
	const INT8 offset = shadow_quality_offset(&main->quality, winpr_GetTickCount64NS(),
	                                          main->bytes.unacked, blocks, total);
	for (UINT32 i = 0; i < n; i++)
	{
		(void)shadow_quality_grid_mark(grids[i], rects[i], counts[i], offset);
		free(rects[i]);
	}
	main->roundOffset = offset;
	main->roundBlocks = blocks;
	main->roundTotal = total;
}

/* this picture's offsets to its encoder, when it takes them */
WINPR_ATTR_NODISCARD
static BOOL shadow_client_quality_apply(rdpShadowClient* client, rdpShadowEncoder* codec)
{
	rdpShadowEncoder* main = client->encoder;
	if ((main->quality.frameMs == 0) || !codec->hevc ||
	    !freerdp_hevc_context_get_option(codec->hevc, FREERDP_HEVC_CONTEXT_OPTION_QP_OFFSETS))
		return TRUE;
	if (!main->roundPlanned)
		shadow_client_quality_plan(client);
	const SHADOW_QUALITY_GRID* g = &codec->qgrid;
	if (!g->next)
		return TRUE;
	if (!freerdp_hevc_context_set_qp_offsets(codec->hevc, g->next, g->cols, g->rows))
		return FALSE;
	main->roundMapped = TRUE;
	return TRUE;
}

#endif

/* a frame is done: the blocks' levels are its maps, the controller learns what the change took.
 * Every frame path calls it (the refine and the controller's clock run without HEVC too: then no
 * block is ever coarse) */
static void shadow_client_quality_done(rdpShadowClient* client, BOOL frameOut)
{
	rdpShadowEncoder* main = client->encoder;
	WINPR_ASSERT(main);
	const UINT64 now = winpr_GetTickCount64NS();
	if (frameOut && main->refineRound)
		shadow_quality_refine_out(&main->quality, now);
	else if (frameOut)
		shadow_quality_frame_out(&main->quality, now);
	if (main->roundMapped && frameOut)
	{
		SHADOW_QUALITY_GRID* grids[SHADOW_GFX_OUTPUTS_MAX] = WINPR_C_ARRAY_INIT;
		RECTANGLE_16 areas[SHADOW_GFX_OUTPUTS_MAX] = WINPR_C_ARRAY_INIT;
		const UINT32 n = shadow_client_quality_grids(client, grids, areas, FALSE);
		for (UINT32 i = 0; i < n; i++)
			shadow_quality_grid_commit(grids[i]);
		if (main->refineRound)
			main->qRefines++;
		else
		{
			shadow_quality_learn(&main->quality, (UINT32)MIN(main->frameBytes, UINT32_MAX),
			                     main->roundBlocks, main->roundTotal, main->roundOffset);
			if (main->roundOffset > 0)
				main->qCoarseFrames++;
		}
		UINT32 coarse = 0;
		for (UINT32 i = 0; i < n; i++)
			coarse += grids[i]->coarse;
		/* while the quality gives: a line every 5 s, what the frames did and why */
		const UINT64 nowMs = now / 1000000ull;
		if (((main->qCoarseFrames > 0) || (coarse > 0)) &&
		    (nowMs - main->qLogTick >= SHADOW_QUALITY_LOG_MS))
		{
			main->qLogTick = nowMs;
			WLog_INFO(TAG,
			          "gfx: quality within the form: %s offset +%d for %" PRIu32 " of %" PRIu32
			          " blocks (%" PRIu64 " KB), %" PRIu32 " blocks coarse, link %" PRIu64
			          " kbit/s, %" PRIu64 " frames coarser, %" PRIu64 " refines",
			          main->refineRound ? "refine," : "change,", main->roundOffset,
			          main->roundBlocks, main->roundTotal, main->frameBytes / 1000u, coarse,
			          shadow_quality_capacity(&main->quality, now) * 8u / 1000u,
			          main->qCoarseFrames, main->qRefines);
		}
	}
	main->roundPlanned = FALSE;
	main->roundMapped = FALSE;
	main->qRegion = nullptr;
}

#if defined(WITH_GFX_AZURE)
WINPR_ATTR_NODISCARD
static BOOL shadow_client_send_hevc(rdpShadowClient* client, const BYTE* pSrcData, UINT32 nSrcStep,
                                    UINT32 SrcFormat, UINT16 nWidth, UINT16 nHeight,
                                    const RECTANGLE_16* damage, RDPGFX_SURFACE_COMMAND* cmd,
                                    const RDPGFX_START_FRAME_PDU* cmdstart,
                                    const RDPGFX_END_FRAME_PDU* cmdend)
{
	WINPR_ASSERT(client);

	rdpShadowEncoder* encoder = shadow_client_codec(client);
	WINPR_ASSERT(encoder);

	UINT error = CHANNEL_RC_OK;
	INT32 rc = 0;
	RDPGFX_HEVC_BITMAP_STREAM hevc = WINPR_C_ARRAY_INIT;

	UINT32 flags = FREERDP_CODEC_HEVC_I420;
	if ((client->confirmedCaps.flags & RDPGFX_CAPS_FLAG_HEVC_I444) != 0)
		flags = FREERDP_CODEC_HEVC_I444;

	if (shadow_encoder_prepare(encoder, flags) < 0)
	{
		WLog_ERR(TAG, "Failed to prepare encoder FREERDP_CODEC_HEVC");
		return FALSE;
	}
	if (!shadow_client_quality_apply(client, encoder))
	{
		WLog_ERR(TAG, "HEVC: the picture's QP offsets were refused");
		return FALSE;
	}

	/* The whole surface is encoded, but only the damaged part needs converting to YUV. */
	WINPR_ASSERT(damage);
	rc = freerdp_hevc_compress(encoder->hevc, pSrcData, SrcFormat, nSrcStep, nWidth, nHeight,
	                           damage, &hevc.data, &hevc.length, &hevc.meta);
	if (rc < 0)
	{
		WLog_ERR(TAG, "freerdp_hevc_compress failed");
		return FALSE;
	}

	/* rc > 0 means new data */
	if (rc > 0)
	{
		cmd->codecId = RDPGFX_CODECID_HEVC420;
		if ((flags & FREERDP_CODEC_HEVC_I444) != 0)
			cmd->codecId = RDPGFX_CODECID_HEVC444;

		// TODO: Extract NAL
		const UINT32 nalArray[1] = { hevc.length };
		hevc.cbNalSizes = sizeof(nalArray);
		hevc.nalSize = nalArray;
		cmd->extra = (void*)&hevc;

		error = shadow_client_gfx_frame_command(client, cmd, cmdstart, cmdend);
		cmd->extra = nullptr;
	}
	free_h264_metablock(&hevc.meta);

	if (error)
	{
		WLog_ERR(TAG, "SurfaceFrameCommand failed with error %" PRIu32 "", error);
		return FALSE;
	}
	return TRUE;
}
#endif

WINPR_ATTR_NODISCARD
static BOOL shadow_client_send_avc444(rdpShadowClient* client, const BYTE* pSrcData,
                                      UINT32 nSrcStep, UINT32 SrcFormat, UINT16 nWidth,
                                      UINT16 nHeight, RDPGFX_SURFACE_COMMAND* cmd,
                                      const RDPGFX_START_FRAME_PDU* cmdstart,
                                      const RDPGFX_END_FRAME_PDU* cmdend)
{
	WINPR_ASSERT(client);

	rdpShadowEncoder* encoder = shadow_client_codec(client);
	WINPR_ASSERT(encoder);

	UINT error = CHANNEL_RC_OK;
	INT32 rc = 0;
	RDPGFX_AVC444_BITMAP_STREAM avc444 = WINPR_C_ARRAY_INIT;
	RECTANGLE_16 regionRect = WINPR_C_ARRAY_INIT;
	const BOOL GfxAVC444v2 = (cmd->codecId == RDPGFX_CODECID_AVC444v2);
	BYTE version = GfxAVC444v2 ? 2 : 1;

	if (shadow_encoder_prepare(encoder, FREERDP_CODEC_AVC444) < 0)
	{
		WLog_ERR(TAG, "Failed to prepare encoder FREERDP_CODEC_AVC444");
		return FALSE;
	}

	WINPR_ASSERT(cmd->left <= UINT16_MAX);
	WINPR_ASSERT(cmd->top <= UINT16_MAX);
	WINPR_ASSERT(cmd->right <= UINT16_MAX);
	WINPR_ASSERT(cmd->bottom <= UINT16_MAX);
	regionRect.left = (UINT16)cmd->left;
	regionRect.top = (UINT16)cmd->top;
	regionRect.right = (UINT16)cmd->right;
	regionRect.bottom = (UINT16)cmd->bottom;
	rc = avc444_compress(encoder->h264, pSrcData, SrcFormat, nSrcStep, nWidth, nHeight, version,
	                     &regionRect, &avc444.LC, &avc444.bitstream[0].data,
	                     &avc444.bitstream[0].length, &avc444.bitstream[1].data,
	                     &avc444.bitstream[1].length, &avc444.bitstream[0].meta,
	                     &avc444.bitstream[1].meta);
	if (rc < 0)
	{
		WLog_ERR(TAG, "avc420_compress failed for avc444");
		return FALSE;
	}

	/* rc > 0 means new data */
	if (rc > 0)
	{
		avc444.cbAvc420EncodedBitstream1 = rdpgfx_estimate_h264_avc420(&avc444.bitstream[0]);
		cmd->extra = (void*)&avc444;
		error = shadow_client_gfx_frame_command(client, cmd, cmdstart, cmdend);
		cmd->extra = nullptr;
	}

	free_h264_metablock(&avc444.bitstream[0].meta);
	free_h264_metablock(&avc444.bitstream[1].meta);
	if (error)
	{
		WLog_ERR(TAG, "SurfaceFrameCommand failed with error %" PRIu32 "", error);
		return FALSE;
	}
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL shadow_client_send_avc420(rdpShadowClient* client, const BYTE* pSrcData,
                                      UINT32 nSrcStep, UINT32 SrcFormat, UINT16 nWidth,
                                      UINT16 nHeight, RDPGFX_SURFACE_COMMAND* cmd,
                                      const RDPGFX_START_FRAME_PDU* cmdstart,
                                      const RDPGFX_END_FRAME_PDU* cmdend)
{
	WINPR_ASSERT(client);

	rdpShadowEncoder* encoder = shadow_client_codec(client);
	WINPR_ASSERT(encoder);

	UINT error = CHANNEL_RC_OK;
	INT32 rc = 0;
	RDPGFX_AVC420_BITMAP_STREAM avc420 = WINPR_C_ARRAY_INIT;
	RECTANGLE_16 regionRect;

	if (shadow_encoder_prepare(encoder, FREERDP_CODEC_AVC420) < 0)
	{
		WLog_ERR(TAG, "Failed to prepare encoder FREERDP_CODEC_AVC420");
		return FALSE;
	}

	WINPR_ASSERT(cmd->left <= UINT16_MAX);
	WINPR_ASSERT(cmd->top <= UINT16_MAX);
	WINPR_ASSERT(cmd->right <= UINT16_MAX);
	WINPR_ASSERT(cmd->bottom <= UINT16_MAX);
	regionRect.left = (UINT16)cmd->left;
	regionRect.top = (UINT16)cmd->top;
	regionRect.right = (UINT16)cmd->right;
	regionRect.bottom = (UINT16)cmd->bottom;
	rc = avc420_compress(encoder->h264, pSrcData, SrcFormat, nSrcStep, nWidth, nHeight, &regionRect,
	                     &avc420.data, &avc420.length, &avc420.meta);
	if (rc < 0)
	{
		WLog_ERR(TAG, "avc420_compress failed");
		return FALSE;
	}

	/* rc > 0 means new data */
	if (rc > 0)
	{
		cmd->codecId = RDPGFX_CODECID_AVC420;
		cmd->extra = (void*)&avc420;
		error = shadow_client_gfx_frame_command(client, cmd, cmdstart, cmdend);
		cmd->extra = nullptr;
	}
	free_h264_metablock(&avc420.meta);

	if (error)
	{
		WLog_ERR(TAG, "SurfaceFrameCommand failed with error %" PRIu32 "", error);
		return FALSE;
	}
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL shadow_client_send_rfx(rdpShadowClient* client, const BYTE* pSrcData, UINT32 nSrcStep,
                                   UINT32 SrcFormat, UINT16 nWidth, UINT16 nHeight,
                                   RDPGFX_SURFACE_COMMAND* cmd,
                                   const RDPGFX_START_FRAME_PDU* cmdstart,
                                   const RDPGFX_END_FRAME_PDU* cmdend)
{
	WINPR_ASSERT(client);

	rdpShadowEncoder* encoder = shadow_client_codec(client);
	WINPR_ASSERT(encoder);

	UINT error = CHANNEL_RC_OK;
	BOOL rc = 0;

	if (shadow_encoder_prepare(encoder, FREERDP_CODEC_REMOTEFX) < 0)
	{
		WLog_ERR(TAG, "Failed to prepare encoder FREERDP_CODEC_REMOTEFX");
		return FALSE;
	}

	const UINT32 rfxFormat = rfx_context_get_pixel_format(encoder->rfx);
	if (rfxFormat != SrcFormat)
	{
		WLog_ERR(TAG, "RFX context pixel format mismatch %s, expected %s",
		         FreeRDPGetColorFormatName(rfxFormat), FreeRDPGetColorFormatName(SrcFormat));
		return FALSE;
	}

	wStream* s = Stream_New(nullptr, 1024);
	WINPR_ASSERT(s);

	WINPR_ASSERT(cmd->left <= UINT16_MAX);
	WINPR_ASSERT(cmd->top <= UINT16_MAX);
	WINPR_ASSERT(cmd->right <= UINT16_MAX);
	WINPR_ASSERT(cmd->bottom <= UINT16_MAX);

	/* GFX RFX dirty tile skipping: split the dirty rect onto the 64x64
	 * surface tile grid and compare each tile against the encoder snapshot
	 * of the last encoded content (shadow_rfx_dirty.c). Only tiles whose
	 * content changed are passed to the RFX encoder. A missing or
	 * mismatching snapshot (first frame, ResetGraphics, resize, new client)
	 * treats every tile as changed and degrades to full encoding. */
	{
		UINT16 numRects = 0;
		RFX_RECT* rects = nullptr;

		if (shadow_rfx_plan_tiles(encoder, pSrcData, nSrcStep, cmd, nWidth, nHeight, &rects,
		                          &numRects) < 0)
		{
			WLog_ERR(TAG, "shadow_rfx_plan_tiles failed");
			Stream_Free(s, TRUE);
			free(rects);
			return FALSE;
		}

		if (numRects == 0)
		{
			/* Every tile of this frame is byte-identical to the last encoded
			 * content: skip the whole frame (no surface command: StartFrame/
			 * EndFrame are sent paired with SurfaceFrameCommand, so no
			 * dangling frame semantics). The frame id is taken only when a
			 * frame is sent (wrapRdpgfxSurfaceFrameCommand): there is none
			 * to give back. */
			Stream_Free(s, TRUE);
			free(rects);
			return TRUE;
		}

		rc = rfx_compose_message(encoder->rfx, s, rects, numRects, pSrcData, nWidth, nHeight,
		                         nSrcStep);

		if (rc)
		{
			const size_t pos = Stream_GetPosition(s);
			shadow_rfx_commit_tiles(encoder, pSrcData, nSrcStep, rects, numRects,
			                        WINPR_ASSERTING_INT_CAST(UINT32, pos));
		}

		free(rects);
	}

	if (!rc)
	{
		WLog_ERR(TAG, "rfx_compose_message failed");
		Stream_Free(s, TRUE);
		return FALSE;
	}

	/* rc > 0 means new data */
	if (rc > 0)
	{
		const size_t pos = Stream_GetPosition(s);
		WINPR_ASSERT(pos <= UINT32_MAX);

		cmd->codecId = RDPGFX_CODECID_CAVIDEO;
		cmd->data = Stream_Buffer(s);
		cmd->length = (UINT32)pos;

		error = shadow_client_gfx_frame_command(client, cmd, cmdstart, cmdend);
		cmd->data = nullptr;
	}

	Stream_Free(s, TRUE);
	if (error)
	{
		WLog_ERR(TAG, "SurfaceFrameCommand failed with error %" PRIu32 "", error);
		return FALSE;
	}
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL shadow_client_send_progressive(rdpShadowClient* client, const BYTE* pSrcData,
                                           UINT32 nSrcStep, UINT32 SrcFormat, UINT16 nWidth,
                                           UINT16 nHeight, RDPGFX_SURFACE_COMMAND* cmd,
                                           const RDPGFX_START_FRAME_PDU* cmdstart,
                                           const RDPGFX_END_FRAME_PDU* cmdend)
{
	WINPR_ASSERT(client);

	rdpShadowEncoder* encoder = shadow_client_codec(client);
	WINPR_ASSERT(encoder);

	UINT error = CHANNEL_RC_OK;
	INT32 rc = 0;
	REGION16 region;
	RECTANGLE_16 regionRect;

	if (shadow_encoder_prepare(encoder, FREERDP_CODEC_PROGRESSIVE) < 0)
	{
		WLog_ERR(TAG, "Failed to prepare encoder FREERDP_CODEC_PROGRESSIVE");
		return FALSE;
	}

	WINPR_ASSERT(cmd->left <= UINT16_MAX);
	WINPR_ASSERT(cmd->top <= UINT16_MAX);
	WINPR_ASSERT(cmd->right <= UINT16_MAX);
	WINPR_ASSERT(cmd->bottom <= UINT16_MAX);
	regionRect.left = (UINT16)cmd->left;
	regionRect.top = (UINT16)cmd->top;
	regionRect.right = (UINT16)cmd->right;
	regionRect.bottom = (UINT16)cmd->bottom;
	region16_init(&region);
	if (!region16_union_rect(&region, &region, &regionRect))
	{
		region16_uninit(&region);
		return FALSE;
	}
	rc = progressive_compress(encoder->progressive, pSrcData, nSrcStep * nHeight, SrcFormat, nWidth,
	                          nHeight, nSrcStep, &region, &cmd->data, &cmd->length);
	region16_uninit(&region);
	if (rc < 0)
	{
		WLog_ERR(TAG, "progressive_compress failed");
		return FALSE;
	}

	/* rc > 0 means new data */
	if (rc > 0)
	{
		cmd->codecId = RDPGFX_CODECID_CAPROGRESSIVE;

		error = shadow_client_gfx_frame_command(client, cmd, cmdstart, cmdend);
	}
	cmd->data = nullptr;

	if (error)
	{
		WLog_ERR(TAG, "SurfaceFrameCommand failed with error %" PRIu32 "", error);
		return FALSE;
	}
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL shadow_client_send_planar(rdpShadowClient* client, const BYTE* pSrcData,
                                      UINT32 nSrcStep, UINT32 SrcFormat,
                                      RDPGFX_SURFACE_COMMAND* cmd,
                                      const RDPGFX_START_FRAME_PDU* cmdstart,
                                      const RDPGFX_END_FRAME_PDU* cmdend)
{
	WINPR_ASSERT(client);

	rdpShadowEncoder* encoder = shadow_client_codec(client);
	WINPR_ASSERT(encoder);

	UINT error = CHANNEL_RC_OK;
	const UINT32 w = cmd->right - cmd->left;
	const UINT32 h = cmd->bottom - cmd->top;
	const BYTE* src =
	    &pSrcData[cmd->top * nSrcStep + cmd->left * FreeRDPGetBytesPerPixel(SrcFormat)];
	if (shadow_encoder_prepare(encoder, FREERDP_CODEC_PLANAR) < 0)
	{
		WLog_ERR(TAG, "Failed to prepare encoder FREERDP_CODEC_PLANAR");
		return FALSE;
	}

	const BOOL rc = freerdp_bitmap_planar_context_reset(encoder->planar, w, h);
	if (!rc)
		return FALSE;

	freerdp_planar_topdown_image(encoder->planar, TRUE);

	cmd->data = freerdp_bitmap_compress_planar(encoder->planar, src, SrcFormat, w, h, nSrcStep,
	                                           nullptr, &cmd->length);
	WINPR_ASSERT(cmd->data || (cmd->length == 0));

	cmd->codecId = RDPGFX_CODECID_PLANAR;

	error = shadow_client_gfx_frame_command(client, cmd, cmdstart, cmdend);
	free(cmd->data);
	cmd->data = nullptr;

	if (error)
	{
		WLog_ERR(TAG, "SurfaceFrameCommand failed with error %" PRIu32 "", error);
		return FALSE;
	}
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL shadow_client_send_uncompressed(rdpShadowClient* client, const BYTE* pSrcData,
                                            UINT32 nSrcStep, UINT32 SrcFormat,
                                            RDPGFX_SURFACE_COMMAND* cmd,
                                            const RDPGFX_START_FRAME_PDU* cmdstart,
                                            const RDPGFX_END_FRAME_PDU* cmdend)
{
	WINPR_ASSERT(client);
	WINPR_ASSERT(cmd);
	WINPR_ASSERT(pSrcData);
	WINPR_ASSERT(cmdstart);
	WINPR_ASSERT(cmdend);

	UINT error = CHANNEL_RC_OK;

	WINPR_ASSERT(cmd->right >= cmd->left);
	WINPR_ASSERT(cmd->bottom >= cmd->top);

	const UINT32 w = cmd->right - cmd->left;
	const UINT32 h = cmd->bottom - cmd->top;
	if ((w == 0) || (h == 0) || (w > UINT32_MAX / 4 / h))
	{
		WLog_ERR(TAG, "input width=%" PRIu32 " x height=%" PRIu32 " is 0 or exceeds UINT32_MAX", w,
		         h);
		return FALSE;
	}
	const UINT32 length = w * 4ul * h;

	if (length == 0)
	{
		WLog_ERR(TAG, "input length == 0");
		return FALSE;
	}

	BYTE* data = malloc(length);
	if (!data)
		return FALSE;

	BOOL rc = freerdp_image_copy_no_overlap(data, cmd->format, 0, 0, 0, w, h, pSrcData, SrcFormat,
	                                        nSrcStep, cmd->left, cmd->top, nullptr, 0);
	if (!rc)
	{
		free(data);
		return FALSE;
	}

	cmd->data = data;
	cmd->length = length;
	cmd->codecId = RDPGFX_CODECID_UNCOMPRESSED;

	error = shadow_client_gfx_frame_command(client, cmd, cmdstart, cmdend);
	free(data);
	cmd->data = nullptr;
	if (error)
	{
		WLog_ERR(TAG, "SurfaceFrameCommand failed with error %" PRIu32 "", error);
		return FALSE;
	}
	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL shadow_avc444_enabled(const rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	switch (client->confirmedCaps.version)
	{
		case RDPGFX_CAPVERSION_10:
		case RDPGFX_CAPVERSION_101:
		case RDPGFX_CAPVERSION_102:
		case RDPGFX_CAPVERSION_103:
		case RDPGFX_CAPVERSION_104:
		case RDPGFX_CAPVERSION_105:
		case RDPGFX_CAPVERSION_106:
		case RDPGFX_CAPVERSION_107:
#if defined(WITH_GFX_AZURE)
		case RDPGFX_CAPVERSION_111:
		case RDPGFX_CAPVERSION_112:
		case RDPGFX_CAPVERSION_113:
		case RDPGFX_CAPVERSION_115:
#endif
			return (client->confirmedCaps.flags & RDPGFX_CAPS_FLAG_AVC_DISABLED) == 0;

		default:
			return FALSE;
	}
}

WINPR_ATTR_NODISCARD
static BOOL shadow_avc420_enabled(const rdpShadowClient* client)
{
	if (shadow_avc444_enabled(client))
		return TRUE;
	if (client->confirmedCaps.version != RDPGFX_CAPVERSION_81)
		return FALSE;
	return (client->confirmedCaps.flags & RDPGFX_CAPS_FLAG_AVC420_ENABLED) != 0;
}

/**
 * Function description
 *
 * @return TRUE on success
 */
WINPR_ATTR_NODISCARD
static BOOL shadow_client_encode_surface_gfx(rdpShadowClient* client, const BYTE* pSrcData,
                                             UINT32 nSrcStep, UINT32 SrcFormat, UINT16 nXSrc,
                                             UINT16 nYSrc, UINT16 nWidth, UINT16 nHeight,
                                             UINT16 srcWidth, UINT16 srcHeight,
                                             const RECTANGLE_16* damage,
                                             const SHADOW_AV_DAMAGE* avDamage)
{
	const rdpContext* context = (const rdpContext*)client;
	RDPGFX_SURFACE_COMMAND cmd = WINPR_C_ARRAY_INIT;
	RDPGFX_START_FRAME_PDU cmdstart = WINPR_C_ARRAY_INIT;
	RDPGFX_END_FRAME_PDU cmdend = WINPR_C_ARRAY_INIT;
	SYSTEMTIME sTime = WINPR_C_ARRAY_INIT;

	if (!context || !pSrcData || !damage)
		return FALSE;

	const rdpSettings* settings = context->settings;
	rdpShadowEncoder* encoder = client->encoder;

	if (!settings || !encoder)
		return FALSE;

	if (client->first_frame)
	{
		if (encoder->rfx)
		{
			if (!rfx_context_reset(encoder->rfx, nWidth, nHeight))
				return FALSE;
		}
		/* After ResetGraphics the client surface has no dependable state:
		 * invalidate the RFX dirty skip snapshot so the next frame is
		 * encoded in full. */
		shadow_rfx_invalidate_snapshot(encoder);
		encoder->avFullNext = TRUE; /* a new client surface: AV1/AV2 name all of it */
		client->first_frame = FALSE;
	}

	GetSystemTime(&sTime);
	cmdstart.timestamp = (UINT32)(sTime.wHour << 22U | sTime.wMinute << 16U | sTime.wSecond << 10U |
	                              sTime.wMilliseconds);
	cmdend.frameId = cmdstart.frameId;
	cmd.surfaceId = encoder->roundOpen ? encoder->roundSurfaceId : client->surfaceId;
	cmd.format = PIXEL_FORMAT_BGRX32;
	cmd.left = nXSrc;
	cmd.top = nYSrc;
	cmd.right = cmd.left + nWidth;
	cmd.bottom = cmd.top + nHeight;
	cmd.width = nWidth;
	cmd.height = nHeight;

	/* The first codec of the order (/gfx-codec-order) this client can take */
	WINPR_ASSERT(client->server);
	const SHADOW_GFX_CODEC* order = client->server->GfxCodecOrder;
	for (size_t x = 0; x < ARRAYSIZE(client->server->GfxCodecOrder); x++)
	{
		switch (order[x])
		{
#if defined(WITH_GFX_AV2)
			case SHADOW_GFX_CODEC_AV2:
				if (freerdp_settings_get_bool(settings, FreeRDP_GfxCodecAV2) &&
				    (client->confirmedCaps.version == RDPGFX_CAPVERSION_FRDP_2))
					return shadow_client_send_av2(client, pSrcData, nSrcStep, SrcFormat, nWidth,
					                              nHeight, avDamage, &cmd, &cmdstart, &cmdend);
				break;
#endif
#if defined(WITH_GFX_AV1)
			case SHADOW_GFX_CODEC_AV1:
				if (shadow_client_av1_enabled(client))
					return shadow_client_send_av1(client, pSrcData, nSrcStep, SrcFormat, nWidth,
					                              nHeight, damage, avDamage, &cmd, &cmdstart,
					                              &cmdend);
				break;
#endif
#if defined(WITH_GFX_AZURE)
			case SHADOW_GFX_CODEC_HEVC:
				if (shadow_client_hevc_enabled(client))
					return shadow_client_send_hevc(client, pSrcData, nSrcStep, SrcFormat, nWidth,
					                               nHeight, damage, &cmd, &cmdstart, &cmdend);
				break;
#endif
#ifdef WITH_GFX_H264
			case SHADOW_GFX_CODEC_AVC444:
			{
				const BOOL GfxAVC444 = freerdp_settings_get_bool(settings, FreeRDP_GfxAVC444);
				const BOOL GfxAVC444v2 = freerdp_settings_get_bool(settings, FreeRDP_GfxAVC444v2);
				if ((GfxAVC444 || GfxAVC444v2) && shadow_avc444_enabled(client))
				{
					cmd.codecId = GfxAVC444v2 ? RDPGFX_CODECID_AVC444v2 : RDPGFX_CODECID_AVC444;
					return shadow_client_send_avc444(client, pSrcData, nSrcStep, SrcFormat, nWidth,
					                                 nHeight, &cmd, &cmdstart, &cmdend);
				}
				break;
			}
			case SHADOW_GFX_CODEC_AVC420:
				if (freerdp_settings_get_bool(settings, FreeRDP_GfxH264) &&
				    shadow_avc420_enabled(client))
					return shadow_client_send_avc420(client, pSrcData, nSrcStep, SrcFormat, nWidth,
					                                 nHeight, &cmd, &cmdstart, &cmdend);
				break;
#endif
			case SHADOW_GFX_CODEC_RFX:
				/* The RFX source image dims must be the whole surface: the tile grid
				 * is aligned to absolute surface coordinates and edge tiles are
				 * truncated at the surface bounds. */
				if (freerdp_settings_get_bool(settings, FreeRDP_RemoteFxCodec) &&
				    (freerdp_settings_get_uint32(settings, FreeRDP_RemoteFxCodecId) != 0))
					return shadow_client_send_rfx(client, pSrcData, nSrcStep, SrcFormat, srcWidth,
					                              srcHeight, &cmd, &cmdstart, &cmdend);
				break;
			case SHADOW_GFX_CODEC_PROGRESSIVE:
				if (freerdp_settings_get_bool(settings, FreeRDP_GfxProgressive))
					return shadow_client_send_progressive(client, pSrcData, nSrcStep, SrcFormat,
					                                      nWidth, nHeight, &cmd, &cmdstart,
					                                      &cmdend);
				break;
			case SHADOW_GFX_CODEC_PLANAR:
				if (freerdp_settings_get_bool(settings, FreeRDP_GfxPlanar))
					return shadow_client_send_planar(client, pSrcData, nSrcStep, SrcFormat, &cmd,
					                                 &cmdstart, &cmdend);
				break;
			default:
				break;
		}
	}

	return shadow_client_send_uncompressed(client, pSrcData, nSrcStep, SrcFormat, &cmd, &cmdstart,
	                                       &cmdend);
}

/* shadow_client_encode_surface_gfx, timed for the 5 s line: the encode and send of a frame, and
 * its send time for the delay to its acknowledgement */
WINPR_ATTR_NODISCARD
static BOOL shadow_client_send_surface_gfx(rdpShadowClient* client, const BYTE* pSrcData,
                                           UINT32 nSrcStep, UINT32 SrcFormat, UINT16 nXSrc,
                                           UINT16 nYSrc, UINT16 nWidth, UINT16 nHeight,
                                           UINT16 srcWidth, UINT16 srcHeight,
                                           const RECTANGLE_16* damage,
                                           const SHADOW_AV_DAMAGE* avDamage)
{
	if (!client || !client->encoder)
		return FALSE;

	rdpShadowEncoder* encoder = client->encoder;
	encoder->gfxFrameOut = FALSE;
	encoder->frameBytes = 0;
	const UINT64 start = winpr_GetTickCount64NS();
	encoder->qRegion = avDamage ? avDamage->region : nullptr;
	const BOOL rc =
	    shadow_client_encode_surface_gfx(client, pSrcData, nSrcStep, SrcFormat, nXSrc, nYSrc,
	                                     nWidth, nHeight, srcWidth, srcHeight, damage, avDamage);
	if (rc && encoder->gfxFrameOut)
	{
		const UINT64 end = winpr_GetTickCount64NS();
		shadow_gfx_stats_frame_sent(&encoder->gfxStats, encoder->frameId, start, end);
		shadow_gfx_bytes_sent(&encoder->bytes, encoder->frameId,
		                      (UINT32)MIN(encoder->frameBytes, UINT32_MAX), end);
		shadow_gfx_stats_round(&encoder->gfxStats, encoder->roundStartNs, end);
	}
	shadow_client_quality_done(client, rc && encoder->gfxFrameOut);
	return rc;
}

/* One frame over the outputs (one GFX surface per monitor): a surface command for each output the
 * damage touches, encoded by the output's own codecs from its part of the picture (the client's
 * copy of the shared surface), all under one frame id between one StartFrame and one EndFrame */
WINPR_ATTR_NODISCARD
static BOOL shadow_client_send_outputs_gfx(rdpShadowClient* client, const BYTE* pSrcData,
                                           UINT32 nSrcStep, UINT32 SrcFormat,
                                           const REGION16* invalidRegion, BOOL fullframegfx)
{
	WINPR_ASSERT(client);
	WINPR_ASSERT(pSrcData);
	WINPR_ASSERT(invalidRegion);
	rdpShadowEncoder* encoder = client->encoder;
	WINPR_ASSERT(encoder);

	if (client->first_frame)
	{
		/* after Reset Graphics every output starts again, from a whole picture */
		for (UINT32 index = 0; index < encoder->outputCount; index++)
		{
			rdpShadowEncoder* codec = encoder->outputs[index].encoder;
			WINPR_ASSERT(codec);
			if (codec->rfx && !rfx_context_reset(codec->rfx, codec->width, codec->height))
				return FALSE;
			shadow_rfx_invalidate_snapshot(codec);
			codec->avFullNext = TRUE;
		}
		client->first_frame = FALSE;
	}

	encoder->gfxFrameOut = FALSE;
	encoder->frameBytes = 0;
	encoder->qRegion = invalidRegion;
	const UINT64 start = winpr_GetTickCount64NS();
	encoder->roundOpen = TRUE;
	encoder->roundStarted = FALSE;

	BOOL rc = TRUE;
	REGION16 part;
	region16_init(&part);
	for (UINT32 index = 0; rc && (index < encoder->outputCount); index++)
	{
		const SHADOW_GFX_OUTPUT* output = &encoder->outputs[index];
		if (!region16_intersect_rect(&part, invalidRegion, &output->rect))
		{
			rc = FALSE;
			break;
		}
		if (region16_is_empty(&part))
			continue; /* a still monitor costs nothing */

		const RECTANGLE_16* extents = region16_extents(&part);
		const UINT16 x = output->rect.left;
		const UINT16 y = output->rect.top;
		const UINT16 width = output->rect.right - x;
		const UINT16 height = output->rect.bottom - y;
		const RECTANGLE_16 damage = { .left = extents->left - x,
			                          .top = extents->top - y,
			                          .right = extents->right - x,
			                          .bottom = extents->bottom - y };
		const BYTE* data = &pSrcData[1ull * y * nSrcStep + 4ull * x];

		const SHADOW_AV_DAMAGE avDamage = { .region = &part, .dx = x, .dy = y };
		encoder->roundSurfaceId = output->surfaceId;
		encoder->roundCodec = output->encoder;
		rc = shadow_client_encode_surface_gfx(
		    client, data, nSrcStep, SrcFormat, fullframegfx ? 0 : damage.left,
		    fullframegfx ? 0 : damage.top, fullframegfx ? width : (damage.right - damage.left),
		    fullframegfx ? height : (damage.bottom - damage.top), width, height, &damage,
		    &avDamage);
	}
	region16_uninit(&part);

	if (rc && encoder->roundStarted)
	{
		UINT error = CHANNEL_RC_OK;
		const RDPGFX_END_FRAME_PDU end = { .frameId = encoder->roundFrameId };
		IFCALLRET(client->rdpgfx->EndFrame, error, client->rdpgfx, &end);
		if (error != CHANNEL_RC_OK)
		{
			WLog_ERR(TAG, "EndFrame failed with error %" PRIu32 "", error);
			rc = FALSE;
		}
		else
			encoder->gfxFrameOut = TRUE;
	}
	encoder->roundOpen = FALSE;
	encoder->roundCodec = nullptr;

	if (rc && encoder->gfxFrameOut)
	{
		const UINT64 end = winpr_GetTickCount64NS();
		shadow_gfx_stats_frame_sent(&encoder->gfxStats, encoder->frameId, start, end);
		shadow_gfx_bytes_sent(&encoder->bytes, encoder->frameId,
		                      (UINT32)MIN(encoder->frameBytes, UINT32_MAX), end);
		shadow_gfx_stats_round(&encoder->gfxStats, encoder->roundStartNs, end);
	}
	shadow_client_quality_done(client, rc && encoder->gfxFrameOut);
	return rc;
}

WINPR_ATTR_NODISCARD
static BOOL stream_surface_bits_supported(const rdpSettings* settings)
{
	const UINT32 supported =
	    freerdp_settings_get_uint32(settings, FreeRDP_SurfaceCommandsSupported);
	return ((supported & SURFCMDS_STREAM_SURFACE_BITS) != 0);
}

WINPR_ATTR_NODISCARD
static BOOL set_surface_bits_supported(const rdpSettings* settings)
{
	const UINT32 supported =
	    freerdp_settings_get_uint32(settings, FreeRDP_SurfaceCommandsSupported);
	return ((supported & SURFCMDS_SET_SURFACE_BITS) != 0);
}

WINPR_ATTR_NODISCARD
static BOOL is_surface_command_supported(const rdpSettings* settings)
{
	if (stream_surface_bits_supported(settings))
	{
		const UINT32 rfxID = freerdp_settings_get_uint32(settings, FreeRDP_RemoteFxCodecId);
		const BOOL supported = freerdp_settings_get_bool(settings, FreeRDP_RemoteFxCodec);
		if (supported && (rfxID != 0))
			return TRUE;
	}
	if (set_surface_bits_supported(settings))
	{
		const UINT32 nsID = freerdp_settings_get_uint32(settings, FreeRDP_NSCodecId);
		const BOOL supported = freerdp_settings_get_bool(settings, FreeRDP_NSCodec);
		if (supported && (nsID != 0))
			return TRUE;
	}
	return FALSE;
}

/**
 * Function description
 *
 * @return TRUE on success
 */
WINPR_ATTR_NODISCARD
static BOOL shadow_client_send_surface_bits(rdpShadowClient* client, BYTE* pSrcData,
                                            UINT32 nSrcStep, UINT16 nXSrc, UINT16 nYSrc,
                                            UINT16 nWidth, UINT16 nHeight)
{
	BOOL ret = TRUE;
	BOOL first = 0;
	BOOL last = 0;
	wStream* s = nullptr;
	size_t numMessages = 0;
	UINT32 frameId = 0;
	rdpUpdate* update = nullptr;
	rdpContext* context = (rdpContext*)client;
	rdpSettings* settings = nullptr;
	rdpShadowEncoder* encoder = nullptr;
	SURFACE_BITS_COMMAND cmd = WINPR_C_ARRAY_INIT;

	if (!context || !pSrcData)
		return FALSE;

	update = context->update;
	settings = context->settings;
	encoder = client->encoder;

	if (!update || !settings || !encoder)
		return FALSE;

	if (encoder->frameAck)
		frameId = shadow_encoder_create_frame_id(encoder);

	// TODO: Check FreeRDP_RemoteFxCodecMode if we should send RFX IMAGE or VIDEO data
	const UINT32 nsID = freerdp_settings_get_uint32(settings, FreeRDP_NSCodecId);
	const UINT32 rfxID = freerdp_settings_get_uint32(settings, FreeRDP_RemoteFxCodecId);
	if (stream_surface_bits_supported(settings) &&
	    freerdp_settings_get_bool(settings, FreeRDP_RemoteFxCodec) && (rfxID != 0))
	{
		RFX_RECT rect = WINPR_C_ARRAY_INIT;

		if (shadow_encoder_prepare(encoder, FREERDP_CODEC_REMOTEFX) < 0)
		{
			WLog_ERR(TAG, "Failed to prepare encoder FREERDP_CODEC_REMOTEFX");
			return FALSE;
		}

		s = encoder->bs;
		rect.x = nXSrc;
		rect.y = nYSrc;
		rect.width = nWidth;
		rect.height = nHeight;

		const UINT32 MultifragMaxRequestSize =
		    freerdp_settings_get_uint32(settings, FreeRDP_MultifragMaxRequestSize);
		RFX_MESSAGE_LIST* messages =
		    rfx_encode_messages(encoder->rfx, &rect, 1, pSrcData,
		                        freerdp_settings_get_uint32(settings, FreeRDP_DesktopWidth),
		                        freerdp_settings_get_uint32(settings, FreeRDP_DesktopHeight),
		                        nSrcStep, &numMessages, MultifragMaxRequestSize);
		if (!messages)
		{
			WLog_ERR(TAG, "rfx_encode_messages failed");
			return FALSE;
		}

		cmd.cmdType = CMDTYPE_STREAM_SURFACE_BITS;
		WINPR_ASSERT(rfxID <= UINT16_MAX);
		cmd.bmp.codecID = (UINT16)rfxID;
		cmd.destLeft = 0;
		cmd.destTop = 0;
		cmd.destRight = freerdp_settings_get_uint32(settings, FreeRDP_DesktopWidth);
		cmd.destBottom = freerdp_settings_get_uint32(settings, FreeRDP_DesktopHeight);
		cmd.bmp.bpp = 32;
		cmd.bmp.flags = 0;
		WINPR_ASSERT(freerdp_settings_get_uint32(settings, FreeRDP_DesktopWidth) <= UINT16_MAX);
		WINPR_ASSERT(freerdp_settings_get_uint32(settings, FreeRDP_DesktopHeight) <= UINT16_MAX);
		cmd.bmp.width = (UINT16)freerdp_settings_get_uint32(settings, FreeRDP_DesktopWidth);
		cmd.bmp.height = (UINT16)freerdp_settings_get_uint32(settings, FreeRDP_DesktopHeight);
		cmd.skipCompression = TRUE;

		for (size_t i = 0; i < numMessages; i++)
		{
			Stream_ResetPosition(s);

			const RFX_MESSAGE* msg = rfx_message_list_get(messages, i);
			if (!rfx_write_message(encoder->rfx, s, msg))
			{
				WLog_ERR(TAG, "rfx_write_message failed");
				ret = FALSE;
				break;
			}

			cmd.bmp.bitmapDataLength = WINPR_ASSERTING_INT_CAST(UINT32, Stream_GetPosition(s));
			cmd.bmp.bitmapData = Stream_Buffer(s);
			first = (i == 0);
			last = ((i + 1) == numMessages);

			if (!encoder->frameAck)
				IFCALLRET(update->SurfaceBits, ret, update->context, &cmd);
			else
				IFCALLRET(update->SurfaceFrameBits, ret, update->context, &cmd, first, last,
				          frameId);

			if (!ret)
			{
				WLog_ERR(TAG, "Send surface bits(RemoteFxCodec) failed");
				break;
			}
		}

		rfx_message_list_free(messages);
	}
	else if (set_surface_bits_supported(settings) &&
	         freerdp_settings_get_bool(settings, FreeRDP_NSCodec) && (nsID != 0))
	{
		if (shadow_encoder_prepare(encoder, FREERDP_CODEC_NSCODEC) < 0)
		{
			WLog_ERR(TAG, "Failed to prepare encoder FREERDP_CODEC_NSCODEC");
			return FALSE;
		}

		s = encoder->bs;
		Stream_ResetPosition(s);
		pSrcData = &pSrcData[(nYSrc * nSrcStep) + (nXSrc * 4)];
		if (!nsc_compose_message(encoder->nsc, s, pSrcData, nWidth, nHeight, nSrcStep))
			return FALSE;

		cmd.cmdType = CMDTYPE_SET_SURFACE_BITS;
		cmd.bmp.bpp = 32;
		WINPR_ASSERT(nsID <= UINT16_MAX);
		cmd.bmp.codecID = (UINT16)nsID;
		cmd.destLeft = nXSrc;
		cmd.destTop = nYSrc;
		cmd.destRight = cmd.destLeft + nWidth;
		cmd.destBottom = cmd.destTop + nHeight;
		cmd.bmp.width = nWidth;
		cmd.bmp.height = nHeight;

		cmd.bmp.bitmapDataLength = WINPR_ASSERTING_INT_CAST(UINT32, Stream_GetPosition(s));
		cmd.bmp.bitmapData = Stream_Buffer(s);
		first = TRUE;
		last = TRUE;

		if (!encoder->frameAck)
			IFCALLRET(update->SurfaceBits, ret, update->context, &cmd);
		else
			IFCALLRET(update->SurfaceFrameBits, ret, update->context, &cmd, first, last, frameId);

		if (!ret)
		{
			WLog_ERR(TAG, "Send surface bits(NSCodec) failed");
		}
	}

	return ret;
}

/**
 * Function description
 * Copy the tile described by bitmap to pDstData and extend its width and height to a
 * multiple of 4 by repeating the last column and line. bitmap->width and bitmap->height
 * are updated to the padded size, the destination rectangle keeps describing the real area.
 *
 * @return TRUE on success
 */
WINPR_ATTR_NODISCARD
static BOOL shadow_client_pad_bitmap_tile(BYTE* pDstData, UINT32 nDstStep, const BYTE* pSrcData,
                                          UINT32 SrcFormat, UINT32 nSrcStep, BITMAP_DATA* bitmap)
{
	const UINT32 width = bitmap->width;
	const UINT32 height = bitmap->height;
	const UINT32 bpp = FreeRDPGetBytesPerPixel(SrcFormat);

	if (!freerdp_image_copy_no_overlap(pDstData, SrcFormat, nDstStep, 0, 0, width, height, pSrcData,
	                                   SrcFormat, nSrcStep, bitmap->destLeft, bitmap->destTop,
	                                   nullptr, FREERDP_FLIP_NONE))
		return FALSE;

	if ((width % 4) != 0)
		bitmap->width += (4 - (width % 4));

	if ((height % 4) != 0)
		bitmap->height += (4 - (height % 4));

	for (UINT32 y = 0; y < height; y++)
	{
		BYTE* line = &pDstData[1ull * y * nDstStep];

		for (UINT32 x = width; x < bitmap->width; x++)
			CopyMemory(&line[1ull * x * bpp], &line[1ull * (width - 1) * bpp], bpp);
	}

	for (UINT32 y = height; y < bitmap->height; y++)
		CopyMemory(&pDstData[1ull * y * nDstStep], &pDstData[1ull * (height - 1) * nDstStep],
		           1ULL * bitmap->width * bpp);

	return TRUE;
}

/**
 * Function description
 *
 * @return TRUE on success
 */
WINPR_ATTR_NODISCARD
static BOOL shadow_client_send_bitmap_update(rdpShadowClient* client, BYTE* pSrcData,
                                             UINT32 nSrcStep, UINT16 nXSrc, UINT16 nYSrc,
                                             UINT16 nWidth, UINT16 nHeight)
{
	BOOL ret = TRUE;
	const BYTE* data = nullptr;
	BYTE* buffer = nullptr;
	BYTE* padded = nullptr;
	UINT32 k = 0;
	UINT32 yIdx = 0;
	UINT32 xIdx = 0;
	UINT32 rows = 0;
	UINT32 cols = 0;
	UINT32 DstSize = 0;
	UINT32 SrcFormat = 0;
	BITMAP_DATA* bitmap = nullptr;
	rdpContext* context = (rdpContext*)client;
	UINT32 totalBitmapSize = 0;
	UINT32 updateSizeEstimate = 0;
	BITMAP_DATA* bitmapData = nullptr;
	BITMAP_UPDATE bitmapUpdate = WINPR_C_ARRAY_INIT;

	if (!context || !pSrcData)
		return FALSE;

	rdpUpdate* update = context->update;
	rdpSettings* settings = context->settings;
	rdpShadowEncoder* encoder = client->encoder;

	if (!update || !settings || !encoder)
		return FALSE;

	const UINT32 maxUpdateSize =
	    freerdp_settings_get_uint32(settings, FreeRDP_MultifragMaxRequestSize);
	if (freerdp_settings_get_uint32(settings, FreeRDP_ColorDepth) < 32)
	{
		if (shadow_encoder_prepare(encoder, FREERDP_CODEC_INTERLEAVED) < 0)
		{
			WLog_ERR(TAG, "Failed to prepare encoder FREERDP_CODEC_INTERLEAVED");
			return FALSE;
		}
	}
	else
	{
		if (shadow_encoder_prepare(encoder, FREERDP_CODEC_PLANAR) < 0)
		{
			WLog_ERR(TAG, "Failed to prepare encoder FREERDP_CODEC_PLANAR");
			return FALSE;
		}
	}

	SrcFormat = PIXEL_FORMAT_BGRX32;

	if ((nXSrc % 4) != 0)
	{
		nWidth += (nXSrc % 4);
		nXSrc -= (nXSrc % 4);
	}

	if ((nYSrc % 4) != 0)
	{
		nHeight += (nYSrc % 4);
		nYSrc -= (nYSrc % 4);
	}

	rows = (nHeight / 64) + ((nHeight % 64) ? 1 : 0);
	cols = (nWidth / 64) + ((nWidth % 64) ? 1 : 0);
	k = 0;
	totalBitmapSize = 0;
	bitmapUpdate.number = rows * cols;

	if (!(bitmapData = (BITMAP_DATA*)calloc(bitmapUpdate.number, sizeof(BITMAP_DATA))))
		return FALSE;

	bitmapUpdate.rectangles = bitmapData;

	/* The bitmap size must be a multiple of 4, but the caller already clipped the area to what
	 * is available and shared. Never read beyond it, pad a copy of the tile instead. */
	if (!(padded = (BYTE*)calloc(64ul * 64ul, 4)))
	{
		ret = FALSE;
		goto out;
	}

	for (yIdx = 0; yIdx < rows; yIdx++)
	{
		for (xIdx = 0; xIdx < cols; xIdx++)
		{
			bitmap = &bitmapData[k];
			bitmap->width = 64;
			bitmap->height = 64;
			bitmap->destLeft = nXSrc + (xIdx * 64);
			bitmap->destTop = nYSrc + (yIdx * 64);

			if (((INT64)bitmap->destLeft + bitmap->width) > (nXSrc + nWidth))
				bitmap->width = (UINT32)(nXSrc + nWidth) - bitmap->destLeft;

			if (((INT64)bitmap->destTop + bitmap->height) > (nYSrc + nHeight))
				bitmap->height = (UINT32)(nYSrc + nHeight) - bitmap->destTop;

			bitmap->destRight = bitmap->destLeft + bitmap->width - 1;
			bitmap->destBottom = bitmap->destTop + bitmap->height - 1;
			bitmap->compressed = TRUE;

			const BYTE* pTileData = pSrcData;
			UINT32 nTileStep = nSrcStep;
			UINT32 nXTile = bitmap->destLeft;
			UINT32 nYTile = bitmap->destTop;

			if (((bitmap->width % 4) != 0) || ((bitmap->height % 4) != 0))
			{
				pTileData = padded;
				nTileStep = 64 * 4;
				nXTile = 0;
				nYTile = 0;

				ret = shadow_client_pad_bitmap_tile(padded, nTileStep, pSrcData, SrcFormat,
				                                    nSrcStep, bitmap);
				if (!ret)
					goto out;
			}

			if (freerdp_settings_get_uint32(settings, FreeRDP_ColorDepth) < 32)
			{
				UINT32 bitsPerPixel = freerdp_settings_get_uint32(settings, FreeRDP_ColorDepth);
				UINT32 bytesPerPixel = (bitsPerPixel + 7) / 8;
				DstSize = 64 * 64 * 4;
				buffer = encoder->grid[k];

				ret = interleaved_compress(encoder->interleaved, buffer, &DstSize, bitmap->width,
				                           bitmap->height, pTileData, SrcFormat, nTileStep, nXTile,
				                           nYTile, nullptr, bitsPerPixel);
				if (!ret)
					goto out;
				bitmap->bitmapDataStream = buffer;
				bitmap->bitmapLength = DstSize;
				bitmap->bitsPerPixel = bitsPerPixel;
				bitmap->cbScanWidth = bitmap->width * bytesPerPixel;
				bitmap->cbUncompressedSize = bitmap->width * bitmap->height * bytesPerPixel;
			}
			else
			{
				UINT32 dstSize = 0;
				buffer = encoder->grid[k];
				data = &pTileData[(nYTile * nTileStep) + (nXTile * 4)];

				buffer =
				    freerdp_bitmap_compress_planar(encoder->planar, data, SrcFormat, bitmap->width,
				                                   bitmap->height, nTileStep, buffer, &dstSize);
				bitmap->bitmapDataStream = buffer;
				bitmap->bitmapLength = dstSize;
				bitmap->bitsPerPixel = 32;
				bitmap->cbScanWidth = bitmap->width * 4;
				bitmap->cbUncompressedSize = bitmap->width * bitmap->height * 4;
			}

			bitmap->cbCompFirstRowSize = 0;
			bitmap->cbCompMainBodySize = bitmap->bitmapLength;
			totalBitmapSize += bitmap->bitmapLength;
			k++;
		}
	}

	bitmapUpdate.number = k;
	updateSizeEstimate = totalBitmapSize + (k * bitmapUpdate.number) + 16;

	if (updateSizeEstimate > maxUpdateSize)
	{
		UINT32 i = 0;
		UINT32 j = 0;
		UINT32 updateSize = 0;
		UINT32 newUpdateSize = 0;
		BITMAP_DATA* fragBitmapData = nullptr;

		if (k > 0)
			fragBitmapData = (BITMAP_DATA*)calloc(k, sizeof(BITMAP_DATA));

		if (!fragBitmapData)
		{
			WLog_ERR(TAG, "Failed to allocate memory for fragBitmapData");
			ret = FALSE;
			goto out;
		}

		bitmapUpdate.rectangles = fragBitmapData;
		i = j = 0;
		updateSize = 1024;

		while (i < k)
		{
			newUpdateSize = updateSize + (bitmapData[i].bitmapLength + 16);

			if (newUpdateSize < maxUpdateSize)
			{
				CopyMemory(&fragBitmapData[j++], &bitmapData[i++], sizeof(BITMAP_DATA));
				updateSize = newUpdateSize;
			}

			if ((newUpdateSize >= maxUpdateSize) || (i + 1) >= k)
			{
				bitmapUpdate.number = j;
				ret = BitmapUpdateProxy(client, &bitmapUpdate);

				if (!ret)
					break;

				updateSize = 1024;
				j = 0;
			}
		}

		free(fragBitmapData);
	}
	else
	{
		ret = BitmapUpdateProxy(client, &bitmapUpdate);
	}

out:
	free(padded);
	free(bitmapData);
	return ret;
}

/* The client's input while a frame is encoded. The client thread read the connection only between
 * encodes, and an AV2 frame of a large screen takes 0.4 to 1.4 s: every key and mouse event waited
 * for it, a key's release came that much after its press, and the desktop repeated the key. While
 * the client thread encodes, this thread reads the connection in its place; the two hand it over
 * with the events below, so only one of them reads at a time. Everything else (the channels, the
 * acknowledgements, a resize) stays on the client thread, between encodes as before.
 *
 * It also takes the subsystem's update rounds meanwhile: their damage waits in the client's region
 * for the next encode, and the subsystem is not held until this encode is done. */
typedef struct
{
	rdpShadowClient* client;
	HANDLE thread;
	HANDLE go;        /* the client thread hands the connection over */
	HANDLE stop;      /* and asks for it back */
	HANDLE idle;      /* this thread let go of it */
	void* subscriber; /* the client's update subscriber, once it has one */
	BOOL quit;
	BOOL failed;           /* the connection is gone: the client thread ends the client */
	BOOL updatePending;    /* a round came during the encode: the next frame is due */
	UINT32 rounds;         /* the rounds it took during the encode (the client's gfx stats) */
	UINT64 captureStartNs; /* the last one's capture times (rdpShadowSubsystem), read for the */
	UINT64 captureNs;      /* client thread while the subsystem waited for that round */
} SHADOW_INPUT_THREAD;

WINPR_ATTR_NODISCARD
static inline BOOL shadow_client_no_surface_update(rdpShadowClient* client,
                                                   SHADOW_GFX_STATUS* pStatus);

static DWORD WINAPI shadow_client_input_thread(LPVOID arg)
{
	SHADOW_INPUT_THREAD* input = (SHADOW_INPUT_THREAD*)arg;
	WINPR_ASSERT(input);
	WINPR_ASSERT(input->client);
	freerdp_peer* peer = input->client->context.peer;
	WINPR_ASSERT(peer);

	while (WaitForSingleObject(input->go, INFINITE) == WAIT_OBJECT_0)
	{
		(void)ResetEvent(input->go);
		if (input->quit)
			break;

		while (!input->failed)
		{
			HANDLE events[MAXIMUM_WAIT_OBJECTS] = WINPR_C_ARRAY_INIT;
			DWORD nCount = 0;
			events[nCount++] = input->stop;
			HANDLE update =
			    input->subscriber ? shadow_multiclient_getevent(input->subscriber) : nullptr;
			if (update)
				events[nCount++] = update;
			const DWORD tmp =
			    peer->GetEventHandles(peer, &events[nCount], ARRAYSIZE(events) - nCount);
			if (tmp == 0)
			{
				WLog_ERR(TAG, "Failed to get FreeRDP transport event handles");
				input->failed = TRUE;
				break;
			}
			nCount += tmp;

			if (WaitForMultipleObjects(nCount, events, FALSE, INFINITE) == WAIT_FAILED)
			{
				input->failed = TRUE;
				break;
			}
			if (WaitForSingleObject(input->stop, 0) == WAIT_OBJECT_0)
				break;

			/* a newer picture: the next encode takes it, and the damage of each round before */
			if (update && (WaitForSingleObject(update, 0) == WAIT_OBJECT_0))
			{
				if (!shadow_client_no_surface_update(input->client, nullptr))
				{
					input->failed = TRUE;
					break;
				}
				/* the subsystem waits until this share is taken: its capture times stay put */
				const rdpShadowSubsystem* subsystem =
				    input->client->server ? input->client->server->subsystem : nullptr;
				input->captureStartNs = subsystem ? subsystem->captureStartNs : 0;
				input->captureNs = subsystem ? subsystem->captureNs : 0;
				input->rounds++;
				(void)shadow_multiclient_consume(input->subscriber);
				input->updatePending = TRUE;
			}

			WINPR_ASSERT(peer->CheckFileDescriptor);
			if (!peer->CheckFileDescriptor(peer))
			{
				WLog_ERR(TAG, "Failed to check FreeRDP file descriptor");
				input->failed = TRUE;
			}
		}

		/* after a failure too: the connection is the client thread's again only after this */
		(void)WaitForSingleObject(input->stop, INFINITE);
		(void)ResetEvent(input->stop);
		(void)SetEvent(input->idle);
	}

	ExitThread(0);
	return 0;
}

static void shadow_client_input_thread_stop(SHADOW_INPUT_THREAD* input)
{
	WINPR_ASSERT(input);

	if (input->thread)
	{
		input->quit = TRUE;
		(void)SetEvent(input->go);
		(void)WaitForSingleObject(input->thread, INFINITE);
		(void)CloseHandle(input->thread);
		input->thread = nullptr;
	}
	if (input->go)
		(void)CloseHandle(input->go);
	if (input->stop)
		(void)CloseHandle(input->stop);
	if (input->idle)
		(void)CloseHandle(input->idle);
	input->go = input->stop = input->idle = nullptr;
}

WINPR_ATTR_NODISCARD
static BOOL shadow_client_input_thread_start(SHADOW_INPUT_THREAD* input, rdpShadowClient* client)
{
	WINPR_ASSERT(input);
	WINPR_ASSERT(client);

	input->client = client;
	/* manual reset: WinPR has no auto-reset events, the threads reset them themselves */
	input->go = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	input->stop = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	input->idle = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	if (input->go && input->stop && input->idle)
		input->thread = CreateThread(nullptr, 0, shadow_client_input_thread, input, 0, nullptr);
	if (!input->thread)
	{
		WLog_ERR(TAG, "Failed to start the input thread");
		shadow_client_input_thread_stop(input);
		return FALSE;
	}
	return TRUE;
}

/* At DEBUG under its own tag: when each encode began and ended and when its frame went out, so a
 * test can tell whether the input was read while a frame was encoded (the keys' own lines are
 * shadow.input's) */
static wLog* shadow_client_frames_log(void)
{
	static wLog* frames = nullptr;
	if (!frames)
		frames = WLog_Get(SERVER_TAG("shadow.frames"));
	return frames;
}

/* An encode's cost at DEBUG under shadow.frames, after its "encode ends": the wall time, this
 * thread's CPU time and its wait for a CPU (Linux), the time in the GFX sends, and the whole
 * process's CPU time meanwhile (the codec's own worker threads, the capture, the input thread).
 * The wall time less this thread's CPU and its wait for a CPU is the time it was blocked: on the
 * codec's workers, the network, a lock. The capture's cost is the subsystem's "capture timing". */
typedef struct
{
	BOOL on;
	UINT64 wallNs;
	UINT64 cpuNs;
	UINT64 runqueueNs;
	UINT64 processNs;
	BOOL haveThread;
	BOOL haveProcess;
} SHADOW_ENCODE_TIMING;

static void shadow_client_encode_timing_begin(rdpShadowClient* client, SHADOW_ENCODE_TIMING* t)
{
	WINPR_ASSERT(client);
	WINPR_ASSERT(client->encoder);
	WINPR_ASSERT(t);

	client->encoder->gfxSendNs = 0;
	t->on = WLog_IsLevelActive(shadow_client_frames_log(), WLOG_DEBUG);
	if (!t->on)
		return;
	t->haveThread = shadow_gfx_stats_thread_cpu(&t->cpuNs, &t->runqueueNs);
	t->haveProcess = shadow_gfx_stats_process_cpu(&t->processNs);
	t->wallNs = winpr_GetTickCount64NS();
}

static double shadow_client_ms(UINT64 ns)
{
	return (double)ns / 1000000.0;
}

static void shadow_client_encode_timing_end(rdpShadowClient* client, const SHADOW_ENCODE_TIMING* t)
{
	WINPR_ASSERT(client);
	WINPR_ASSERT(client->encoder);
	WINPR_ASSERT(t);

	if (!t->on)
		return;
	const UINT64 wall = winpr_GetTickCount64NS() - t->wallNs;
	UINT64 cpu = 0;
	UINT64 runqueue = UINT64_MAX;
	UINT64 process = 0;
	const BOOL haveThread = t->haveThread && shadow_gfx_stats_thread_cpu(&cpu, &runqueue);
	const BOOL haveProcess = t->haveProcess && shadow_gfx_stats_process_cpu(&process);
	cpu = (haveThread && (cpu >= t->cpuNs)) ? cpu - t->cpuNs : 0;
	const BOOL haveRunqueue =
	    haveThread && (runqueue != UINT64_MAX) && (t->runqueueNs != UINT64_MAX);
	runqueue = (haveRunqueue && (runqueue >= t->runqueueNs)) ? runqueue - t->runqueueNs : 0;
	process = (haveProcess && (process >= t->processNs)) ? process - t->processNs : 0;
	const UINT64 busy = cpu + runqueue;
	const UINT64 blocked = (haveThread && (wall > busy)) ? wall - busy : 0;

	char runqueueText[32] = "-";
	char blockedText[32] = "-";
	if (haveRunqueue)
	{
		(void)_snprintf(runqueueText, sizeof(runqueueText), "%.1f", shadow_client_ms(runqueue));
		(void)_snprintf(blockedText, sizeof(blockedText), "%.1f", shadow_client_ms(blocked));
	}
	char cpuText[32] = "-";
	if (haveThread)
		(void)_snprintf(cpuText, sizeof(cpuText), "%.1f", shadow_client_ms(cpu));
	char processText[32] = "-";
	if (haveProcess)
		(void)_snprintf(processText, sizeof(processText), "%.1f", shadow_client_ms(process));

	WLog_Print(shadow_client_frames_log(), WLOG_DEBUG,
	           "encode timing: wall %.1f ms, thread cpu %s ms, waiting for a cpu %s ms, "
	           "blocked %s ms, send %.1f ms, process cpu %s ms",
	           shadow_client_ms(wall), cpuText, runqueueText, blockedText,
	           shadow_client_ms(client->encoder->gfxSendNs), processText);
}

/* the connection goes to the input thread for an encode */
static void shadow_client_input_begin(SHADOW_INPUT_THREAD* input)
{
	WINPR_ASSERT(input);
	(void)ResetEvent(input->idle);
	(void)SetEvent(input->go);
}

/* and comes back; FALSE when the input thread found it gone */
WINPR_ATTR_NODISCARD
static BOOL shadow_client_input_end(SHADOW_INPUT_THREAD* input)
{
	WINPR_ASSERT(input);
	(void)SetEvent(input->stop);
	(void)WaitForSingleObject(input->idle, INFINITE);
	return !input->failed;
}

/* The picture a client encodes, copied out of the surface: the encoder reads the copy, so the
 * surface lock is held only for the copy and the subsystem goes on capturing during the encode. It
 * keeps the whole picture; each frame copies the rectangles that changed since the one before. */
typedef struct
{
	const rdpShadowSurface* surface; /* nullptr: the next frame copies the whole surface */
	BYTE* data;
	size_t size;
	UINT32 width;
	UINT32 height;
	UINT32 scanline;
	UINT32 format;
} SHADOW_FRAME_COPY;

static void shadow_client_frame_copy_free(SHADOW_FRAME_COPY* copy)
{
	WINPR_ASSERT(copy);
	winpr_aligned_free(copy->data);
	*copy = (SHADOW_FRAME_COPY){ 0 };
}

/* under surface->lock: the region's pixels into the copy, or all of them for a new surface */
WINPR_ATTR_NODISCARD
static BOOL shadow_client_frame_copy_take(SHADOW_FRAME_COPY* copy, const rdpShadowSurface* surface,
                                          const REGION16* region)
{
	WINPR_ASSERT(copy);
	WINPR_ASSERT(surface);
	WINPR_ASSERT(region);

	const size_t size = 1ull * surface->scanline * surface->height;
	if ((copy->surface != surface) || (copy->width != surface->width) ||
	    (copy->height != surface->height) || (copy->scanline != surface->scanline) ||
	    (copy->format != surface->format))
	{
		if (size > copy->size)
		{
			BYTE* data = (BYTE*)winpr_aligned_malloc(size, 32);
			if (!data)
				return FALSE;
			winpr_aligned_free(copy->data);
			copy->data = data;
			copy->size = size;
		}
		CopyMemory(copy->data, surface->data, size);
		copy->surface = surface;
		copy->width = surface->width;
		copy->height = surface->height;
		copy->scanline = surface->scanline;
		copy->format = surface->format;
		return TRUE;
	}

	const size_t bpp = FreeRDPGetBytesPerPixel(surface->format);
	UINT32 numRects = 0;
	const RECTANGLE_16* rects = region16_rects(region, &numRects);
	for (UINT32 i = 0; i < numRects; i++)
	{
		const RECTANGLE_16* r = &rects[i];
		const size_t offset = 1ull * r->top * surface->scanline + bpp * r->left;
		const size_t length = bpp * (r->right - r->left);
		for (UINT32 y = r->top; y < r->bottom; y++)
		{
			const size_t at = offset + 1ull * (y - r->top) * surface->scanline;
			CopyMemory(&copy->data[at], &surface->data[at], length);
		}
	}
	return TRUE;
}

/* One frame from the client's copy of the surface, nothing locked. invalidRegion is in the
 * surface's coordinates (the outputs take their parts of it); nXSrc .. nHeight are its extents,
 * moved by the sub rect as pSrcData is. */
WINPR_ATTR_NODISCARD
static BOOL shadow_client_send_copy(rdpShadowClient* client, SHADOW_GFX_STATUS* pStatus,
                                    const SHADOW_FRAME_COPY* copy, const REGION16* invalidRegion,
                                    BYTE* pSrcData, UINT32 nSrcStep, UINT32 SrcFormat, INT64 nXSrc,
                                    INT64 nYSrc, INT64 nWidth, INT64 nHeight)
{
	BOOL ret = TRUE;
	rdpSettings* settings = client->context.settings;
	WINPR_ASSERT(settings);
	WINPR_ASSERT(copy);
	WINPR_ASSERT(invalidRegion);

	// WLog_INFO(TAG, "shadow_client_send_surface_update: x: %" PRId64 " y: %" PRId64 " width: %"
	// PRId64 " height: %" PRId64 " right: %" PRId64 " bottom: %" PRId64, 	nXSrc, nYSrc, nWidth,
	// nHeight, nXSrc + nWidth, nYSrc + nHeight);

	if (freerdp_settings_get_bool(settings, FreeRDP_SupportGraphicsPipeline))
	{
		if (pStatus->gfxOpened && client->areGfxCapsReady)
		{
			/* Only codecs that need constant full-frame dimensions (SPS/PPS
			 * bind the resolution, AV1 the sequence header) must encode the
			 * whole desktop. rfx and progressive interpret nWidth/nHeight as
			 * source image dims with the cmd rect as the dirty region, and
			 * planar/uncompressed encode the cmd rect directly, so those may
			 * keep the dirty extents. */
			const RECTANGLE_16 damage = { .left = WINPR_ASSERTING_INT_CAST(UINT16, nXSrc),
				                          .top = WINPR_ASSERTING_INT_CAST(UINT16, nYSrc),
				                          .right = WINPR_ASSERTING_INT_CAST(UINT16, nXSrc + nWidth),
				                          .bottom =
				                              WINPR_ASSERTING_INT_CAST(UINT16, nYSrc + nHeight) };
			const BOOL fullframegfx =
#if defined(WITH_GFX_AV1)
			    shadow_client_av1_enabled(client) ||
#endif
			    freerdp_settings_get_bool(settings, FreeRDP_GfxH264) ||
			    freerdp_settings_get_bool(settings, FreeRDP_GfxAVC444) ||
			    freerdp_settings_get_bool(settings, FreeRDP_GfxAVC444v2) ||
			    (freerdp_settings_get_bool(settings, FreeRDP_RemoteFxCodec) &&
			     (freerdp_settings_get_uint32(settings, FreeRDP_RemoteFxCodecId) != 0)) ||
			    freerdp_settings_get_bool(settings, FreeRDP_GfxProgressive);
			if (fullframegfx)
			{
				nWidth = freerdp_settings_get_uint32(settings, FreeRDP_DesktopWidth);
				nHeight = freerdp_settings_get_uint32(settings, FreeRDP_DesktopHeight);
			}

			/* Create primary surface if have not */
			if (!pStatus->gfxSurfaceCreated)
			{
				/* Only init surface when we have h264 supported */
				if (!shadow_client_rdpgfx_reset_graphic(client))
					return FALSE;

				if (!shadow_client_rdpgfx_new_surface(client))
					return FALSE;

				pStatus->gfxSurfaceCreated = TRUE;
			}

			if (client->encoder && (client->encoder->outputCount > 1))
				return shadow_client_send_outputs_gfx(client, copy->data, copy->scanline,
				                                      copy->format, invalidRegion, fullframegfx);

			WINPR_ASSERT(nWidth >= 0);
			WINPR_ASSERT(nWidth <= UINT16_MAX);
			WINPR_ASSERT(nHeight >= 0);
			WINPR_ASSERT(nHeight <= UINT16_MAX);
			/* the damage region in the client surface's coordinates (a shared sub
			 * rectangle starts at the surface's origin) */
			const rdpShadowServer* server = client->server;
			WINPR_ASSERT(server);
			const SHADOW_AV_DAMAGE avDamage = {
				.region = invalidRegion,
				.dx = server->shareSubRect ? server->subRect.left : 0,
				.dy = server->shareSubRect ? server->subRect.top : 0
			};
			ret = shadow_client_send_surface_gfx(
			    client, pSrcData, nSrcStep, SrcFormat, fullframegfx ? 0 : (UINT16)nXSrc,
			    fullframegfx ? 0 : (UINT16)nYSrc, (UINT16)nWidth, (UINT16)nHeight,
			    (UINT16)copy->width, (UINT16)copy->height, &damage, &avDamage);
		}
		else
		{
			ret = TRUE;
		}
	}
	else if (is_surface_command_supported(settings))
	{
		WINPR_ASSERT(nXSrc >= 0);
		WINPR_ASSERT(nXSrc <= UINT16_MAX);
		WINPR_ASSERT(nYSrc >= 0);
		WINPR_ASSERT(nYSrc <= UINT16_MAX);
		WINPR_ASSERT(nWidth >= 0);
		WINPR_ASSERT(nWidth <= UINT16_MAX);
		WINPR_ASSERT(nHeight >= 0);
		WINPR_ASSERT(nHeight <= UINT16_MAX);
		ret = shadow_client_send_surface_bits(client, pSrcData, nSrcStep, (UINT16)nXSrc,
		                                      (UINT16)nYSrc, (UINT16)nWidth, (UINT16)nHeight);
	}
	else
	{
		WINPR_ASSERT(nXSrc >= 0);
		WINPR_ASSERT(nXSrc <= UINT16_MAX);
		WINPR_ASSERT(nYSrc >= 0);
		WINPR_ASSERT(nYSrc <= UINT16_MAX);
		WINPR_ASSERT(nWidth >= 0);
		WINPR_ASSERT(nWidth <= UINT16_MAX);
		WINPR_ASSERT(nHeight >= 0);
		WINPR_ASSERT(nHeight <= UINT16_MAX);
		ret = shadow_client_send_bitmap_update(client, pSrcData, nSrcStep, (UINT16)nXSrc,
		                                       (UINT16)nYSrc, (UINT16)nWidth, (UINT16)nHeight);
	}

	return ret;
}

/**
 * Function description
 * Sends the surface as it is now: its changed rectangles go into the client's copy under the
 * surface lock, the update round in *round (if any) is taken, then the copy is encoded while the
 * input thread reads the connection.
 *
 * @return TRUE on success (or nothing need to be updated)
 */
WINPR_ATTR_NODISCARD
static BOOL shadow_client_send_surface_update(rdpShadowClient* client, SHADOW_GFX_STATUS* pStatus,
                                              SHADOW_FRAME_COPY* copy, SHADOW_INPUT_THREAD* input,
                                              void** round)
{
	BOOL ret = TRUE;
	BOOL locked = FALSE;
	INT64 nXSrc = 0;
	INT64 nYSrc = 0;
	INT64 nWidth = 0;
	INT64 nHeight = 0;
	rdpContext* context = (rdpContext*)client;
	rdpSettings* settings = nullptr;
	rdpShadowServer* server = nullptr;
	rdpShadowSurface* surface = nullptr;
	REGION16 invalidRegion;
	RECTANGLE_16 surfaceRect;
	const RECTANGLE_16* extents = nullptr;
	BYTE* pSrcData = nullptr;
	UINT32 nSrcStep = 0;
	UINT32 SrcFormat = 0;
	UINT32 numRects = 0;
	const RECTANGLE_16* rects = nullptr;

	if (!context || !pStatus || !copy || !input)
		return FALSE;

	settings = context->settings;
	server = client->server;

	if (!settings || !server)
		return FALSE;

	surface = client->inLobby ? server->lobby : server->surface;

	if (!surface)
		return FALSE;

#if defined(WITH_RDPEUDP_SERVER)
	/* Link saturated. Accumulate dirty regions for a later frame to avoid queuing stale images.
	 * Nothing is copied: the damage waits in the client's region, the round goes back with the
	 * caller. */
	FreeRDP_UdpSendState sendState = WINPR_C_ARRAY_INIT;
	sendState.size = sizeof(sendState);
	if (freerdp_peer_get_udp_send_state(context->peer, &sendState) && sendState.writeBlocked)
	{
		BOOL kept = TRUE;
		EnterCriticalSection(&surface->lock);
		EnterCriticalSection(&(client->lock));
		rects = region16_rects(&(surface->invalidRegion), &numRects);
		for (UINT32 index = 0; kept && (index < numRects); index++)
			kept = region16_union_rect(&(client->invalidRegion), &(client->invalidRegion),
			                           &rects[index]);
		LeaveCriticalSection(&(client->lock));
		LeaveCriticalSection(&surface->lock);
		return kept;
	}
#endif

	{
		EnterCriticalSection(&(client->lock));
		region16_init(&invalidRegion);

		const BOOL res = region16_copy(&invalidRegion, &(client->invalidRegion));
		region16_clear(&(client->invalidRegion));
		LeaveCriticalSection(&(client->lock));
		if (!res)
			goto out;
	}

	EnterCriticalSection(&surface->lock);
	locked = TRUE;
	rects = region16_rects(&(surface->invalidRegion), &numRects);

	for (UINT32 index = 0; index < numRects; index++)
	{
		if (!region16_union_rect(&invalidRegion, &invalidRegion, &rects[index]))
			goto out;
	}

	surfaceRect.left = 0;
	surfaceRect.top = 0;
	WINPR_ASSERT(surface->width <= UINT16_MAX);
	WINPR_ASSERT(surface->height <= UINT16_MAX);
	surfaceRect.right = (UINT16)surface->width;
	surfaceRect.bottom = (UINT16)surface->height;
	if (!region16_intersect_rect(&invalidRegion, &invalidRegion, &surfaceRect))
		goto out;

	if (server->shareSubRect)
	{
		if (!region16_intersect_rect(&invalidRegion, &invalidRegion, &(server->subRect)))
			goto out;
	}

	if (region16_is_empty(&invalidRegion))
	{
		/* No image region need to be updated. Success */
		goto out;
	}

	if (!shadow_client_frame_copy_take(copy, surface, &invalidRegion))
	{
		ret = FALSE;
		goto out;
	}

	extents = region16_extents(&invalidRegion);
	nXSrc = extents->left;
	nYSrc = extents->top;
	nWidth = extents->right - extents->left;
	nHeight = extents->bottom - extents->top;
	pSrcData = copy->data;
	nSrcStep = copy->scanline;
	SrcFormat = copy->format;

	/* Move to new pSrcData / nXSrc / nYSrc according to sub rect */
	if (server->shareSubRect)
	{
		INT32 subX = 0;
		INT32 subY = 0;
		subX = server->subRect.left;
		subY = server->subRect.top;
		nXSrc -= subX;
		nYSrc -= subY;
		WINPR_ASSERT(nXSrc >= 0);
		WINPR_ASSERT(nXSrc <= UINT16_MAX);
		WINPR_ASSERT(nYSrc >= 0);
		WINPR_ASSERT(nYSrc <= UINT16_MAX);
		pSrcData = &pSrcData[((UINT16)subY * nSrcStep) + ((UINT16)subX * 4U)];
	}

	LeaveCriticalSection(&surface->lock);
	locked = FALSE;

	/* the round is taken: from here the subsystem may change the surface again */
	if (round && *round)
	{
		(void)shadow_multiclient_consume(*round);
		*round = nullptr;
	}

	/* before the input thread takes the connection: a key it reads comes after this line */
	WLog_Print(shadow_client_frames_log(), WLOG_DEBUG, "encode begins");
	SHADOW_ENCODE_TIMING timing = WINPR_C_ARRAY_INIT;
	shadow_client_encode_timing_begin(client, &timing);
	shadow_client_input_begin(input);
	ret = shadow_client_send_copy(client, pStatus, copy, &invalidRegion, pSrcData, nSrcStep,
	                              SrcFormat, nXSrc, nYSrc, nWidth, nHeight);
	if (!shadow_client_input_end(input))
		ret = FALSE;
	/* the input thread gave the connection back: no key it reads comes after this line */
	WLog_Print(shadow_client_frames_log(), WLOG_DEBUG, "encode ends");
	shadow_client_encode_timing_end(client, &timing);

out:
	if (locked)
		LeaveCriticalSection(&surface->lock);
	region16_uninit(&invalidRegion);
	return ret;
}

/* A size change can go through the graphics pipeline once its surface exists */
WINPR_ATTR_NODISCARD
static BOOL shadow_client_gfx_can_reset(rdpShadowClient* client, const SHADOW_GFX_STATUS* pStatus)
{
	WINPR_ASSERT(client);
	WINPR_ASSERT(pStatus);

	return pStatus->gfxOpened && pStatus->gfxSurfaceCreated && client->areGfxCapsReady &&
	       client->rdpgfx &&
	       freerdp_settings_get_bool(client->context.settings, FreeRDP_SupportGraphicsPipeline);
}

/**
 * Function description
 * Resize a client that has the graphics pipeline with the [MS-RDPEGFX] Reset Graphics PDU: delete
 * the surface, Reset Graphics with the new size and monitors, then a new surface mapped to the
 * output. The client resizes its desktop on the Reset Graphics PDU, so there is no
 * Deactivate All and no reactivation: nothing else (pointer, sound, input) is held, and every
 * frame after this is for the new size, on the new surface.
 *
 * @return TRUE on success
 */
WINPR_ATTR_NODISCARD
static BOOL shadow_client_gfx_resize(rdpShadowClient* client, SHADOW_GFX_STATUS* pStatus)
{
	WINPR_ASSERT(client);
	WINPR_ASSERT(pStatus);
	WINPR_ASSERT(client->server);
	WINPR_ASSERT(client->server->surface);

	rdpSettings* settings = client->context.settings;
	WINPR_ASSERT(settings);

	RECTANGLE_16 viewport = {
		.left = 0,
		.top = 0,
		.right = WINPR_ASSERTING_INT_CAST(UINT16, client->server->surface->width),
		.bottom = WINPR_ASSERTING_INT_CAST(UINT16, client->server->surface->height)
	};
	if (client->server->shareSubRect)
	{
		if (!rectangles_intersection(&viewport, &(client->server->subRect), &viewport))
			return FALSE;
	}
	const UINT32 width = viewport.right - viewport.left;
	const UINT32 height = viewport.bottom - viewport.top;

	if (!shadow_client_rdpgfx_release_surface(client))
		return FALSE;
	pStatus->gfxSurfaceCreated = FALSE;

	if (!freerdp_settings_set_uint32(settings, FreeRDP_DesktopWidth, width))
		return FALSE;
	if (!freerdp_settings_set_uint32(settings, FreeRDP_DesktopHeight, height))
		return FALSE;

	if (!shadow_client_rdpgfx_reset_graphic(client))
		return FALSE;
	if (!shadow_client_rdpgfx_new_surface(client))
		return FALSE;
	pStatus->gfxSurfaceCreated = TRUE;

	/* the codecs are sized for the old surface, the next frame is a whole one */
	if (shadow_encoder_reset(client->encoder) < 0)
	{
		WLog_ERR(TAG, "Failed to reset encoder");
		return FALSE;
	}

	EnterCriticalSection(&(client->lock));
	region16_clear(&(client->invalidRegion));
	LeaveCriticalSection(&(client->lock));
	shadow_client_mark_invalid(client, 0, nullptr);

	WLog_INFO(TAG, "Client %s resized to %" PRIu32 "x%" PRIu32 " by Reset Graphics",
	          client->context.peer->hostname, width, height);
	return TRUE;
}

/**
 * Function description
 * Notify client for resize. The new desktop width/height
 * should have already been updated in rdpSettings.
 *
 * @return TRUE on success
 */
WINPR_ATTR_NODISCARD
static BOOL shadow_client_send_resize(rdpShadowClient* client, SHADOW_GFX_STATUS* pStatus)
{
	rdpContext* context = (rdpContext*)client;
	rdpSettings* settings = nullptr;
	freerdp_peer* peer = nullptr;

	if (!context || !pStatus)
		return FALSE;

	peer = context->peer;
	settings = context->settings;

	if (!peer || !settings)
		return FALSE;

	/**
	 * Unset client activated flag to avoid sending update message during
	 * resize. DesktopResize will reactive the client and
	 * shadow_client_activate would be invoked later.
	 */
	client->activated = FALSE;

	/* Close Gfx surfaces */
	if (pStatus->gfxSurfaceCreated)
	{
		if (!shadow_client_rdpgfx_release_surface(client))
			return FALSE;

		pStatus->gfxSurfaceCreated = FALSE;
	}

	/* Send Resize */
	if (!shadow_send_desktop_resize(client))
		return FALSE;
	shadow_reset_desktop_resize(client);

	/* Clear my invalidRegion. shadow_client_activate refreshes fullscreen */
	EnterCriticalSection(&(client->lock));
	region16_clear(&(client->invalidRegion));
	LeaveCriticalSection(&(client->lock));
	return TRUE;
}

/**
 * Function description
 * Mark invalid region for client
 *
 * @return TRUE on success
 */
WINPR_ATTR_NODISCARD
static BOOL shadow_client_surface_update(rdpShadowClient* client, REGION16* region)
{
	UINT32 numRects = 0;
	const RECTANGLE_16* rects = nullptr;
	rects = region16_rects(region, &numRects);
	shadow_client_mark_invalid(client, numRects, rects);
	return TRUE;
}

/**
 * Function description
 * Only union invalid region from server surface
 *
 * @return TRUE on success
 */
WINPR_ATTR_NODISCARD
static inline BOOL shadow_client_no_surface_update(rdpShadowClient* client,
                                                   SHADOW_GFX_STATUS* pStatus)
{
	rdpShadowServer* server = nullptr;
	rdpShadowSurface* surface = nullptr;
	WINPR_UNUSED(pStatus);
	WINPR_ASSERT(client);
	server = client->server;
	WINPR_ASSERT(server);
	surface = client->inLobby ? server->lobby : server->surface;
	EnterCriticalSection(&surface->lock);
	const BOOL rc = shadow_client_surface_update(client, &(surface->invalidRegion));
	LeaveCriticalSection(&surface->lock);
	return rc;
}

WINPR_ATTR_NODISCARD
static int shadow_client_subsystem_process_message(rdpShadowClient* client, wMessage* message)
{
	rdpContext* context = (rdpContext*)client;

	WINPR_ASSERT(message);
	WINPR_ASSERT(context);

	rdpUpdate* update = context->update;
	WINPR_ASSERT(update);

	/* FIXME: the pointer updates appear to be broken when used with bulk compression and mstsc */

	switch (message->id)
	{
		case SHADOW_MSG_OUT_POINTER_POSITION_UPDATE_ID:
		{
			POINTER_POSITION_UPDATE pointerPosition;
			const SHADOW_MSG_OUT_POINTER_POSITION_UPDATE* msg =
			    (const SHADOW_MSG_OUT_POINTER_POSITION_UPDATE*)message->wParam;
			pointerPosition.xPos = msg->xPos;
			pointerPosition.yPos = msg->yPos;

			WINPR_ASSERT(client->server);
			if (client->server->shareSubRect)
			{
				pointerPosition.xPos -= client->server->subRect.left;
				pointerPosition.yPos -= client->server->subRect.top;
			}

			if (client->activated)
			{
				if ((msg->xPos != client->pointerX) || (msg->yPos != client->pointerY))
				{
					WINPR_ASSERT(update->pointer);
					if (!IFCALLRESULT(TRUE, update->pointer->PointerPosition, context,
					                  &pointerPosition))
						return -1;
					client->pointerX = msg->xPos;
					client->pointerY = msg->yPos;
				}
			}

			break;
		}

		case SHADOW_MSG_OUT_POINTER_ALPHA_UPDATE_ID:
		{
			POINTER_NEW_UPDATE pointerNew = WINPR_C_ARRAY_INIT;
			POINTER_COLOR_UPDATE* pointerColor = WINPR_C_ARRAY_INIT;
			POINTER_CACHED_UPDATE pointerCached = WINPR_C_ARRAY_INIT;
			const SHADOW_MSG_OUT_POINTER_ALPHA_UPDATE* msg =
			    (const SHADOW_MSG_OUT_POINTER_ALPHA_UPDATE*)message->wParam;

			WINPR_ASSERT(msg);
			pointerNew.xorBpp = 24;
			pointerColor = &(pointerNew.colorPtrAttr);
			pointerColor->cacheIndex = 0;
			pointerColor->hotSpotX = WINPR_ASSERTING_INT_CAST(UINT16, msg->xHot);
			pointerColor->hotSpotY = WINPR_ASSERTING_INT_CAST(UINT16, msg->yHot);
			pointerColor->width = WINPR_ASSERTING_INT_CAST(UINT16, msg->width);
			pointerColor->height = WINPR_ASSERTING_INT_CAST(UINT16, msg->height);
			pointerColor->lengthAndMask = WINPR_ASSERTING_INT_CAST(UINT16, msg->lengthAndMask);
			pointerColor->lengthXorMask = WINPR_ASSERTING_INT_CAST(UINT16, msg->lengthXorMask);
			pointerColor->xorMaskData = msg->xorMaskData;
			pointerColor->andMaskData = msg->andMaskData;
			pointerCached.cacheIndex = pointerColor->cacheIndex;

			if (client->activated)
			{
				if (client->server->ShowMouseCursor)
				{
					if (!IFCALLRESULT(TRUE, update->pointer->PointerNew, context, &pointerNew))
						return -1;
					if (!IFCALLRESULT(TRUE, update->pointer->PointerCached, context,
					                  &pointerCached))
						return -1;
				}
				else
				{
					POINTER_SYSTEM_UPDATE pointer_system = WINPR_C_ARRAY_INIT;
					pointer_system.type = SYSPTR_DEFAULT;
					if (!IFCALLRESULT(TRUE, update->pointer->PointerSystem, context,
					                  &pointer_system))
						return -1;
				}
			}

			break;
		}

		case SHADOW_MSG_OUT_AUDIO_OUT_SAMPLES_ID:
		{
			const SHADOW_MSG_OUT_AUDIO_OUT_SAMPLES* msg =
			    (const SHADOW_MSG_OUT_AUDIO_OUT_SAMPLES*)message->wParam;

			WINPR_ASSERT(msg);

			/* Samples that arrive before the client agreed on a format (or when it
			 * agreed on none) are dropped */
			if (client->activated && client->rdpsnd)
			{
				rdpsnd_server_context_lock(client->rdpsnd);
				if (client->rdpsnd->Activated &&
				    (client->rdpsnd->selected_client_format < client->rdpsnd->num_client_formats))
				{
					client->rdpsnd->src_format = msg->audio_format;

					const UINT error =
					    IFCALLRESULT(CHANNEL_RC_OK, client->rdpsnd->SendSamples, client->rdpsnd,
					                 msg->buf, msg->nFrames, msg->wTimestamp);
					if (CHANNEL_RC_OK != error)
					{
						shadow_client_free_queued_message(message);
						rdpsnd_server_context_unlock(client->rdpsnd);
						return -1;
					}
				}
				rdpsnd_server_context_unlock(client->rdpsnd);
			}

			break;
		}

		case SHADOW_MSG_OUT_AUDIO_OUT_VOLUME_ID:
		{
			const SHADOW_MSG_OUT_AUDIO_OUT_VOLUME* msg =
			    (const SHADOW_MSG_OUT_AUDIO_OUT_VOLUME*)message->wParam;

			if (client->activated && client->rdpsnd && client->rdpsnd->Activated)
			{
				const UINT error = IFCALLRESULT(CHANNEL_RC_OK, client->rdpsnd->SetVolume,
				                                client->rdpsnd, msg->left, msg->right);
				if (CHANNEL_RC_OK != error)
				{
					shadow_client_free_queued_message(message);
					return -1;
				}
			}

			break;
		}

		default:
			WLog_ERR(TAG, "Unknown message id: %" PRIu32 "", message->id);
			break;
	}

	shadow_client_free_queued_message(message);
	return 1;
}

/* Puts the queued channel data on the wire. The client thread and the sound thread both do it,
 * one at a time, so that the chunks of a channel keep their order. Only the client thread opens
 * channels (autoOpen). While a resize reactivation is in flight the data stays queued: it goes
 * once the client is active again (shadow_client_activate). */
WINPR_ATTR_NODISCARD
static BOOL shadow_client_drain_channels(rdpShadowClient* client, BOOL autoOpen)
{
	WINPR_ASSERT(client);

	EnterCriticalSection(&client->vcmLock);
	const BOOL rc = client->channelsHeld ||
	                WTSVirtualChannelManagerCheckFileDescriptorEx(client->vcm, autoOpen);
	LeaveCriticalSection(&client->vcmLock);
	return rc;
}

/* Sends the sound samples and volume as they come. On the client thread they waited for every
 * frame to be encoded first (40 to 120 ms a frame with AV2, its key frames 500 to 800 ms), and
 * the client ran dry: the sound crackled. */
static DWORD WINAPI shadow_client_sound_thread(LPVOID arg)
{
	rdpShadowClient* client = (rdpShadowClient*)arg;
	WINPR_ASSERT(client);
	wMessageQueue* queue = client->SoundQueue;
	WINPR_ASSERT(queue);
	BOOL warned = FALSE;
	BOOL broken = FALSE;

	while (MessageQueue_Wait(queue))
	{
		wMessage message = WINPR_C_ARRAY_INIT;
		BOOL quit = FALSE;
		BOOL queued = FALSE;

		while (MessageQueue_Peek(queue, &message, TRUE))
		{
			if (message.id == WMQ_QUIT)
			{
				quit = TRUE;
				break;
			}

			/* the connection is gone: drop the sound, the client thread ends the client */
			if (broken)
			{
				shadow_client_free_queued_message(&message);
				continue;
			}

			/* frees the message */
			const int rc = shadow_client_subsystem_process_message(client, &message);
			if ((rc < 0) && !warned)
			{
				warned = TRUE;
				WLog_WARN(TAG, "sound: the samples or the volume could not be sent");
			}
			queued = TRUE;
		}

		/* A failed drain means the connection is gone. Draining on held the channel lock and
		 * wrote every chunk again into the dead transport, and the client thread waited for
		 * the lock instead of ending the client. */
		if (queued && !broken && !shadow_client_drain_channels(client, FALSE))
		{
			broken = TRUE;
			WLog_DBG(TAG, "sound: the channel data was not sent, no more sound for this client");
		}

		if (quit)
			break;
	}

	ExitThread(0);
	return 0;
}

static void shadow_client_sound_thread_stop(rdpShadowClient* client)
{
	WINPR_ASSERT(client);

	if (!client->soundThread)
		return;

	/* fails only without memory; the thread uses the channels, so it must be gone anyway */
	if (!MessageQueue_PostQuit(client->SoundQueue, 0))
		WLog_ERR(TAG, "sound: cannot ask the sound thread to stop");
	(void)WaitForSingleObject(client->soundThread, INFINITE);
	(void)CloseHandle(client->soundThread);
	client->soundThread = nullptr;
}

/* A client that has never acknowledged a frame (and did not suspend the acknowledgements) still
 * gets one frame this often, so it is not frozen. A client that acknowledges is held at the limit:
 * one that stops reading for longer than TcpAckTimeout (9 s) is disconnected by TCP anyway. */
#define SHADOW_GFX_ACK_STALL_MS 2000u

/* GFX flow control: TRUE when this round's frame must wait. The server sent every damaged frame
 * however far the client was behind, and on a slow link the frames queued up in TCP for seconds:
 * the client showed old pictures, the sound and the pointer came late. Like xrdp, at most
 * maxInFlight frames go out without an acknowledgement; the damage of the rounds in between
 * waits in the client's region and goes out in one frame when an acknowledgement comes. */
#if defined(WITH_RDPEUDP_SERVER)
/* More than one round trip of data waits in the UDP tunnel's own queue, beyond what its
 * congestion window lets out: a new frame would only wait behind it, so the round's damage is
 * held as for a client behind on its acknowledgements (one flow control, the frames in flight's)
 * and goes out merged once the queue is down. The tunnel's acknowledgements are frames' too, so
 * the window sees a slow tunnel later; this sees it at once. Below SHADOW_UDP_QUEUE_MIN nothing
 * is held: one frame of a changed screen may be that big by itself. */
#define SHADOW_UDP_QUEUE_MIN (64u * 1024u)

WINPR_ATTR_NODISCARD
static BOOL shadow_client_udp_queue_over(rdpShadowClient* client)
{
	FreeRDP_UdpSendState state = WINPR_C_ARRAY_INIT;
	state.size = sizeof(state);
	if (!freerdp_peer_get_udp_send_state(client->context.peer, &state) ||
	    (state.size < sizeof(state)) || (state.rateBytesPerSecond == 0) || (state.rttMs == 0))
		return FALSE;
	const UINT64 roundTrip = state.rateBytesPerSecond * state.rttMs / 1000u;
	return state.queuedBytes > MAX(roundTrip, SHADOW_UDP_QUEUE_MIN);
}
#endif

/* before its first acknowledgement a client held for its bytes gets a frame after this long:
 * the first frame alone may take seconds on a slow link */
#define SHADOW_GFX_BYTES_FIRST_ACK_MS 10000u
/* while the byte control holds frames: a line every 5 s */
#define SHADOW_GFX_BYTES_LOG_MS 5000u

static void shadow_client_gfx_bytes_log(rdpShadowEncoder* encoder, UINT64 tickNs)
{
	const UINT64 now = tickNs / 1000000ull;
	if (!encoder->bytesHeld || (now - encoder->bytesLogTick < SHADOW_GFX_BYTES_LOG_MS))
		return;
	encoder->bytesLogTick = now;
	WLog_INFO(TAG,
	          "gfx: paced by bytes: %" PRIu64 " KB not acknowledged, the next frame ~%" PRIu32
	          " KB, budget %" PRIu64 " KB (%" PRIu32 " ms of %" PRIu64 " kbit/s)",
	          encoder->bytes.unacked / 1000u, encoder->bytes.lastBytes / 1000u,
	          shadow_gfx_bytes_budget(&encoder->bytes) / 1000u, encoder->bytes.queueMs,
	          shadow_gfx_bytes_rate(&encoder->bytes) * 8u / 1000u);
}

WINPR_ATTR_NODISCARD
static BOOL shadow_client_gfx_must_wait(rdpShadowClient* client, const SHADOW_GFX_STATUS* status)
{
	WINPR_ASSERT(client);
	WINPR_ASSERT(status);
	rdpShadowEncoder* encoder = client->encoder;
	WINPR_ASSERT(encoder);

	encoder->udpQueueHeld = FALSE;
	if ((encoder->maxInFlight == 0) || !status->gfxOpened || !client->areGfxCapsReady ||
	    !freerdp_settings_get_bool(client->context.settings, FreeRDP_SupportGraphicsPipeline))
		return FALSE;

	/* 0 when the client suspended its acknowledgements */
	const UINT32 inFlight = shadow_encoder_inflight_frames(encoder);
	encoder->gfxStats.maxInFlight = MAX(encoder->gfxStats.maxInFlight, inFlight);
	encoder->inFlightPeak = MAX(encoder->inFlightPeak, inFlight);
#if defined(WITH_RDPEUDP_SERVER)
	/* after the peaks: the window's sizing (shadow_gfx_window_next) still sees a second held
	 * for the tunnel as one whose frames were out */
	if (shadow_client_udp_queue_over(client))
	{
		encoder->udpQueueHeld = TRUE;
		return TRUE;
	}
#endif
	/* the bytes in flight (shadow_gfx_bytes.h), unless the client suspended its
	 * acknowledgements: then nothing comes back to count them down */
	const UINT64 tickNs = winpr_GetTickCount64NS();
	encoder->bytesHeld = (encoder->queueDepth != SUSPEND_FRAME_ACKNOWLEDGEMENT) &&
	                     !shadow_gfx_bytes_may_send(&encoder->bytes, tickNs);
	if (encoder->bytesHeld)
	{
		encoder->bytesHeldTick = GetTickCount64();
		shadow_quality_held(&encoder->quality, tickNs);
	}
	shadow_client_gfx_bytes_log(encoder, tickNs);
	if ((inFlight < encoder->maxInFlight) && !encoder->bytesHeld)
		return FALSE;

	const UINT64 now = GetTickCount64();
	/* a client that never acknowledges still gets a frame now and then; held for its bytes
	 * before its first acknowledgement, the first frame's own time on the link comes first */
	const UINT64 stallMs =
	    encoder->bytesHeld ? SHADOW_GFX_BYTES_FIRST_ACK_MS : SHADOW_GFX_ACK_STALL_MS;
	if (!encoder->everAcked && (now - encoder->lastAckTick >= stallMs))
	{
		if (!encoder->warnedNoAck)
		{
			encoder->warnedNoAck = TRUE;
			WLog_WARN(TAG,
			          "gfx: the client acknowledges no frame, one frame every %u ms (%" PRIu32
			          " in flight)",
			          SHADOW_GFX_ACK_STALL_MS, inFlight);
		}
		/* the next one after another stall period */
		encoder->lastAckTick = now;
		return FALSE;
	}
	return TRUE;
}

/* AV1's and AV2's bit rate follows the link, changed in place (no key frame): down at once, up
 * slowly after quiet seconds, never above what the server was given. The link's rate is the UDP
 * tunnel's (what its congestion window carries) where there is one; else (TCP, QUIC, a relay) the
 * capacity the frames showed (shadow_quality.h) while the byte pacer paces, and once it no longer
 * does the given rate comes back step by step. Only for a target the server was given (a bit rate
 * mode: VBR, CBR, CQ); a quality (0, Q, fixed qp) keeps its quality and the frames wait instead
 * (T2a-1). It runs on the client thread, between two encodes, never beside one: the codecs'
 * contexts are this thread's alone. */
#define SHADOW_LINK_STEP_MS 2000u
#define SHADOW_LINK_QUIET_MS 4000u

/* The sound on a slow link: the hosts offer Opus at 96 kbit/s, half of a 190 kbit/s link; at
 * 32 kbit/s Opus still carries speech and music well. Below 1 Mbit/s it steps down, back up above
 * 1.5 Mbit/s (no flapping in between). Only an encoder that takes a rate in place changes. */
#define SHADOW_SOUND_SLOW_BPS 32000u
#define SHADOW_SOUND_SLOW_BELOW 125000u /* bytes per second: 1 Mbit/s */
#define SHADOW_SOUND_FAST_ABOVE 187500u /* 1.5 Mbit/s */

static void shadow_client_follow_link_sound(rdpShadowClient* client, UINT64 rate)
{
	rdpShadowEncoder* encoder = client->encoder;
	if (!client->rdpsnd || !client->rdpsnd->Activated)
		return;
	UINT32 next = encoder->soundBitRate;
	if (rate < SHADOW_SOUND_SLOW_BELOW)
		next = SHADOW_SOUND_SLOW_BPS;
	else if (rate > SHADOW_SOUND_FAST_ABOVE)
		next = 0;
	if (next == encoder->soundBitRate)
		return;
	if (!rdpsnd_server_set_bitrate(client->rdpsnd, next))
		return;
	encoder->soundBitRate = next;
	WLog_INFO(TAG, "sound: %s for a link of %" PRIu64 " kbit/s",
	          next ? "Opus at 32 kbit/s" : "the format's bit rate again", rate * 8u / 1000u);
}

static void shadow_client_follow_link(rdpShadowClient* client)
{
	rdpShadowEncoder* encoder = client->encoder;
	const rdpShadowServer* server = client->server;
	if (!encoder || !server)
		return;
	const UINT64 now = GetTickCount64();
	if (now - encoder->linkStepTick < SHADOW_LINK_STEP_MS)
		return;
	encoder->linkStepTick = now;

	UINT64 rate = 0;
	BOOL quiet = FALSE;
#if defined(WITH_RDPEUDP_SERVER)
	FreeRDP_UdpSendState state = WINPR_C_ARRAY_INIT;
	state.size = sizeof(state);
	if (freerdp_peer_get_udp_send_state(client->context.peer, &state) &&
	    (state.size >= sizeof(state)) && (state.rateBytesPerSecond > 0))
	{
		rate = state.rateBytesPerSecond;
		quiet = (now - encoder->udpHeldTick) >= SHADOW_LINK_QUIET_MS;
	}
#endif
	if (rate == 0)
	{
		const UINT64 nowNs = winpr_GetTickCount64NS();
		quiet = (now - encoder->bytesHeldTick) >= SHADOW_LINK_QUIET_MS;
		if (shadow_gfx_bytes_paced(&encoder->bytes, nowNs))
			rate = shadow_quality_capacity(&encoder->quality, nowNs);
		/* not paced (or nothing known): the given rate, back up a step at a time */
		if (rate == 0)
		{
			rate = 1000ull * UINT32_MAX; /* "no limit": x64 in kbit/s still fits */
			quiet = TRUE;
		}
	}
	shadow_client_follow_link_sound(client, rate);

#if defined(WITH_GFX_AV1)
	if (encoder->av1 && (server->AV1BitRate > 0) && (server->AV1RateControlMode != FREERDP_AV1_Q))
	{
		const UINT32 next =
		    shadow_encoder_link_kbps_next(server->AV1BitRate, encoder->av1LiveKbps, rate, quiet);
		if ((next > 0) && freerdp_av1_context_set_option(
		                      encoder->av1, FREERDP_AV1_CONTEXT_OPTION_BITRATE_LIVE, next))
		{
			encoder->av1LiveKbps = next;
			encoder->gfxStats.liveKbps = next;
		}
	}
#endif
#if defined(WITH_GFX_AV2)
	if (encoder->av2 && (server->AV2BitRate > 0) && (server->AV2RateControlMode != FREERDP_AV2_Q))
	{
		const UINT32 next =
		    shadow_encoder_link_kbps_next(server->AV2BitRate, encoder->av2LiveKbps, rate, quiet);
		if ((next > 0) && freerdp_av2_context_set_option(
		                      encoder->av2, FREERDP_AV2_CONTEXT_OPTION_BITRATE_LIVE, next))
		{
			encoder->av2LiveKbps = next;
			encoder->gfxStats.liveKbps = next;
		}
	}
#endif
#if !defined(WITH_GFX_AV1) && !defined(WITH_GFX_AV2)
	WINPR_UNUSED(server);
	WINPR_UNUSED(quiet);
	WINPR_UNUSED(rate);
#endif
}

/* What this client's frames did (shadow_gfx_stats.h), counted always, period by period (the
 * counters a client's overlay can be sent). The line is written when asked for
 * (rdpShadowServer::statsPeriod, /gfx-stats-period) or when its logger is at DEBUG or TRACE. */
static void shadow_client_gfx_stats(rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	rdpShadowEncoder* encoder = client->encoder;
	WINPR_ASSERT(encoder);

	const UINT32 seconds = client->server ? client->server->statsPeriod : 0;
	const UINT64 periodMs = 1000ull * ((seconds > 0) ? seconds : SHADOW_GFX_STATS_DEFAULT_SECONDS);
	const UINT64 now = GetTickCount64();
	/* every pass, not once a period: the encoder is named at its first picture, as the codecs'
	 * own lines were (a short session may end before its first period) */
	shadow_encoder_info_check(client);
	if (now - encoder->statsLogged < periodMs)
		return;
	if ((encoder->statsLogged != 0) && ((seconds > 0) || shadow_gfx_stats_debug()))
		shadow_gfx_stats_write(&encoder->gfxStats, encoder->maxInFlight,
		                       encoder->queueDepth == SUSPEND_FRAME_ACKNOWLEDGEMENT,
		                       now - encoder->statsLogged);
	const BOOL toSocket = client->server && client->server->statsIpc;
#if defined(CHANNEL_ASTATS_SERVER)
	const BOOL toChannel = astats_server_context_is_open(encoder->astats);
#else
	const BOOL toChannel = FALSE;
#endif
	if ((encoder->statsLogged != 0) && (toSocket || toChannel))
	{
		SHADOW_GFX_VALUES values = WINPR_C_ARRAY_INIT;
		shadow_gfx_stats_values(&encoder->gfxStats, encoder->maxInFlight,
		                        now - encoder->statsLogged, encoder->lastAckframeId, &values);
		encoder->statsPeriods++;
		/* the whole process (every client, the capture), so a reader sees whether the server had
		 * the CPU it needed; the host's load beside it */
		UINT64 cpuNs = 0;
		if (shadow_gfx_stats_process_cpu(&cpuNs))
		{
			if ((encoder->statsCpuNs != 0) && (cpuNs >= encoder->statsCpuNs))
			{
				values.hasProcessCpu = TRUE;
				values.processCpuMs = (cpuNs - encoder->statsCpuNs) / 1000000ull;
			}
			encoder->statsCpuNs = cpuNs;
		}
		values.hasHostLoad = shadow_gfx_stats_host_load(&values.hostLoadX100);
		if (toSocket)
		{
			const UINT64 nowNs = winpr_GetTickCount64NS();
			const UINT64 nowMs = winpr_GetUnixTimeNS() / 1000000ull;
			SHADOW_GFX_PERIOD_INFO info = {
				.connectionId = encoder->connectionId,
				.peer = encoder->peer,
				.startedAt = encoder->startedAt,
				.connectedMs = encoder->connectedMs,
				.periods = encoder->statsPeriods,
				.timeMs = nowMs,
				.ns = nowNs,
				.acksSuspended = encoder->queueDepth == SUSPEND_FRAME_ACKNOWLEDGEMENT,
				.fps = encoder->fps,
				.maxFps = encoder->maxFps,
			};
			/* the client's cameras: one more period of theirs */
#if defined(WITH_SHADOW_CAMERA)
			char camera[3072] = WINPR_C_ARRAY_INIT;
			if (shadow_camera_client_stats_json(client, now, camera, sizeof(camera)))
				info.camera = camera;
			else
				WLog_DBG(TAG, "the camera's stats did not fit, left out");
#endif
			/* the channels' and QUIC's bytes: which one fills the link */
			char traffic[2048] = WINPR_C_ARRAY_INIT;
			EnterCriticalSection(&client->vcmLock);
			const BOOL haveTraffic =
			    WTSVirtualChannelManagerTrafficJson(client->vcm, traffic, sizeof(traffic));
			LeaveCriticalSection(&client->vcmLock);
			if (haveTraffic)
				info.traffic = traffic;
			else
				WLog_DBG(TAG, "the channels' traffic did not fit, left out");
			char object[8192] = WINPR_C_ARRAY_INIT;
			if (shadow_gfx_stats_json(&values, &info, object, sizeof(object)))
				shadow_stats_ipc_client_period(client->server->statsIpc, encoder->connectionId,
				                               object);
		}
#if defined(CHANNEL_ASTATS_SERVER)
		if (toChannel)
		{
			ASTATS_VALUE report[ASTATS_ID_LAST] = WINPR_C_ARRAY_INIT;
			const size_t count =
			    shadow_gfx_stats_report(&values, encoder->statsPeriods, report, ARRAYSIZE(report));
			EnterCriticalSection(&client->vcmLock);
			(void)astats_server_context_report(encoder->astats, report, count);
			LeaveCriticalSection(&client->vcmLock);
		}
#endif
	}
	shadow_gfx_stats_next_period(&encoder->gfxStats);
	encoder->statsLogged = now;
}

/* sends this round's frame; a frame that goes out after held rounds carries their damage. The
 * frame is the client's copy of the surface, encoded while the input thread reads the connection
 * (shadow_client_send_surface_update); *round, if any, is taken right after the copy. */
WINPR_ATTR_NODISCARD
static BOOL shadow_client_send_frame(rdpShadowClient* client, SHADOW_GFX_STATUS* status,
                                     SHADOW_FRAME_COPY* copy, SHADOW_INPUT_THREAD* input,
                                     void** round)
{
	WINPR_ASSERT(client);
	rdpShadowEncoder* encoder = client->encoder;
	WINPR_ASSERT(encoder);

	shadow_client_key_now(client);
	const UINT64 sent = encoder->gfxStats.sent;
	if (!shadow_client_send_surface_update(client, status, copy, input, round))
		return FALSE;
	/* when the frame went out (shadow_client_frames_log) */
	if (encoder->gfxStats.sent != sent)
		WLog_Print(shadow_client_frames_log(), WLOG_DEBUG, "frame sent");
	if (encoder->gfxHeld && (encoder->gfxStats.sent != sent))
	{
		encoder->gfxStats.merged++;
		/* a stall: held longer than SHADOW_GFX_STALL_RTTS round trips without a queue (the
		 * lowest acknowledgement delay of the last minute or two), counted to show how a real link
		 * fares */
		UINT64 baseNs = encoder->ackDelayMinNs;
		if ((encoder->ackDelayPrevMinNs != 0) &&
		    ((baseNs == 0) || (encoder->ackDelayPrevMinNs < baseNs)))
			baseNs = encoder->ackDelayPrevMinNs;
		const UINT64 stallMs =
		    MAX(SHADOW_GFX_STALL_MIN_MS, SHADOW_GFX_STALL_RTTS * baseNs / 1000000u);
		if ((encoder->heldSince != 0) && (GetTickCount64() - encoder->heldSince > stallMs))
			encoder->gfxStats.stalls++;
	}
	encoder->gfxHeld = FALSE;
	encoder->heldSince = 0;
	return TRUE;
}

/* The screen is still and some blocks went out coarser (shadow_quality.h): a frame that sharpens
 * as many as the link has room for, the same pixels again with lower offsets. It waits for the
 * pacer like any frame, and goes before nothing the user does: the next change comes first. */
WINPR_ATTR_NODISCARD
static BOOL shadow_client_quality_refine(rdpShadowClient* client, SHADOW_GFX_STATUS* status,
                                         SHADOW_FRAME_COPY* copy, SHADOW_INPUT_THREAD* input)
{
	WINPR_ASSERT(client);
	rdpShadowEncoder* main = client->encoder;
	WINPR_ASSERT(main);
	if (main->quality.frameMs == 0)
		return TRUE;
	SHADOW_QUALITY_GRID* grids[SHADOW_GFX_OUTPUTS_MAX] = WINPR_C_ARRAY_INIT;
	RECTANGLE_16 areas[SHADOW_GFX_OUTPUTS_MAX] = WINPR_C_ARRAY_INIT;
	const UINT32 n = shadow_client_quality_grids(client, grids, areas, FALSE);
	const UINT64 now = winpr_GetTickCount64NS();
	if (!shadow_quality_refine_due(&main->quality, grids, n, now) ||
	    shadow_client_gfx_must_wait(client, status))
		return TRUE;
	const UINT32 picked =
	    shadow_quality_refine_pick(&main->quality, grids, n, now, main->bytes.unacked);
	if (picked == 0)
		return TRUE;

	/* the picked blocks are the frame's damage */
	for (UINT32 gi = 0; gi < n; gi++)
	{
		const SHADOW_QUALITY_GRID* g = grids[gi];
		const UINT32 w = (UINT32)(areas[gi].right - areas[gi].left);
		const UINT32 h = (UINT32)(areas[gi].bottom - areas[gi].top);
		for (UINT32 i = 0; g->level && (i < g->cols * g->rows); i++)
		{
			if (g->next[i] == g->level[i])
				continue;
			RECTANGLE_16 r = shadow_quality_grid_rect(g, i, w, h);
			r.left += areas[gi].left;
			r.right += areas[gi].left;
			r.top += areas[gi].top;
			r.bottom += areas[gi].top;
			shadow_client_mark_invalid(client, 1, &r);
		}
	}
	main->refineRound = TRUE;
	main->roundBlocks = picked;
	const BOOL rc = shadow_client_send_frame(client, status, copy, input, nullptr);
	main->refineRound = FALSE;
	return rc;
}
/* TRUE when the client is gone (shadow_pacing_client_gone): its frames wait for acknowledgements
 * and nothing came from it for SHADOW_PACING_GONE_MS, on its connection (input, RTT answers) or as
 * a frame acknowledgement (which a UDP tunnel may carry). Logged once, with what was heard last. */
WINPR_ATTR_NODISCARD
static BOOL shadow_client_gone(rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	rdpShadowEncoder* encoder = client->encoder;
	if (!encoder)
		return FALSE;

	const UINT64 now = GetTickCount64();
	UINT64 inBytes = 0;
	if (!freerdp_get_stats(client->context.rdp, &inBytes, nullptr, nullptr, nullptr))
		return FALSE;
	if ((encoder->heardTick == 0) || (inBytes != encoder->heardBytes))
	{
		encoder->heardBytes = inBytes;
		encoder->heardTick = now;
	}
	const BOOL ackLast = encoder->lastAckTick > encoder->heardTick;
	const UINT64 heard = ackLast ? encoder->lastAckTick : encoder->heardTick;
	shadow_screens_heard(client, heard);
	const UINT32 inFlight = shadow_encoder_inflight_frames(encoder);
	if (!shadow_pacing_client_gone(now, heard, inFlight, client->suppressOutput,
	                               SHADOW_PACING_GONE_MS))
		return FALSE;

	WLog_WARN(TAG,
	          "Client %s (%s): nothing heard for %" PRIu64 " s (the last: %s), %" PRIu32
	          " frames in flight: disconnected (it can reconnect)",
	          client->context.peer ? client->context.peer->hostname : "?",
	          (client->sockfd >= 0) ? "TCP" : "QUIC", (now - heard) / 1000,
	          ackLast ? "a frame acknowledgement" : "data on its connection", inFlight);
	return TRUE;
}

/* Large static channel data (a clipboard picture) goes out here in bursts, one per turn of the
 * client's loop: sent whole, 17 MB on a slow link kept this thread from the client's input, the
 * pictures and the rounds for minutes. Not under vcmLock: only this thread sends it. */
typedef struct
{
	UINT32 window; /* the bytes that may be on the way, 0: none of this data yet */
	UINT64 nextMs; /* without marks: when the next one goes */
	UINT64 startMs;
	size_t sent; /* since startMs */
	UINT64 linkRate; /* shadow_large_link_rate(), bytes per second, 0: not read yet */
} SHADOW_LARGE_SEND;

static void shadow_client_large_ended(SHADOW_LARGE_SEND* large, const char* how)
{
	WINPR_ASSERT(large);
	if (large->sent > 0)
		WLog_INFO(TAG, "large channel data: %" PRIuz " bytes in %" PRIu64 " ms, %s", large->sent,
		          GetTickCount64() - large->startMs, how);
	large->sent = 0;
	large->window = 0;
}

/* what the link carries of the pictures while they fill it (shadow_gfx_bytes.h), else 0 */
WINPR_ATTR_NODISCARD
static UINT64 shadow_client_busy_rate(const rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	const rdpShadowEncoder* encoder = client->encoder;
	if (!encoder || !encoder->bytes.everAcked ||
	    !shadow_gfx_bytes_paced(&encoder->bytes, winpr_GetTickCount64NS()))
		return 0;
	return shadow_gfx_bytes_rate(&encoder->bytes);
}

WINPR_ATTR_NODISCARD
static BOOL shadow_client_send_large(rdpShadowClient* client, SHADOW_LARGE_SEND* large)
{
	WINPR_ASSERT(client);
	WINPR_ASSERT(large);

	if (!WTSVirtualChannelManagerLargeWaiting(client->vcm))
	{
		shadow_client_large_ended(large, "all sent");
		return TRUE;
	}
	if (!client->activated || client->channelsHeld ||
	    (freerdp_get_state(&client->context) != CONNECTION_STATE_ACTIVE))
		return TRUE;

	SHADOW_MARK_ANSWER answer = WINPR_C_ARRAY_INIT;
	UINT32 burst = SHADOW_LARGE_FIRST;
	const UINT64 now = GetTickCount64();
	const SHADOW_MARK_STATE state = shadow_client_autodetect_mark_state(client, &answer);
	switch (state)
	{
		case SHADOW_MARK_WAIT:
			return TRUE;
		case SHADOW_MARK_READY:
			if (large->window == 0)
				large->window = shadow_large_next(0, 0, 0, 0);
			else if (answer.bytes > 0)
			{
				if (large->linkRate == 0)
					large->linkRate = 125ull * shadow_client_autodetect_bandwidth(client);
				large->linkRate =
				    shadow_large_link_rate(large->linkRate, answer.tookMs, answer.latestMs);
				const UINT64 picturesRate = shadow_client_busy_rate(client);
				const UINT64 busyRate = (picturesRate > 0) ? MAX(picturesRate, large->linkRate) : 0;
				large->window =
				    shadow_large_next(answer.bytes, answer.tookMs,
				                      (busyRate > 0) ? answer.latestMs : answer.baseMs, busyRate);
			}
			burst = large->window / 2;
			break;
		default:
			if (now < large->nextMs)
				return TRUE;
			large->nextMs = now + SHADOW_LARGE_BLIND_MS;
			break;
	}

	size_t sent = 0;
	if (large->sent == 0)
		large->startMs = now;
	const BOOL ok = WTSVirtualChannelManagerSendLarge(client->vcm, burst, &sent);
	large->sent += sent;
	if (!ok)
		return FALSE;
	return (state != SHADOW_MARK_READY) || shadow_client_autodetect_mark(client, (UINT32)sent);
}

/* A session's encoders free hundreds of MB in small pieces (AV2 at 5120x1600), and glibc keeps
 * most of that in the arenas of the threads that are gone: the server stayed as large as its
 * largest sessions together. Other C libraries give it back by themselves. */
static void shadow_client_return_memory(void)
{
#if defined(__GLIBC__)
	const UINT64 start = winpr_GetTickCount64NS();
	const int given = malloc_trim(0);
	WLog_DBG(TAG, "freed memory given back to the system: %s, %" PRIu64 " us",
	         given ? "some" : "none", (winpr_GetTickCount64NS() - start) / 1000);
#endif
}

WINPR_ATTR_NODISCARD
static DWORD WINAPI shadow_client_thread(LPVOID arg)
{
	rdpShadowClient* client = (rdpShadowClient*)arg;
	BOOL rc = FALSE;
	DWORD status = 0;
	wMessage message = WINPR_C_ARRAY_INIT;
	wMessage pointerPositionMsg = WINPR_C_ARRAY_INIT;
	wMessage pointerAlphaMsg = WINPR_C_ARRAY_INIT;
	wMessage audioVolumeMsg = WINPR_C_ARRAY_INIT;
	HANDLE ChannelEvent = nullptr;
	void* UpdateSubscriber = nullptr;
	HANDLE UpdateEvent = nullptr;
	freerdp_peer* peer = nullptr;
	rdpContext* context = nullptr;
	rdpSettings* settings = nullptr;
	rdpShadowServer* server = nullptr;
	rdpShadowSubsystem* subsystem = nullptr;
	wMessageQueue* MsgQueue = nullptr;
	/* This should only be visited in client thread */
	SHADOW_GFX_STATUS gfxstatus = WINPR_C_ARRAY_INIT;
	SHADOW_INPUT_THREAD inputThread = WINPR_C_ARRAY_INIT;
	SHADOW_FRAME_COPY frameCopy = WINPR_C_ARRAY_INIT;
	SHADOW_LARGE_SEND large = WINPR_C_ARRAY_INIT;
	BOOL dispTried = FALSE;
#if defined(WITH_SHADOW_CAMERA)
	BOOL cameraTried = FALSE;
#endif
#if defined(WITH_SHADOW_USB)
	BOOL usbTried = FALSE;
#endif
	rdpUpdate* update = nullptr;

	WINPR_ASSERT(client);

	MsgQueue = client->MsgQueue;
	WINPR_ASSERT(MsgQueue);

	server = client->server;
	WINPR_ASSERT(server);
	subsystem = client->subsystem;
	context = (rdpContext*)client;
	peer = context->peer;
	WINPR_ASSERT(peer);
	WINPR_ASSERT(peer->context);

	settings = peer->context->settings;
	WINPR_ASSERT(settings);

	peer->Capabilities = shadow_client_capabilities;
	peer->PostConnect = shadow_client_post_connect;
	peer->Activate = shadow_client_activate;
	peer->Logon = shadow_client_logon;
	shadow_input_register_callbacks(peer->context->input);

#if defined(WITH_SHADOW_SESMAN_LIFE)
	shadow_sesman_life_take(client);
#endif
	rc = peer->Initialize(peer);
	if (!rc)
		goto out;

	update = peer->context->update;
	WINPR_ASSERT(update);

	update->RefreshRect = shadow_client_refresh_rect_pdu;
	update->SuppressOutput = shadow_client_suppress_output_pdu;
	update->SurfaceFrameAcknowledge = shadow_client_surface_frame_acknowledge;

	if ((!client->vcm) || (!subsystem->updateEvent))
		goto out;

	ChannelEvent = WTSVirtualChannelManagerGetEventHandle(client->vcm);
	WINPR_ASSERT(ChannelEvent);

	rc = freerdp_settings_set_bool(settings, FreeRDP_UnicodeInput, TRUE);
	WINPR_ASSERT(rc);
	rc = freerdp_settings_set_bool(settings, FreeRDP_HasHorizontalWheel, TRUE);
	WINPR_ASSERT(rc);
	rc = freerdp_settings_set_bool(settings, FreeRDP_HasExtendedMouseEvent, TRUE);
	WINPR_ASSERT(rc);
	rc = freerdp_settings_set_bool(settings, FreeRDP_SupportMonitorLayoutPdu, TRUE);
	WINPR_ASSERT(rc);

	client->soundThread = CreateThread(nullptr, 0, shadow_client_sound_thread, client, 0, nullptr);
	if (!client->soundThread)
	{
		WLog_ERR(TAG, "Failed to start the sound thread");
		goto fail;
	}

	if (!shadow_client_input_thread_start(&inputThread, client))
		goto fail;
	shadow_input_watch_start(client);

	while (1)
	{
		HANDLE events[MAXIMUM_WAIT_OBJECTS] = WINPR_C_ARRAY_INIT;
		DWORD nCount = 0;

		/* The subsystem and all other clients wait until every subscriber has
		 * consumed the current frame. Only subscribe once the connection sequence
		 * is done: peer->CheckFileDescriptor blocks this thread during the TLS
		 * and NLA handshake for as long as the (not yet authenticated) peer wants,
		 * and before activation there is nothing to send anyway. */
		if (!UpdateSubscriber && client->activated)
		{
			/* the desktop's: at a server that had none, another one than before the login */
			UpdateSubscriber = shadow_multiclient_get_subscriber(client->subsystem->updateEvent);

			if (!UpdateSubscriber)
				goto fail;

			UpdateEvent = shadow_multiclient_getevent(UpdateSubscriber);
			WINPR_ASSERT(UpdateEvent);
			/* idle: it reads only while this thread encodes */
			inputThread.subscriber = UpdateSubscriber;

			/* The full screen refresh requested by shadow_client_activate may
			 * already have been published without us, request it again */
			if (!shadow_client_refresh_request(client))
				goto fail;
		}

		if (UpdateEvent)
			events[nCount++] = UpdateEvent;
		{
			DWORD tmp = peer->GetEventHandles(peer, &events[nCount], 64 - nCount);

			if (tmp == 0)
			{
				WLog_ERR(TAG, "Failed to get FreeRDP transport event handles");
				goto fail;
			}

			nCount += tmp;
		}
		/* channel data held during a reactivation: its event would wake this loop for nothing */
		if (!client->channelsHeld)
			events[nCount++] = ChannelEvent;
		events[nCount++] = MessageQueue_Event(MsgQueue);

#if defined(CHANNEL_RDPGFX_SERVER)
		HANDLE gfxevent = rdpgfx_server_get_event_handle(client->rdpgfx);

		if (gfxevent)
			events[nCount++] = gfxevent;
#endif

		/* a frame that waits for an acknowledgement also goes out after a stall; one that came
		 * during the last encode goes now */
		DWORD timeout = MIN(client->encoder->gfxHeld ? 100 : INFINITE,
		                    shadow_client_autodetect_timeout(client));
		timeout = MIN(timeout, shadow_input_watch_timeout(client));
		/* With a UDP tunnel on offer the channel manager is checked every second: it moves
		 * the channels to the tunnel once it has waited long enough for the client's answers
		 * to their creation, and nothing signals that moment. */
		const BOOL udp = (freerdp_settings_get_uint32(settings, FreeRDP_MultitransportFlags) &
		                  SOFTSYNC_TCP_TO_UDP) != 0;
		if (udp && (timeout > 1000))
			timeout = 1000;
		/* With the stats socket on, the period goes out on time even when nothing else wakes
		 * the loop (a still desktop); without it the wait is as before. */
		if (client->activated)
			timeout = MIN(timeout,
			              shadow_gfx_stats_wait_ms(server->statsIpc != nullptr, server->statsPeriod,
			                                       client->encoder->statsLogged, GetTickCount64()));
		/* frames in flight: look at least every second whether the client is gone */
		if (client->activated && (shadow_encoder_inflight_frames(client->encoder) > 0))
			timeout = MIN(timeout, 1000);
		/* coarser blocks to sharpen once the screen is still */
		if (client->activated && (client->encoder->quality.frameMs > 0) &&
		    shadow_client_quality_coarse(client))
			timeout = MIN(timeout, SHADOW_QUALITY_REFINE_QUIET_MS);
		/* nothing wakes the loop for the next burst to a client that answers no mark */
		if (client->activated && WTSVirtualChannelManagerLargeWaiting(client->vcm))
			timeout = MIN(timeout, SHADOW_LARGE_TURN_MS);
		if (inputThread.updatePending)
			timeout = 0;
		if (client->loginBy != 0)
		{
			const UINT64 now = GetTickCount64();
			if (now >= client->loginBy)
			{
				WLog_INFO(TAG, "%s did not log in in time: its connection ends", peer->hostname);
				goto fail;
			}
			timeout = MIN(timeout, (DWORD)MIN(client->loginBy - now, 1000));
		}
		status = WaitForMultipleObjects(nCount, events, FALSE, timeout);

		if (status == WAIT_FAILED)
			goto fail;

		/* Rounds the subsystem dropped because this client did not take them in time (it waits a
		 * second for each): their damage is gone, so the whole screen goes again. */
		const UINT32 missed =
		    UpdateSubscriber ? shadow_multiclient_take_missed(UpdateSubscriber) : 0;
		if (missed > 0)
		{
			WLog_INFO(TAG,
			          "the client missed %" PRIu32 " update round(s), the whole screen goes again",
			          missed);
			shadow_client_mark_invalid(client, 0, nullptr);
			if (!shadow_client_refresh_request(client))
				goto fail;
		}

		/* A round published now, or one the input thread took during the last encode: the
		 * subsystem has changed the surface since, and the next frame shows it as it is now. */
		void* round = (UpdateEvent && (WaitForSingleObject(UpdateEvent, 0) == WAIT_OBJECT_0))
		                  ? UpdateSubscriber
		                  : nullptr;
		if (round || inputThread.updatePending)
		{
			/* the rounds the input thread took meanwhile, and the last one's capture times */
			const UINT32 takenRounds = inputThread.rounds;
			const UINT64 takenStartNs = inputThread.captureStartNs;
			const UINT64 takenNs = inputThread.captureNs;
			inputThread.updatePending = FALSE;
			inputThread.rounds = 0;

			/* The UpdateEvent means to start sending current frame. It is
			 * triggered from subsystem implementation and it should ensure
			 * that the screen and primary surface meta data (width, height,
			 * scanline, invalid region, etc) is not changed until it is reset
			 * (at shadow_multiclient_consume). As best practice, subsystem
			 * implementation should invoke shadow_subsystem_frame_update which
			 * triggers the event and then wait for completion. The frame is
			 * copied before, so the round is consumed before the encode. */
			if (client->activated && !client->suppressOutput)
			{
				client->encoder->gfxStats.captured += takenRounds + (round ? 1 : 0);
				if (round)
				{
					/* the subsystem waits until this client has taken the frame: its capture
					 * times stay put while we read them */
					const rdpShadowSubsystem* subsystem =
					    client->server ? client->server->subsystem : nullptr;
					client->encoder->roundStartNs = subsystem ? subsystem->captureStartNs : 0;
					if (client->encoder->roundStartNs != 0)
						shadow_gfx_stats_capture(&client->encoder->gfxStats, subsystem->captureNs);
				}
				else
				{
					/* only rounds the input thread took: the frame is the last one's, as the
					 * input thread read its times */
					client->encoder->roundStartNs = takenStartNs;
					if (takenStartNs != 0)
						shadow_gfx_stats_capture(&client->encoder->gfxStats, takenNs);
				}

				/* Send screen update or resize to this client */

				/* Check resize */
				if (shadow_client_recalc_desktop_size(client))
				{
					if (shadow_client_gfx_can_reset(client, &gfxstatus))
					{
						/* the new size and this update's frame for it, in that order */
						if (!shadow_client_gfx_resize(client, &gfxstatus))
						{
							WLog_ERR(TAG, "Failed to resize the graphics pipeline");
							break;
						}
						if (!shadow_client_send_frame(client, &gfxstatus, &frameCopy, &inputThread,
						                              &round))
						{
							WLog_ERR(TAG, "Failed to send surface update");
							break;
						}
					}
					/* Screen size changed, do resize */
					else if (!shadow_client_send_resize(client, &gfxstatus))
					{
						WLog_ERR(TAG, "Failed to send resize message");
						break;
					}
				}
				/* the same size, another layout: only a GFX client's monitors and surfaces
				 * depend on it (the one picture of a client without GFX does not) */
				else if (shadow_client_gfx_can_reset(client, &gfxstatus) &&
				         shadow_client_gfx_layout_changed(client))
				{
					WLog_INFO(TAG, "Client %s: the monitor layout changed, the size did not",
					          client->context.peer->hostname);
					if (!shadow_client_gfx_resize(client, &gfxstatus))
					{
						WLog_ERR(TAG, "Failed to reset the graphics pipeline for the new layout");
						break;
					}
					if (!shadow_client_send_frame(client, &gfxstatus, &frameCopy, &inputThread,
					                              &round))
					{
						WLog_ERR(TAG, "Failed to send surface update");
						break;
					}
				}
				else if (shadow_client_gfx_must_wait(client, &gfxstatus))
				{
					/* the client is behind: keep the damage for when it caught up */
					if (!shadow_client_no_surface_update(client, &gfxstatus))
					{
						WLog_ERR(TAG, "Failed to handle surface update");
						break;
					}
					if (!client->encoder->gfxHeld)
						client->encoder->heldSince = GetTickCount64();
					client->encoder->gfxHeld = TRUE;
					client->encoder->gfxStats.held++;
					if (client->encoder->udpQueueHeld)
					{
						client->encoder->gfxStats.udpHeld++;
						client->encoder->udpHeldTick = GetTickCount64();
					}
				}
				else
				{
					/* Send frame */
					if (!shadow_client_send_frame(client, &gfxstatus, &frameCopy, &inputThread,
					                              &round))
					{
						WLog_ERR(TAG, "Failed to send surface update");
						break;
					}
				}
			}
			else
			{
				/* Our client don't receive graphic updates. Just save the invalid region */
				if (!shadow_client_no_surface_update(client, &gfxstatus))
				{
					WLog_ERR(TAG, "Failed to handle surface update");
					break;
				}
			}

			/* the round, unless the frame took it already */
			if (round)
				(void)shadow_multiclient_consume(round);
		}

		WINPR_ASSERT(peer->CheckFileDescriptor);
		if (!peer->CheckFileDescriptor(peer))
		{
			WLog_ERR(TAG, "Failed to check FreeRDP file descriptor");
			goto fail;
		}
		/* a client that stopped reading without closing: TCP does not end it (nothing waits in
		 * its send queue), so the server does */
		if (client->activated && shadow_client_gone(client))
			goto fail;

		if (!shadow_client_autodetect_poll(client))
		{
			WLog_ERR(TAG, "Failed to send an RTT Measure Request");
			goto fail;
		}
		if (!shadow_input_watch_poll(client))
		{
			WLog_ERR(TAG, "Failed to ask the client for a sign of life");
			goto fail;
		}

		if (client->activated &&
		    WTSVirtualChannelManagerIsChannelJoined(client->vcm, DRDYNVC_SVC_CHANNEL_NAME))
		{
			switch (WTSVirtualChannelManagerGetDrdynvcState(client->vcm))
			{
				/* Dynamic channel status may have been changed after processing */
				case DRDYNVC_STATE_NONE:

					/* Call this routine to Initialize drdynvc channel */
					if (!shadow_client_drain_channels(client, TRUE))
					{
						WLog_ERR(TAG, "Failed to initialize drdynvc channel");
						goto fail;
					}

					break;

				case DRDYNVC_STATE_READY:
#if defined(CHANNEL_ASTATS_SERVER)
					/* asked for once; open or refused, it costs nothing more */
					if (client->encoder->astats &&
					    !astats_server_context_is_open(client->encoder->astats))
					{
						EnterCriticalSection(&client->vcmLock);
						astats_server_context_check(client->encoder->astats);
						LeaveCriticalSection(&client->vcmLock);
					}
					/* a notice that came before the channel opened */
					if (client->encoder->noticePending &&
					    astats_server_context_is_open(client->encoder->astats))
					{
						EnterCriticalSection(&client->vcmLock);
						if (client->encoder->noticePending &&
						    astats_server_context_notice(client->encoder->astats,
						                                 client->encoder->noticeArea,
						                                 client->encoder->notice))
							client->encoder->noticePending = FALSE;
						LeaveCriticalSection(&client->vcmLock);
					}
#endif
#if defined(CHANNEL_AUDIN_SERVER)
					if (client->audin && !IFCALLRESULT(TRUE, client->audin->IsOpen, client->audin))
					{
						if (!IFCALLRESULT(FALSE, client->audin->Open, client->audin))
						{
							WLog_ERR(TAG, "Failed to initialize audin channel");
							goto fail;
						}
					}
#endif

					/* Without it the client only keeps the size it connected with */
					if (client->disp && !dispTried)
					{
						dispTried = TRUE;
						if (client->disp->Open(client->disp) != CHANNEL_RC_OK)
							WLog_WARN(TAG, "Failed to open Display Control");
					}

#if defined(WITH_SHADOW_CAMERA)
					/* asked for once: a client without a camera never answers */
					if (!cameraTried)
					{
						cameraTried = TRUE;
						shadow_camera_client_open(client);
					}
#endif
#if defined(WITH_SHADOW_USB)
					/* once: the USB thread opens the control channel and waits for devices */
					if (!usbTried)
					{
						usbTried = TRUE;
						shadow_usb_client_open(client);
					}
#endif

					/* Init RDPGFX dynamic channel */
					if (freerdp_settings_get_bool(settings, FreeRDP_SupportGraphicsPipeline) &&
					    client->rdpgfx && !gfxstatus.gfxOpened)
					{
						client->rdpgfx->FrameAcknowledge = shadow_client_rdpgfx_frame_acknowledge;
						client->rdpgfx->CapsAdvertise = shadow_client_rdpgfx_caps_advertise;

						if (!client->rdpgfx->Open(client->rdpgfx))
						{
							WLog_WARN(TAG, "Failed to open GraphicsPipeline");
							if (!freerdp_settings_set_bool(settings,
							                               FreeRDP_SupportGraphicsPipeline, FALSE))
								goto fail;
						}
						else
						{
							gfxstatus.gfxOpened = TRUE;
							WLog_INFO(TAG, "Gfx Pipeline Opened");
						}
					}

					break;

				default:
					break;
			}
		}

		if ((WaitForSingleObject(ChannelEvent, 0) == WAIT_OBJECT_0) ||
		    (udp && (status == WAIT_TIMEOUT) && client->activated))
		{
			if (!shadow_client_drain_channels(client, TRUE))
			{
				WLog_ERR(TAG, "WTSVirtualChannelManagerCheckFileDescriptor failure");
				goto fail;
			}
		}

#if defined(CHANNEL_RDPGFX_SERVER)
		if (gfxevent)
		{
			if (WaitForSingleObject(gfxevent, 0) == WAIT_OBJECT_0)
			{
				const UINT error = rdpgfx_server_handle_messages(client->rdpgfx);
				if (error != CHANNEL_RC_OK)
					goto fail;
			}
		}
#endif

		/* an acknowledgement (or a stall) let the waiting damage go: one frame of the surface as
		 * it is now, not the frames that were skipped */
		if (client->encoder->gfxHeld && client->activated && !client->suppressOutput &&
		    !shadow_client_gfx_must_wait(client, &gfxstatus))
		{
			if (!shadow_client_send_frame(client, &gfxstatus, &frameCopy, &inputThread, nullptr))
			{
				WLog_ERR(TAG, "Failed to send surface update");
				goto fail;
			}
		}
		/* a still screen with coarser blocks: sharpen them while nothing else is going out */
		if (client->activated && !client->suppressOutput && !client->encoder->gfxHeld &&
		    !inputThread.updatePending &&
		    !shadow_client_quality_refine(client, &gfxstatus, &frameCopy, &inputThread))
		{
			WLog_ERR(TAG, "Failed to send a refine frame");
			goto fail;
		}
		/* after the pictures of this turn */
		if (!shadow_client_send_large(client, &large))
		{
			WLog_ERR(TAG, "Failed to send large channel data");
			goto fail;
		}
		if (client->activated)
		{
			shadow_client_follow_link(client);
			shadow_client_gfx_stats(client);
		}

		if (WaitForSingleObject(MessageQueue_Event(MsgQueue), 0) == WAIT_OBJECT_0)
		{
			/* Drain messages. Pointer update could be accumulated. */
			pointerPositionMsg.id = 0;
			pointerPositionMsg.Free = nullptr;
			pointerAlphaMsg.id = 0;
			pointerAlphaMsg.Free = nullptr;
			audioVolumeMsg.id = 0;
			audioVolumeMsg.Free = nullptr;

			while (MessageQueue_Peek(MsgQueue, &message, TRUE))
			{
				if (message.id == WMQ_QUIT)
				{
					break;
				}

				switch (message.id)
				{
					case SHADOW_MSG_OUT_POINTER_POSITION_UPDATE_ID:
						/* Abandon previous message */
						shadow_client_free_queued_message(&pointerPositionMsg);
						pointerPositionMsg = message;
						break;

					case SHADOW_MSG_OUT_POINTER_ALPHA_UPDATE_ID:
						/* Abandon previous message */
						shadow_client_free_queued_message(&pointerAlphaMsg);
						pointerAlphaMsg = message;
						break;

					case SHADOW_MSG_OUT_AUDIO_OUT_VOLUME_ID:
						/* Abandon previous message */
						shadow_client_free_queued_message(&audioVolumeMsg);
						audioVolumeMsg = message;
						break;

					default:
						if (!shadow_client_subsystem_process_message(client, &message))
							goto fail;
						break;
				}
			}

			if (message.id == WMQ_QUIT)
			{
				/* Release stored message */
				shadow_client_free_queued_message(&pointerPositionMsg);
				shadow_client_free_queued_message(&pointerAlphaMsg);
				shadow_client_free_queued_message(&audioVolumeMsg);
				goto fail;
			}
			else
			{
				/* Process accumulated messages if needed */
				if (pointerPositionMsg.id)
				{
					if (!shadow_client_subsystem_process_message(client, &pointerPositionMsg))
						goto fail;
				}

				if (pointerAlphaMsg.id)
				{
					if (!shadow_client_subsystem_process_message(client, &pointerAlphaMsg))
						goto fail;
				}

				if (audioVolumeMsg.id)
				{
					if (!shadow_client_subsystem_process_message(client, &audioVolumeMsg))
						goto fail;
				}
			}
		}
	}

fail:
	shadow_client_large_ended(&large, "the connection ended");

	/* idle here: it reads the connection only while this thread encodes */
	shadow_client_input_thread_stop(&inputThread);
	/* no input comes any more, and it reads the connection's signs of life */
	shadow_input_watch_stop(client);
#if defined(WITH_SHADOW_SESMAN_LIFE)
	shadow_sesman_life_free(client);
#endif
	shadow_client_frame_copy_free(&frameCopy);

	/* The sound thread uses the channels: stop it first */
	shadow_client_sound_thread_stop(client);

	/* Free channels early because we establish channels in post connect */
#if defined(CHANNEL_AUDIN_SERVER)
	if (client->audin && !IFCALLRESULT(TRUE, client->audin->IsOpen, client->audin))
	{
		if (!IFCALLRESULT(FALSE, client->audin->Close, client->audin))
		{
			WLog_WARN(TAG, "AUDIN shutdown failure!");
		}
	}
#endif

	if (gfxstatus.gfxOpened)
	{
		if (gfxstatus.gfxSurfaceCreated)
		{
			if (!shadow_client_rdpgfx_release_surface(client))
				WLog_WARN(TAG, "GFX release surface failure!");
		}

		WINPR_ASSERT(client->rdpgfx);
		WINPR_ASSERT(client->rdpgfx->Close);
		rc = client->rdpgfx->Close(client->rdpgfx);
		WINPR_ASSERT(rc);
	}

	shadow_client_channels_free(client);

	if (UpdateSubscriber)
	{
		shadow_multiclient_release_subscriber(UpdateSubscriber);
		UpdateSubscriber = nullptr;
	}

	shadow_client_send_end_reason(client, peer);

	/* however the client went, no key or button it held stays down on the shared desktop;
	 * before the subsystem lets it go, which may take a while */
	if (!shadow_input_release_keys(client))
		WLog_WARN(TAG, "not every key the client held could be released");
	if (!shadow_input_release_buttons(client))
		WLog_WARN(TAG, "not every mouse button the client held could be released");

	subsystem = client->subsystem;
	if (peer->connected && subsystem->ClientDisconnect)
	{
		subsystem->ClientDisconnect(subsystem, client);
	}

out:
	WINPR_ASSERT(peer->Disconnect);
	peer->Disconnect(peer);
	freerdp_peer_context_free(peer);
	freerdp_peer_free(peer);
	shadow_client_return_memory();
	/* last: a server that stops waits for this, then frees what the lines above used */
	(void)InterlockedDecrement(&server->clientThreads);
	ExitThread(0);
	return 0;
}

BOOL shadow_client_accepted(freerdp_listener* listener, freerdp_peer* peer)
{
	rdpShadowClient* client = nullptr;
	rdpShadowServer* server = nullptr;

	if (!listener || !peer)
		return FALSE;

	server = (rdpShadowServer*)listener->info;
	WINPR_ASSERT(server);

	peer->ContextExtra = (void*)server;
	peer->ContextSize = sizeof(rdpShadowClient);
	peer->ContextNew = shadow_client_context_new;
	peer->ContextFree = shadow_client_context_free;

	/* the client's address for the stats socket: now, while the peer holds its socket; the
	 * context's transport takes it over */
	char peerName[64] = WINPR_C_ARRAY_INIT;
	if (!shadow_stats_ipc_peer_name(peer->sockfd, peerName, sizeof(peerName)))
		peerName[0] = '\0';
	const int sockfd = peer->sockfd;
	int sesmanUdpCtl = -1;
#if defined(WITH_SHADOW_SESMAN_UDP)
	/* through the session manager: its preamble first, with the control socket for UDP; a QUIC
	 * connection (no socket) comes straight from the client */
	BOOL controlOnly = FALSE;
	if (server->ipcSocket && (sockfd >= 0) &&
	    !shadow_sesman_udp_accept(server, sockfd, &sesmanUdpCtl, &controlOnly))
		return FALSE;
	/* before the connection offers its tunnel: one answer at a time on its control socket */
	shadow_sesman_udp_claim_quic(server, sesmanUdpCtl);
	if (controlOnly)
	{
		/* a pre-start: QUIC was all it came for (the listener drops the connection and logs
		 * that the accept did not go on); a server without a desktop keeps the control socket */
		if (server->door)
			shadow_door_take(server->door, sesmanUdpCtl, server->quicOpen);
		else
			(void)close(sesmanUdpCtl);
		return FALSE;
	}
#endif

	if (!freerdp_peer_context_new_ex(peer, server->settings))
	{
#if defined(WITH_SHADOW_SESMAN_UDP)
		if (sesmanUdpCtl >= 0)
			(void)close(sesmanUdpCtl);
#endif
		return FALSE;
	}

	client = (rdpShadowClient*)peer->context;
	WINPR_ASSERT(client);
	client->sockfd = sockfd;
	client->sesmanUdpCtl = sesmanUdpCtl;
#if defined(WITH_SHADOW_SESMAN_UDP)
	if (server->door)
		client->loginBy = shadow_door_login_by(server->door, GetTickCount64());
#endif
	if (client->encoder)
		(void)_snprintf(client->encoder->peer, sizeof(client->encoder->peer), "%s", peerName);

#if defined(WITH_SHADOW_SESMAN_UDP)
	if (!shadow_sesman_udp_hooks(peer, client, shadow_client_udp_write_unblocked))
	{
		freerdp_peer_context_free(peer);
		return FALSE;
	}
#elif defined(WITH_RDPEUDP_SERVER)
	FreeRDP_UdpPeerCallbacks callbacks = WINPR_C_ARRAY_INIT;
	callbacks.size = sizeof(callbacks);
	callbacks.WriteUnblocked = shadow_client_udp_write_unblocked;
	if (!freerdp_peer_set_udp_callbacks(peer, &callbacks, client))
	{
		freerdp_peer_context_free(peer);
		return FALSE;
	}
#endif

	/* The client thread runs the GFX encoders, and some of them (libavm's AV2 bitstream packer, for
	 * one) need more stack than the 512 KiB a secondary thread gets by default on macOS. Ask for
	 * the 8 MiB a Linux thread usually gets; on Windows it is only reserved, not committed.
	 *
	 * The client thread owns peer and its context (client) from the moment it exists and
	 * frees both when the connection ends: do not touch either of them after this call. */
	(void)InterlockedIncrement(&server->clientThreads);
	HANDLE hThread = CreateThread(nullptr, SHADOW_CLIENT_THREAD_STACK_SIZE, shadow_client_thread,
	                              client, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
	if (!hThread)
	{
		(void)InterlockedDecrement(&server->clientThreads);
		freerdp_peer_context_free(peer);
		return FALSE;
	}

	/* Close the thread handle to make it detached. */
	(void)CloseHandle(hThread);

	return TRUE;
}

static void shadow_msg_out_addref(wMessage* message)
{
	SHADOW_MSG_OUT* msg = nullptr;

	WINPR_ASSERT(message);
	msg = (SHADOW_MSG_OUT*)message->wParam;
	WINPR_ASSERT(msg);

	InterlockedIncrement(&(msg->refCount));
}

static void shadow_msg_out_release(wMessage* message)
{
	SHADOW_MSG_OUT* msg = nullptr;

	WINPR_ASSERT(message);
	msg = (SHADOW_MSG_OUT*)message->wParam;
	WINPR_ASSERT(msg);

	if (InterlockedDecrement(&(msg->refCount)) <= 0)
	{
		IFCALL(msg->Free, message->id, msg);
	}
}

WINPR_ATTR_NODISCARD
static BOOL shadow_client_dispatch_msg(rdpShadowClient* client, wMessage* message)
{
	if (!client || !message)
		return FALSE;

	/* Add reference when it is posted */
	shadow_msg_out_addref(message);

	/* the sound has a thread of its own: see shadow_client_sound_thread */
	wMessageQueue* queue = client->MsgQueue;
	if ((message->id == SHADOW_MSG_OUT_AUDIO_OUT_SAMPLES_ID) ||
	    (message->id == SHADOW_MSG_OUT_AUDIO_OUT_VOLUME_ID))
		queue = client->SoundQueue;

	WINPR_ASSERT(queue);
	if (MessageQueue_Dispatch(queue, message))
		return TRUE;
	else
	{
		/* Release the reference since post failed */
		shadow_msg_out_release(message);
		return FALSE;
	}
}

BOOL shadow_client_post_msg(rdpShadowClient* client, void* context, UINT32 type,
                            SHADOW_MSG_OUT* msg, void* lParam)
{
	wMessage message = WINPR_C_ARRAY_INIT;
	message.context = context;
	message.id = type;
	message.wParam = (void*)msg;
	message.lParam = lParam;
	message.Free = shadow_msg_out_release;
	return shadow_client_dispatch_msg(client, &message);
}

int shadow_client_boardcast_msg(rdpShadowServer* server, void* context, UINT32 type,
                                SHADOW_MSG_OUT* msg, void* lParam)
{
	wMessage message = WINPR_C_ARRAY_INIT;
	int count = 0;

	WINPR_ASSERT(server);
	WINPR_ASSERT(msg);

	message.context = context;
	message.id = type;
	message.wParam = (void*)msg;
	message.lParam = lParam;
	message.Free = shadow_msg_out_release;
	/* First add reference as we reference it in this function.
	 * Therefore it would not be free'ed during post. */
	shadow_msg_out_addref(&message);

	WINPR_ASSERT(server->clients);
	ArrayList_Lock(server->clients);

	for (size_t index = 0; index < ArrayList_Count(server->clients); index++)
	{
		rdpShadowClient* client = (rdpShadowClient*)ArrayList_GetItem(server->clients, index);

		if (shadow_client_dispatch_msg(client, &message))
		{
			count++;
		}
	}

	ArrayList_Unlock(server->clients);
	/* Release the reference for this function */
	shadow_msg_out_release(&message);
	return count;
}

void shadow_client_end_sessions(rdpShadowServer* server)
{
	WINPR_ASSERT(server);
	WINPR_ASSERT(server->clients);

	/* first: a client that asks for control from now on gets none, nor does one just accepted */
	server->mayInteract = FALSE;

	ArrayList_Lock(server->clients);
	for (size_t index = 0; index < ArrayList_Count(server->clients); index++)
	{
		rdpShadowClient* client = (rdpShadowClient*)ArrayList_GetItem(server->clients, index);
		/* a client's thread that encodes a frame ends after it: until then its input thread still
		 * reads and its sound still goes out */
		client->mayInteract = FALSE;
		if (!MessageQueue_PostQuit(client->SoundQueue, 0))
			WLog_WARN(TAG, "the sound of a client ends only with its session");
	}
	ArrayList_Unlock(server->clients);
}

int shadow_client_boardcast_quit(rdpShadowServer* server, int nExitCode)
{
	wMessageQueue* queue = nullptr;
	int count = 0;

	WINPR_ASSERT(server);
	WINPR_ASSERT(server->clients);

	ArrayList_Lock(server->clients);

	for (size_t index = 0; index < ArrayList_Count(server->clients); index++)
	{
		queue = ((rdpShadowClient*)ArrayList_GetItem(server->clients, index))->MsgQueue;

		if (MessageQueue_PostQuit(queue, nExitCode))
		{
			count++;
		}
	}

	ArrayList_Unlock(server->clients);
	return count;
}
