/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * A client's shared drives in the session (Linux: ~/RemoteDrives/<name>, FUSE 3)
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

#include <freerdp/config.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <pwd.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <winpr/assert.h>
#include <winpr/collections.h>
#include <winpr/synch.h>
#include <winpr/wtsapi.h>

#include <freerdp/channels/rdpdr.h>
#include <freerdp/log.h>
#include <freerdp/server/rdpdr.h>

#include "shadow_drive.h"
#include "shadow_drive_fuse.h"
#include "shadow_drive_names.h"

#define TAG SERVER_TAG("shadow.drive")

#define DRIVES_FOLDER "RemoteDrives"

extern char** environ;

/* one drive the client announced */
typedef struct
{
	UINT32 deviceId;
	char name[SHADOW_DRIVE_NAME_MAX + 4]; /* with "-<n>" */
	char path[PATH_MAX];                  /* ~/RemoteDrives/<name> */
	ShadowDriveFuse* fuse;                /* its mount, NULL if it has none */
} ShadowDrive;

typedef struct
{
	rdpShadowClient* client;
	RdpdrServerContext* rdpdr;
	wArrayList* drives; /* ShadowDrive* */
} DriveClient;

static struct
{
	CRITICAL_SECTION lock; /* the clients and their drives */
	BOOL initialized;
	BOOL cleaned;        /* the stale mounts, once */
	wArrayList* clients; /* DriveClient* */
	char root[PATH_MAX]; /* ~/RemoteDrives */
} g_drive;

static BOOL drive_enabled(void)
{
	// NOLINTNEXTLINE(concurrency-mt-unsafe)
	const char* on = getenv("FREERDP_SHADOW_DRIVE");
	return !on || (strcmp(on, "off") != 0);
}

/* ~/RemoteDrives of the user this server runs as */
static BOOL drive_root(char* out, size_t size)
{
	// NOLINTNEXTLINE(concurrency-mt-unsafe)
	const char* home = getenv("HOME");
	struct passwd pw = WINPR_C_ARRAY_INIT;
	struct passwd* found = nullptr;
	char buffer[4096] = WINPR_C_ARRAY_INIT;
	if (!home || (home[0] != '/'))
	{
		if ((getpwuid_r(geteuid(), &pw, buffer, sizeof(buffer), &found) != 0) || !found ||
		    !found->pw_dir || (found->pw_dir[0] != '/'))
			return FALSE;
		home = found->pw_dir;
	}
	const int rc = snprintf(out, size, "%s/%s", home, DRIVES_FOLDER);
	return (rc > 0) && ((size_t)rc < size);
}

static BOOL drive_global(void)
{
	if (g_drive.initialized)
		return TRUE;
	if (!drive_root(g_drive.root, sizeof(g_drive.root)))
	{
		WLog_WARN(TAG, "no home folder for the shared drives");
		return FALSE;
	}
	if (!InitializeCriticalSectionAndSpinCount(&g_drive.lock, 4000))
		return FALSE;
	g_drive.clients = ArrayList_New(TRUE);
	if (!g_drive.clients)
	{
		DeleteCriticalSection(&g_drive.lock);
		return FALSE;
	}
	g_drive.initialized = TRUE;
	return TRUE;
}

/* fusermount3 -u -z <path>: a lazy unmount, which a dead FUSE server's mount needs */
static BOOL fuse_unmount(const char* path)
{
	char* const argv[] = { "fusermount3", "-u", "-z", (char*)path, nullptr };
	pid_t pid = 0;
	const int rc = posix_spawnp(&pid, "fusermount3", nullptr, nullptr, argv, environ);
	if (rc != 0)
	{
		WLog_WARN(TAG, "cannot run fusermount3 for %s: %s", path, strerror(rc));
		return FALSE;
	}
	int status = 0;
	while (waitpid(pid, &status, 0) < 0)
	{
		if (errno != EINTR)
			return FALSE;
	}
	return WIFEXITED(status) && (WEXITSTATUS(status) == 0);
}

static BOOL process_alive(UINT32 pid)
{
	if ((pid == 0) || (pid > INT_MAX))
		return FALSE;
	return (kill((pid_t)pid, 0) == 0) || (errno == EPERM);
}

