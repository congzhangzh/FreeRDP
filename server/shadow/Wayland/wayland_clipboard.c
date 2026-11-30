/**
 * FreeRDP: A Remote Desktop Protocol Implementation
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

/* The clipboard of the KWin and wlroots subsystems: the session's side of the shadow server's
 * clipboard core (shadow_cliprdr.c), through ext_data_control_v1. From the author's wlup module
 * (clip.c), with every mime type, not text only, as the Mutter subsystem's clipboard.
 *
 *   session to clients: the data device announces each new selection as an offer, with its mime
 *   types (shadow_clipboard_session_changed); a client that pastes gets one of them read through
 *   a pipe (ClipboardRead, shadow_clipboard_session_data)
 *   clients to session: a data source offering a client's mime types becomes the selection
 *   (ClipboardOffer); a program that pastes gets the data written to its pipe, asked of the
 *   client (shadow_clipboard_session_request, ClipboardProvide)
 *
 * The Wayland side runs on the subsystem thread; the pipes are read and written on a thread of
 * their own, so a slow transfer never holds the session. Our own selection is never read: the
 * compositor would ask our source to write it. */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <string.h>
#include <unistd.h>

#include <wayland-client.h>

#include <winpr/assert.h>
#include <winpr/crt.h>
#include <winpr/synch.h>
#include <winpr/thread.h>

#include <freerdp/log.h>

#include "wayland_clipboard.h"

#define TAG SERVER_TAG("shadow.wayland")

#if defined(WAYLAND_HAVE_DATA_CONTROL)

#include "ext-data-control-v1-client-protocol.h"

/* our own source offers it too: a selection that has it is ours, whatever order the compositor
 * sends the new selection and our old source's cancel in */
#define WAYLAND_CLIP_OWN_MIME "application/x-freerdp-shadow-clipboard"

/* the mime types an offer may have: more are left out */
#define WAYLAND_CLIP_MAX_MIMES 64
/* pastes of the session waiting for a client's answer */
#define WAYLAND_CLIP_MAX_SENDS 32

/* the clipboard thread's jobs */
#define WAYLAND_CLIP_JOB_READ 1
#define WAYLAND_CLIP_JOB_WRITE 2

/* an offer of the compositor, and the mime types it announced */
typedef struct
{
	struct ext_data_control_offer_v1* offer;
	char* mimes[WAYLAND_CLIP_MAX_MIMES];
	size_t count;
} waylandClipOffer;

/* a paste of the session: the pipe its program waits on, for request id */
typedef struct
{
	UINT32 request;
	int fd;
} waylandClipSend;

/* a job of the clipboard thread: read fd to its end, or write data to it */
typedef struct
{
	int fd;
	BYTE* data;
	size_t size;
} waylandClipJob;

struct wayland_clipboard
{
	rdpShadowSubsystem* subsystem;
	struct wl_display* display;
	char compositor[32]; /* for the log: "KWin" */
	struct ext_data_control_manager_v1* manager;
	struct wl_seat* seat;
	struct ext_data_control_device_v1* device;
	waylandClipOffer* selection;               /* the session's, nullptr: empty or ours */
	struct ext_data_control_source_v1* source; /* ours: a client's data is the selection */
	CRITICAL_SECTION lock;                     /* sends: the subsystem and the client threads */
	waylandClipSend sends[WAYLAND_CLIP_MAX_SENDS];
	UINT32 nextRequest;
	wMessageQueue* jobs;
	HANDLE thread;
};

static void wayland_clip_offer_free(waylandClipOffer* offer)
{
	if (!offer)
		return;
	if (offer->offer)
		ext_data_control_offer_v1_destroy(offer->offer);
	for (size_t i = 0; i < offer->count; i++)
		free(offer->mimes[i]);
	free(offer);
}

