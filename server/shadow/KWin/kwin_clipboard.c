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

/* The KWin subsystem's clipboard: the session's side of the shadow server's clipboard core
 * (shadow_cliprdr.c), through ext_data_control_v1. From the author's wlup module (clip.c), with
 * every mime type, not text only, as the Mutter subsystem's clipboard.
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

#include "kwin_clipboard.h"

#define TAG SERVER_TAG("shadow.kwin")

#if defined(KWIN_HAVE_DATA_CONTROL)

#include "ext-data-control-v1-client-protocol.h"

/* our own source offers it too: a selection that has it is ours, whatever order the compositor
 * sends the new selection and our old source's cancel in */
#define KWIN_CLIP_OWN_MIME "application/x-freerdp-shadow-clipboard"

/* the mime types an offer may have: more are left out */
#define KWIN_CLIP_MAX_MIMES 64
/* pastes of the session waiting for a client's answer */
#define KWIN_CLIP_MAX_SENDS 32

/* the clipboard thread's jobs */
#define KWIN_CLIP_JOB_READ 1
#define KWIN_CLIP_JOB_WRITE 2

/* an offer of the compositor, and the mime types it announced */
typedef struct
{
	struct ext_data_control_offer_v1* offer;
	char* mimes[KWIN_CLIP_MAX_MIMES];
	size_t count;
} kwinClipOffer;

/* a paste of the session: the pipe its program waits on, for request id */
typedef struct
{
	UINT32 request;
	int fd;
} kwinClipSend;

/* a job of the clipboard thread: read fd to its end, or write data to it */
typedef struct
{
	int fd;
	BYTE* data;
	size_t size;
} kwinClipJob;

struct kwin_clipboard
{
	kwinShadowSubsystem* kwin;
	struct ext_data_control_manager_v1* manager;
	struct wl_seat* seat;
	struct ext_data_control_device_v1* device;
	kwinClipOffer* selection;                  /* the session's, nullptr: empty or ours */
	struct ext_data_control_source_v1* source; /* ours: a client's data is the selection */
	CRITICAL_SECTION lock;                     /* sends: the subsystem and the client threads */
	kwinClipSend sends[KWIN_CLIP_MAX_SENDS];
	UINT32 nextRequest;
	wMessageQueue* jobs;
	HANDLE thread;
};

static void kwin_clip_offer_free(kwinClipOffer* offer)
{
	if (!offer)
		return;
	if (offer->offer)
		ext_data_control_offer_v1_destroy(offer->offer);
	for (size_t i = 0; i < offer->count; i++)
		free(offer->mimes[i]);
	free(offer);
}

static void kwin_clip_job_free(kwinClipJob* job)
{
	if (!job)
		return;
	if (job->fd >= 0)
		close(job->fd);
	free(job->data);
	free(job);
}

static void kwin_clip_job_message_free(wMessage* message)
{
	if (message)
		kwin_clip_job_free((kwinClipJob*)message->context);
}

/* ------------------------------------------------------------------------ */
/* the clipboard thread                                                      */
/* ------------------------------------------------------------------------ */

/* reads fd to its end: the session's data for the client that pastes */
static void kwin_clip_read_all(kwinClipboard* clip, int fd)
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
	rdpShadowServer* server = clip->kwin->common.server;
	if (server && !shadow_clipboard_session_data(server, ok ? data : nullptr, ok ? size : 0))
		WLog_DBG(TAG, "no client waited for the session's clipboard data");
	free(data);
}

/* writes all of data to fd: a client's data for the program that pastes */
static void kwin_clip_write_all(int fd, const BYTE* data, size_t size)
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