/* Mounts of a server that is gone stay behind ("Transport endpoint is not connected"): the
 * first client of this server unmounts the ones under ~/RemoteDrives whose server is not
 * running, and removes the empty folders left there. A mount of another live server, and
 * anything that is not a mount of one, is left alone. */
static void drive_clean_stale(void)
{
	FILE* fp = fopen("/proc/self/mountinfo", "r");
	if (fp)
	{
		char line[4096] = WINPR_C_ARRAY_INIT;
		const size_t rootLength = strlen(g_drive.root);
		while (fgets(line, sizeof(line), fp))
		{
			char mountPoint[PATH_MAX] = WINPR_C_ARRAY_INIT;
			char fsType[128] = WINPR_C_ARRAY_INIT;
			char source[256] = WINPR_C_ARRAY_INIT;
			UINT32 pid = 0;
			if (!shadow_drive_mountinfo(line, mountPoint, sizeof(mountPoint), fsType,
			                            sizeof(fsType), source, sizeof(source)) ||
			    (strncmp(mountPoint, g_drive.root, rootLength) != 0) ||
			    (mountPoint[rootLength] != '/') ||
			    !shadow_drive_mount_is_ours(fsType, source, &pid))
				continue;
			if (((pid_t)pid != getpid()) && process_alive(pid))
				continue;
			if (fuse_unmount(mountPoint))
				WLog_INFO(TAG, "unmounted %s, a drive of a server that is gone (%s)", mountPoint,
				          source);
			else
				WLog_WARN(TAG, "cannot unmount %s, a drive of a server that is gone (%s)",
				          mountPoint, source);
		}
		(void)fclose(fp);
	}

	DIR* dir = opendir(g_drive.root);
	if (!dir)
		return;
	const struct dirent* entry = nullptr;
	// NOLINTNEXTLINE(concurrency-mt-unsafe)
	while ((entry = readdir(dir)))
	{
		if ((strcmp(entry->d_name, ".") == 0) || (strcmp(entry->d_name, "..") == 0))
			continue;
		/* rmdir takes an empty folder alone */
		(void)unlinkat(dirfd(dir), entry->d_name, AT_REMOVEDIR);
	}
	(void)closedir(dir);
}

static void drive_unmount(ShadowDrive* drive);

/* ArrayList's free: the drive's mount goes with it */
static void drive_free(void* obj)
{
	ShadowDrive* drive = obj;
	if (drive)
		drive_unmount(drive);
	free(drive);
}

/* Is the name taken: a folder in ~/RemoteDrives, or a drive of a client of this server?
 * (g_drive.lock held) */
static BOOL drive_name_taken(const char* name, void* arg)
{
	WINPR_UNUSED(arg);
	char path[PATH_MAX] = WINPR_C_ARRAY_INIT;
	const int rc = snprintf(path, sizeof(path), "%s/%s", g_drive.root, name);
	if ((rc < 0) || ((size_t)rc >= sizeof(path)))
		return TRUE;
	struct stat st = WINPR_C_ARRAY_INIT;
	if ((lstat(path, &st) == 0) || (errno != ENOENT))
		return TRUE;

	const size_t clients = ArrayList_Count(g_drive.clients);
	for (size_t i = 0; i < clients; i++)
	{
		const DriveClient* dc = ArrayList_GetItem(g_drive.clients, i);
		const size_t count = dc ? ArrayList_Count(dc->drives) : 0;
		for (size_t j = 0; j < count; j++)
		{
			const ShadowDrive* drive = ArrayList_GetItem(dc->drives, j);
			if (drive && (strcmp(drive->name, name) == 0))
				return TRUE;
		}
	}
	return FALSE;
}

/* The drive's files at its folder: ~/RemoteDrives (0700) and the drive's own empty folder (0700),
 * a FUSE mount on it */
static ShadowDriveFuse* drive_mount(DriveClient* dc, ShadowDrive* drive)
{
	WINPR_ASSERT(dc);
	WINPR_ASSERT(drive);
	if ((mkdir(g_drive.root, 0700) != 0) && (errno != EEXIST))
	{
		WLog_WARN(TAG, "cannot make %s: %s", g_drive.root, strerror(errno));
		return nullptr;
	}
	if (mkdir(drive->path, 0700) != 0)
	{
		WLog_WARN(TAG, "cannot make %s: %s", drive->path, strerror(errno));
		return nullptr;
	}
	ShadowDriveFuse* fuse = shadow_drive_fuse_new(dc->rdpdr, drive->deviceId, drive->path);
	if (!fuse)
	{
		(void)rmdir(drive->path);
		(void)rmdir(g_drive.root);
		return nullptr;
	}
	WLog_INFO(TAG, "drive %" PRIu32 " '%s' is at %s", drive->deviceId, drive->name, drive->path);
	return fuse;
}

