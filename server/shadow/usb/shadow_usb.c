/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * A client's USB devices plugged into this host (Linux: vhci-hcd over USB/IP)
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

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <freerdp/config.h>

#include <winpr/assert.h>
#include <winpr/collections.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>
#include <winpr/thread.h>

#include <freerdp/log.h>
#include <freerdp/server/urbdrc.h>

#include "shadow_usb.h"
#include "shadow_usb_desc.h"
#include "shadow_usb_hold.h"
#include "../shadow_usb_helper.h"
#include "../shadow_client.h"

#include <freerdp/channels/astats.h>

#define TAG SERVER_TAG("shadow.usb")

/* ------------------------------------------------------------------------------------------ */
/* the policy */

BOOL shadow_usb_allowed(const char* allow, UINT16 vid, UINT16 pid)
{
	if (!allow)
		return FALSE;
	const char* p = allow;
	while (*p)
	{
		while ((*p == ',') || isspace((unsigned char)*p))
			p++;
		if (!*p)
			break;
		unsigned v = 0;
		unsigned d = 0;
		int used = 0;
		/* exactly <4 hex>:<4 hex>; anything else (a "*", "all", a short id) matches nothing */
		if ((sscanf(p, "%4x:%4x%n", &v, &d, &used) == 2) && (used == 9) &&
		    isxdigit((unsigned char)p[3]) && isxdigit((unsigned char)p[8]) &&
		    ((p[used] == '\0') || (p[used] == ',') || isspace((unsigned char)p[used])))
		{
			if ((v == vid) && (d == pid))
				return TRUE;
		}
		while (*p && (*p != ','))
			p++;
	}
	return FALSE;
}

static BOOL usb_enabled(void)
{
	const char* on = getenv("FREERDP_SHADOW_USB");
	return on && (_stricmp(on, "on") == 0);
}

#if defined(__linux__)

#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <sys/socket.h>
#include <unistd.h>

/* ------------------------------------------------------------------------------------------ */
/* USB/IP (Linux's drivers/usb/usbip, usbip_common.h): big-endian, 48-byte headers; the wire
 * format is shared with the urbdrc client's usbip backend (channels/urbdrc/common/usbip.h) */

#include "usbip.h"

/* a request sent to the client, waiting for its completion */
typedef enum
{
	USB_REQ_PLAIN,
	USB_REQ_SET_CONFIGURATION,
	USB_REQ_SET_INTERFACE
} UsbRequestKind;

typedef struct
{
	UINT32 seqnum;    /* the kernel's */
	UINT32 requestId; /* ours, on the channel */
	BOOL in;
	UINT32 length; /* what the kernel asked for */
	UsbRequestKind kind;
	BYTE setup[8];
} UsbPending;

/* after the session manager plugged a device in: ask whether its disk would want an
 * administrator's password (DISKCHECK) every POLL ms until it has a disk, for WAIT ms at most
 * (a mouse never has one) */
#define DISK_CHECK_POLL_MS 500u
#define DISK_CHECK_WAIT_MS 20000u

typedef struct
{
	const void* owner; /* its session's UsbClient */
	UINT32 UsbDevice;
	UINT16 vid;
	UINT16 pid;
	int sock; /* our end; vhci-hcd has the other */
	HANDLE sockEvent;
	int port;
	BOOL attached;
	BOOL highSpeed;
	BOOL held;        /* in g_usb.holds */
	UINT64 waitSince; /* another session holds the same device: not plugged in yet */
	BOOL waitTold;
	UINT64 leftSince; /* held, but the kernel still has the old one */
	wStream* rx;
	wArrayList* pending; /* UsbPending* */
	BYTE* configs[8];    /* full configuration descriptors as read, by bConfigurationValue 1..8 */
	size_t configLength[8];
	BYTE currentConfig;
	BOOL superSpeedTold;   /* logged that its descriptor says USB 3 */
	UINT64 diskCheckUntil; /* the session manager plugged it in: ask about its disk until then */
	UINT64 diskCheckNext;
	UINT32 configHandle;
	UINT32 pipes[32];
} ShadowUsbDevice;

typedef struct
{
	rdpShadowClient* client;
	UrbdrcServerContext* urbdrc;
	HANDLE thread;
	HANDLE stop;
	wArrayList* devices; /* ShadowUsbDevice* */
	UINT32 nextRequestId;
	char vhci[256];
	char* allow;
	char helper[108]; /* the session manager's socket (FREERDP_SHADOW_USB_HELPER), "": none */
	int helperConn;   /* this session's connection to it, -1: none yet */
	CRITICAL_SECTION helperLock;
	BOOL helperLockReady;
	char refused[SHADOW_USB_HELPER_LINE]; /* the last reason told, so each is told once */
} UsbClient;

static struct
{
	CRITICAL_SECTION lock;
	BOOL initialized;
	wArrayList* clients; /* UsbClient* */
	wArrayList* holds;   /* ShadowUsbHold*: what is plugged in, for all sessions */
	BOOL noHubTold;
} g_usb;

static BOOL usb_global(void)
{
	if (g_usb.initialized)
		return TRUE;
	if (!InitializeCriticalSectionAndSpinCount(&g_usb.lock, 4000))
		return FALSE;
	g_usb.clients = ArrayList_New(TRUE);
	g_usb.holds = ArrayList_New(FALSE); /* under the lock */
	if (!g_usb.clients || !g_usb.holds)
		return FALSE;
	g_usb.initialized = TRUE;
	return TRUE;
}

/* ------------------------------------------------------------------------------------------ */
/* vhci-hcd */

static BOOL sysfs_write(const char* dir, const char* file, const char* text)
{
	char path[320] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(path, sizeof(path), "%s/%s", dir, file);
	FILE* fp = fopen(path, "w");
	if (!fp)
	{
		const int err = errno; /* the caller reads it: the log must not change it */
		WLog_ERR(TAG,
		         "%s: %s. USB from clients needs vhci-hcd loaded and write access to its attach "
		         "and detach files for this server's user (the host's admin turns it on: README)",
		         path, strerror(err));
		errno = err;
		return FALSE;
	}
	const BOOL ok = (fputs(text, fp) >= 0);
	const BOOL closed = (fclose(fp) == 0);
	if (!ok || !closed)
		WLog_ERR(TAG, "%s: writing '%s' failed: %s", path, text, strerror(errno));
	return ok && closed;
}