static void wayland_clip_job_free(waylandClipJob* job)
{
	if (!job)
		return;
	if (job->fd >= 0)
		close(job->fd);
	free(job->data);
	free(job);
}

static void wayland_clip_job_message_free(wMessage* message)
{
	if (message)
		wayland_clip_job_free((waylandClipJob*)message->context);
}

/* ------------------------------------------------------------------------ */
/* the clipboard thread                                                      */
/* ------------------------------------------------------------------------ */

/* reads fd to its end: the session's data for the client that pastes */
static void wayland_clip_read_all(waylandClipboard* clip, int fd)
{
	WINPR_ASSERT(clip);
	BYTE* data = nullptr;
	size_t size = 0;
	size_t capacity = 0;
	BOOL ok = TRUE;
	for (;;)
	{
		if (size == capacity)
		{
			if (capacity >= SHADOW_CLIPBOARD_MAX_SIZE)
			{
				WLog_WARN(TAG, "the session's clipboard data is larger than %" PRIu64 " bytes",
				          (UINT64)SHADOW_CLIPBOARD_MAX_SIZE);
				ok = FALSE;
				break;
			}
			const size_t more = (capacity == 0) ? 65536 : capacity * 2;
			BYTE* grown = realloc(data, MIN(more, SHADOW_CLIPBOARD_MAX_SIZE));
			if (!grown)
			{
				ok = FALSE;
				break;
			}
			data = grown;
			capacity = MIN(more, SHADOW_CLIPBOARD_MAX_SIZE);
		}
		const ssize_t got = read(fd, &data[size], capacity - size);
		if (got > 0)
			size += (size_t)got;
		else if (got == 0)
			break;
		else if (errno != EINTR)
		{
			ok = FALSE;
			break;
		}
	}
	rdpShadowServer* server = clip->subsystem->server;
	if (server && !shadow_clipboard_session_data(server, ok ? data : nullptr, ok ? size : 0))
		WLog_DBG(TAG, "no client waited for the session's clipboard data");
	free(data);
}

/* writes all of data to fd: a client's data for the program that pastes */
static void wayland_clip_write_all(int fd, const BYTE* data, size_t size)
{
	size_t done = 0;
	while (done < size)
	{
		const ssize_t put = write(fd, &data[done], size - done);
		if (put > 0)
			done += (size_t)put;
		else if ((put < 0) && (errno == EINTR))
			continue;
		else
		{
			WLog_DBG(TAG, "the program that pasted took %" PRIuz " of %" PRIuz " bytes", done,
			         size);
			break;
		}
	}
}

static DWORD WINAPI wayland_clip_thread(LPVOID arg)
{
	waylandClipboard* clip = (waylandClipboard*)arg;
	WINPR_ASSERT(clip);

	while (MessageQueue_Wait(clip->jobs))
	{
		wMessage message = WINPR_C_ARRAY_INIT;
		if (!MessageQueue_Peek(clip->jobs, &message, TRUE))
			continue;
		if (message.id == WMQ_QUIT)
			break;
		waylandClipJob* job = (waylandClipJob*)message.context;
		if (job && (message.id == WAYLAND_CLIP_JOB_READ))
			wayland_clip_read_all(clip, job->fd);
		else if (job && (message.id == WAYLAND_CLIP_JOB_WRITE))
			wayland_clip_write_all(job->fd, job->data, job->size);
		if (message.Free)
			message.Free(&message);
	}
	ExitThread(0);
	return 0;
}

WINPR_ATTR_NODISCARD
static BOOL wayland_clip_post_job(waylandClipboard* clip, UINT32 id, waylandClipJob* job)
{
	WINPR_ASSERT(clip);
	WINPR_ASSERT(job);
	wMessage message = WINPR_C_ARRAY_INIT;
	message.id = id;
	message.context = job;
	message.Free = wayland_clip_job_message_free;
	if (clip->jobs && MessageQueue_Dispatch(clip->jobs, &message))
		return TRUE;
	wayland_clip_job_free(job);
	return FALSE;
}

