/**
 * FreeRDP: A Remote Desktop Protocol Implementation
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

#include <freerdp/config.h>

#include <winpr/crt.h>
#include <winpr/ssl.h>
#include <winpr/path.h>
#include <winpr/cmdline.h>
#include <winpr/winsock.h>

#include <winpr/tools/makecert.h>

#include <freerdp/server/shadow.h>
#include <freerdp/settings.h>

#include <freerdp/log.h>

#if !defined(_WIN32)
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>

#include <winpr/synch.h>
#include <winpr/thread.h>
#else
#include "../Win/win_stop.h"
#endif

#if defined(WITH_SHADOW_CAMERA_MAC)
#include <string.h>

#include "camera_activate.h"
#endif
#define TAG SERVER_TAG("shadow")

WINPR_ATTR_NODISCARD
static const char* boolstr(BOOL val)
{
	return val ? "TRUE" : "FALSE";
}

static void dump_security_settings(const rdpSettings* settings)
{
	WINPR_ASSERT(settings);
	const BOOL nla = freerdp_settings_get_bool(settings, FreeRDP_NlaSecurity);
	const BOOL ext = freerdp_settings_get_bool(settings, FreeRDP_ExtSecurity);
	const BOOL tls = freerdp_settings_get_bool(settings, FreeRDP_TlsSecurity);
	const BOOL rdp = freerdp_settings_get_bool(settings, FreeRDP_RdpSecurity);
	const BOOL aad = freerdp_settings_get_bool(settings, FreeRDP_AadSecurity);
	const BOOL rdstls = freerdp_settings_get_bool(settings, FreeRDP_RdstlsSecurity);

	WLog_INFO(TAG, "security: RDP:%s, TLS:%s, NLA:%s, EXT:%s, AAD:%s, RDSTLS:%s", boolstr(rdp),
	          boolstr(tls), boolstr(nla), boolstr(ext), boolstr(aad), boolstr(rdstls));
}

#if !defined(_WIN32)
/* SIGTERM (a service manager's stop) and SIGINT end the server as its own end does: the clients
 * are told, so they know at once instead of at their idle timeout (QUIC: 30 s), held keys are
 * released, an unlocked screen is locked again. The whole stop has this long, whatever hangs: a
 * stuck client never holds up a service's restart. */
#define STOP_LIMIT_MS 3000

static const int stopSignals[] = { SIGTERM, SIGINT };
static int stopPipe[2] = { -1, -1 };

/* a signal handler: write() and nothing else */
static void stop_signal(int signum)
{
	const int saved = errno;
	const unsigned char number = (unsigned char)signum;
	const ssize_t rc = write(stopPipe[1], &number, sizeof(number));
	WINPR_UNUSED(rc);
	errno = saved;
}

/* TRUE: stopPipe[0] is readable once SIGTERM or SIGINT came. The first one stops the server
 * cleanly, a second one ends the process at once (SA_RESETHAND). One that is ignored (SIGINT of a
 * shell's background job) stays ignored. */
WINPR_ATTR_NODISCARD
static BOOL stop_signals_install(void)
{
	if (pipe(stopPipe) != 0)
		return FALSE;
	for (size_t x = 0; x < ARRAYSIZE(stopPipe); x++)
	{
		if ((fcntl(stopPipe[x], F_SETFD, FD_CLOEXEC) != 0) ||
		    (fcntl(stopPipe[x], F_SETFL, O_NONBLOCK) != 0))
			return FALSE;
	}

	for (size_t x = 0; x < ARRAYSIZE(stopSignals); x++)
	{
		struct sigaction old = WINPR_C_ARRAY_INIT;
		if ((sigaction(stopSignals[x], nullptr, &old) == 0) && (old.sa_handler == SIG_IGN))
			continue;
		struct sigaction action = WINPR_C_ARRAY_INIT;
		action.sa_handler = stop_signal;
		action.sa_flags = (int)(SA_RESTART | SA_RESETHAND);
		(void)sigemptyset(&action.sa_mask);
		if (sigaction(stopSignals[x], &action, nullptr) != 0)
			return FALSE;
	}
	return TRUE;
}