/* a free high-speed port (state 004, VDEV_ST_NULL) from the status file, its last device gone */
static int vhci_free_port(const char* vhci)
{
	char path[320] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(path, sizeof(path), "%s/status", vhci);
	FILE* fp = fopen(path, "r");
	if (!fp)
	{
		WLog_ERR(TAG, "%s: %s (is vhci-hcd loaded?)", path, strerror(errno));
		return -1;
	}
	char line[256] = WINPR_C_ARRAY_INIT;
	int port = -1;
	while (fgets(line, sizeof(line), fp))
	{
		char hub[8] = WINPR_C_ARRAY_INIT;
		int p = 0;
		int state = 0;
		/* "hs  0000 004 000 00000000 000000 0-0" */
		if ((sscanf(line, "%7s %d %d", hub, &p, &state) == 3) && (strcmp(hub, "hs") == 0) &&
		    (state == 4) && !shadow_usb_port_left(vhci, p))
		{
			port = p;
			break;
		}
	}
	(void)fclose(fp);
	if ((port >= 0) && !shadow_usb_port_known(vhci, port))
	{
		EnterCriticalSection(&g_usb.lock);
		const BOOL told = g_usb.noHubTold;
		g_usb.noHubTold = TRUE;
		LeaveCriticalSection(&g_usb.lock);
		if (!told)
			WLog_WARN(
			    TAG,
			    "no root hub found for port %d of %s: whether the kernel still has an old device "
			    "there can't be checked",
			    port, vhci);
	}
	return port;
}

/* Once per cause and session: why a device was not plugged in */
static void usb_refused(UsbClient* uc, const char* why)
{
	if (strcmp(uc->refused, why) == 0)
		return;
	(void)_snprintf(uc->refused, sizeof(uc->refused), "%s", why);
	WLog_WARN(TAG, "USB: %s", why);
	/* and on the client, once: never a silent refusal */
	char text[SHADOW_USB_HELPER_LINE + 8] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(text, sizeof(text), "USB: %s", why);
	shadow_client_notice(uc->client, ASTATS_NOTICE_USB, text);
}

/* Started by the session manager: it plugs the device in (it is root, we need no write access to
 * vhci-hcd). "OK <port>" -> port, else -1 and the reason told once. */
static int helper_attach(UsbClient* uc, ShadowUsbDevice* dev, int sock, int speed)
{
	char line[SHADOW_USB_HELPER_LINE] = WINPR_C_ARRAY_INIT;
	char answer[SHADOW_USB_HELPER_LINE] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(line, sizeof(line), "ATTACH %d %" PRIu32 " %04" PRIx16 ":%04" PRIx16, speed,
	                (UINT32)((1u << 16) | (dev->UsbDevice & 0xFFFF)), dev->vid, dev->pid);
	int port = -1;
	EnterCriticalSection(&uc->helperLock);
	if (uc->helperConn < 0)
		uc->helperConn = shadow_usb_helper_connect(uc->helper);
	if (uc->helperConn < 0)
	{
		(void)_snprintf(answer, sizeof(answer),
		                "the session manager does not answer on %s (%s): devices cannot be "
		                "plugged in",
		                uc->helper, strerror(errno));
	}
	else if (shadow_usb_helper_request(uc->helperConn, line, sock, answer, sizeof(answer)))
		port = atoi(answer + 2);
	else if (!answer[0])
	{
		(void)_snprintf(answer, sizeof(answer), "NO the session manager closed the connection");
		(void)close(uc->helperConn);
		uc->helperConn = -1;
	}
	LeaveCriticalSection(&uc->helperLock);
	if (port < 0)
		usb_refused(uc, (strncmp(answer, "NO ", 3) == 0) ? answer + 3 : answer);
	return port;
}

static BOOL helper_detach(UsbClient* uc, int port)
{
	char line[32] = WINPR_C_ARRAY_INIT;
	char answer[SHADOW_USB_HELPER_LINE] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(line, sizeof(line), "DETACH %d", port);
	EnterCriticalSection(&uc->helperLock);
	const BOOL ok = (uc->helperConn >= 0) &&
	                shadow_usb_helper_request(uc->helperConn, line, -1, answer, sizeof(answer));
	LeaveCriticalSection(&uc->helperLock);
	if (!ok)
		WLog_WARN(TAG, "USB: port %d: %s", port, answer[0] ? answer : "no session manager");
	return ok;
}

/* Without the session manager this server writes vhci-hcd itself, as its user, with the groups
 * its process got at login: why that was refused, in words for the user */
static void usb_access_reason(char* why, size_t size, const char* path, int err)
{
	struct passwd pw = WINPR_C_ARRAY_INIT;
	struct passwd* found = nullptr;
	char buf[4096] = WINPR_C_ARRAY_INIT;
	const struct group* gr = getgrnam(SHADOW_USB_GROUP);
	if ((getpwuid_r(getuid(), &pw, buf, sizeof(buf), &found) != 0) || !found || !gr)
	{
		(void)_snprintf(why, size, "this server may not write %s (%s)", path, strerror(err));
		return;
	}
	BOOL inDatabase = FALSE;
	gid_t groups[256] = WINPR_C_ARRAY_INIT;
	int n = ARRAYSIZE(groups);
	if (getgrouplist(pw.pw_name, pw.pw_gid, groups, &n) >= 0)
	{
		for (int x = 0; x < n; x++)
			inDatabase = inDatabase || (groups[x] == gr->gr_gid);
	}
	BOOL inProcess = (getegid() == gr->gr_gid);
	n = getgroups(ARRAYSIZE(groups), groups);
	for (int x = 0; x < n; x++)
		inProcess = inProcess || (groups[x] == gr->gr_gid);

	if (inDatabase && !inProcess)
		(void)_snprintf(why, size,
		                "%s was added after this login; reboot or run `loginctl terminate-user "
		                "%s` (it ends all of %s's sessions), then connect again",
		                SHADOW_USB_GROUP, pw.pw_name, pw.pw_name);
	else if (!inDatabase)
		(void)_snprintf(why, size, "%s may not attach devices on this server (group %s)",
		                pw.pw_name, SHADOW_USB_GROUP);
	else
		(void)_snprintf(why, size, "this server may not write %s (%s)", path, strerror(err));
}