static void drive_unmount(ShadowDrive* drive)
{
	WINPR_ASSERT(drive);
	if (!drive->fuse)
		return;
	shadow_drive_fuse_free(drive->fuse);
	drive->fuse = nullptr;
	(void)rmdir(drive->path);
	/* only once the last drive is gone */
	(void)rmdir(g_drive.root);
}

/* the mount of the client's drive, NULL if it has none: the rdpdr channel's thread alone makes
 * and frees them (and the channel is stopped before its client's drives go) */
static ShadowDriveFuse* drive_fuse_of(RdpdrServerContext* context, UINT32 deviceId)
{
	DriveClient* dc = context->data;
	ShadowDriveFuse* fuse = nullptr;
	if (!dc)
		return nullptr;
	EnterCriticalSection(&g_drive.lock);
	const size_t count = ArrayList_Count(dc->drives);
	for (size_t i = 0; i < count; i++)
	{
		const ShadowDrive* drive = ArrayList_GetItem(dc->drives, i);
		if (drive && (drive->deviceId == deviceId))
		{
			fuse = drive->fuse;
			break;
		}
	}
	LeaveCriticalSection(&g_drive.lock);
	return fuse;
}

static void on_query_directory_complete(RdpdrServerContext* context, void* callbackData,
                                        UINT32 ioStatus, FILE_DIRECTORY_INFORMATION* fdi)
{
	ShadowDriveRequestData* data = callbackData;
	ShadowDriveFuse* fuse = data ? drive_fuse_of(context, data->deviceId) : nullptr;
	if (fuse)
		shadow_drive_fuse_query_directory_complete(fuse, data->requestId, ioStatus, fdi);
	/* a listing completes once per entry, then once more without one */
	if ((ioStatus != 0) || !fdi)
		free(data);
}

static void on_open_file_complete(RdpdrServerContext* context, void* callbackData, UINT32 ioStatus,
                                  UINT32 deviceId, UINT32 fileId)
{
	WINPR_UNUSED(deviceId);
	ShadowDriveRequestData* data = callbackData;
	ShadowDriveFuse* fuse = data ? drive_fuse_of(context, data->deviceId) : nullptr;
	if (fuse)
		shadow_drive_fuse_open_file_complete(fuse, data->requestId, ioStatus, fileId);
	free(data);
}

static void on_read_file_complete(RdpdrServerContext* context, void* callbackData, UINT32 ioStatus,
                                  const char* buffer, UINT32 length)
{
	ShadowDriveRequestData* data = callbackData;
	ShadowDriveFuse* fuse = data ? drive_fuse_of(context, data->deviceId) : nullptr;
	if (fuse)
		shadow_drive_fuse_read_file_complete(fuse, data->requestId, ioStatus, buffer, length);
	free(data);
}

static void on_write_file_complete(RdpdrServerContext* context, void* callbackData, UINT32 ioStatus,
                                   UINT32 bytesWritten)
{
	ShadowDriveRequestData* data = callbackData;
	ShadowDriveFuse* fuse = data ? drive_fuse_of(context, data->deviceId) : nullptr;
	if (fuse)
		shadow_drive_fuse_write_file_complete(fuse, data->requestId, ioStatus, bytesWritten);
	free(data);
}

static void on_status_complete(RdpdrServerContext* context, void* callbackData, UINT32 ioStatus)
{
	ShadowDriveRequestData* data = callbackData;
	ShadowDriveFuse* fuse = data ? drive_fuse_of(context, data->deviceId) : nullptr;
	if (fuse)
		shadow_drive_fuse_status_complete(fuse, data->requestId, ioStatus);
	free(data);
}

static void on_volume_complete(RdpdrServerContext* context, void* callbackData, UINT32 ioStatus,
                               UINT64 totalBytes, UINT64 availableBytes)
{
	ShadowDriveRequestData* data = callbackData;
	ShadowDriveFuse* fuse = data ? drive_fuse_of(context, data->deviceId) : nullptr;
	if (fuse)
		shadow_drive_fuse_volume_complete(fuse, data->requestId, ioStatus, totalBytes,
		                                  availableBytes);
	free(data);
}