static DWORD WINAPI kwin_clip_thread(LPVOID arg)
{
	kwinClipboard* clip = (kwinClipboard*)arg;
	WINPR_ASSERT(clip);

	while (MessageQueue_Wait(clip->jobs))
	{
		wMessage message = WINPR_C_ARRAY_INIT;
		if (!MessageQueue_Peek(clip->jobs, &message, TRUE))
			continue;
		if (message.id == WMQ_QUIT)
			break;
		kwinClipJob* job = (kwinClipJob*)message.context;
		if (job && (message.id == KWIN_CLIP_JOB_READ))
			kwin_clip_read_all(clip, job->fd);
		else if (job && (message.id == KWIN_CLIP_JOB_WRITE))
			kwin_clip_write_all(job->fd, job->data, job->size);
		if (message.Free)
			message.Free(&message);
	}
	ExitThread(0);
	return 0;
}

WINPR_ATTR_NODISCARD
static BOOL kwin_clip_post_job(kwinClipboard* clip, UINT32 id, kwinClipJob* job)
{
	WINPR_ASSERT(clip);
	WINPR_ASSERT(job);
	wMessage message = WINPR_C_ARRAY_INIT;
	message.id = id;
	message.context = job;
	message.Free = kwin_clip_job_message_free;
	if (clip->jobs && MessageQueue_Dispatch(clip->jobs, &message))
		return TRUE;
	kwin_clip_job_free(job);
	return FALSE;
}

/* ------------------------------------------------------------------------ */
/* the compositor's side (subsystem thread)                                  */
/* ------------------------------------------------------------------------ */

static void kwin_clip_offer_mime(void* data, WINPR_ATTR_UNUSED struct ext_data_control_offer_v1* o,
                                 const char* mimeType)
{
	kwinClipOffer* offer = (kwinClipOffer*)data;
	WINPR_ASSERT(offer);
	if (!mimeType || (offer->count >= ARRAYSIZE(offer->mimes)))
		return;
	offer->mimes[offer->count] = _strdup(mimeType);
	if (offer->mimes[offer->count])
		offer->count++;
}

static const struct ext_data_control_offer_v1_listener kwin_clip_offer_listener = {
	.offer = kwin_clip_offer_mime,
};

static void kwin_clip_device_data_offer(void* data,
                                        WINPR_ATTR_UNUSED struct ext_data_control_device_v1* d,
                                        struct ext_data_control_offer_v1* o)
{
	WINPR_UNUSED(data);
	kwinClipOffer* offer = calloc(1, sizeof(kwinClipOffer));
	if (!offer)
	{
		ext_data_control_offer_v1_destroy(o);
		return;
	}
	offer->offer = o;
	(void)ext_data_control_offer_v1_add_listener(o, &kwin_clip_offer_listener, offer);
}

static void kwin_clip_device_selection(void* data,
                                       WINPR_ATTR_UNUSED struct ext_data_control_device_v1* d,
                                       struct ext_data_control_offer_v1* o)
{
	kwinClipboard* clip = (kwinClipboard*)data;
	WINPR_ASSERT(clip);

	kwin_clip_offer_free(clip->selection);
	clip->selection = nullptr;
	kwinClipOffer* offer = o ? (kwinClipOffer*)ext_data_control_offer_v1_get_user_data(o) : nullptr;
	rdpShadowServer* server = clip->kwin->common.server;
	BOOL own = FALSE;
	for (size_t i = 0; offer && (i < offer->count); i++)
		own |= (strcmp(offer->mimes[i], KWIN_CLIP_OWN_MIME) == 0);
	if (own)
	{
		/* our own source: the clients' data, which the core has; never read back */
		kwin_clip_offer_free(offer);
		return;
	}
	clip->selection = offer;
	const char* mimes[KWIN_CLIP_MAX_MIMES] = WINPR_C_ARRAY_INIT;
	size_t count = 0;
	for (size_t i = 0; offer && (i < offer->count); i++)
		mimes[count++] = offer->mimes[i];
	WLog_DBG(TAG, "the session's clipboard: %" PRIuz " mime type(s)", count);
	if (server && !shadow_clipboard_session_changed(server, mimes, count))
		WLog_WARN(TAG, "the clients were not told of the session's clipboard");
}