/* FALSE while another session has the same device plugged in */
static BOOL device_hold(ShadowUsbDevice* dev)
{
	EnterCriticalSection(&g_usb.lock);
	dev->held = shadow_usb_hold_take(g_usb.holds, dev->owner, dev->vid, dev->pid);
	LeaveCriticalSection(&g_usb.lock);
	return dev->held;
}

/* TRUE: dev may be plugged in now. No other session has the same device, and the kernel let the
 * old one go, or takes too long for it: then it gets another port (shadow_usb_port_left) */
static BOOL device_may_plug_in(UsbClient* uc, ShadowUsbDevice* dev)
{
	if (!dev->held && !device_hold(dev))
		return FALSE;
	if (!shadow_usb_device_left(uc->vhci, dev->vid, dev->pid))
		return TRUE;
	const UINT64 now = GetTickCount64();
	if (!dev->leftSince)
	{
		dev->leftSince = now;
		WLog_INFO(TAG, "device %04" PRIx16 ":%04" PRIx16 ": the kernel still has the old one",
		          dev->vid, dev->pid);
	}
	if (now - dev->leftSince < SHADOW_USB_LEFT_MAX_MS)
		return FALSE;
	WLog_WARN(TAG,
	          "device %04" PRIx16 ":%04" PRIx16 ": the kernel still has the old one after "
	          "%" PRIu64 " ms, taking another port",
	          dev->vid, dev->pid, now - dev->leftSince);
	return TRUE;
}

static BOOL vhci_attach(UsbClient* uc, ShadowUsbDevice* dev)
{
	int sv[2] = { -1, -1 };
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0)
	{
		WLog_ERR(TAG, "socketpair: %s", strerror(errno));
		return FALSE;
	}

	const int speed = dev->highSpeed ? USBIP_SPEED_HIGH : USBIP_SPEED_FULL;
	int port = -1;
	if (uc->helper[0])
	{
		port = helper_attach(uc, dev, sv[1], speed);
		if (port < 0)
			goto fail;
	}
	else
	{
		port = vhci_free_port(uc->vhci);
		if (port < 0)
		{
			WLog_ERR(TAG, "no free port on %s", uc->vhci);
			goto fail;
		}

		/* "<port> <sockfd> <devid> <speed>": vhci-hcd takes its own reference to the socket */
		char text[64] = WINPR_C_ARRAY_INIT;
		(void)_snprintf(text, sizeof(text), "%d %d %" PRIu32 " %d", port, sv[1],
		                (UINT32)((1u << 16) | (dev->UsbDevice & 0xFFFF)), speed);
		if (!sysfs_write(uc->vhci, "attach", text))
		{
			const int err = errno;
			if ((err == EACCES) || (err == EPERM))
			{
				char path[320] = WINPR_C_ARRAY_INIT;
				char why[SHADOW_USB_HELPER_LINE] = WINPR_C_ARRAY_INIT;
				(void)_snprintf(path, sizeof(path), "%s/attach", uc->vhci);
				usb_access_reason(why, sizeof(why), path, err);
				usb_refused(uc, why);
			}
			goto fail;
		}
	}

	(void)close(sv[1]);
	const int flags = fcntl(sv[0], F_GETFL);
	(void)fcntl(sv[0], F_SETFL, flags | O_NONBLOCK);
	dev->sock = sv[0];
	dev->port = port;
	dev->attached = TRUE;
	dev->sockEvent = CreateFileDescriptorEvent(nullptr, FALSE, FALSE, dev->sock, WINPR_FD_READ);
	if (uc->helper[0])
		dev->diskCheckUntil = GetTickCount64() + DISK_CHECK_WAIT_MS;
	WLog_INFO(TAG, "device %04" PRIx16 ":%04" PRIx16 " plugged into %s port %d%s", dev->vid,
	          dev->pid, uc->vhci, port, uc->helper[0] ? " by the session manager" : "");
	return dev->sockEvent != nullptr;

fail:
	(void)close(sv[0]);
	(void)close(sv[1]);
	return FALSE;
}

static void device_free(void* obj)
{
	ShadowUsbDevice* dev = obj;
	if (!dev)
		return;
	if (dev->sockEvent)
		(void)CloseHandle(dev->sockEvent);
	if (dev->sock >= 0)
		(void)close(dev->sock);
	/* unplugged, its socket closed: a session that waits for it may plug it in */
	if (dev->held)
	{
		EnterCriticalSection(&g_usb.lock);
		shadow_usb_hold_drop(g_usb.holds, dev->owner, dev->vid, dev->pid);
		LeaveCriticalSection(&g_usb.lock);
	}
	Stream_Free(dev->rx, TRUE);
	ArrayList_Free(dev->pending);
	for (size_t i = 0; i < ARRAYSIZE(dev->configs); i++)
		free(dev->configs[i]);
	free(dev);
}

static void device_unplug(UsbClient* uc, ShadowUsbDevice* dev)
{
	if (dev->attached)
	{
		char text[16] = WINPR_C_ARRAY_INIT;
		(void)_snprintf(text, sizeof(text), "%d", dev->port);
		if (uc->helper[0] ? helper_detach(uc, dev->port) : sysfs_write(uc->vhci, "detach", text))
			WLog_INFO(TAG, "device %04" PRIx16 ":%04" PRIx16 " unplugged from port %d", dev->vid,
			          dev->pid, dev->port);
		dev->attached = FALSE;
	}
}

static ShadowUsbDevice* device_find(UsbClient* uc, UINT32 UsbDevice)
{
	const size_t count = ArrayList_Count(uc->devices);
	for (size_t i = 0; i < count; i++)
	{
		ShadowUsbDevice* dev = ArrayList_GetItem(uc->devices, i);
		if (dev && (dev->UsbDevice == UsbDevice))
			return dev;
	}
	return nullptr;
}

/* ------------------------------------------------------------------------------------------ */
/* USB/IP replies */