/* a close: nobody waits for it */
static void on_close_file_complete(RdpdrServerContext* context, void* callbackData, UINT32 ioStatus)
{
	WINPR_UNUSED(context);
	WINPR_UNUSED(ioStatus);
	free(callbackData);
}

static UINT on_drive_create(RdpdrServerContext* context, const RdpdrDevice* device)
{
	WINPR_ASSERT(context);
	WINPR_ASSERT(device);
	DriveClient* dc = context->data;
	WINPR_ASSERT(dc);

	ShadowDrive* drive = calloc(1, sizeof(ShadowDrive));
	if (!drive)
		return CHANNEL_RC_NO_MEMORY;
	drive->deviceId = device->DeviceId;

	char base[SHADOW_DRIVE_NAME_MAX + 1] = WINPR_C_ARRAY_INIT;
	if (shadow_drive_name(device->DeviceData, device->DeviceDataLength, device->PreferredDosName,
	                      base, sizeof(base)) == 0)
	{
		free(drive);
		return CHANNEL_RC_OK;
	}

	for (size_t i = 0; i < ArrayList_Count(dc->drives); i++)
	{
		const ShadowDrive* other = ArrayList_GetItem(dc->drives, i);
		if (other && (other->deviceId == device->DeviceId))
		{
			WLog_WARN(TAG, "drive %" PRIu32 " announced twice: the first one stays",
			          device->DeviceId);
			free(drive);
			return CHANNEL_RC_OK;
		}
	}

	EnterCriticalSection(&g_drive.lock);
	BOOL named =
	    shadow_drive_unique(base, drive_name_taken, nullptr, drive->name, sizeof(drive->name));
	if (named)
	{
		const int rc =
		    snprintf(drive->path, sizeof(drive->path), "%s/%s", g_drive.root, drive->name);
		named = (rc > 0) && ((size_t)rc < sizeof(drive->path));
	}
	if (named && !ArrayList_Append(dc->drives, drive))
		named = FALSE;
	LeaveCriticalSection(&g_drive.lock);

	if (!named)
	{
		WLog_WARN(TAG, "drive %" PRIu32 " '%s': no free folder name in %s", device->DeviceId, base,
		          g_drive.root);
		free(drive);
		return CHANNEL_RC_OK;
	}
	/* the rdpdr thread alone changes the drive after this */
	drive->fuse = drive_mount(dc, drive);
	if (!drive->fuse)
		WLog_WARN(TAG, "drive %" PRIu32 " '%s' could not be mounted", drive->deviceId, drive->name);
	return CHANNEL_RC_OK;
}

static UINT on_drive_delete(RdpdrServerContext* context, UINT32 deviceId)
{
	WINPR_ASSERT(context);
	DriveClient* dc = context->data;
	WINPR_ASSERT(dc);

	EnterCriticalSection(&g_drive.lock);
	const size_t count = ArrayList_Count(dc->drives);
	for (size_t i = 0; i < count; i++)
	{
		ShadowDrive* drive = ArrayList_GetItem(dc->drives, i);
		if (drive && (drive->deviceId == deviceId))
		{
			WLog_INFO(TAG, "drive %" PRIu32 " '%s' removed by the client", deviceId, drive->name);
			/* unmounted by drive_free */
			ArrayList_RemoveAt(dc->drives, i);
			break;
		}
	}
	LeaveCriticalSection(&g_drive.lock);
	return CHANNEL_RC_OK;
}

static void drive_client_free(DriveClient* dc)
{
	if (!dc)
		return;
	if (dc->rdpdr)
	{
		if (dc->rdpdr->Stop)
			(void)dc->rdpdr->Stop(dc->rdpdr);
		rdpdr_server_context_free(dc->rdpdr);
	}
	/* the channel's thread is gone: the drives are unmounted by drive_free */
	ArrayList_Free(dc->drives);
	free(dc);
}