static void kwin_clip_device_finished(void* data, struct ext_data_control_device_v1* d)
{
	kwinClipboard* clip = (kwinClipboard*)data;
	WINPR_ASSERT(clip);
	WLog_WARN(TAG, "KWin ended the clipboard's data device: no clipboard");
	ext_data_control_device_v1_destroy(d);
	clip->device = nullptr;
}

static void
kwin_clip_device_primary_selection(WINPR_ATTR_UNUSED void* data,
                                   WINPR_ATTR_UNUSED struct ext_data_control_device_v1* d,
                                   struct ext_data_control_offer_v1* o)
{
	/* the primary selection (middle click) is not RDP's */
	if (o)
		kwin_clip_offer_free((kwinClipOffer*)ext_data_control_offer_v1_get_user_data(o));
}

static const struct ext_data_control_device_v1_listener kwin_clip_device_listener = {
	.data_offer = kwin_clip_device_data_offer,
	.selection = kwin_clip_device_selection,
	.finished = kwin_clip_device_finished,
	.primary_selection = kwin_clip_device_primary_selection,
};

/* a program of the session pastes a client's data: asked of the client, written to fd by
 * kwin_clip_provide */
static void kwin_clip_source_send(void* data,
                                  WINPR_ATTR_UNUSED struct ext_data_control_source_v1* source,
                                  const char* mimeType, int32_t fd)
{
	kwinClipboard* clip = (kwinClipboard*)data;
	WINPR_ASSERT(clip);

	if (mimeType && (strcmp(mimeType, KWIN_CLIP_OWN_MIME) == 0))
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
		clip->sends[i] = (kwinClipSend){ .request = request, .fd = fd };
		stored = TRUE;
		break;
	}
	LeaveCriticalSection(&clip->lock);
	rdpShadowServer* server = clip->kwin->common.server;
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

static void kwin_clip_source_cancelled(void* data, struct ext_data_control_source_v1* source)
{
	kwinClipboard* clip = (kwinClipboard*)data;
	WINPR_ASSERT(clip);
	if (clip->source == source)
		clip->source = nullptr;
	ext_data_control_source_v1_destroy(source);
}

static const struct ext_data_control_source_v1_listener kwin_clip_source_listener = {
	.send = kwin_clip_source_send,
	.cancelled = kwin_clip_source_cancelled,
};

/* subsystem thread: a client copied: its mime types become the session's selection; none: the
 * selection it offered goes */
static void kwin_clip_set_offer(kwinClipboard* clip, char** mimes)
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
		(void)ext_data_control_source_v1_add_listener(clip->source, &kwin_clip_source_listener,
		                                              clip);
		for (size_t i = 0; mimes[i]; i++)
			ext_data_control_source_v1_offer(clip->source, mimes[i]);
		ext_data_control_source_v1_offer(clip->source, KWIN_CLIP_OWN_MIME);
	}
	/* none: the selection the client offered goes */
	ext_data_control_device_v1_set_selection(clip->device, clip->source);
	if (old)
		ext_data_control_source_v1_destroy(old);
}

/* subsystem thread: a client pastes: the session's selection read through a pipe */
static void kwin_clip_start_read(kwinClipboard* clip, const char* mime)
{
	WINPR_ASSERT(clip);
	rdpShadowServer* server = clip->kwin->common.server;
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
	(void)wl_display_flush(clip->kwin->display);
	kwinClipJob* job = calloc(1, sizeof(kwinClipJob));
	if (!job)
	{
		close(fds[0]);
		if (server && !shadow_clipboard_session_data(server, nullptr, 0))
			WLog_DBG(TAG, "no client waited for the session's clipboard data");
		return;
	}
	job->fd = fds[0];
	if (!kwin_clip_post_job(clip, KWIN_CLIP_JOB_READ, job) && server &&
	    !shadow_clipboard_session_data(server, nullptr, 0))
		WLog_DBG(TAG, "no client waited for the session's clipboard data");
}

/* ------------------------------------------------------------------------ */
/* the clipboard core's hooks (any thread: the work goes to the threads)     */
/* ------------------------------------------------------------------------ */