static BOOL usbip_send(ShadowUsbDevice* dev, const BYTE* data, size_t length)
{
	/* the socket is non-blocking for reads; a reply waits until vhci-hcd takes it */
	size_t done = 0;
	while (done < length)
	{
		const ssize_t n = send(dev->sock, &data[done], length - done, MSG_NOSIGNAL);
		if (n > 0)
		{
			done += (size_t)n;
			continue;
		}
		if ((n < 0) && ((errno == EAGAIN) || (errno == EWOULDBLOCK) || (errno == EINTR)))
		{
			Sleep(1);
			continue;
		}
		WLog_ERR(TAG, "USB/IP send: %s", strerror(errno));
		return FALSE;
	}
	return TRUE;
}

static BOOL ret_submit(ShadowUsbDevice* dev, UINT32 seqnum, INT32 status, const BYTE* data,
                       UINT32 actual)
{
	BYTE header[USBIP_HEADER_LENGTH] = WINPR_C_ARRAY_INIT;
	/* actual_length; start_frame, packets, errors 0 */
	const USBIP_HEADER h = {
		.command = USBIP_RET_SUBMIT, .seqnum = seqnum, .status = status, .actual_length = actual
	};
	if (!usbip_header_write(header, &h) || !usbip_send(dev, header, sizeof(header)))
		return FALSE;
	return (actual == 0) || !data || usbip_send(dev, data, actual);
}

static BOOL ret_unlink(ShadowUsbDevice* dev, UINT32 seqnum, INT32 status)
{
	BYTE header[USBIP_HEADER_LENGTH] = WINPR_C_ARRAY_INIT;
	const USBIP_HEADER h = { .command = USBIP_RET_UNLINK, .seqnum = seqnum, .status = status };
	if (!usbip_header_write(header, &h))
		return FALSE;
	return usbip_send(dev, header, sizeof(header));
}

/* success, a stall, a cancel; anything else is a protocol error (-EPROTO) */
static INT32 usbd_to_errno(const URBDRC_SERVER_COMPLETION* c)
{
	return usbip_status_from_usbd(c->UsbdStatus, c->HResult);
}

/* ------------------------------------------------------------------------------------------ */
/* requests to the client */

static UINT32 next_request(UsbClient* uc)
{
	uc->nextRequestId = (uc->nextRequestId + 1) & 0x7FFFFFFF;
	if (uc->nextRequestId == 0)
		uc->nextRequestId = 1;
	return uc->nextRequestId;
}

static BOOL send_request(UsbClient* uc, ShadowUsbDevice* dev, UsbPending* req, wStream* tsUrb,
                         UINT32 OutputBufferSize, const BYTE* outData)
{
	if (!ArrayList_Append(dev->pending, req))
	{
		free(req);
		return FALSE;
	}
	const UINT error = urbdrc_server_transfer(uc->urbdrc, dev->UsbDevice, req->in, tsUrb,
	                                          OutputBufferSize, outData);
	if (error == CHANNEL_RC_OK)
		return TRUE;
	WLog_WARN(TAG, "transfer to the client failed: 0x%08" PRIx32, error);
	const UINT32 seqnum = req->seqnum;
	ArrayList_Remove(dev->pending, req);
	return ret_submit(dev, seqnum, -ENODEV, nullptr, 0);
}

/* a TS_URB built in its own stream (a select): sent, or the kernel gets a stall; frees both */
static BOOL send_built(UsbClient* uc, ShadowUsbDevice* dev, UsbPending* req, wStream* tsUrb,
                       BOOL built)
{
	if (!built)
	{
		const UINT32 seqnum = req->seqnum;
		Stream_Free(tsUrb, TRUE);
		free(req);
		return ret_submit(dev, seqnum, -EPIPE, nullptr, 0);
	}
	const BOOL ok = send_request(uc, dev, req, tsUrb, 0, nullptr);
	Stream_Free(tsUrb, TRUE);
	return ok;
}

