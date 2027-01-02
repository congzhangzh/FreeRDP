/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Session Shadowing
 *
 * Copyright 2014 Marc-Andre Moreau <marcandre.moreau@gmail.com>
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

#ifndef FREERDP_SERVER_SHADOW_H
#define FREERDP_SERVER_SHADOW_H

#include <freerdp/api.h>
#include <freerdp/types.h>

#include <freerdp/freerdp.h>
#include <freerdp/settings.h>
#include <freerdp/listener.h>

#include <freerdp/channels/wtsvc.h>
#include <freerdp/channels/channels.h>
#include <freerdp/channels/rdpecam.h>

#include <freerdp/server/encomsp.h>
#include <freerdp/server/remdesk.h>
#include <freerdp/server/rdpsnd.h>
#if defined(CHANNEL_AUDIN_SERVER)
#include <freerdp/server/audin.h>
#endif
#include <freerdp/server/disp.h>
#if defined(CHANNEL_CLIPRDR_SERVER)
#include <freerdp/server/cliprdr.h>
#endif
#include <freerdp/server/rdpgfx.h>

#include <freerdp/codec/color.h>
#include <freerdp/codec/region.h>

#include <winpr/crt.h>
#include <winpr/synch.h>
#include <winpr/collections.h>
#include <winpr/cmdline.h>