BOOL shadow_drive_client_init(rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	if (!drive_enabled())
		return TRUE;
	if (!WTSVirtualChannelManagerIsChannelJoined(client->vcm, RDPDR_SVC_CHANNEL_NAME))
		return TRUE;
	if (!client->mayInteract)
	{
		WLog_INFO(TAG, "a view-only client: no shared drives");
		return TRUE;
	}
	if (geteuid() == 0)
	{
		WLog_WARN(TAG, "this server runs as root: no shared drives (they go to the session "
		               "user's home)");
		return TRUE;
	}
	/* drives are a convenience: without them the session goes on */
	if (!drive_global())
		return TRUE;

	DriveClient* dc = calloc(1, sizeof(DriveClient));
	if (!dc)
		return TRUE;
	dc->client = client;
	dc->drives = ArrayList_New(FALSE);
	if (dc->drives)
	{
		wObject* obj = ArrayList_Object(dc->drives);
		obj->fnObjectFree = drive_free;
	}
	dc->rdpdr = rdpdr_server_context_new(client->vcm);
	/* the drive calls with 64-bit offsets, nothing less (FreeRDP 3.33) */
	if (dc->rdpdr && (!dc->rdpdr->DriveReadFileEx || !dc->rdpdr->DriveWriteFileEx ||
	                  !dc->rdpdr->DriveRenameFileEx || !dc->rdpdr->DriveSetFileSize ||
	                  !dc->rdpdr->DriveSetFileTimes || !dc->rdpdr->DriveQueryVolumeInformation))
	{
		WLog_WARN(TAG, "the rdpdr server has no 64-bit drive calls: no shared drives");
		rdpdr_server_context_free(dc->rdpdr);
		dc->rdpdr = nullptr;
	}
	if (!dc->drives || !dc->rdpdr)
	{
		drive_client_free(dc);
		return TRUE;
	}
	dc->rdpdr->data = dc;
	dc->rdpdr->rdpcontext = &client->context;
	/* file systems alone: no printers, ports or smart cards */
	dc->rdpdr->supported = RDPDR_DTYP_FILESYSTEM;
	dc->rdpdr->OnDriveCreate = on_drive_create;
	dc->rdpdr->OnDriveDelete = on_drive_delete;
	dc->rdpdr->OnDriveQueryDirectoryComplete = on_query_directory_complete;
	dc->rdpdr->OnDriveOpenFileComplete = on_open_file_complete;
	dc->rdpdr->OnDriveReadFileComplete = on_read_file_complete;
	dc->rdpdr->OnDriveWriteFileComplete = on_write_file_complete;
	dc->rdpdr->OnDriveCloseFileComplete = on_close_file_complete;
	dc->rdpdr->OnDriveCreateDirectoryComplete = on_status_complete;
	dc->rdpdr->OnDriveDeleteDirectoryComplete = on_status_complete;
	dc->rdpdr->OnDriveDeleteFileComplete = on_status_complete;
	dc->rdpdr->OnDriveRenameFileComplete = on_status_complete;
	dc->rdpdr->OnDriveSetFileInformationComplete = on_status_complete;
	dc->rdpdr->OnDriveQueryVolumeInformationComplete = on_volume_complete;

	EnterCriticalSection(&g_drive.lock);
	if (!g_drive.cleaned)
	{
		drive_clean_stale();
		g_drive.cleaned = TRUE;
	}
	const BOOL added = ArrayList_Append(g_drive.clients, dc);
	LeaveCriticalSection(&g_drive.lock);
	if (!added)
	{
		drive_client_free(dc);
		return TRUE;
	}

	const UINT rc = dc->rdpdr->Start(dc->rdpdr);
	if (rc != CHANNEL_RC_OK)
	{
		WLog_WARN(TAG, "cannot open the client's drive channel: 0x%08" PRIx32, rc);
		shadow_drive_client_uninit(client);
	}
	return TRUE;
}

void shadow_drive_client_uninit(rdpShadowClient* client)
{
	WINPR_ASSERT(client);
	if (!g_drive.initialized)
		return;

	DriveClient* found = nullptr;
	EnterCriticalSection(&g_drive.lock);
	const size_t count = ArrayList_Count(g_drive.clients);
	for (size_t i = 0; i < count; i++)
	{
		DriveClient* dc = ArrayList_GetItem(g_drive.clients, i);
		if (dc && (dc->client == client))
		{
			found = dc;
			ArrayList_RemoveAt(g_drive.clients, i);
			break;
		}
	}
	LeaveCriticalSection(&g_drive.lock);

	/* the channel's thread ends first: no callback runs on the drives after this */
	drive_client_free(found);
}