static BOOL handle_submit(UsbClient* uc, ShadowUsbDevice* dev, const BYTE* h, const BYTE* data,
                          UINT32 dataLength)
{
	const UINT32 seqnum = usbip_get32(&h[4]);
	const BOOL in = (usbip_get32(&h[12]) == USBIP_DIR_IN);
	const UINT32 ep = usbip_get32(&h[16]);
	const UINT32 length = usbip_get32(&h[24]);
	const UINT32 packets = usbip_get32(&h[32]);
	const BYTE* setup = &h[40];

	if (USBIP_IS_ISO_PACKETS(packets))
	{
		/* isochronous: not in this version */
		return ret_submit(dev, seqnum, -EPIPE, nullptr, 0);
	}

	UsbPending* req = calloc(1, sizeof(UsbPending));
	if (!req)
		return FALSE;
	req->seqnum = seqnum;
	req->requestId = next_request(uc);
	req->in = in;
	req->length = length;
	memcpy(req->setup, setup, 8);

	BYTE buffer[64] = WINPR_C_ARRAY_INIT;
	wStream sbuffer = WINPR_C_ARRAY_INIT;
	wStream* s = Stream_StaticInit(&sbuffer, buffer, sizeof(buffer));
	wStream* big = nullptr;
	BOOL ok = FALSE;
	if (!s)
	{
		free(req);
		return FALSE;
	}

	if (ep == 0)
	{
		const BYTE type = setup[0];
		const BYTE request = setup[1];
		const UINT16 value = (UINT16)(setup[2] | (setup[3] << 8));
		const UINT16 index = (UINT16)(setup[4] | (setup[5] << 8));
		const UINT16 wLength = (UINT16)(setup[6] | (setup[7] << 8));

		if ((type == 0x00) && (request == 9)) /* SET_CONFIGURATION */
		{
			const BYTE cfg = (BYTE)(value & 0xFF);
			if ((cfg == 0) || (cfg > ARRAYSIZE(dev->configs)) || !dev->configs[cfg - 1])
			{
				free(req);
				return ret_submit(dev, seqnum, (cfg == 0) ? 0 : -EPIPE, nullptr, 0);
			}
			big = Stream_New(nullptr, 64 + dev->configLength[cfg - 1] * 2);
			req->kind = USB_REQ_SET_CONFIGURATION;
			req->in = TRUE; /* the client takes TS_URB_SELECT_CONFIGURATION as TRANSFER_IN */
			ok = big && urbdrc_server_write_select_configuration(
			                big, req->requestId, dev->configs[cfg - 1], dev->configLength[cfg - 1]);
			if (ok)
				dev->currentConfig = cfg;
			return send_built(uc, dev, req, big, ok);
		}
		if ((type == 0x01) && (request == 11)) /* SET_INTERFACE */
		{
			const BYTE cfg = dev->currentConfig;
			if ((cfg == 0) || !dev->configs[cfg - 1])
			{
				free(req);
				return ret_submit(dev, seqnum, -EPIPE, nullptr, 0);
			}
			big = Stream_New(nullptr, 64 + dev->configLength[cfg - 1] * 2);
			req->kind = USB_REQ_SET_INTERFACE;
			req->in = TRUE;
			ok = big && urbdrc_server_write_select_interface(
			                big, req->requestId, dev->configHandle, dev->configs[cfg - 1],
			                dev->configLength[cfg - 1], (BYTE)(index & 0xFF), (BYTE)(value & 0xFF));
			return send_built(uc, dev, req, big, ok);
		}
		if ((type == 0x02) && (request == 1) && (value == 0)) /* CLEAR_FEATURE(ENDPOINT_HALT) */
		{
			const BYTE address = (BYTE)(index & 0xFF);
			UINT32 pipe = dev->pipes[urbdrc_server_endpoint_index(address)];
			if (!pipe)
				pipe = address; /* FreeRDP's client takes the endpoint from the low byte */
			req->in = TRUE;
			ok = urbdrc_server_write_pipe_request(
			    s, req->requestId, URBDRC_TS_URB_SYNC_RESET_PIPE_AND_CLEAR_STALL, pipe);
			if (!ok)
			{
				free(req);
				return ret_submit(dev, seqnum, -EPIPE, nullptr, 0);
			}
			return send_request(uc, dev, req, s, 0, nullptr);
		}

		/* everything else as it is: the setup packet, wLength bytes */
		req->in = (type & 0x80) != 0;
		ok = urbdrc_server_write_control_transfer(
		    s, req->requestId,
		    req->in ? (URBDRC_USBD_TRANSFER_DIRECTION_IN | URBDRC_USBD_SHORT_TRANSFER_OK) : 0, 5000,
		    setup);
		if (!ok)
		{
			free(req);
			return ret_submit(dev, seqnum, -EPIPE, nullptr, 0);
		}
		req->length = wLength;
		return send_request(uc, dev, req, s, wLength, req->in ? nullptr : data);
	}

	/* bulk or interrupt */
	const BYTE address = (BYTE)((ep & 0x0F) | (in ? 0x80 : 0));
	UINT32 pipe = dev->pipes[urbdrc_server_endpoint_index(address)];
	if (!pipe)
		pipe = address;
	ok = urbdrc_server_write_bulk_or_interrupt(
	    s, req->requestId, pipe,
	    in ? (URBDRC_USBD_TRANSFER_DIRECTION_IN | URBDRC_USBD_SHORT_TRANSFER_OK) : 0);
	if (!ok || (!in && (dataLength < length)))
	{
		free(req);
		return ret_submit(dev, seqnum, -EPIPE, nullptr, 0);
	}
	return send_request(uc, dev, req, s, length, in ? nullptr : data);
}

static BOOL handle_unlink(UsbClient* uc, ShadowUsbDevice* dev, const BYTE* h)
{
	const UINT32 seqnum = usbip_get32(&h[4]);
	const UINT32 victim = usbip_get32(&h[20]);
	const size_t count = ArrayList_Count(dev->pending);
	for (size_t i = 0; i < count; i++)
	{
		UsbPending* req = ArrayList_GetItem(dev->pending, i);
		if (req && (req->seqnum == victim))
		{
			(void)urbdrc_server_cancel(uc->urbdrc, dev->UsbDevice, req->requestId);
			ArrayList_RemoveAt(dev->pending, i); /* a late completion is dropped */
			return ret_unlink(dev, seqnum, -ECONNRESET);
		}
	}
	return ret_unlink(dev, seqnum, 0); /* already completed */
}

/* everything vhci-hcd sent; FALSE when the socket is gone */
static BOOL device_read(UsbClient* uc, ShadowUsbDevice* dev)
{
	BYTE chunk[16384];
	for (;;)
	{
		const ssize_t n = recv(dev->sock, chunk, sizeof(chunk), 0);
		if (n > 0)
		{
			if (!Stream_EnsureRemainingCapacity(dev->rx, (size_t)n))
				return FALSE;
			Stream_Write(dev->rx, chunk, (size_t)n);
			continue;
		}
		if (n == 0)
			return FALSE;
		if ((errno == EAGAIN) || (errno == EWOULDBLOCK))
			break;
		if (errno == EINTR)
			continue;
		return FALSE;
	}

	/* the whole commands */
	BYTE* buffer = Stream_Buffer(dev->rx);
	const size_t have = Stream_GetPosition(dev->rx);
	size_t at = 0;
	while (have - at >= USBIP_HEADER_LENGTH)
	{
		const BYTE* h = &buffer[at];
		const UINT32 command = usbip_get32(&h[0]);
		size_t need = USBIP_HEADER_LENGTH;
		if ((command == USBIP_CMD_SUBMIT) && (usbip_get32(&h[12]) == USBIP_DIR_OUT))
			need += usbip_get32(&h[24]);
		const UINT32 packets = usbip_get32(&h[32]);
		if ((command == USBIP_CMD_SUBMIT) && USBIP_IS_ISO_PACKETS(packets) &&
		    (packets < USBIP_MAX_ISO_PACKETS))
			need += (size_t)USBIP_ISO_PACKET_LENGTH * packets; /* iso descriptors */
		if (need > 16u * 1024u * 1024u)
			return FALSE;
		if (have - at < need)
			break;

		BOOL ok = TRUE;
		if (command == USBIP_CMD_SUBMIT)
			ok = handle_submit(uc, dev, h, h + USBIP_HEADER_LENGTH,
			                   (UINT32)(need - USBIP_HEADER_LENGTH));
		else if (command == USBIP_CMD_UNLINK)
			ok = handle_unlink(uc, dev, h);
		else
			WLog_WARN(TAG, "USB/IP command %" PRIu32 " ignored", command);
		if (!ok)
			return FALSE;
		at += need;
	}
	if (at > 0)
	{
		memmove(buffer, &buffer[at], have - at);
		if (!Stream_SetPosition(dev->rx, have - at))
			return FALSE;
	}
	return TRUE;
}