#ifdef __cplusplus
extern "C"
{
#endif

	typedef struct rdp_shadow_client rdpShadowClient;
	typedef struct rdp_shadow_server rdpShadowServer;
	typedef struct rdp_shadow_screen rdpShadowScreen;
	typedef struct rdp_shadow_surface rdpShadowSurface;
	typedef struct rdp_shadow_encoder rdpShadowEncoder;
	typedef struct rdp_shadow_capture rdpShadowCapture;
	typedef struct rdp_shadow_subsystem rdpShadowSubsystem;
	typedef struct rdp_shadow_multiclient_event rdpShadowMultiClientEvent;
	typedef struct rdp_shadow_clipboard rdpShadowClipboard; /** @since version 3.34.0 */
	struct rdp_shadow_abilities; /** what the server can encode @since version 3.35.0 */
	struct rdp_shadow_screen_pick; /** a client's choice of screens @since version 3.35.0 */

	typedef struct S_RDP_SHADOW_ENTRY_POINTS RDP_SHADOW_ENTRY_POINTS;
	typedef int (*pfnShadowSubsystemEntry)(RDP_SHADOW_ENTRY_POINTS* pEntryPoints);

	typedef rdpShadowSubsystem* (*pfnShadowSubsystemNew)(void);
	typedef void (*pfnShadowSubsystemFree)(rdpShadowSubsystem* subsystem);

	typedef int (*pfnShadowSubsystemInit)(rdpShadowSubsystem* subsystem);
	typedef int (*pfnShadowSubsystemUninit)(rdpShadowSubsystem* subsystem);

	typedef int (*pfnShadowSubsystemStart)(rdpShadowSubsystem* subsystem);
	typedef int (*pfnShadowSubsystemStop)(rdpShadowSubsystem* subsystem);

	typedef UINT32 (*pfnShadowEnumMonitors)(MONITOR_DEF* monitors, UINT32 maxMonitors);

	typedef int (*pfnShadowAuthenticate)(rdpShadowSubsystem* subsystem, rdpShadowClient* client,
	                                     const char* user, const char* domain,
	                                     const char* password);
	typedef BOOL (*pfnShadowClientConnect)(rdpShadowSubsystem* subsystem, rdpShadowClient* client);
	typedef void (*pfnShadowClientDisconnect)(rdpShadowSubsystem* subsystem,
	                                          rdpShadowClient* client);
	typedef BOOL (*pfnShadowClientCapabilities)(rdpShadowSubsystem* subsystem,
	                                            rdpShadowClient* client);
	/** The client asks for another desktop size. A subsystem that sets this offers Display
	 *  Control to its clients. Runs on the channel's thread and must not block.
	 *  @since version 3.34.0 */
	typedef BOOL (*pfnShadowClientResize)(rdpShadowSubsystem* subsystem, rdpShadowClient* client,
	                                      UINT32 width, UINT32 height);
	/** The client's monitors: their rects in the client's coordinates (its primary at 0,0) and
	 *  which one is the primary, from Display Control. A subsystem that sets this (with
	 *  ClientResize) gets the whole layout instead of the primary's size, and can give the
	 *  session a monitor per client monitor. Runs on the channel's thread and must not block.
	 *  @since version 3.34.0 */
	typedef BOOL (*pfnShadowClientLayout)(rdpShadowSubsystem* subsystem, rdpShadowClient* client,
	                                      const rdpMonitor* monitors, UINT32 count);

	/** A client's pick of screens (LivePick), from shadow_subsystem_apply_pick() on the
	 *  subsystem's thread, after the server's monitorsChoice, selectedMonitor and (with
	 *  SHADOW_MONITORS_CHOICE_SOME) monitorsMask were set to it and before the screen is
	 *  resized: a subsystem that captures per monitor records the picked ones. FALSE: it could
	 *  not, and what was shared before comes back.
	 *  @since version 3.35.0 */
	typedef BOOL (*pfnShadowPickScreens)(rdpShadowSubsystem* subsystem, UINT32 selected, BOOL all);

	/** The server ends: the reason its clients are told (ERRINFO_*), which keeps them from
	 *  connecting again. ERRINFO_SUCCESS: none, also when it can't be told. Not on the
	 *  subsystem's thread, which still runs. The clients' sessions still run and wait for the
	 *  answer, except after shadow_server_sharing_closed(). @since version 3.36.0 */
	typedef UINT32 (*pfnShadowEndReason)(rdpShadowSubsystem* subsystem);

	/** The client logged in as the session's own user (shadow_login_check()), here or while this
	 *  server had no desktop yet. Optional. @since version 3.36.0 */
	typedef void (*pfnShadowClientLoggedIn)(rdpShadowSubsystem* subsystem, rdpShadowClient* client);

	typedef BOOL (*pfnShadowSynchronizeEvent)(rdpShadowSubsystem* subsystem,
	                                          rdpShadowClient* client, UINT32 flags);
	typedef BOOL (*pfnShadowKeyboardEvent)(rdpShadowSubsystem* subsystem, rdpShadowClient* client,
	                                       UINT16 flags, UINT8 code);
	typedef BOOL (*pfnShadowUnicodeKeyboardEvent)(rdpShadowSubsystem* subsystem,
	                                              rdpShadowClient* client, UINT16 flags,
	                                              UINT16 code);
	typedef BOOL (*pfnShadowMouseEvent)(rdpShadowSubsystem* subsystem, rdpShadowClient* client,
	                                    UINT16 flags, UINT16 x, UINT16 y);
	typedef BOOL (*pfnShadowRelMouseEvent)(rdpShadowSubsystem* subsystem, rdpShadowClient* client,
	                                       UINT16 flags, INT16 xDelta,
	                                       INT16 yDelta); /** @since version 3.15.0 */

	typedef BOOL (*pfnShadowExtendedMouseEvent)(rdpShadowSubsystem* subsystem,
	                                            rdpShadowClient* client, UINT16 flags, UINT16 x,
	                                            UINT16 y);

	typedef BOOL (*pfnShadowChannelAudinServerReceiveSamples)(rdpShadowSubsystem* subsystem,
	                                                          rdpShadowClient* client,
	                                                          const AUDIO_FORMAT* format,
	                                                          wStream* data);

	/** The clipboard of the session, for a subsystem that has one: see
	 *  shadow_clipboard_session_changed(). Each hook may run on any thread, must not block,
	 *  and must not call the shadow_clipboard_ functions before it returned: the work goes
	 *  to the subsystem's own thread.
	 *
	 *  @since version 3.34.0
	 */
#define SHADOW_CLIPBOARD_MAX_SIZE (256ull * 1024ull * 1024ull)

	/** The mime types of files, with ClipboardFiles. A client's files reach the disk before
	 *  shadow_clipboard_session_request() ends in ClipboardProvide: that may take as long as
	 *  they take to arrive, not the moments of the other mime types.
	 *
	 *  @since version 3.34.0
	 */
#define SHADOW_CLIPBOARD_MIME_URI_LIST "text/uri-list"
#define SHADOW_CLIPBOARD_MIME_GNOME_FILES "x-special/gnome-copied-files"

	/** A client copied: the session offers its data from now on, in these mime types. With
	 *  none, that client left or has nothing to offer: the session drops the offer. */
	typedef BOOL (*pfnShadowClipboardOffer)(rdpShadowSubsystem* subsystem,
	                                        const char* const* mimeTypes, size_t count);

	/** A client pastes: read the session's clipboard, and hand the data, or a failure, to
	 *  shadow_clipboard_session_data(). One read at a time. */
	typedef BOOL (*pfnShadowClipboardRead)(rdpShadowSubsystem* subsystem, const char* mimeType);

	/** The answer to shadow_clipboard_session_request(): the data, or nullptr on a failure.
	 *  It is only valid during the call. */
	typedef BOOL (*pfnShadowClipboardProvide)(rdpShadowSubsystem* subsystem, UINT32 request,
	                                          const BYTE* data, size_t size);

	/** A client's camera (MS-RDPECAM) feeds the session's virtual camera. The core decides the
	 *  owner (one camera per host: the first client whose camera starts; the next one when it
	 *  leaves) and the media type (H.264, MJPG, then raw); a subsystem with a virtual camera
	 *  gets each sample of the owner, as its media type says. The sample is only valid during
	 *  the call. @since version 3.34.0 */
	typedef BOOL (*pfnShadowCameraSample)(rdpShadowSubsystem* subsystem, rdpShadowClient* owner,
	                                      const CAM_MEDIA_TYPE_DESCRIPTION* type,
	                                      const BYTE* sample, size_t size);
	/** The owner's camera stopped (or the owner left): the virtual camera shows its still
	 *  picture until the next owner. @since version 3.34.0 */
	typedef void (*pfnShadowCameraStop)(rdpShadowSubsystem* subsystem, rdpShadowClient* owner);

	struct rdp_shadow_client
	{
		rdpContext context;

		HANDLE thread; /* unused since 3.34.2 */
		BOOL activated;
		BOOL first_frame;
		BOOL inLobby;
		BOOL mayView;
		BOOL mayInteract;
		BOOL suppressOutput;
		UINT16 surfaceId;
		wMessageQueue* MsgQueue;
		CRITICAL_SECTION lock;
		REGION16 invalidRegion;
		rdpShadowServer* server;
		rdpShadowEncoder* encoder;
		rdpShadowSubsystem* subsystem;

		UINT32 pointerX;
		UINT32 pointerY;

		HANDLE vcm;
		EncomspServerContext* encomsp;
		RemdeskServerContext* remdesk;
		RdpsndServerContext* rdpsnd;
#if defined(CHANNEL_AUDIN_SERVER)
		audin_server_context* audin;
#endif
		RdpgfxServerContext* rdpgfx;
#if defined(CHANNEL_CLIPRDR_SERVER)
		CliprdrServerContext* cliprdr; /** @since version 3.33.1 */
#endif

		BOOL resizeRequested;
		UINT32 resizeWidth;
		UINT32 resizeHeight;
		BOOL areGfxCapsReady; /** @since version 3.3.0 */
		RDPGFX_CAPSET confirmedCaps; /** @since version 3.25.0 */
		/** sound samples and volume: a thread of their own sends them, so that a frame being
		 *  encoded does not hold the sound back
		 *  @since version 3.34.0 */
		wMessageQueue* SoundQueue;
		HANDLE soundThread;       /** @since version 3.34.0 */
		CRITICAL_SECTION vcmLock; /** one drain of the channel queue at a time
		                           *  @since version 3.34.0 */
		/** the keys this client pressed and has not released, one bit per scan code with its
		 *  KBD_FLAGS_EXTENDED (0x100) and KBD_FLAGS_EXTENDED1 (0x200) flags
		 *  @since version 3.34.0 */
		BYTE keysDown[128];
		/** the mouse buttons this client pressed and has not released, one bit each: 0 left,
		 *  1 right, 2 middle (PTR_FLAGS_BUTTON1..3), 3 and 4 the extended buttons
		 *  (PTR_XFLAGS_BUTTON1, PTR_XFLAGS_BUTTON2)
		 *  @since version 3.34.0 */
		BYTE buttonsDown;
		DispServerContext* disp; /** @since version 3.34.0 */
		/** the peer's socket, kept from before the transport took it over (the peer's own
		 *  sockfd is -1 then): a refused client's connection is closed gracefully with it
		 *  @since version 3.34.0 */
		int sockfd;
		/** the session manager's control socket for this connection's UDP relay, -1 without
		 *  one (server/shadow/sesman/sesman_udp.h)
		 *  @since version 3.34.0 */
		int sesmanUdpCtl;
		/** the session manager wants to hear there of this client's login
		 *  @since version 3.35.0 */
		BOOL sesmanTellLogin;
		/** the flags of the client's RDPGFX_CAPVERSION_FRDP_3 set (RDPGFX_CAPS_FLAG_HEVC_10BIT),
		 *  0 without one; information only, never confirmed
		 *  @since version 3.35.0 */
		UINT32 hevcFlags;
		/** why the server refused this client (a form it named that the server can't send),
		 *  empty while it is not refused; the client's thread sends
		 *  ERRINFO_GRAPHICS_MODE_NOT_SUPPORTED and closes
		 *  @since version 3.35.0 */
		char refusedReason[256];
		/** what the server did with its screens for this client, packed, waiting for the
		 *  statistics channel (shadow_screens.c); 0: nothing to say
		 *  @since version 3.35.0 */
		volatile LONG screensDid;
		/** the client was told that its later changes are not followed: said once
		 *  @since version 3.35.0 */
		BOOL screensRefusalSaid;
		/** how many monitors this client asked for last: another number later is its own
		 *  screens changing. The subsystem's @since version 3.35.0 */
		UINT32 screensAsked;
		BOOL channelsHeld; /** no channel data during a resize reactivation, guarded by vcmLock
		                    *  @since version 3.36.0 */
		/** lets go of the keys this client holds when its line hangs (shadow_input.c), nullptr
		 *  without that
		 *  @since version 3.36.0 */
		struct rdp_shadow_input_watch* inputWatch;
		/** the signs of life of the client behind the session manager (shadow_sesman_life.c),
		 *  nullptr without one
		 *  @since version 3.36.0 */
		struct rdp_shadow_sesman_life* sesmanLife;
		/** at a server without a desktop: when the client has to be logged in (GetTickCount64()),
		 *  0: no limit @since version 3.36.0 */
		UINT64 loginBy;
	};

	/** Whether a subsystem can share all monitors (rdpShadowSubsystem::allMonitors): its capture
	 *  then fills the surface the server makes of the bounding box of every monitor, at that
	 *  box's place (rdpShadowSurface::x and ::y), and monitors[] has every monitor
	 *  @since version 3.34.0 */
	typedef enum
	{
		SHADOW_ALL_MONITORS_NONE = 0, /**< one monitor only (the default) */
		SHADOW_ALL_MONITORS_OPTIN,    /**< all monitors with /monitors:all */
		SHADOW_ALL_MONITORS_DEFAULT   /**< all monitors unless /monitors:<index> */
	} SHADOW_ALL_MONITORS;

	/** What /monitors chose (rdpShadowServer::monitorsChoice) @since version 3.34.0 */
	typedef enum
	{
		SHADOW_MONITORS_CHOICE_DEFAULT = 0, /**< the subsystem's default */
		SHADOW_MONITORS_CHOICE_ONE,         /**< /monitors:<index>: that monitor only */
		SHADOW_MONITORS_CHOICE_ALL,         /**< /monitors:all */
		SHADOW_MONITORS_CHOICE_SOME         /**< the monitors of monitorsMask (a client's pick)
		                                       @since version 3.35.0 */
	} SHADOW_MONITORS_CHOICE;

	/** The GFX codecs of /gfx-codec-order, in rdpShadowServer::GfxCodecOrder
	 *  @since version 3.34.0 */
	typedef enum
	{
		SHADOW_GFX_CODEC_NONE = 0, /**< ends a shorter list */
		SHADOW_GFX_CODEC_AV2,
		SHADOW_GFX_CODEC_AV1,
		SHADOW_GFX_CODEC_HEVC,
		SHADOW_GFX_CODEC_AVC444,
		SHADOW_GFX_CODEC_AVC420,
		SHADOW_GFX_CODEC_RFX,
		SHADOW_GFX_CODEC_PROGRESSIVE,
		SHADOW_GFX_CODEC_PLANAR,
		SHADOW_GFX_CODEC_COUNT
	} SHADOW_GFX_CODEC;

	struct rdp_shadow_server
	{
		void* ext;
		HANDLE thread;
		HANDLE StopEvent;
		wArrayList* clients;
		rdpSettings* settings;
		rdpShadowScreen* screen;
		rdpShadowSurface* surface;
		rdpShadowSurface* lobby;
		rdpShadowCapture* capture;
		rdpShadowSubsystem* subsystem;

		DWORD port;
		BOOL mayView;
		BOOL mayInteract;
		BOOL shareSubRect;
		BOOL authentication;
		UINT32 selectedMonitor;
		RECTANGLE_16 subRect;

		/* Codec settings */
		RLGR_MODE rfxMode; /* unused */
		H264_RATECONTROL_MODE h264RateControlMode;
		UINT32 h264BitRate;
		UINT32 h264FrameRate;
		UINT32 h264QP;

		char* ipcSocket;
		char* ConfigPath;
		char* CertificateFile;
		char* PrivateKeyFile;
		CRITICAL_SECTION lock;
		freerdp_listener* listener;

		size_t maxClientsConnected;
		BOOL SupportMultiRectBitmapUpdates; /** @since version 3.13.0 */
		BOOL ShowMouseCursor;               /** @since version 3.15.0 */
#if defined(WITH_GFX_AV1)
		FREERDP_AV1_RATECONTROL AV1RateControlMode; /** @since version 3.15.0 */
		UINT32 AV1BitRate;                          /** @since version 3.15.0 */
#else
	    UINT32 reservedAV1[2];
#endif
		BOOL h264HwAccel; /** @since version 3.32.0 */
		/** how many clients hold each key of rdpShadowClient::keysDown, guarded by lock
		 *  @since version 3.34.0 */
		UINT16 keysHeld[0x400];
		/** how many clients hold each button of rdpShadowClient::buttonsDown, guarded by lock
		 *  @since version 3.34.0 */
		UINT16 buttonsHeld[5];
#if defined(WITH_GFX_AV2)
		FREERDP_AV2_RATECONTROL AV2RateControlMode; /** @since version 3.34.0 */
		UINT32 AV2BitRate;                          /** @since version 3.34.0 */
#else
	    UINT32 reservedAV2[2];
#endif
		rdpShadowClipboard* clipboard; /** @since version 3.34.0 */
#if defined(WITH_GFX_AZURE)
		FREERDP_HEVC_RATECONTROL HEVCRateControlMode; /** @since version 3.34.0 */
		UINT32 HEVCBitRate;                           /** @since version 3.34.0 */
#else
	    UINT32 reservedHEVC[2];
#endif
#if defined(WITH_GFX_AV1)
		/** FREERDP_AV1_CONTEXT_OPTION_CQ_LEVEL, _THREADS and _SPEED, see
		 *  shadow_server_encoder_defaults() @since version 3.34.0 */
		UINT32 AV1CQLevel;
		UINT32 AV1Threads;
		UINT32 AV1Speed;
#else
	    UINT32 reservedAV1Tune[3];
#endif
#if defined(WITH_GFX_AV2)
		/** FREERDP_AV2_CONTEXT_OPTION_QP, _THREADS, _SPEED, _TILE_COLUMNS and _DPB_SIZE, see
		 *  shadow_server_encoder_defaults() @since version 3.34.0 */
		UINT32 AV2QP;
		UINT32 AV2Threads;
		UINT32 AV2Speed;
		UINT32 AV2TileColumns;
		UINT32 AV2DpbSize;
#else
	    UINT32 reservedAV2Tune[5];
#endif
		/** the GFX codecs in the order a client is tried with them (/gfx-codec-order, then the
		 *  rest in the default order AV2, AV1, HEVC, AVC444, AVC420, RFX, progressive, planar);
		 *  uncompressed comes last @since version 3.34.0 */
		SHADOW_GFX_CODEC GfxCodecOrder[SHADOW_GFX_CODEC_COUNT];
		/** the most frames per second the server captures and sends, for every subsystem and
		 *  encoder (/framerate, 1 to 120); 0 keeps the rate each of them has of its own
		 *  @since version 3.34.0 */
		UINT32 maxFrameRate;
		/** write the GFX counters of each client every so many seconds, at INFO on
		 *  com.freerdp.server.shadow.gfx (/gfx-stats-period, FREERDP_SHADOW_GFX_STATS_PERIOD); 0
		 * (the default): only when that logger is at DEBUG or TRACE, every 5 s. They are counted
		 * either way.
		 *  @since version 3.34.0 */
		UINT32 statsPeriod;
		/** FREERDP_AV1_CONTEXT_OPTION_TILE_COLUMNS (log2; /codec av1:tile-columns), 0 when the
		 *  build has no AV1 @since version 3.34.0 */
		UINT32 AV1TileColumns;
		/** the stats socket's path (/stats-ipc, FREERDP_SHADOW_STATS_IPC): nullptr: none, "": the
		 *  default one, freerdp-shadow-<pid>.stats.sock in XDG_RUNTIME_DIR or TMPDIR
		 *  @since version 3.34.0 */
		char* statsIpcPath;
		/** the socket while the server runs, the server's own @since version 3.34.0 */
		struct s_shadow_stats_ipc* statsIpc;
		/** /codec-first (freerdp_av1_context_set_codec_first()): nullptr, the default, is
		 *  hardware first on any device @since version 3.34.0 */
		char* CodecFirst;
		/** /monitors: one monitor, all of them, or the subsystem's default
		 *  @since version 3.34.0 */
		SHADOW_MONITORS_CHOICE monitorsChoice;
		/** TRUE (the default; /gfx-client-order, FREERDP_SHADOW_GFX_CLIENT_ORDER): of a client's
		 *  GFX capability sets the server confirms the one the client prefers (its last) that
		 *  the server can serve, a set whose codec the server does not send this client coming
		 *  after the others; FALSE: the server's order (GfxCodecOrder)
		 *  @since version 3.34.0 */
		BOOL GfxFollowClientCapsOrder;
#if defined(WITH_GFX_AV2)
		/** av2:fixed-qp (FREERDP_AV2_CONTEXT_OPTION_FIXED_QP): every frame at AV2QP, in constant
		 *  quality; FALSE, the default: libavm codes the key and golden frames finer
		 *  @since version 3.34.0 */
		BOOL AV2FixedQP;
#else
	    BOOL reservedAV2FixedQP;
#endif
#if defined(WITH_GFX_AZURE)
		/** hevc:qp (FREERDP_HEVC_CONTEXT_OPTION_QP): the QP of constant quality
		 *  (FREERDP_HEVC_Q, the default) and hevc:bit-depth: 10 (the default) to clients that
		 *  decode 10-bit HEVC (RDPGFX_CAPS_FLAG_HEVC_10BIT), 8 to the others; 8 for everyone
		 *  @since version 3.35.0 */
		UINT32 HEVCQP;
		UINT32 HEVCBitDepth;
#else
	    UINT32 reservedHEVCTune[2];
#endif
#if defined(WITH_GFX_AZURE)
		/** /gfx-hevc:i444 named: 4:4:4 or the server does not start, in software too; FALSE for
		 *  /gfx-hevc (on), whose chroma is GfxHevcOpen444
		 *  @since version 3.35.0 */
		BOOL GfxHevc444Named;
		/** /gfx-hevc (on), a client that leaves the chroma open (the owner, 2026-12-02): 4:4:4
		 *  whenever an encoder makes it, hardware first choosing only that encoder; set by
		 *  shadow_server_start()
		 *  @since version 3.35.0 */
		BOOL GfxHevcOpen444;
#else
	    BOOL reservedHevcChroma[2];
#endif
		/** what the server can encode, probed in the background (shadow_abilities.c)
		 *  @since version 3.35.0 */
		struct rdp_shadow_abilities* abilities;
		/** a client's choice of the screens shared (ASTATS_PDU_PICK), waiting for the
		 *  subsystem's thread (shadow_subsystem_apply_pick()) @since version 3.35.0 */
		struct rdp_shadow_screen_pick* screenPick;
		/** with SHADOW_MONITORS_CHOICE_SOME the monitors shared, bit N the subsystem's
		 *  monitors[N] @since version 3.35.0 */
		UINT32 monitorsMask;
		/** a QUIC listener is open (/quic, FreeRDP_QuicTransport): one per TCP address, or per
		 *  /quic-address entry  @since version 3.35.0 */
		BOOL quicOpen;
		/** /quic-address: with /ipc-socket, the addresses QUIC listens on (comma separated;
		 *  every address without it)  @since version 3.35.0 */
		char* quicAddress;
		/** /quic:sesman: QUIC comes through the session manager's UDP listener, claimed on the
		 *  control socket of the first connection it relays (sesman/sesman_udp.h)
		 *  @since version 3.35.0 */
		BOOL quicSesman;
		/** /quic-web-port, /quic-web-host: where browsers reach WebTransport when it is not the
		 *  server's own QUIC port (a session manager's port, a port forward), told to web
		 *  clients (ASTATS_PDU_WEBTRANSPORT); 0 / nullptr: the server's own port, and the name
		 *  the client reached the server by  @since version 3.35.0 */
		UINT32 quicWebPort;
		char* quicWebHost;
#if defined(WITH_GFX_AV1)
		/** av1:bit-depth: 0 (the default) 8-bit unless a client names 10 (AV1:<chroma>:10); 10
		 *  to every client that decodes it (RDPGFX_CAPS_FLAG_AV1_10BIT_SUPPORTED); 8 for everyone,
		 *  a client that names 10 is refused. The PO, 2026-12-05: 8 by default until the cost is
		 *  measured @since version 3.35.0 */
		UINT32 AV1BitDepth;
#else
	    UINT32 reservedAV1BitDepth;
#endif
		/** the client threads that run: the server goes only after the last one
		 *  @since version 3.35.0 */
		LONG clientThreads;
#if defined(WITH_GFX_AV2)
		/** av2:bit-depth, as AV1BitDepth: 0 (the default) 8-bit unless a client names 10
		 *  (AV2:<chroma>:10); 10 to every client that decodes it; 8 for everyone, a client that
		 *  names 10 is refused @since version 3.36.0 */
		UINT32 AV2BitDepth;
#else
	    UINT32 reservedAV2BitDepth;
#endif
		/** why the server ends, for its clients (pfnShadowEndReason), set once it does; -1 while
		 *  that is not known yet and they wait for it
		 *  @since version 3.36.0 */
		LONG endReason;
		/** the server's local socket: 0 there is none (any more), 1 it has its name, 2 it has
		 *  another one while the desktop ends (shadow_server_desktop_ends()); under lock
		 *  @since version 3.36.0 */
		UINT32 socketState;
		/** the desktop closed the sharing (shadow_server_sharing_closed())
		 *  @since version 3.36.0 */
		LONG sharingClosed;
		/** /sesman-door: this server waits for a login without a desktop (shadow_door.h),
		 *  nullptr for every other @since version 3.36.0 */
		struct rdp_shadow_door* door;
		/** /free-memory-after: once nobody was connected for so many seconds, the capture lets go
		 *  of its picture buffers until the next client comes; 0 (the default) never. GNOME only
		 *  so far @since version 3.36.0 */
		UINT32 freeMemoryAfter;
	};

	struct rdp_shadow_surface
	{
		rdpShadowServer* server;

		UINT16 x;
		UINT16 y;
		UINT32 width;
		UINT32 height;
		UINT32 scanline;
		DWORD format;
		BYTE* data;

		CRITICAL_SECTION lock;
		REGION16 invalidRegion;
	};

	struct S_RDP_SHADOW_ENTRY_POINTS
	{
		WINPR_ATTR_NODISCARD pfnShadowSubsystemNew New;
		pfnShadowSubsystemFree Free;

		WINPR_ATTR_NODISCARD pfnShadowSubsystemInit Init;
		pfnShadowSubsystemUninit Uninit;

		WINPR_ATTR_NODISCARD pfnShadowSubsystemStart Start;
		pfnShadowSubsystemStop Stop;

		WINPR_ATTR_NODISCARD pfnShadowEnumMonitors EnumMonitors;
	};

	struct rdp_shadow_subsystem
	{
		RDP_SHADOW_ENTRY_POINTS ep;
		HANDLE event;
		UINT32 numMonitors;
		UINT32 captureFrameRate;
		UINT32 selectedMonitor;
		MONITOR_DEF monitors[16];
		MONITOR_DEF virtualScreen;

		/* This event indicates that we have graphic change */
		/* such as screen update and resize. It should not be */
		/* used by subsystem implementation directly */
		rdpShadowMultiClientEvent* updateEvent;

		wMessagePipe* MsgPipe;
		UINT32 pointerX;
		UINT32 pointerY;

		AUDIO_FORMAT* rdpsndFormats;
		size_t nRdpsndFormats;
		AUDIO_FORMAT* audinFormats;
		size_t nAudinFormats;

		WINPR_ATTR_NODISCARD pfnShadowSynchronizeEvent SynchronizeEvent;
		WINPR_ATTR_NODISCARD pfnShadowKeyboardEvent KeyboardEvent;
		WINPR_ATTR_NODISCARD pfnShadowUnicodeKeyboardEvent UnicodeKeyboardEvent;
		WINPR_ATTR_NODISCARD pfnShadowMouseEvent MouseEvent;
		WINPR_ATTR_NODISCARD pfnShadowExtendedMouseEvent ExtendedMouseEvent;
		WINPR_ATTR_NODISCARD pfnShadowChannelAudinServerReceiveSamples AudinServerReceiveSamples;

		WINPR_ATTR_NODISCARD pfnShadowAuthenticate Authenticate;
		WINPR_ATTR_NODISCARD pfnShadowClientConnect ClientConnect;
		pfnShadowClientDisconnect ClientDisconnect;
		WINPR_ATTR_NODISCARD pfnShadowClientCapabilities ClientCapabilities;

		rdpShadowServer* server;

		WINPR_ATTR_NODISCARD pfnShadowRelMouseEvent RelMouseEvent; /** @since version 3.15.0 */

		/* all three, or a client gets no clipboard channel from the core */
		WINPR_ATTR_NODISCARD pfnShadowClipboardOffer ClipboardOffer; /** @since version 3.34.0 */
		WINPR_ATTR_NODISCARD pfnShadowClipboardRead ClipboardRead;   /** @since version 3.34.0 */
		WINPR_ATTR_NODISCARD pfnShadowClipboardProvide
		    ClipboardProvide; /** @since version 3.34.0 */
		/* it can wait for files, see SHADOW_CLIPBOARD_MIME_URI_LIST: the clients may copy them */
		BOOL ClipboardFiles; /** @since version 3.34.0 */

		WINPR_ATTR_NODISCARD pfnShadowClientResize ClientResize; /** @since version 3.34.0 */
		WINPR_ATTR_NODISCARD pfnShadowClientLayout ClientLayout; /** @since version 3.34.0 */

		/** the frame published now (shadow_subsystem_frame_update()): when its capture started
		 *  (winpr_GetTickCount64NS(); 0: not a capture, or the backend does not tell) and how
		 *  long it took, for the clients' counters @since version 3.34.0 */
		UINT64 captureStartNs;
		UINT64 captureNs; /** @since version 3.34.0 */
		/** whether this subsystem can share all monitors, set in its Init
		 *  @since version 3.34.0 */
		SHADOW_ALL_MONITORS allMonitors;

		/** the session's virtual camera, for a subsystem that has one (both, or neither) */
		WINPR_ATTR_NODISCARD pfnShadowCameraSample CameraSample; /** @since version 3.34.0 */
		pfnShadowCameraStop CameraStop;                          /** @since version 3.34.0 */

		/** which choices of screens this subsystem applies while clients are connected
		 *  (SHADOW_LIVE_PICK_*, set in its Init): it then calls shadow_subsystem_apply_pick()
		 *  on its own thread, where it captures. 0: a client's pick is answered "this server
		 *  can't change its screens live". @since version 3.35.0 */
		UINT32 LivePick;
		/** optional, see pfnShadowPickScreens @since version 3.35.0 */
		WINPR_ATTR_NODISCARD pfnShadowPickScreens PickScreens;
		/** optional, see pfnShadowEndReason @since version 3.36.0 */
		WINPR_ATTR_NODISCARD pfnShadowEndReason EndReason;
		/** optional, see pfnShadowClientLoggedIn @since version 3.36.0 */
		pfnShadowClientLoggedIn ClientLoggedIn;
	};

/** a single screen @since version 3.35.0 */
#define SHADOW_LIVE_PICK_ONE 0x01u
/** every screen (with allMonitors not SHADOW_ALL_MONITORS_NONE) @since version 3.35.0 */
#define SHADOW_LIVE_PICK_ALL 0x02u
/** several screens, not all: SHADOW_MONITORS_CHOICE_SOME @since version 3.35.0 */
#define SHADOW_LIVE_PICK_SOME 0x04u

/* Definition of message between subsystem and clients */
#define SHADOW_MSG_IN_REFRESH_REQUEST_ID 1001

	typedef struct S_SHADOW_MSG_OUT SHADOW_MSG_OUT;
	typedef void (*MSG_OUT_FREE_FN)(UINT32 id,
	                                SHADOW_MSG_OUT* msg); /* function to free SHADOW_MSG_OUT */

	struct S_SHADOW_MSG_OUT
	{
		LONG refCount; /* InterlockedIncrement() and InterlockedDecrement() take a LONG* */
		MSG_OUT_FREE_FN Free;
	};

#define SHADOW_MSG_OUT_POINTER_POSITION_UPDATE_ID 2001
#define SHADOW_MSG_OUT_POINTER_ALPHA_UPDATE_ID 2002
#define SHADOW_MSG_OUT_AUDIO_OUT_SAMPLES_ID 2003
#define SHADOW_MSG_OUT_AUDIO_OUT_VOLUME_ID 2004

	typedef struct
	{
		SHADOW_MSG_OUT common;
		UINT32 xPos;
		UINT32 yPos;
	} SHADOW_MSG_OUT_POINTER_POSITION_UPDATE;

	typedef struct
	{
		SHADOW_MSG_OUT common;
		UINT32 xHot;
		UINT32 yHot;
		UINT32 width;
		UINT32 height;
		UINT32 lengthAndMask;
		UINT32 lengthXorMask;
		BYTE* xorMaskData;
		BYTE* andMaskData;
	} SHADOW_MSG_OUT_POINTER_ALPHA_UPDATE;

	typedef struct
	{
		SHADOW_MSG_OUT common;
		AUDIO_FORMAT* audio_format;
		void* buf;
		size_t nFrames;
		UINT16 wTimestamp;
	} SHADOW_MSG_OUT_AUDIO_OUT_SAMPLES;

	typedef struct
	{
		SHADOW_MSG_OUT common;
		UINT16 left;
		UINT16 right;
	} SHADOW_MSG_OUT_AUDIO_OUT_VOLUME;

	FREERDP_API void shadow_subsystem_set_entry_builtin(const char* name);
	FREERDP_API void shadow_subsystem_set_entry(pfnShadowSubsystemEntry pEntry);

	/** @brief Add a subsystem to the ones the server may use.
	 *
	 *  When more than one is added (and none is set with \b shadow_subsystem_set_entry), the
	 *  server uses the first that finds a monitor, in the order they were added. The command
	 *  line option \b /subsystem changes that order.
	 *
	 *  @param name The name \b /subsystem knows it by
	 *  @param pEntry The subsystem's entry function
	 *
	 *  @return \b TRUE for success, \b FALSE for an invalid argument or too many subsystems
	 *
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL shadow_subsystem_add_entry(const char* name, pfnShadowSubsystemEntry pEntry);

#if !defined(WITHOUT_FREERDP_3x_DEPRECATED)
	WINPR_DEPRECATED_VAR(
	    "[since 3.4.0] Use shadow_subsystem_pointer_convert_alpha_pointer_data_to_format instead",
	    WINPR_ATTR_NODISCARD FREERDP_API int shadow_subsystem_pointer_convert_alpha_pointer_data(
	        const BYTE* WINPR_RESTRICT pixels, BOOL premultiplied, UINT32 width, UINT32 height,
	        SHADOW_MSG_OUT_POINTER_ALPHA_UPDATE* WINPR_RESTRICT pointerColor));
#endif

	/** @brief Convert a pointer image from input format to RDP specific encoding
	 *
	 *  @param pixels A pointer to the pixel data
	 *  @param format The pixel format of the pointer image
	 *  @param premultiplied Premultiplied format, requires scaling of pixel colors
	 *  @param width The width in pixels of the pointer
	 *  @param height The height of the pointer
	 *  @param pointerColor A pointer to the struct that can hold the encoded data
	 *
	 *  @return \b >=0 for success, \b <0 for any failure
	 *
	 *  @since version 3.4.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API int shadow_subsystem_pointer_convert_alpha_pointer_data_to_format(
	    const BYTE* WINPR_RESTRICT pixels, UINT32 format, BOOL premultiplied, UINT32 width,
	    UINT32 height, SHADOW_MSG_OUT_POINTER_ALPHA_UPDATE* WINPR_RESTRICT pointerColor);

	WINPR_ATTR_NODISCARD
	FREERDP_API int shadow_server_parse_command_line(rdpShadowServer* server, int argc, char** argv,
	                                                 COMMAND_LINE_ARGUMENT_A* cargs);

	WINPR_ATTR_NODISCARD
	FREERDP_API int shadow_server_command_line_status_print(rdpShadowServer* server, int argc,
	                                                        char** argv, int status,
	                                                        const COMMAND_LINE_ARGUMENT_A* cargs);

	WINPR_ATTR_NODISCARD
	FREERDP_API int shadow_server_start(rdpShadowServer* server);

	FREERDP_API int shadow_server_stop(rdpShadowServer* server);

	WINPR_ATTR_NODISCARD
	FREERDP_API int shadow_server_init(rdpShadowServer* server);

	FREERDP_API int shadow_server_uninit(rdpShadowServer* server);

	WINPR_ATTR_NODISCARD
	FREERDP_API UINT32 shadow_enum_monitors(MONITOR_DEF* monitors, UINT32 maxMonitors);

	/** Puts the monitors a subsystem found in the form the server uses: moved so that the top left
	 *  of their bounding box is 0,0 (a monitor may be left of or above the primary one), the
	 *  primary one (MONITOR_PRIMARY, else the first) at index 0 with only it flagged, the others in
	 *  their order. Fails on no monitors, an empty one, or a box wider or taller than UINT16_MAX.
	 *  @since version 3.34.0 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL shadow_monitors_normalize(MONITOR_DEF* monitors, UINT32 count);

	/** What a subsystem has to know of its desktop, a variable of the environment by its name. A
	 *  server that ran before its desktop was told it instead (shadow_subsystem_set_env()): an
	 *  environment can't be changed safely while threads run.
	 *  @return nullptr when it is not set or empty
	 *  @since version 3.36.0 */
	WINPR_ATTR_NODISCARD
	FREERDP_API const char* shadow_subsystem_env(const char* name);

	/** Tells it, from now on in place of the environment's. Before the subsystem is made, on the
	 *  thread that makes it. value: "" for not set
	 *  @since version 3.36.0 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL shadow_subsystem_set_env(const char* name, const char* value);

	FREERDP_API void shadow_server_free(rdpShadowServer* server);

	WINPR_ATTR_MALLOC(shadow_server_free, 1)
	WINPR_ATTR_NODISCARD
	FREERDP_API rdpShadowServer* shadow_server_new(void);

	WINPR_ATTR_NODISCARD
	FREERDP_API int shadow_capture_align_clip_rect(RECTANGLE_16* rect, const RECTANGLE_16* clip);

#if !defined(WITHOUT_FREERDP_3x_DEPRECATED)
	WINPR_DEPRECATED_VAR("[since 3.4.0] Use shadow_capture_compare_with_format",
	                     WINPR_ATTR_NODISCARD FREERDP_API int shadow_capture_compare(
	                         const BYTE* WINPR_RESTRICT pData1, UINT32 nStep1, UINT32 nWidth,
	                         UINT32 nHeight, const BYTE* WINPR_RESTRICT pData2, UINT32 nStep2,
	                         RECTANGLE_16* WINPR_RESTRICT rect));
#endif

	/** @brief Compare two framebuffer images of possibly different formats with each other
	 *
	 *  @param pData1  A pointer to the data of image 1
	 *  @param format1 The format of image 1
	 *  @param nStep1  The line width in bytes of image 1
	 *  @param nWidth  The line width in pixels of image 1
	 *  @param nHeight The height of image 1
	 *  @param pData2  A pointer to the data of image 2
	 *  @param format2 The format of image 2
	 *  @param nStep2  The line width in bytes of image 2
	 *  @param rect A pointer to the rectangle of the images to compare
	 *
	 *  @return \b 0 if equal, \b >0 if not equal and \b <0 for any error
	 *
	 *  @since version 3.4.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API int shadow_capture_compare_with_format(const BYTE* WINPR_RESTRICT pData1,
	                                                   UINT32 format1, UINT32 nStep1, UINT32 nWidth,
	                                                   UINT32 nHeight,
	                                                   const BYTE* WINPR_RESTRICT pData2,
	                                                   UINT32 format2, UINT32 nStep2,
	                                                   RECTANGLE_16* WINPR_RESTRICT rect);

	/** Publishes the surface's frame to the clients and waits until every one has taken it (after a
	 *  frame published with shadow_subsystem_frame_publish(), it waits for that one first). */
	FREERDP_API void shadow_subsystem_frame_update(rdpShadowSubsystem* subsystem);

	/** A subsystem that captures the next frame while the clients encode this one: publishes the
	 *  surface's frame and returns at once. Until shadow_subsystem_frame_wait() returns, the
	 *  clients read the surface (data, invalid region): the subsystem may only read it, and
	 *  captures into a buffer of its own. @since version 3.34.0 */
	FREERDP_API void shadow_subsystem_frame_publish(rdpShadowSubsystem* subsystem);

	/** what a subsystem that makes screens does for a client (shadow_subsystem_ask_screens()) */
	typedef enum
	{
		SHADOW_SCREENS_ACT_KEEP = 0, /**< nothing: the session's screens stay */
		SHADOW_SCREENS_ACT_FOLLOW,   /**< the client's screens, by the subsystem's own rules */
		SHADOW_SCREENS_ACT_MAKE      /**< the client's screens, the session's others go */
	} SHADOW_SCREENS_ACT;

	/**
	 * A client connects (connecting) or changes its own screens later: may it change the
	 * session's? The screens belong to the client that made them until it leaves or stays
	 * silent for SHADOW_SCREENS_SILENT_MS; nobody else changes them. An answer that lets the
	 * client make screens makes it the owner. The client gets to know the result
	 * (ASTATS_PDU_SCREENS_DID) when it named a wish ("Screens on the server"), or when another
	 * device's screens were kept.
	 *
	 * @param monitors the client's monitors; nullptr with count 0: this subsystem makes no
	 * screens
	 * @param hadClient a client's screens were in the session before
	 * @param keeps without a wish the subsystem's own rule keeps the screens anyway
	 * @since version 3.35.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API SHADOW_SCREENS_ACT shadow_subsystem_ask_screens(rdpShadowSubsystem* subsystem,
	                                                            rdpShadowClient* client,
	                                                            const rdpMonitor* monitors,
	                                                            UINT32 count, BOOL hadClient,
	                                                            BOOL keeps, BOOL connecting);

	/**
	 * The same question from a subsystem whose newest client decides about the screens, whoever
	 * made them (KWin, wlroots): TRUE, it may change them. With a wish ("Screens on the server")
	 * the client gets its answer when it connects, and "keep" keeps them.
	 *
	 * @param makes this session's screens can be made (not a real desktop's)
	 * @since version 3.35.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL shadow_subsystem_newest_makes_screens(rdpShadowSubsystem* subsystem,
	                                                       rdpShadowClient* client, BOOL makes,
	                                                       BOOL connecting);

	/** Tells the user of a client (nullptr: of every client) something about the server the
	 *  session does not show, a whole sentence (ASTATS_NOTICE_SERVER); a client without the
	 *  FreeRDP::Advanced::Stats channel gets nothing. @since version 3.34.0 */
	FREERDP_API void shadow_subsystem_notice(rdpShadowSubsystem* subsystem, rdpShadowClient* client,
	                                         const char* text);

	/** A subsystem's desktop said that it is about to end (ends), or is still there a while later:
	 *  meanwhile a server behind the session manager takes no new login. The session manager finds
	 *  none, waits for the end and hands the login to the next desktop. The clients that are in
	 *  stay. Any thread. @since version 3.36.0 */
	FREERDP_API void shadow_server_desktop_ends(rdpShadowServer* server, BOOL ends);

	/** Checks the password of the account this server runs as, with PAM (the service
	 *  "freerdp-shadow" when the system has one, else "login"). Any other user is refused, and
	 *  so is everyone in a build without PAM.
	 *  @return 1 when it is right, -1 when it is not
	 *  @since version 3.36.0 */
	WINPR_ATTR_NODISCARD
	FREERDP_API int shadow_login_check(const char* user, const char* password);

	/** A subsystem's desktop closed the sharing, so the server ends. The sessions of its clients
	 *  end at once; only then the subsystem is asked for the reason (pfnShadowEndReason), which
	 *  may take a few seconds here, and the clients are told. Any thread.
	 *  @since version 3.36.0 */
	FREERDP_API void shadow_server_sharing_closed(rdpShadowServer* server);

	/** Waits until every client has taken the frame published last (at once when none is out);
	 *  then the subsystem may write the surface again. @since version 3.34.0 */
	FREERDP_API void shadow_subsystem_frame_wait(rdpShadowSubsystem* subsystem);

	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL shadow_client_post_msg(rdpShadowClient* client, void* context, UINT32 type,
	                                        SHADOW_MSG_OUT* msg, void* lParam);

	WINPR_ATTR_NODISCARD
	FREERDP_API int shadow_client_boardcast_msg(rdpShadowServer* server, void* context, UINT32 type,
	                                            SHADOW_MSG_OUT* msg, void* lParam);

	WINPR_ATTR_NODISCARD
	FREERDP_API int shadow_client_boardcast_quit(rdpShadowServer* server, int nExitCode);

	/** The session's clipboard changed, and not through ClipboardOffer.
	 *
	 *  @param server The server
	 *  @param mimeTypes What the session offers now
	 *  @param count The number of mime types, 0 for an empty clipboard
	 *
	 *  @return \b TRUE for success, \b FALSE otherwise
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL shadow_clipboard_session_changed(rdpShadowServer* server,
	                                                  const char* const* mimeTypes, size_t count);

	/** The answer to ClipboardRead.
	 *
	 *  @param server The server
	 *  @param data What the session holds in that mime type, nullptr on a failure
	 *  @param size The size of \b data
	 *
	 *  @return \b TRUE for success, \b FALSE when no read was waiting
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL shadow_clipboard_session_data(rdpShadowServer* server, const BYTE* data,
	                                               size_t size);

	/** The session pastes what a client offered: ClipboardProvide gets the answer.
	 *
	 *  @param server The server
	 *  @param request Any number of the subsystem's, ClipboardProvide gets it back
	 *  @param mimeType One of the mime types of ClipboardOffer
	 *
	 *  @return \b TRUE for success, \b FALSE otherwise
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL shadow_clipboard_session_request(rdpShadowServer* server, UINT32 request,
	                                                  const char* mimeType);

	WINPR_ATTR_NODISCARD
	FREERDP_API UINT32 shadow_encoder_preferred_fps(rdpShadowEncoder* encoder);

	WINPR_ATTR_NODISCARD
	FREERDP_API UINT32 shadow_encoder_inflight_frames(rdpShadowEncoder* encoder);

	/** The capture rate for a subsystem that follows its clients' suggestions
	 *  (shadow_encoder_preferred_fps()): the highest one of the connected clients, so that a slow
	 *  or stalled client does not slow the others (it skips frames instead).
	 *  @param current the rate to keep when no client suggests one
	 *  @since version 3.34.0 */
	WINPR_ATTR_NODISCARD
	FREERDP_API UINT32 shadow_subsystem_capture_rate(rdpShadowSubsystem* subsystem, UINT32 current);

	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL shadow_screen_resize(rdpShadowScreen* screen);

	/** On the subsystem's capture thread, between two captures, for a subsystem with LivePick:
	 *  applies a client's choice of screens if one waits (waits for the clients to take the
	 *  frame, shares the chosen screens, resizes the screen, which sends the clients a Reset
	 *  Graphics), else returns at once. @since version 3.35.0 */
	FREERDP_API void shadow_subsystem_apply_pick(rdpShadowSubsystem* subsystem);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_H */