/* ------------------------------------------------------------------------ */
/* the compositor's side (subsystem thread)                                  */
/* ------------------------------------------------------------------------ */

static void wayland_clip_offer_mime(void* data,
                                    WINPR_ATTR_UNUSED struct ext_data_control_offer_v1* o,
                                    const char* mimeType)
{
	waylandClipOffer* offer = (waylandClipOffer*)data;
	WINPR_ASSERT(offer);
	if (!mimeType || (offer->count >= ARRAYSIZE(offer->mimes)))
		return;
	offer->mimes[offer->count] = _strdup(mimeType);
	if (offer->mimes[offer->count])
		offer->count++;
}

static const struct ext_data_control_offer_v1_listener wayland_clip_offer_listener = {
	.offer = wayland_clip_offer_mime,
};

static void wayland_clip_device_data_offer(void* data,
                                           WINPR_ATTR_UNUSED struct ext_data_control_device_v1* d,
                                           struct ext_data_control_offer_v1* o)
{
	WINPR_UNUSED(data);
	waylandClipOffer* offer = calloc(1, sizeof(waylandClipOffer));
	if (!offer)
	{
		ext_data_control_offer_v1_destroy(o);
		return;
	}
	offer->offer = o;
	(void)ext_data_control_offer_v1_add_listener(o, &wayland_clip_offer_listener, offer);
}

static void wayland_clip_device_selection(void* data,
                                          WINPR_ATTR_UNUSED struct ext_data_control_device_v1* d,
                                          struct ext_data_control_offer_v1* o)
{
	waylandClipboard* clip = (waylandClipboard*)data;
	WINPR_ASSERT(clip);

	wayland_clip_offer_free(clip->selection);
	clip->selection = nullptr;
	waylandClipOffer* offer =
	    o ? (waylandClipOffer*)ext_data_control_offer_v1_get_user_data(o) : nullptr;
	rdpShadowServer* server = clip->subsystem->server;
	BOOL own = FALSE;
	for (size_t i = 0; offer && (i < offer->count); i++)
		own |= (strcmp(offer->mimes[i], WAYLAND_CLIP_OWN_MIME) == 0);
	if (own)
	{
		/* our own source: the clients' data, which the core has; never read back */
		wayland_clip_offer_free(offer);
		return;
	}
	clip->selection = offer;
	const char* mimes[WAYLAND_CLIP_MAX_MIMES] = WINPR_C_ARRAY_INIT;
	size_t count = 0;
	for (size_t i = 0; offer && (i < offer->count); i++)
		mimes[count++] = offer->mimes[i];
	WLog_DBG(TAG, "the session's clipboard: %" PRIuz " mime type(s)", count);
	if (server && !shadow_clipboard_session_changed(server, mimes, count))
		WLog_WARN(TAG, "the clients were not told of the session's clipboard");
}

static void wayland_clip_device_finished(void* data, struct ext_data_control_device_v1* d)
{
	waylandClipboard* clip = (waylandClipboard*)data;
	WINPR_ASSERT(clip);
	WLog_WARN(TAG, "%s ended the clipboard's data device: no clipboard", clip->compositor);
	ext_data_control_device_v1_destroy(d);
	clip->device = nullptr;
}

static void
wayland_clip_device_primary_selection(WINPR_ATTR_UNUSED void* data,
                                      WINPR_ATTR_UNUSED struct ext_data_control_device_v1* d,
                                      struct ext_data_control_offer_v1* o)
{
	/* the primary selection (middle click) is not RDP's */
	if (o)
		wayland_clip_offer_free((waylandClipOffer*)ext_data_control_offer_v1_get_user_data(o));
}

static const struct ext_data_control_device_v1_listener wayland_clip_device_listener = {
	.data_offer = wayland_clip_device_data_offer,
	.selection = wayland_clip_device_selection,
	.finished = wayland_clip_device_finished,
	.primary_selection = wayland_clip_device_primary_selection,
};