/* ------------------------------------------------------------------------------------------ */
/* the channel's callbacks (the client's thread for USB) */

static BOOL on_device_added(UrbdrcServerContext* context, const URBDRC_SERVER_DEVICE* device)
{
	UsbClient* uc = context->custom;
	WINPR_ASSERT(uc);

	if (!shadow_usb_allowed(uc->allow, device->VendorId, device->ProductId))
	{
		WLog_INFO(TAG,
		          "device %04" PRIx16 ":%04" PRIx16 " refused: not in FREERDP_SHADOW_USB_ALLOW",
		          device->VendorId, device->ProductId);
		return FALSE;
	}
	if (device->HasClass && (device->DeviceClass == 0x09))
	{
		WLog_INFO(TAG, "device %04" PRIx16 ":%04" PRIx16 " refused: a hub", device->VendorId,
		          device->ProductId);
		return FALSE;
	}

	ShadowUsbDevice* dev = calloc(1, sizeof(ShadowUsbDevice));
	if (!dev)
		return FALSE;
	dev->sock = -1;
	dev->owner = uc;
	dev->highSpeed = device->HighSpeed;
	dev->UsbDevice = device->UsbDevice;
	dev->vid = device->VendorId;
	dev->pid = device->ProductId;
	dev->rx = Stream_New(nullptr, 65536);
	dev->pending = ArrayList_New(FALSE);
	if (!dev->rx || !dev->pending)
		goto fail;
	{
		wObject* obj = ArrayList_Object(dev->pending);
		obj->fnObjectFree = free;
	}
	if (!device_may_plug_in(uc, dev))
	{
		dev->waitSince = GetTickCount64();
		if (!dev->held)
			WLog_INFO(TAG,
			          "device %04" PRIx16 ":%04" PRIx16 " waits: another session has it plugged in",
			          dev->vid, dev->pid);
	}
	else if (!vhci_attach(uc, dev))
		goto fail;
	if (!ArrayList_Append(uc->devices, dev))
	{
		device_unplug(uc, dev);
		goto fail;
	}
	return TRUE;

fail:
	device_free(dev);
	return FALSE;
}

static void on_device_removed(UrbdrcServerContext* context, UINT32 UsbDevice)
{
	UsbClient* uc = context->custom;
	WINPR_ASSERT(uc);
	ShadowUsbDevice* dev = device_find(uc, UsbDevice);
	if (!dev)
		return; /* refused */
	device_unplug(uc, dev);
	ArrayList_Remove(uc->devices, dev);
}

/* a configuration descriptor the kernel read in full: kept for SET_CONFIGURATION */
static void keep_config(ShadowUsbDevice* dev, const UsbPending* req, const BYTE* data,
                        UINT32 length)
{
	const BYTE* s = req->setup;
	if ((s[0] != 0x80) || (s[1] != 6) || (s[3] != 2) || (length < 9) || (data[1] != 2))
		return;
	const UINT16 total = (UINT16)(data[2] | (data[3] << 8));
	const BYTE value = data[5];
	if ((length < total) || (value == 0) || (value > ARRAYSIZE(dev->configs)))
		return;
	BYTE* copy = malloc(total);
	if (!copy)
		return;
	memcpy(copy, data, total);
	free(dev->configs[value - 1]);
	dev->configs[value - 1] = copy;
	dev->configLength[value - 1] = total;
}

static void on_completion(UrbdrcServerContext* context, UINT32 UsbDevice,
                          const URBDRC_SERVER_COMPLETION* c)
{
	UsbClient* uc = context->custom;
	WINPR_ASSERT(uc);
	ShadowUsbDevice* dev = device_find(uc, UsbDevice);
	if (!dev)
		return;

	UsbPending* req = nullptr;
	size_t i = 0;
	const size_t count = ArrayList_Count(dev->pending);
	for (; i < count; i++)
	{
		req = ArrayList_GetItem(dev->pending, i);
		if (req && (req->requestId == c->RequestId))
			break;
		req = nullptr;
	}
	if (!req)
		return; /* unlinked before it completed */

	const INT32 status = usbd_to_errno(c);
	UINT32 actual = c->OutputBufferSize;
	if (actual > req->length)
		actual = req->length;
	const BYTE* data = (req->in && c->OutputBuffer) ? c->OutputBuffer : nullptr;
	if (req->in && !data)
		actual = 0;

	switch (req->kind)
	{
		case USB_REQ_SET_CONFIGURATION:
			if ((status == 0) && c->TsUrbResult)
			{
				memset(dev->pipes, 0, sizeof(dev->pipes));
				if (!urbdrc_server_read_pipe_handles(c->TsUrbResult, c->CbTsUrbResult, TRUE,
				                                     &dev->configHandle, dev->pipes))
					WLog_WARN(TAG, "select configuration result unreadable");
			}
			data = nullptr;
			actual = 0;
			break;
		case USB_REQ_SET_INTERFACE:
			if ((status == 0) && c->TsUrbResult)
			{
				if (!urbdrc_server_read_pipe_handles(c->TsUrbResult, c->CbTsUrbResult, FALSE,
				                                     nullptr, dev->pipes))
					WLog_WARN(TAG, "select interface result unreadable");
			}
			data = nullptr;
			actual = 0;
			break;
		default:
			if ((status == 0) && data)
				keep_config(dev, req, data, actual);
			if (!req->in)
				data = nullptr;
			break;
	}

	/* GET_DESCRIPTOR(DEVICE): a USB 3 device's answer as on a USB 2 port, the port it has here */
	BYTE device[18] = WINPR_C_ARRAY_INIT;
	if ((status == 0) && data && (req->setup[0] == 0x80) && (req->setup[1] == 6) &&
	    (req->setup[3] == 1) && (actual <= sizeof(device)))
	{
		memcpy(device, data, actual);
		if (shadow_usb_device_descriptor_high_speed(device, actual))
		{
			if (!dev->superSpeedTold)
				WLog_INFO(TAG, "USB device %" PRIu32 " is a USB 3 device: attached at high speed",
				          UsbDevice);
			dev->superSpeedTold = TRUE;
			data = device;
		}
	}

	const UINT32 seqnum = req->seqnum;
	ArrayList_RemoveAt(dev->pending, i); /* frees req */
	if (!ret_submit(dev, seqnum, status, data, actual))
		WLog_WARN(TAG, "USB/IP reply for device %" PRIu32 " failed", UsbDevice);
}