/* from here a signal ends the process at once, as without all this */
static void stop_signals_remove(void)
{
	for (size_t x = 0; x < ARRAYSIZE(stopSignals); x++)
	{
		struct sigaction old = WINPR_C_ARRAY_INIT;
		if ((sigaction(stopSignals[x], nullptr, &old) == 0) && (old.sa_handler == stop_signal))
			(void)signal(stopSignals[x], SIG_DFL);
	}
}

/* the hard limit: no log (its lock may be what hangs), no atexit handlers */
WINPR_ATTR_NODISCARD
static DWORD WINAPI stop_limit_thread(WINPR_ATTR_UNUSED LPVOID arg)
{
	static const char text[] =
	    "freerdp-shadow-cli: the clean stop took too long, the process ends now\n";
	Sleep(STOP_LIMIT_MS);
	const ssize_t rc = write(STDERR_FILENO, text, sizeof(text) - 1);
	WINPR_UNUSED(rc);
	_exit(0);
	return 0;
}

/* until the server ended by itself (FALSE) or a signal asks for its end (TRUE) */
WINPR_ATTR_NODISCARD
static BOOL wait_for_stop(rdpShadowServer* server)
{
	HANDLE stopEvent = nullptr;
	if (!stop_signals_install() ||
	    !(stopEvent = CreateFileDescriptorEvent(nullptr, FALSE, FALSE, stopPipe[0], WINPR_FD_READ)))
	{
		WLog_WARN(TAG, "no clean stop on SIGTERM");
		stop_signals_remove();
		(void)WaitForSingleObject(server->thread, INFINITE);
		return FALSE;
	}

	HANDLE handles[] = { server->thread, stopEvent };
	const DWORD status = WaitForMultipleObjects(ARRAYSIZE(handles), handles, FALSE, INFINITE);
	(void)CloseHandle(stopEvent);
	if (status != WAIT_OBJECT_0 + 1)
	{
		stop_signals_remove();
		return FALSE;
	}

	HANDLE limit = CreateThread(nullptr, 0, stop_limit_thread, nullptr, 0, nullptr);
	if (!limit)
		_exit(0); /* never a stop without its limit */
	(void)CloseHandle(limit);

	unsigned char number = 0;
	const ssize_t rc = read(stopPipe[0], &number, sizeof(number));
	WINPR_UNUSED(rc);
	WLog_INFO(TAG, "%s: the server stops", (number == SIGINT) ? "SIGINT" : "SIGTERM");
	return TRUE;
}
#else
/* the messages of this thread's windows, until WM_QUIT (FALSE) or until freerdp-shadow-service asks
 * for the server's end (TRUE); the service ends the process when that takes too long */
WINPR_ATTR_NODISCARD
static BOOL wait_for_stop(void)
{
	MSG msg = WINPR_C_ARRAY_INIT;
	HANDLE stopEvent = win_shadow_stop_event_open();
	BOOL stop = FALSE;

	while (stopEvent && !stop)
	{
		while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE))
		{
			if (msg.message == WM_QUIT)
			{
				(void)CloseHandle(stopEvent);
				return FALSE;
			}
			TranslateMessage(&msg);
			DispatchMessage(&msg);
		}

		const DWORD status = MsgWaitForMultipleObjects(1, &stopEvent, FALSE, INFINITE, QS_ALLINPUT);
		if (status == WAIT_OBJECT_0)
			stop = TRUE;
		else if (status != WAIT_OBJECT_0 + 1)
		{
			WLog_WARN(TAG, "no clean stop: waiting failed with 0x%08lX", GetLastError());
			break;
		}
	}
	if (stopEvent)
		(void)CloseHandle(stopEvent);
	if (stop)
	{
		WLog_INFO(TAG, "freerdp-shadow-service: the server stops");
		return TRUE;
	}

	while (GetMessage(&msg, nullptr, 0, 0))
	{
		TranslateMessage(&msg);
		DispatchMessage(&msg);
	}
	return FALSE;
}
#endif