/* a program of the session pastes a client's data: asked of the client, written to fd by
 * wayland_clipboard_provide */
static void wayland_clip_source_send(void* data,
                                     WINPR_ATTR_UNUSED struct ext_data_control_source_v1* source,
                                     const char* mimeType, int32_t fd)
{
	waylandClipboard* clip = (waylandClipboard*)data;
	WINPR_ASSERT(clip);

	if (mimeType && (strcmp(mimeType, WAYLAND_CLIP_OWN_MIME) == 0))
	{
		close(fd); /* only a marker: nothing in it */
		return;
	}
	UINT32 request = 0;
	BOOL stored = FALSE;
	EnterCriticalSection(&clip->lock);
	for (size_t i = 0; i < ARRAYSIZE(clip->sends); i++)
	{
		if (clip->sends[i].fd >= 0)
			continue;
		request = ++clip->nextRequest;
		clip->sends[i] = (waylandClipSend){ .request = request, .fd = fd };
		stored = TRUE;
		break;
	}
	LeaveCriticalSection(&clip->lock);
	rdpShadowServer* server = clip->subsystem->server;
	if (!stored || !server || !shadow_clipboard_session_request(server, request, mimeType))
	{
		WLog_DBG(TAG, "a paste of %s in the session was not asked of the client",
		         mimeType ? mimeType : "?");
		EnterCriticalSection(&clip->lock);
		for (size_t i = 0; stored && (i < ARRAYSIZE(clip->sends)); i++)
		{
			if (clip->sends[i].request == request)
				clip->sends[i].fd = -1;
		}
		LeaveCriticalSection(&clip->lock);
		close(fd);
	}
}

static void wayland_clip_source_cancelled(void* data, struct ext_data_control_source_v1* source)
{
	waylandClipboard* clip = (waylandClipboard*)data;
	WINPR_ASSERT(clip);
	if (clip->source == source)
		clip->source = nullptr;
	ext_data_control_source_v1_destroy(source);
}

static const struct ext_data_control_source_v1_listener wayland_clip_source_listener = {
	.send = wayland_clip_source_send,
	.cancelled = wayland_clip_source_cancelled,
};

/* subsystem thread: a client copied: its mime types become the session's selection; none: the
 * selection it offered goes */
static void wayland_clip_set_offer(waylandClipboard* clip, char** mimes)
{
	WINPR_ASSERT(clip);
	if (!clip->device)
		return;
	/* the old source goes after the new selection is set: destroyed first, it would empty the
	 * session's clipboard for a moment, and the clients, the one that copied too, would be told */
	struct ext_data_control_source_v1* old = clip->source;
	clip->source = nullptr;
	if (mimes && mimes[0])
		clip->source = ext_data_control_manager_v1_create_data_source(clip->manager);
	if (clip->source)
	{
		(void)ext_data_control_source_v1_add_listener(clip->source, &wayland_clip_source_listener,
		                                              clip);
		for (size_t i = 0; mimes[i]; i++)
			ext_data_control_source_v1_offer(clip->source, mimes[i]);
		ext_data_control_source_v1_offer(clip->source, WAYLAND_CLIP_OWN_MIME);
	}
	/* none: the selection the client offered goes */
	ext_data_control_device_v1_set_selection(clip->device, clip->source);
	if (old)
		ext_data_control_source_v1_destroy(old);
}