/* ------------------------------------------------------------------------------------------ */
/* the client's USB thread */

/* Once a device the session manager plugged in has a disk, the session manager asks polkit
 * whether opening it would want an administrator's password (a session from a client has no
 * seat); when it would, the client is told once for this device, in the session manager's words */
static BOOL disk_checks(UsbClient* uc)
{
	BOOL pending = FALSE;
	const UINT64 now = GetTickCount64();
	const size_t count = ArrayList_Count(uc->devices);
	for (size_t i = 0; i < count; i++)
	{
		ShadowUsbDevice* dev = ArrayList_GetItem(uc->devices, i);
		if (!dev || !dev->diskCheckUntil)
			continue;
		if (!dev->attached || (now >= dev->diskCheckUntil))
		{
			dev->diskCheckUntil = 0; /* no disk (or gone): nothing to tell */
			continue;
		}
		pending = TRUE;
		if (now < dev->diskCheckNext)
			continue;
		dev->diskCheckNext = now + DISK_CHECK_POLL_MS;

		char line[32] = WINPR_C_ARRAY_INIT;
		char answer[SHADOW_USB_HELPER_LINE] = WINPR_C_ARRAY_INIT;
		(void)_snprintf(line, sizeof(line), "DISKCHECK %d", dev->port);
		EnterCriticalSection(&uc->helperLock);
		const BOOL ok = (uc->helperConn >= 0) &&
		                shadow_usb_helper_request(uc->helperConn, line, -1, answer, sizeof(answer));
		LeaveCriticalSection(&uc->helperLock);
		if (!ok && (strcmp(answer, "WAIT") == 0))
			continue;
		dev->diskCheckUntil = 0;
		if (!ok)
		{
			WLog_WARN(TAG, "USB: port %d's disk: %s", dev->port,
			          answer[0] ? answer : "no session manager");
			continue;
		}
		if ((answer[2] == ' ') && answer[3])
		{
			char text[SHADOW_USB_HELPER_LINE + 8] = WINPR_C_ARRAY_INIT;
			(void)_snprintf(text, sizeof(text), "USB: %s", answer + 3);
			WLog_INFO(TAG, "device %04" PRIx16 ":%04" PRIx16 ": %s", dev->vid, dev->pid, text);
			shadow_client_notice(uc->client, ASTATS_NOTICE_USB, text);
		}
	}
	return pending;
}

/* Devices that wait for another session, then the kernel, to let go of the same one: plugged in
 * once they have, given back to the client after a minute. A device or session that goes takes its
 * wait with it. Returns TRUE while one waits. */
static BOOL waiting_devices(UsbClient* uc)
{
	BOOL waiting = FALSE;
	for (size_t i = ArrayList_Count(uc->devices); i > 0; i--)
	{
		ShadowUsbDevice* dev = ArrayList_GetItem(uc->devices, i - 1);
		if (!dev || !dev->waitSince)
			continue;
		const UINT64 waited = GetTickCount64() - dev->waitSince;
		if (device_may_plug_in(uc, dev))
		{
			WLog_INFO(TAG,
			          "device %04" PRIx16 ":%04" PRIx16 ": plugged in after a wait of %" PRIu64
			          " ms",
			          dev->vid, dev->pid, waited);
			dev->waitSince = 0;
			if (!vhci_attach(uc, dev)) /* frees dev */
				(void)urbdrc_server_retract(uc->urbdrc, dev->UsbDevice,
				                            URBDRC_RETRACT_BLOCKED_BY_POLICY);
			continue;
		}
		/* held: no other session is in the way, only the kernel's old device, and not for long */
		const BOOL past = dev->held && (waited >= SHADOW_USB_WAIT_MAX_MS);
		switch (past ? SHADOW_USB_WAIT_ON : shadow_usb_wait(waited, dev->waitTold))
		{
			case SHADOW_USB_WAIT_TELL:
				dev->waitTold = TRUE;
				shadow_client_notice(uc->client, ASTATS_NOTICE_USB,
				                     "Your USB device comes back in a moment.");
				break;
			case SHADOW_USB_WAIT_END:
				WLog_WARN(TAG,
				          "device %04" PRIx16 ":%04" PRIx16 " refused: another session still has "
				          "it plugged in after %" PRIu64 " ms",
				          dev->vid, dev->pid, waited);
				shadow_client_notice(uc->client, ASTATS_NOTICE_USB,
				                     "This USB device is in use in another session.");
				(void)urbdrc_server_retract(uc->urbdrc, dev->UsbDevice, /* frees dev */
				                            URBDRC_RETRACT_BLOCKED_BY_POLICY);
				continue;
			case SHADOW_USB_WAIT_ON:
			default:
				break;
		}
		waiting = TRUE;
	}
	return waiting;
}