int main(int argc, char** argv)
{
#if defined(WITH_SHADOW_CAMERA_MAC)
	/* the camera extension's commands (activate, deactivate, status, pattern): an
	 * OSSystemExtensionRequest has to come from the app's main executable, this one */
	if ((argc > 1) && (strcmp(argv[1], "--camera-extension") == 0))
		return cam_mac_camera_main(argc - 1, &argv[1]);
#endif
	int status = 0;
	DWORD dwExitCode = 0;
	COMMAND_LINE_ARGUMENT_A shadow_args[] = {
		{ "log-filters", COMMAND_LINE_VALUE_REQUIRED, "<tag>:<level>[,<tag>:<level>[,...]]",
		  nullptr, nullptr, -1, nullptr, "Set logger filters, see wLog(7) for details" },
		{ "log-level", COMMAND_LINE_VALUE_REQUIRED, "[OFF|FATAL|ERROR|WARN|INFO|DEBUG|TRACE]",
		  nullptr, nullptr, -1, nullptr, "Set the default log level, see wLog(7) for details" },
		{ "port", COMMAND_LINE_VALUE_REQUIRED, "<number>", nullptr, nullptr, -1, nullptr,
		  "Server port" },
		{ "ipc-socket", COMMAND_LINE_VALUE_REQUIRED, "<ipc-socket>", nullptr, nullptr, -1, nullptr,
		  "Server IPC socket" },
		{ "bind-address", COMMAND_LINE_VALUE_REQUIRED, "<bind-address>[,<another address>, ...]",
		  nullptr, nullptr, -1, nullptr,
		  "An address to bind to. Use '[<ipv6>]' for IPv6 addresses, e.g. '[::1]' for "
		  "localhost" },
		{ "server-side-cursor", COMMAND_LINE_VALUE_BOOL, nullptr, nullptr, nullptr, -1, nullptr,
		  "hide mouse cursor in RDP client." },
		{ "monitors", COMMAND_LINE_VALUE_OPTIONAL, "<0,1,2...|all>", nullptr, nullptr, -1, nullptr,
		  "Share one monitor, or all of them where the subsystem can; without a value, list them" },
		{ "subsystem", COMMAND_LINE_VALUE_OPTIONAL, "<name>[,<name>...]", nullptr, nullptr, -1,
		  nullptr, "Subsystems to try, in this order, or list them" },
		{ "max-connections", COMMAND_LINE_VALUE_REQUIRED, "<number>", nullptr, nullptr, -1, nullptr,
		  "maximum connections allowed to server, 0 to deactivate" },
		{ "mouse-relative", COMMAND_LINE_VALUE_BOOL, nullptr, nullptr, nullptr, -1, nullptr,
		  "enable support for relative mouse events" },
		{ "rect", COMMAND_LINE_VALUE_REQUIRED, "<x,y,w,h>", nullptr, nullptr, -1, nullptr,
		  "Select rectangle within monitor to share" },
		{ "auth", COMMAND_LINE_VALUE_BOOL, nullptr, BoolValueTrue, nullptr, -1, nullptr,
		  "Clients must authenticate" },
		{ "remote-guard", COMMAND_LINE_VALUE_BOOL, nullptr, BoolValueFalse, nullptr, -1, nullptr,
		  "Remote credential guard" },
		{ "restricted-admin", COMMAND_LINE_VALUE_BOOL, nullptr, BoolValueTrue, nullptr, -1, nullptr,
		  "Restricted Admin" },
		{ "vmconnect", COMMAND_LINE_VALUE_FLAG | COMMAND_LINE_VALUE_BOOL, nullptr, BoolValueFalse,
		  nullptr, -1, nullptr, "Hyper-V console server (bind on vsock://1)" },
		{ "may-view", COMMAND_LINE_VALUE_BOOL, nullptr, BoolValueTrue, nullptr, -1, nullptr,
		  "Clients may view without prompt" },
		{ "may-interact", COMMAND_LINE_VALUE_BOOL, nullptr, BoolValueTrue, nullptr, -1, nullptr,
		  "Clients may interact without prompt" },
		{ "sec", COMMAND_LINE_VALUE_REQUIRED, "<rdp|tls|nla|ext>", nullptr, nullptr, -1, nullptr,
		  "force specific protocol security" },
		{ "sec-rdp", COMMAND_LINE_VALUE_BOOL, nullptr, BoolValueTrue, nullptr, -1, nullptr,
		  "rdp protocol security" },
		{ "sec-tls", COMMAND_LINE_VALUE_BOOL, nullptr, BoolValueTrue, nullptr, -1, nullptr,
		  "tls protocol security" },
		{ "sec-nla", COMMAND_LINE_VALUE_BOOL, nullptr, BoolValueTrue, nullptr, -1, nullptr,
		  "nla protocol security" },
		{ "sec-ext", COMMAND_LINE_VALUE_BOOL, nullptr, BoolValueTrue, nullptr, -1, nullptr,
		  "nla extended protocol security" },
		{ "sam-file", COMMAND_LINE_VALUE_REQUIRED, "<file>", nullptr, nullptr, -1, nullptr,
		  "NTLM SAM file for NLA authentication" },
		{ "keytab", COMMAND_LINE_VALUE_REQUIRED, "<file>", nullptr, nullptr, -1, nullptr,
		  "Kerberos keytab file for NLA authentication" },
		{ "ccache", COMMAND_LINE_VALUE_REQUIRED, "<file>", nullptr, nullptr, -1, nullptr,
		  "Kerberos host ccache file for NLA authentication" },
		{ "tls-secrets-file", COMMAND_LINE_VALUE_REQUIRED, "<file>", nullptr, nullptr, -1, nullptr,
		  "file where tls secrets shall be stored" },
		{ "nsc", COMMAND_LINE_VALUE_BOOL, nullptr, BoolValueTrue, nullptr, -1, nullptr,
		  "Allow NSC codec" },
		{ "rfx", COMMAND_LINE_VALUE_BOOL, nullptr, BoolValueTrue, nullptr, -1, nullptr,
		  "Allow RFX surface bits" },
		{ "gfx", COMMAND_LINE_VALUE_BOOL, nullptr, BoolValueTrue, nullptr, -1, nullptr,
		  "Allow GFX pipeline" },
#if defined(WITH_RDPEUDP_SERVER)
		{ "multitransport", COMMAND_LINE_VALUE_BOOL, nullptr, BoolValueFalse, nullptr, -1, nullptr,
		  "[experimental] Offer clients the UDP multitransport tunnel" },
#endif
#if defined(WITH_SHADOW_SESMAN_UDP)
		{ "sesman-door", COMMAND_LINE_VALUE_BOOL, nullptr, BoolValueFalse, nullptr, -1, nullptr,
		  "The session manager's: start without a desktop, take QUIC clients and check their "
		  "login, then ask the session manager for the desktop. Needs /ipc-socket and "
		  "/quic:sesman" },
#endif
#if defined(WITH_QUIC)
		{ "quic", COMMAND_LINE_VALUE_OPTIONAL, "[<port>|sesman]", nullptr, nullptr, -1, nullptr,
		  "[experimental] Also serve RDP over QUIC, our own transport (clients ask with /quic), "
		  "on the TCP port's UDP: one port for TCP, RDP-UDP and QUIC. <port>: on that UDP port "
		  "instead. sesman: through the session manager's UDP port (it passes that)" },
		{ "quic-address", COMMAND_LINE_VALUE_REQUIRED, "<address>[,<address>...]", nullptr, nullptr,
		  -1, nullptr,
		  "[experimental] With /ipc-socket: the addresses QUIC listens on (IPv6 in brackets; "
		  "every address without it). A session manager passes its own" },
		{ "quic-web", COMMAND_LINE_VALUE_REQUIRED, "<origin>[,<origin>...]", nullptr, nullptr, -1,
		  nullptr,
		  "[experimental] With /quic: browsers on these pages (e.g. https://rdp.example.org) may "
		  "connect over WebTransport, on the same UDP port. Off unless named. Its certificates "
		  "are kept a year ahead beside the server's own (shadow/webtransport, hashes.json), and "
		  "a web client is told them in a session, so it connects so next time by itself" },
		{ "quic-web-port", COMMAND_LINE_VALUE_REQUIRED, "<port>", nullptr, nullptr, -1, nullptr,
		  "[experimental] With /quic-web: the UDP port browsers reach, when it is not this "
		  "server's own (/quic:sesman: the session manager's port; a port forward)" },
		{ "quic-web-host", COMMAND_LINE_VALUE_REQUIRED, "<name>", nullptr, nullptr, -1, nullptr,
		  "[experimental] With /quic-web: the host name browsers reach, when it is not the name "
		  "a web client already uses for this server" },
		{ "quic-cc", COMMAND_LINE_VALUE_REQUIRED, "bbr|cubic|reno", nullptr, nullptr, -1, nullptr,
		  "[experimental] QUIC congestion control the picture is sent with, for clients that name "
		  "none: bbr unless named (a client's /quic-cc comes first). bbr keeps the picture smooth "
		  "on a lossy link (Wi-Fi, mobile, long distance); on a slow link shared with others' "
		  "downloads it takes most of it, there cubic leaves them room" },
#endif
#if defined(WITH_GFX_AV1)
		{ "gfx-av1", COMMAND_LINE_VALUE_OPTIONAL, "[:profile:[low|high|0|1]|off]", BoolValueTrue,
		  nullptr, -1, nullptr, "Allow GFX pipeline AV1 codec extension" },
#endif
#if defined(WITH_GFX_AV2)
		{ "gfx-av2", COMMAND_LINE_VALUE_OPTIONAL, "[:profile:[low|high|0|1]|off]", BoolValueTrue,
		  nullptr, -1, nullptr, "Allow GFX pipeline AV2 codec extension" },
#endif
		{ "config-file", COMMAND_LINE_VALUE_REQUIRED, "<path>", nullptr, nullptr, -1, nullptr,
		  "The configuration file: FREERDP_SHADOW_* settings as KEY=VALUE lines, under the "
		  "environment's and the command line's (default: shadow/shadow.conf in the FreeRDP "
		  "config directory, if there is one)" },
		{ "gfx-client-order", COMMAND_LINE_VALUE_BOOL, nullptr, BoolValueTrue, nullptr, -1, nullptr,
		  "Confirm the GFX capability set the client prefers (the last it lists) of those the "
		  "server can serve; one whose codec the server does not send comes after the others. "
		  "On by default; -gfx-client-order: the server's own order (/gfx-codec-order)" },
		{ "gfx-codec-order", COMMAND_LINE_VALUE_REQUIRED, "<codec>[,<codec>...]", nullptr, nullptr,
		  -1, nullptr,
		  "The order the GFX codecs are tried in, of hevc, av1, av2, avc444, avc420, rfx, "
		  "progressive, planar: the ones given first, the others after them in this order (the "
		  "first three are the codec system's server order, FREERDP_CODEC_ORDER server=). It "
		  "only ranks: the /gfx-<codec> switches and the client decide which can be used. With "
		  "/gfx-client-order (the default) the client picks the capability set and this order "
		  "ranks the codecs that set allows" },
		{ "gfx-progressive", COMMAND_LINE_VALUE_BOOL, nullptr, BoolValueTrue, nullptr, -1, nullptr,
		  "Allow GFX progressive codec" },
		{ "gfx-rfx", COMMAND_LINE_VALUE_BOOL, nullptr, BoolValueTrue, nullptr, -1, nullptr,
		  "Allow GFX RFX codec" },
		{ "gfx-planar", COMMAND_LINE_VALUE_BOOL, nullptr, BoolValueTrue, nullptr, -1, nullptr,
		  "Allow GFX planar codec" },
		{ "gfx-avc420", COMMAND_LINE_VALUE_BOOL, nullptr, BoolValueTrue, nullptr, -1, nullptr,
		  "Allow GFX AVC420 codec" },
		{ "gfx-avc444", COMMAND_LINE_VALUE_BOOL, nullptr, BoolValueTrue, nullptr, -1, nullptr,
		  "Allow GFX AVC444 codec" },
		{ "codec", COMMAND_LINE_VALUE_REQUIRED, "<codec>:<key>:<value>[,<codec>:<key>:<value>...]",
		  nullptr, nullptr, -1, nullptr,
		  "Encoder settings, bit rates in kbit/s: h264:rate-control:vbr|cqp, h264:bitrate, "
		  "h264:qp:<0-51>; av1 and av2: rate-control:vbr|cbr|cq|q, bitrate, threads, cpu-used; "
		  "av1: cq-level:<0-63>, bit-depth:8|10 (default: 8-bit unless a client names 10; 10: "
		  "10-bit to clients that can decode it, smoother gradients, not HDR; 8: 8-bit for all); "
		  "av1 and av2: tile-columns:<0-6>; av2: qp:<0-255>, "
		  "dpb-size:<1-16>, fixed-qp:on|off (every frame at qp, constant quality), bit-depth:8|10 "
		  "(as av1's); hevc: "
		  "rate-control:q|vbr, qp:<0-51> (8-bit scale), bitrate, bit-depth:8|10 (default 10: "
		  "10-bit to clients that can decode it, 8-bit to the others). bit-depth is a rule for "
		  "every client; one client asks for one form with /gfx:<CODEC>:<chroma>:<depth> "
		  "(docs/codec-system.md, 5.1). A codec not built in is refused; the same value can "
		  "come from FREERDP_SHADOW_CODEC in the environment or the configuration file, the "
		  "command line's keys over theirs" },
		{ "gfx-stats-period", COMMAND_LINE_VALUE_REQUIRED, "<seconds>", nullptr, nullptr, -1,
		  nullptr,
		  "Write the GFX counters of each client (captured, sent, held, acknowledged, encode "
		  "time) every <seconds>, at INFO on com.freerdp.server.shadow.gfx (default 0: only when "
		  "that logger is at DEBUG or TRACE, every 5 s; or FREERDP_SHADOW_GFX_STATS_PERIOD from "
		  "the environment or the configuration file)" },
#if defined(WITH_GFX_AV1)
		{ "codec-first", COMMAND_LINE_VALUE_REQUIRED, "hardware[:<id>[,<id>...]]|software", nullptr,
		  nullptr, -1, nullptr,
		  "Which video encoder goes first (AV1 4:2:0), as the client's /codec-first: hardware, "
		  "the default: the GPU's when one takes the stream (the devices <id> of /codec-list in "
		  "this order, or any), libaom as fallback; software: libaom. The GPU keeps /codec's "
		  "rate control, cq and q as its quality 100 - cq-level x 5 / 8" },
#endif
		{ "codec-list", COMMAND_LINE_VALUE_FLAG, nullptr, nullptr, nullptr, -1, nullptr,
		  "List this machine's hardware video encoders (AV1's with the ids of /codec-first, then "
		  "HEVC 4:2:0's), then, for each of the 14 forms (codec, chroma, bit depth), every "
		  "encoder in the order a session tries them, hardware then software, with its answer, "
		  "and exit" },
		{ "encode-floor", COMMAND_LINE_VALUE_FLAG, nullptr, nullptr, nullptr, -1, nullptr,
		  "Measure the quality floor of this machine's hardware video encoders and exit: each "
		  "against the software encoder of its form at the same real bit rate, as the server does "
		  "at start (FREERDP_SHADOW_QUALITY_FLOOR_DB, the margin, 1.0 dB by default)" },
		{ "stats-ipc", COMMAND_LINE_VALUE_OPTIONAL, "[<path>|on|off]", nullptr, nullptr, -1,
		  nullptr,
		  "Send the GFX counters of every client, each 5 s period, as a line of JSON "
		  "(\"freerdp-shadow-stats\") to a local socket only this user may read, by default "
		  "freerdp-shadow-<pid>.stats.sock in XDG_RUNTIME_DIR or TMPDIR (or "
		  "FREERDP_SHADOW_STATS_IPC from the environment or the configuration file; default off)" },
		{ "framerate", COMMAND_LINE_VALUE_REQUIRED, "<1-120>", nullptr, nullptr, -1, nullptr,
		  "The most frames per second the server captures and sends, for every subsystem and "
		  "codec (default: each its own, e.g. 60 for the encoders, 30 for H.264; or "
		  "FREERDP_SHADOW_FRAMERATE from the environment or the configuration file)" },
		{ "free-memory-after", COMMAND_LINE_VALUE_REQUIRED, "<minutes>", nullptr, nullptr, -1,
		  nullptr,
		  "Give the picture's memory back once nobody was connected for so many minutes (or "
		  "seconds: 30s); the next client gets a new picture. The desktop goes on. GNOME only so "
		  "far (default: 0, never)" },
#if defined(WITH_GFX_AZURE)
		{ "gfx-hevc", COMMAND_LINE_VALUE_OPTIONAL, "[on|off|i420|i444]", BoolValueTrue, nullptr, -1,
		  nullptr, "Allow GFX pipeline HEVC codec extension" },
#endif
		{ "bitmap-compat", COMMAND_LINE_VALUE_BOOL, nullptr, BoolValueFalse, nullptr, -1, nullptr,
		  "Limit BitmapUpdate to 1 rectangle (fixes broken windows 11 24H2 clients)" },
		{ "version", COMMAND_LINE_VALUE_FLAG | COMMAND_LINE_PRINT_VERSION, nullptr, nullptr,
		  nullptr, -1, nullptr, "Print version" },
		{ "buildconfig", COMMAND_LINE_VALUE_FLAG | COMMAND_LINE_PRINT_BUILDCONFIG, nullptr, nullptr,
		  nullptr, -1, nullptr, "Print the build configuration" },
		{ "help", COMMAND_LINE_VALUE_FLAG | COMMAND_LINE_PRINT_HELP, nullptr, nullptr, nullptr, -1,
		  "?", "Print help" },
		{ nullptr, 0, nullptr, nullptr, nullptr, -1, nullptr, nullptr }
	};

	shadow_subsystem_set_entry_builtin(nullptr);

	rdpShadowServer* server = shadow_server_new();

	if (!server)
	{
		status = -1;
		WLog_ERR(TAG, "Server new failed");
		goto fail;
	}

	{
		rdpSettings* settings = server->settings;
		WINPR_ASSERT(settings);

		if (!freerdp_settings_set_bool(settings, FreeRDP_NlaSecurity, TRUE) ||
		    !freerdp_settings_set_bool(settings, FreeRDP_ExtSecurity, TRUE) ||
		    !freerdp_settings_set_bool(settings, FreeRDP_TlsSecurity, TRUE) ||
		    !freerdp_settings_set_bool(settings, FreeRDP_RdpSecurity, TRUE))
			goto fail;

		/* By default allow all GFX modes.
		 * This can be changed with command line flags [+|-]gfx-CODEC
		 */
		if (!freerdp_settings_set_uint32(settings, FreeRDP_ColorDepth, 32) ||
		    !freerdp_settings_set_bool(settings, FreeRDP_NSCodec, TRUE) ||
		    !freerdp_settings_set_bool(settings, FreeRDP_RemoteFxCodec, TRUE) ||
		    !freerdp_settings_set_bool(settings, FreeRDP_RemoteFxImageCodec, TRUE) ||
		    !freerdp_settings_set_uint32(settings, FreeRDP_RemoteFxRlgrMode, RLGR3) ||
		    !freerdp_settings_set_bool(settings, FreeRDP_GfxH264, TRUE) ||
		    !freerdp_settings_set_bool(settings, FreeRDP_GfxAVC444, TRUE) ||
		    !freerdp_settings_set_bool(settings, FreeRDP_GfxAVC444v2, TRUE) ||
		    !freerdp_settings_set_bool(settings, FreeRDP_GfxProgressive, TRUE) ||
		    !freerdp_settings_set_bool(settings, FreeRDP_GfxProgressiveV2, TRUE))
			goto fail;

		if (!freerdp_settings_set_bool(settings, FreeRDP_MouseUseRelativeMove, FALSE) ||
		    !freerdp_settings_set_bool(settings, FreeRDP_HasRelativeMouseEvent, FALSE))
			goto fail;
	}

	if ((status = shadow_server_parse_command_line(server, argc, argv, shadow_args)) < 0)
	{
		status = shadow_server_command_line_status_print(server, argc, argv, status, shadow_args);
		/* a list, the help or the version was asked for and printed: that is success */
		if ((status <= COMMAND_LINE_STATUS_PRINT) && (status > COMMAND_LINE_STATUS_PRINT_LAST))
			status = 0;
		goto fail;
	}

	if (server->authentication)
		dump_security_settings(server->settings);
	else
		WLog_INFO(TAG, "authentication: disabled");

	if ((status = shadow_server_init(server)) < 0)
	{
		WLog_ERR(TAG, "Server initialization failed.");
		goto fail;
	}

	if ((status = shadow_server_start(server)) < 0)
	{
		WLog_ERR(TAG, "Failed to start server.");
		goto fail;
	}

#ifdef _WIN32
	if (wait_for_stop())
	{
		status = 0;
		goto fail; /* shadow_server_uninit() stops it */
	}
	(void)WaitForSingleObject(server->thread, INFINITE);
#else
	if (wait_for_stop(server))
	{
		status = 0;
		goto fail; /* shadow_server_uninit() stops it */
	}
#endif

	if (!GetExitCodeThread(server->thread, &dwExitCode))
		status = -1;
	else
		status = (int)dwExitCode;

fail:
	shadow_server_uninit(server);
	shadow_server_free(server);
	return status;
}