/* subsystem thread: a client pastes: the session's selection read through a pipe */
static void wayland_clip_start_read(waylandClipboard* clip, const char* mime)
{
	WINPR_ASSERT(clip);
	rdpShadowServer* server = clip->subsystem->server;
	int fds[2] = { -1, -1 };
	if (!clip->selection || !mime || (pipe(fds) != 0))
	{
		if (server && !shadow_clipboard_session_data(server, nullptr, 0))
			WLog_DBG(TAG, "no client waited for the session's clipboard data");
		return;
	}
	/* not inherited by a program the server starts */
	(void)fcntl(fds[0], F_SETFD, FD_CLOEXEC);
	(void)fcntl(fds[1], F_SETFD, FD_CLOEXEC);
	ext_data_control_offer_v1_receive(clip->selection->offer, mime, fds[1]);
	close(fds[1]);
	(void)wl_display_flush(clip->display);
	waylandClipJob* job = calloc(1, sizeof(waylandClipJob));
	if (!job)
	{
		close(fds[0]);
		if (server && !shadow_clipboard_session_data(server, nullptr, 0))
			WLog_DBG(TAG, "no client waited for the session's clipboard data");
		return;
	}
	job->fd = fds[0];
	if (!wayland_clip_post_job(clip, WAYLAND_CLIP_JOB_READ, job) && server &&
	    !shadow_clipboard_session_data(server, nullptr, 0))
		WLog_DBG(TAG, "no client waited for the session's clipboard data");
}

/* ------------------------------------------------------------------------ */
/* the clipboard core's hooks (any thread: the work goes to the threads)     */
/* ------------------------------------------------------------------------ */

static void wayland_clip_mimes_message_free(wMessage* message)
{
	if (!message)
		return;
	char** mimes = (char**)message->context;
	for (size_t i = 0; mimes && mimes[i]; i++)
		free(mimes[i]);
	free(mimes);
}

static void wayland_clip_read_message_free(wMessage* message)
{
	if (message)
		free(message->context);
}

BOOL wayland_clipboard_offer(waylandClipboard* clip, const char* const* mimeTypes, size_t count)
{
	if (!clip)
		return FALSE;
	rdpShadowSubsystem* subsystem = clip->subsystem;
	WINPR_ASSERT(subsystem);
	char** mimes = calloc(count + 1, sizeof(char*));
	if (!mimes)
		return FALSE;
	for (size_t i = 0; i < count; i++)
	{
		mimes[i] = _strdup(mimeTypes[i]);
		if (!mimes[i])
		{
			wMessage gone = { .context = mimes };
			wayland_clip_mimes_message_free(&gone);
			return FALSE;
		}
	}
	wMessage message = WINPR_C_ARRAY_INIT;
	message.id = WAYLAND_CLIPBOARD_MSG_OFFER;
	message.context = mimes;
	message.Free = wayland_clip_mimes_message_free;
	if (MessageQueue_Dispatch(subsystem->MsgPipe->In, &message))
		return TRUE;
	wayland_clip_mimes_message_free(&message);
	return FALSE;
}

BOOL wayland_clipboard_read(waylandClipboard* clip, const char* mimeType)
{
	if (!clip)
		return FALSE;
	rdpShadowSubsystem* subsystem = clip->subsystem;
	WINPR_ASSERT(subsystem);
	char* mime = _strdup(mimeType ? mimeType : "");
	if (!mime)
		return FALSE;
	wMessage message = WINPR_C_ARRAY_INIT;
	message.id = WAYLAND_CLIPBOARD_MSG_READ;
	message.context = mime;
	message.Free = wayland_clip_read_message_free;
	if (MessageQueue_Dispatch(subsystem->MsgPipe->In, &message))
		return TRUE;
	free(mime);
	return FALSE;
}