static DWORD WINAPI usb_thread(LPVOID arg)
{
	UsbClient* uc = arg;
	WINPR_ASSERT(uc);

	if (urbdrc_server_open(uc->urbdrc) != CHANNEL_RC_OK)
	{
		WLog_WARN(TAG, "the USB control channel did not open");
		return 0;
	}

	for (;;)
	{
		const BOOL waiting = waiting_devices(uc); /* may plug in: before the handles */
		HANDLE handles[MAXIMUM_WAIT_OBJECTS] = WINPR_C_ARRAY_INIT;
		DWORD n = 0;
		handles[n++] = uc->stop;
		n += urbdrc_server_get_event_handles(uc->urbdrc, &handles[n], MAXIMUM_WAIT_OBJECTS / 2 - n);
		const size_t devices = ArrayList_Count(uc->devices);
		for (size_t i = 0; (i < devices) && (n < MAXIMUM_WAIT_OBJECTS); i++)
		{
			ShadowUsbDevice* dev = ArrayList_GetItem(uc->devices, i);
			if (dev && dev->sockEvent)
				handles[n++] = dev->sockEvent;
		}

		const BOOL checking = disk_checks(uc);
		const DWORD timeout = urbdrc_server_is_pending(uc->urbdrc) ? 100
		                      : waiting                            ? SHADOW_USB_WAIT_POLL_MS
		                      : checking                           ? DISK_CHECK_POLL_MS
		                                                           : 1000;
		const DWORD rc = WaitForMultipleObjects(n, handles, FALSE, timeout);
		if (rc == WAIT_FAILED)
			break;
		if (WaitForSingleObject(uc->stop, 0) == WAIT_OBJECT_0)
			break;

		if (urbdrc_server_check_events(uc->urbdrc) == ERROR_NOT_CONNECTED)
		{
			WLog_INFO(TAG, "the client closed its USB control channel");
			break;
		}

		for (size_t i = ArrayList_Count(uc->devices); i > 0; i--)
		{
			ShadowUsbDevice* dev = ArrayList_GetItem(uc->devices, i - 1);
			if (!dev || !dev->sockEvent ||
			    (WaitForSingleObject(dev->sockEvent, 0) != WAIT_OBJECT_0))
				continue;
			if (!device_read(uc, dev))
			{
				/* vhci-hcd let it go (detached here or by the admin): the client takes it back */
				WLog_INFO(TAG, "device %04" PRIx16 ":%04" PRIx16 ": vhci-hcd closed its socket",
				          dev->vid, dev->pid);
				dev->attached = FALSE;
				(void)urbdrc_server_retract(uc->urbdrc, dev->UsbDevice,
				                            URBDRC_RETRACT_BLOCKED_BY_POLICY);
			}
		}
	}

	(void)urbdrc_server_close(uc->urbdrc); /* every device is unplugged on its way out */
	return 0;
}

/* ------------------------------------------------------------------------------------------ */

static void usb_client_free(UsbClient* uc)
{
	if (!uc)
		return;
	if (uc->thread)
	{
		(void)SetEvent(uc->stop);
		(void)WaitForSingleObject(uc->thread, INFINITE);
		(void)CloseHandle(uc->thread);
	}
	urbdrc_server_context_free(uc->urbdrc);
	ArrayList_Free(uc->devices);
	if (uc->stop)
		(void)CloseHandle(uc->stop);
	free(uc->allow);
	/* the session manager unplugs what this connection still holds */
	if (uc->helperConn >= 0)
		(void)close(uc->helperConn);
	if (uc->helperLockReady)
		DeleteCriticalSection(&uc->helperLock);
	free(uc);
}

static UsbClient* usb_client_get(rdpShadowClient* client)
{
	UsbClient* found = nullptr;
	EnterCriticalSection(&g_usb.lock);
	const size_t count = ArrayList_Count(g_usb.clients);
	for (size_t i = 0; i < count; i++)
	{
		UsbClient* uc = ArrayList_GetItem(g_usb.clients, i);
		if (uc && (uc->client == client))
		{
			found = uc;
			break;
		}
	}
	LeaveCriticalSection(&g_usb.lock);
	return found;
}

BOOL shadow_usb_client_init(rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	if (!usb_enabled())
		return TRUE;
	if (!usb_global())
		return FALSE;

	UsbClient* uc = calloc(1, sizeof(UsbClient));
	if (!uc)
		return FALSE;
	uc->client = client;
	const char* vhci = getenv("FREERDP_SHADOW_USB_VHCI");
	(void)_snprintf(uc->vhci, sizeof(uc->vhci), "%s",
	                (vhci && *vhci) ? vhci : "/sys/devices/platform/vhci_hcd.0");
	const char* allow = getenv("FREERDP_SHADOW_USB_ALLOW");
	uc->allow = _strdup(allow ? allow : "");
	const char* helper = getenv(SHADOW_USB_HELPER_ENV);
	(void)_snprintf(uc->helper, sizeof(uc->helper), "%s", helper ? helper : "");
	uc->helperConn = -1;
	uc->helperLockReady = InitializeCriticalSectionAndSpinCount(&uc->helperLock, 4000);
	if (!uc->helperLockReady)
		goto fail;
	uc->devices = ArrayList_New(FALSE);
	uc->stop = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	uc->urbdrc = urbdrc_server_context_new(client->vcm);
	if (!uc->allow || !uc->devices || !uc->stop || !uc->urbdrc)
		goto fail;
	{
		wObject* obj = ArrayList_Object(uc->devices);
		obj->fnObjectFree = device_free;
	}
	uc->urbdrc->custom = uc;
	uc->urbdrc->DeviceAdded = on_device_added;
	uc->urbdrc->DeviceRemoved = on_device_removed;
	uc->urbdrc->Completion = on_completion;

	EnterCriticalSection(&g_usb.lock);
	const BOOL added = ArrayList_Append(g_usb.clients, uc);
	LeaveCriticalSection(&g_usb.lock);
	if (added)
		return TRUE;

fail:
	usb_client_free(uc);
	return FALSE;
}

void shadow_usb_client_open(rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	if (!usb_enabled() || !g_usb.initialized)
		return;
	UsbClient* uc = usb_client_get(client);
	if (!uc || uc->thread)
		return;
	if (!client->mayInteract)
	{
		WLog_INFO(TAG, "a view-only client: no USB channel");
		return;
	}
	if (!uc->allow[0])
	{
		WLog_INFO(TAG, "FREERDP_SHADOW_USB is on but FREERDP_SHADOW_USB_ALLOW lists no device");
		return;
	}
	uc->thread = CreateThread(nullptr, 0, usb_thread, uc, 0, nullptr);
	if (!uc->thread)
		WLog_ERR(TAG, "the USB thread did not start");
}

void shadow_usb_client_uninit(rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	if (!g_usb.initialized)
		return;
	UsbClient* uc = usb_client_get(client);
	if (!uc)
		return;
	EnterCriticalSection(&g_usb.lock);
	ArrayList_Remove(g_usb.clients, uc);
	LeaveCriticalSection(&g_usb.lock);
	usb_client_free(uc);
}

#else /* not Linux: no virtual USB host controller here yet */

BOOL shadow_usb_client_init(rdpShadowClient* client)
{
	WINPR_UNUSED(client);
	if (usb_enabled())
		WLog_WARN(TAG, "FREERDP_SHADOW_USB is on, but this host can only receive USB on Linux");
	return TRUE;
}

void shadow_usb_client_open(rdpShadowClient* client)
{
	WINPR_UNUSED(client);
}

void shadow_usb_client_uninit(rdpShadowClient* client)
{
	WINPR_UNUSED(client);
}

#endif