static void kwin_clip_mimes_message_free(wMessage* message)
{
	if (!message)
		return;
	char** mimes = (char**)message->context;
	for (size_t i = 0; mimes && mimes[i]; i++)
		free(mimes[i]);
	free(mimes);
}

static void kwin_clip_read_message_free(wMessage* message)
{
	if (message)
		free(message->context);
}

WINPR_ATTR_NODISCARD
static BOOL kwin_clip_offer(rdpShadowSubsystem* subsystem, const char* const* mimeTypes,
                            size_t count)
{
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
			kwin_clip_mimes_message_free(&gone);
			return FALSE;
		}
	}
	wMessage message = WINPR_C_ARRAY_INIT;
	message.id = KWIN_MSG_CLIP_OFFER;
	message.context = mimes;
	message.Free = kwin_clip_mimes_message_free;
	if (MessageQueue_Dispatch(subsystem->MsgPipe->In, &message))
		return TRUE;
	kwin_clip_mimes_message_free(&message);
	return FALSE;
}

WINPR_ATTR_NODISCARD
static BOOL kwin_clip_read(rdpShadowSubsystem* subsystem, const char* mimeType)
{
	WINPR_ASSERT(subsystem);
	char* mime = _strdup(mimeType ? mimeType : "");
	if (!mime)
		return FALSE;
	wMessage message = WINPR_C_ARRAY_INIT;
	message.id = KWIN_MSG_CLIP_READ;
	message.context = mime;
	message.Free = kwin_clip_read_message_free;
	if (MessageQueue_Dispatch(subsystem->MsgPipe->In, &message))
		return TRUE;
	free(mime);
	return FALSE;
}

WINPR_ATTR_NODISCARD
static BOOL kwin_clip_provide(rdpShadowSubsystem* subsystem, UINT32 request, const BYTE* data,
                              size_t size)
{
	kwinShadowSubsystem* kwin = (kwinShadowSubsystem*)subsystem;
	WINPR_ASSERT(kwin);
	kwinClipboard* clip = kwin->clipboard;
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

	kwinClipJob* job = calloc(1, sizeof(kwinClipJob));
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
			kwin_clip_job_free(job);
			return FALSE;
		}
		memcpy(job->data, data, size);
		job->size = size;
	}
	/* nothing to write (a failure): closing the pipe ends the paste */
	return kwin_clip_post_job(clip, KWIN_CLIP_JOB_WRITE, job);
}

/* ------------------------------------------------------------------------ */
/* kwin_shadow.c's side                                                      */
/* ------------------------------------------------------------------------ */

BOOL kwin_clipboard_global(kwinShadowSubsystem* kwin, struct wl_registry* registry, uint32_t name,
                           const char* interface, uint32_t version)
{
	WINPR_ASSERT(kwin);
	WINPR_ASSERT(interface);

	const BOOL manager = strcmp(interface, ext_data_control_manager_v1_interface.name) == 0;
	const BOOL seat = strcmp(interface, wl_seat_interface.name) == 0;
	if (!manager && !seat)
		return FALSE;
	if (!kwin->clipboard)
	{
		kwinClipboard* clip = calloc(1, sizeof(kwinClipboard));
		if (!clip)
			return TRUE;
		if (!InitializeCriticalSectionAndSpinCount(&clip->lock, 4000))
		{
			free(clip);
			return TRUE;
		}
		for (size_t i = 0; i < ARRAYSIZE(clip->sends); i++)
			clip->sends[i].fd = -1;
		clip->kwin = kwin;
		kwin->clipboard = clip;
	}
	kwinClipboard* clip = kwin->clipboard;
	if (manager && !clip->manager)
		clip->manager = wl_registry_bind(registry, name, &ext_data_control_manager_v1_interface,
		                                 MIN(version, 1u));
	if (seat && !clip->seat)
		clip->seat = wl_registry_bind(registry, name, &wl_seat_interface, 1);
	return TRUE;
}