BOOL wayland_clipboard_provide(waylandClipboard* clip, UINT32 request, const BYTE* data,
                               size_t size)
{
	if (!clip)
		return FALSE;

	int fd = -1;
	EnterCriticalSection(&clip->lock);
	for (size_t i = 0; i < ARRAYSIZE(clip->sends); i++)
	{
		if ((clip->sends[i].fd >= 0) && (clip->sends[i].request == request))
		{
			fd = clip->sends[i].fd;
			clip->sends[i].fd = -1;
			break;
		}
	}
	LeaveCriticalSection(&clip->lock);
	if (fd < 0)
		return FALSE;

	waylandClipJob* job = calloc(1, sizeof(waylandClipJob));
	if (!job)
	{
		close(fd);
		return FALSE;
	}
	job->fd = fd;
	if (data && (size > 0))
	{
		job->data = malloc(size);
		if (!job->data)
		{
			wayland_clip_job_free(job);
			return FALSE;
		}
		memcpy(job->data, data, size);
		job->size = size;
	}
	/* nothing to write (a failure): closing the pipe ends the paste */
	return wayland_clip_post_job(clip, WAYLAND_CLIP_JOB_WRITE, job);
}

/* ------------------------------------------------------------------------ */
/* the subsystem's side                                                      */
/* ------------------------------------------------------------------------ */

waylandClipboard* wayland_clipboard_new(rdpShadowSubsystem* subsystem, struct wl_display* display,
                                        const char* compositor)
{
	WINPR_ASSERT(subsystem);
	WINPR_ASSERT(display);

	waylandClipboard* clip = calloc(1, sizeof(waylandClipboard));
	if (!clip)
		return nullptr;
	if (!InitializeCriticalSectionAndSpinCount(&clip->lock, 4000))
	{
		free(clip);
		return nullptr;
	}
	for (size_t i = 0; i < ARRAYSIZE(clip->sends); i++)
		clip->sends[i].fd = -1;
	clip->subsystem = subsystem;
	clip->display = display;
	(void)_snprintf(clip->compositor, sizeof(clip->compositor), "%s",
	                compositor ? compositor : "the compositor");
	return clip;
}

BOOL wayland_clipboard_global(waylandClipboard* clip, struct wl_registry* registry, uint32_t name,
                              const char* interface, uint32_t version)
{
	WINPR_ASSERT(interface);

	const BOOL manager = strcmp(interface, ext_data_control_manager_v1_interface.name) == 0;
	const BOOL seat = strcmp(interface, wl_seat_interface.name) == 0;
	if (!manager && !seat)
		return FALSE;
	/* no clipboard (no memory for it): the globals are the subsystem's */
	if (!clip)
		return FALSE;
	if (manager && !clip->manager)
		clip->manager = wl_registry_bind(registry, name, &ext_data_control_manager_v1_interface,
		                                 MIN(version, 1u));
	if (seat && !clip->seat)
		clip->seat = wl_registry_bind(registry, name, &wl_seat_interface, 1);
	return TRUE;
}

BOOL wayland_clipboard_start(waylandClipboard* clip)
{
	if (!clip || !clip->manager || !clip->seat)
	{
		WLog_INFO(TAG, "no ext_data_control_manager_v1 for this server: no clipboard");
		return FALSE;
	}
	clip->device = ext_data_control_manager_v1_get_data_device(clip->manager, clip->seat);
	if (!clip->device || (ext_data_control_device_v1_add_listener(
	                          clip->device, &wayland_clip_device_listener, clip) != 0))
	{
		WLog_WARN(TAG, "no data device: no clipboard");
		return FALSE;
	}
	return TRUE;
}

BOOL wayland_clipboard_thread_start(waylandClipboard* clip)
{
	if (!clip || !clip->device)
		return TRUE;
	clip->jobs = MessageQueue_New(nullptr);
	if (!clip->jobs)
		return FALSE;
	clip->thread = CreateThread(nullptr, 0, wayland_clip_thread, clip, 0, nullptr);
	return clip->thread != nullptr;
}

void wayland_clipboard_thread_stop(waylandClipboard* clip)
{
	if (!clip)
		return;
	if (clip->thread)
	{
		if (!MessageQueue_PostQuit(clip->jobs, 0))
			WLog_WARN(TAG, "cannot stop the clipboard thread");
		(void)WaitForSingleObject(clip->thread, INFINITE);
		(void)CloseHandle(clip->thread);
		clip->thread = nullptr;
	}
	MessageQueue_Free(clip->jobs);
	clip->jobs = nullptr;
}