BOOL kwin_clipboard_start(kwinShadowSubsystem* kwin)
{
	WINPR_ASSERT(kwin);
	kwinClipboard* clip = kwin->clipboard;
	if (!clip || !clip->manager || !clip->seat)
	{
		WLog_INFO(TAG, "no ext_data_control_manager_v1 for this server: no clipboard");
		return FALSE;
	}
	clip->device = ext_data_control_manager_v1_get_data_device(clip->manager, clip->seat);
	if (!clip->device || (ext_data_control_device_v1_add_listener(
	                          clip->device, &kwin_clip_device_listener, clip) != 0))
	{
		WLog_WARN(TAG, "no data device: no clipboard");
		return FALSE;
	}
	kwin->common.ClipboardOffer = kwin_clip_offer;
	kwin->common.ClipboardRead = kwin_clip_read;
	kwin->common.ClipboardProvide = kwin_clip_provide;
	/* the pipes are written on a thread of their own: they can wait for a client's files */
	kwin->common.ClipboardFiles = TRUE;
	return TRUE;
}

BOOL kwin_clipboard_thread_start(kwinShadowSubsystem* kwin)
{
	WINPR_ASSERT(kwin);
	kwinClipboard* clip = kwin->clipboard;
	if (!clip || !clip->device)
		return TRUE;
	clip->jobs = MessageQueue_New(nullptr);
	if (!clip->jobs)
		return FALSE;
	clip->thread = CreateThread(nullptr, 0, kwin_clip_thread, clip, 0, nullptr);
	return clip->thread != nullptr;
}

void kwin_clipboard_thread_stop(kwinShadowSubsystem* kwin)
{
	WINPR_ASSERT(kwin);
	kwinClipboard* clip = kwin->clipboard;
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

BOOL kwin_clipboard_message(kwinShadowSubsystem* kwin, const wMessage* message)
{
	WINPR_ASSERT(kwin);
	WINPR_ASSERT(message);
	kwinClipboard* clip = kwin->clipboard;
	if (message->id == KWIN_MSG_CLIP_OFFER)
	{
		if (clip)
			kwin_clip_set_offer(clip, (char**)message->context);
		return TRUE;
	}
	if (message->id == KWIN_MSG_CLIP_READ)
	{
		if (clip)
			kwin_clip_start_read(clip, (const char*)message->context);
		return TRUE;
	}
	return FALSE;
}

void kwin_clipboard_free(kwinShadowSubsystem* kwin)
{
	WINPR_ASSERT(kwin);
	kwinClipboard* clip = kwin->clipboard;
	if (!clip)
		return;
	kwin_clipboard_thread_stop(kwin);
	kwin_clip_offer_free(clip->selection);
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
	kwin->clipboard = nullptr;
}

#else /* no ext-data-control-v1.xml at build time: no clipboard */

BOOL kwin_clipboard_global(WINPR_ATTR_UNUSED kwinShadowSubsystem* kwin,
                           WINPR_ATTR_UNUSED struct wl_registry* registry,
                           WINPR_ATTR_UNUSED uint32_t name, WINPR_ATTR_UNUSED const char* interface,
                           WINPR_ATTR_UNUSED uint32_t version)
{
	return FALSE;
}

BOOL kwin_clipboard_start(WINPR_ATTR_UNUSED kwinShadowSubsystem* kwin)
{
	WLog_INFO(TAG, "built without ext-data-control-v1: no clipboard");
	return FALSE;
}

BOOL kwin_clipboard_thread_start(WINPR_ATTR_UNUSED kwinShadowSubsystem* kwin)
{
	return TRUE;
}

void kwin_clipboard_thread_stop(WINPR_ATTR_UNUSED kwinShadowSubsystem* kwin)
{
}

BOOL kwin_clipboard_message(WINPR_ATTR_UNUSED kwinShadowSubsystem* kwin,
                            WINPR_ATTR_UNUSED const wMessage* message)
{
	return FALSE;
}

void kwin_clipboard_free(WINPR_ATTR_UNUSED kwinShadowSubsystem* kwin)
{
}

#endif