BOOL wayland_clipboard_message(waylandClipboard* clip, const wMessage* message)
{
	WINPR_ASSERT(message);
	if (message->id == WAYLAND_CLIPBOARD_MSG_OFFER)
	{
		if (clip)
			wayland_clip_set_offer(clip, (char**)message->context);
		return TRUE;
	}
	if (message->id == WAYLAND_CLIPBOARD_MSG_READ)
	{
		if (clip)
			wayland_clip_start_read(clip, (const char*)message->context);
		return TRUE;
	}
	return FALSE;
}

void wayland_clipboard_free(waylandClipboard* clip)
{
	if (!clip)
		return;
	wayland_clipboard_thread_stop(clip);
	wayland_clip_offer_free(clip->selection);
	if (clip->source)
		ext_data_control_source_v1_destroy(clip->source);
	if (clip->device)
		ext_data_control_device_v1_destroy(clip->device);
	if (clip->manager)
		ext_data_control_manager_v1_destroy(clip->manager);
	if (clip->seat)
		wl_seat_destroy(clip->seat);
	for (size_t i = 0; i < ARRAYSIZE(clip->sends); i++)
	{
		if (clip->sends[i].fd >= 0)
			close(clip->sends[i].fd);
	}
	DeleteCriticalSection(&clip->lock);
	free(clip);
}

#else /* no ext-data-control-v1.xml at build time: no clipboard */

waylandClipboard* wayland_clipboard_new(WINPR_ATTR_UNUSED rdpShadowSubsystem* subsystem,
                                        WINPR_ATTR_UNUSED struct wl_display* display,
                                        WINPR_ATTR_UNUSED const char* compositor)
{
	return nullptr;
}

BOOL wayland_clipboard_global(WINPR_ATTR_UNUSED waylandClipboard* clip,
                              WINPR_ATTR_UNUSED struct wl_registry* registry,
                              WINPR_ATTR_UNUSED uint32_t name,
                              WINPR_ATTR_UNUSED const char* interface,
                              WINPR_ATTR_UNUSED uint32_t version)
{
	return FALSE;
}

BOOL wayland_clipboard_start(WINPR_ATTR_UNUSED waylandClipboard* clip)
{
	WLog_INFO(TAG, "built without ext-data-control-v1: no clipboard");
	return FALSE;
}

BOOL wayland_clipboard_thread_start(WINPR_ATTR_UNUSED waylandClipboard* clip)
{
	return TRUE;
}

void wayland_clipboard_thread_stop(WINPR_ATTR_UNUSED waylandClipboard* clip)
{
}

BOOL wayland_clipboard_message(WINPR_ATTR_UNUSED waylandClipboard* clip,
                               WINPR_ATTR_UNUSED const wMessage* message)
{
	return FALSE;
}

void wayland_clipboard_free(WINPR_ATTR_UNUSED waylandClipboard* clip)
{
}

BOOL wayland_clipboard_offer(WINPR_ATTR_UNUSED waylandClipboard* clip,
                             WINPR_ATTR_UNUSED const char* const* mimeTypes,
                             WINPR_ATTR_UNUSED size_t count)
{
	return FALSE;
}

BOOL wayland_clipboard_read(WINPR_ATTR_UNUSED waylandClipboard* clip,
                            WINPR_ATTR_UNUSED const char* mimeType)
{
	return FALSE;
}

BOOL wayland_clipboard_provide(WINPR_ATTR_UNUSED waylandClipboard* clip,
                               WINPR_ATTR_UNUSED UINT32 request, WINPR_ATTR_UNUSED const BYTE* data,
                               WINPR_ATTR_UNUSED size_t size)
{
	return FALSE;
}

#endif
