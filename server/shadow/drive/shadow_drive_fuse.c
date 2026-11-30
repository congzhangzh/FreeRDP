/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * One client drive as a FUSE 3 file system of the session's user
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

#define FUSE_USE_VERSION 35

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <fuse_lowlevel.h>

#include <winpr/assert.h>
#include <winpr/collections.h>
#include <winpr/file.h>
#include <winpr/synch.h>
#include <winpr/sysinfo.h>
#include <winpr/thread.h>

#include <freerdp/log.h>

#include "shadow_drive_fuse.h"
#include "shadow_drive_names.h"

#define TAG SERVER_TAG("shadow.drive")

/*
 * A view of a client drive.
 *
 * Every FUSE operation that needs data from the client is answered asynchronously: the FUSE
 * thread sends the rdpdr request and returns, and the completion, which arrives on the rdpdr
 * channel's thread, replies to the FUSE request. The attributes of a file come from the listing
 * of its folder, which is kept for a short time.
 */

#define LISTING_CACHE_MS 2000

/* A request is at most MAX_IO_SIZE large, so a client that is still there answers it well
 * within this time. Without an answer the rdpdr channel is most likely gone: fail the request
 * loudly instead of blocking whoever reads the drive (a file manager, or this server). */
#define REQUEST_TIMEOUT_MS 60000
#define WATCHDOG_INTERVAL_MS 5000
#define VOLUME_CACHE_MS 10000
#define ATTR_TIMEOUT_S 1.0
#define FILETIME_TO_UNIX_EPOCH_S UINT64_C(11644473600)

/* [MS-ERREF] 2.3.1 */
#define DRIVE_STATUS_SUCCESS 0x00000000u
#define DRIVE_STATUS_ACCESS_DENIED 0xC0000022u
#define DRIVE_STATUS_NO_SUCH_FILE 0xC000000Fu
#define DRIVE_STATUS_OBJECT_NAME_NOT_FOUND 0xC0000034u
#define DRIVE_STATUS_OBJECT_PATH_NOT_FOUND 0xC000003Au
#define DRIVE_STATUS_NO_MORE_FILES 0x80000006u
#define DRIVE_STATUS_OBJECT_NAME_COLLISION 0xC0000035u
#define DRIVE_STATUS_DISK_FULL 0xC000007Fu
#define DRIVE_STATUS_FILE_IS_A_DIRECTORY 0xC00000BAu
#define DRIVE_STATUS_NOT_SUPPORTED 0xC00000BBu
#define DRIVE_STATUS_DIRECTORY_NOT_EMPTY 0xC0000101u
#define DRIVE_STATUS_NOT_A_DIRECTORY 0xC0000103u

/* Every request is a round trip to the client: large ones */
#define MAX_IO_SIZE (1024 * 1024)

/* Windows clients check the access of the handle for each request without mapping the generic
 * rights (GENERIC_READ, GENERIC_WRITE): the specific rights of FILE_GENERIC_READ and
 * FILE_GENERIC_WRITE ([MS-SMB2] 2.2.13.1.1) */
#define DRIVE_FILE_GENERIC_READ 0x00120089u
#define DRIVE_FILE_GENERIC_WRITE 0x00120116u
/* [MS-SMB2] 2.2.13 CreateDisposition */
#define DRIVE_FILE_OPEN 0x00000001u
#define DRIVE_FILE_CREATE 0x00000002u
#define DRIVE_FILE_OPEN_IF 0x00000003u
#define DRIVE_FILE_OVERWRITE_IF 0x00000005u

typedef struct
{
	fuse_ino_t* items;
	size_t count;
	size_t capacity;
} InoList;

typedef struct
{
	fuse_ino_t ino;
	fuse_ino_t parentIno;
	char* name;
	char* path;
	BOOL isDir;
	UINT64 size;
	UINT64 writeTime;
	UINT64 accessTime;
	UINT64 changeTime;

	/* the generation of the parent's listing this node was last seen in */
	UINT64 seenGeneration;
	/* when a create, mkdir or rename added it */
	UINT64 addedMs;

	/* folders only */
	UINT64 generation;
	UINT64 changeSeq;
	UINT64 listedMs;
	InoList children;
	UINT32 listingRequestId;
} DriveNode;

typedef enum
{
	REQUEST_LIST,
	REQUEST_OPEN,
	REQUEST_READ,
	REQUEST_WRITE,
	REQUEST_STATUS,
	REQUEST_VOLUME
} RequestType;

typedef enum
{
	STATUS_OP_MKDIR,
	STATUS_OP_UNLINK,
	STATUS_OP_RMDIR,
	STATUS_OP_RENAME,
	STATUS_OP_SET_SIZE,
	STATUS_OP_SET_TIMES
} StatusOp;

typedef enum
{
	WAITER_LOOKUP,
	WAITER_READDIR
} WaiterType;

typedef struct s_waiter
{
	WaiterType type;
	fuse_req_t req;
	char* name;
	size_t size;
	off_t offset;
	struct s_waiter* next;
} ListingWaiter;

typedef struct
{
	char* name;
	BOOL isDir;
	UINT64 size;
	UINT64 writeTime;
	UINT64 accessTime;
	UINT64 changeTime;
} ListingEntry;

typedef struct
{
	UINT32 id;
	RequestType type;
	UINT64 createdMs;
	fuse_ino_t ino;
	fuse_req_t req;
	struct fuse_file_info fileInfo;

	/* REQUEST_LIST */
	ListingEntry* entries;
	size_t entryCount;
	size_t entryCapacity;
	ListingWaiter* waiters;
	ListingWaiter* lastWaiter;
	UINT64 changeSeq;
	UINT64 startedMs;

	/* REQUEST_OPEN of a new file, REQUEST_STATUS */
	BOOL create;
	fuse_ino_t parentIno;
	char* name;
	fuse_ino_t newParentIno;
	char* newName;
	StatusOp statusOp;

	/* REQUEST_WRITE */
	UINT64 offset;

	/* STATUS_OP_SET_SIZE, STATUS_OP_SET_TIMES */
	UINT64 size;
	BOOL setTimes;
	INT64 accessTime;
	INT64 writeTime;
} DriveRequest;

struct s_shadow_drive_fuse
{
	RdpdrServerContext* rdpdr;
	UINT32 deviceId;
	char* mountPath;

	struct fuse_session* session;
	HANDLE thread;
	int wakeFd;

	CRITICAL_SECTION lock;
	DriveNode** nodes; /* by inode: [0] unused, [FUSE_ROOT_ID] the root */
	size_t nodeCount;
	size_t nodeCapacity;
	wHashTable* paths; /* path -> DriveNode*, the node that has the path now */

	DriveRequest** requests;
	size_t requestCount;
	size_t requestCapacity;
	UINT32 nextRequestId;
	BOOL inShutdown;

	HANDLE watchdog;
	HANDLE stopEvent;
	BOOL timedOut;

	UINT64 volumeTotal;
	UINT64 volumeAvailable;
	UINT64 volumeQueriedMs;
};

static UINT64 now_ms(void)
{
	return GetTickCount64();
}

/* now, in 100 ns units since 1601 */
static UINT64 filetime_now(void)
{
	struct timespec ts = WINPR_C_ARRAY_INIT;
	(void)clock_gettime(CLOCK_REALTIME, &ts);
	return ((UINT64)ts.tv_sec + FILETIME_TO_UNIX_EPOCH_S) * 10000000ull +
	       (UINT64)ts.tv_nsec / 100ull;
}

static void filetime_to_timespec(UINT64 filetime, struct timespec* ts)
{
	const UINT64 seconds = filetime / 10000000ull;
	if (seconds < FILETIME_TO_UNIX_EPOCH_S)
	{
		ts->tv_sec = 0;
		ts->tv_nsec = 0;
		return;
	}
	ts->tv_sec = (time_t)(seconds - FILETIME_TO_UNIX_EPOCH_S);
	ts->tv_nsec = (long)((filetime % 10000000ull) * 100ull);
}

static INT64 filetime_from_timespec(const struct timespec* ts)
{
	return ((INT64)ts->tv_sec + (INT64)FILETIME_TO_UNIX_EPOCH_S) * 10000000ll + ts->tv_nsec / 100;
}

static int errno_from_io_status(UINT32 ioStatus)
{
	switch (ioStatus)
	{
		case DRIVE_STATUS_SUCCESS:
			return 0;
		case DRIVE_STATUS_NO_SUCH_FILE:
		case DRIVE_STATUS_OBJECT_NAME_NOT_FOUND:
		case DRIVE_STATUS_OBJECT_PATH_NOT_FOUND:
			return ENOENT;
		case DRIVE_STATUS_ACCESS_DENIED:
			return EACCES;
		case DRIVE_STATUS_OBJECT_NAME_COLLISION:
			return EEXIST;
		case DRIVE_STATUS_DISK_FULL:
			return ENOSPC;
		case DRIVE_STATUS_FILE_IS_A_DIRECTORY:
			return EISDIR;
		case DRIVE_STATUS_NOT_SUPPORTED:
			return EOPNOTSUPP;
		case DRIVE_STATUS_DIRECTORY_NOT_EMPTY:
			return ENOTEMPTY;
		case DRIVE_STATUS_NOT_A_DIRECTORY:
			return ENOTDIR;
		default:
			return EIO;
	}
}

/* Trashing a file on a client drive would move it into a hidden folder on the client, where
 * nobody looks for it: the trash folders at the top of the drive are hidden and refused, so
 * file managers delete instead. */
static BOOL is_trash_name(fuse_ino_t parentIno, const char* name)
{
	return (parentIno == FUSE_ROOT_ID) &&
	       ((strcmp(name, ".Trash") == 0) || (strncmp(name, ".Trash-", 7) == 0));
}

/* A name the client cannot hold as one name: it would be another path there, or none */
static BOOL is_bad_name(const char* name)
{
	return (name[0] == '\0') || (strpbrk(name, "\\:*?\"<>|") != nullptr);
}

static char* strdup_printf(const char* fmt, const char* a, const char* b)
{
	const int n = snprintf(nullptr, 0, fmt, a, b);
	if (n < 0)
		return nullptr;
	char* s = malloc((size_t)n + 1);
	if (s)
		(void)snprintf(s, (size_t)n + 1, fmt, a, b);
	return s;
}

static BOOL ino_list_add(InoList* list, fuse_ino_t ino)
{
	if (list->count == list->capacity)
	{
		const size_t capacity = (list->capacity > 0) ? 2 * list->capacity : 16;
		fuse_ino_t* items = realloc(list->items, capacity * sizeof(fuse_ino_t));
		if (!items)
			return FALSE;
		list->items = items;
		list->capacity = capacity;
	}
	list->items[list->count++] = ino;
	return TRUE;
}

static void ino_list_remove(InoList* list, fuse_ino_t ino)
{
	for (size_t i = 0; i < list->count; i++)
	{
		if (list->items[i] == ino)
		{
			memmove(&list->items[i], &list->items[i + 1],
			        (list->count - i - 1) * sizeof(fuse_ino_t));
			list->count--;
			return;
		}
	}
}

static void node_free(DriveNode* node)
{
	if (!node)
		return;
	free(node->children.items);
	free(node->path);
	free(node->name);
	free(node);
}

static void waiters_free(ListingWaiter* waiter)
{
	while (waiter)
	{
		ListingWaiter* next = waiter->next;
		free(waiter->name);
		free(waiter);
		waiter = next;
	}
}

static void request_free(DriveRequest* request)
{
	if (!request)
		return;
	for (size_t i = 0; i < request->entryCount; i++)
		free(request->entries[i].name);
	free(request->entries);
	waiters_free(request->waiters);
	free(request->newName);
	free(request->name);
	free(request);
}

static DriveNode* get_node(ShadowDriveFuse* drive, fuse_ino_t ino)
{
	if ((ino == 0) || (ino >= drive->nodeCount))
		return nullptr;
	return drive->nodes[ino];
}

/* is node the one that has its path now? */
static BOOL path_holder(ShadowDriveFuse* drive, const DriveNode* node)
{
	return node->path && (HashTable_GetItemValue(drive->paths, node->path) == node);
}

static BOOL path_set(ShadowDriveFuse* drive, DriveNode* node)
{
	if (HashTable_Contains(drive->paths, node->path))
		return HashTable_SetItemValue(drive->paths, node->path, node);
	return HashTable_Insert(drive->paths, node->path, node);
}

static char* child_path(const DriveNode* parent, const char* name)
{
	if (parent->ino == FUSE_ROOT_ID)
		return strdup_printf("%s%s", "/", name);
	return strdup_printf("%s/%s", parent->path, name);
}

static DriveNode* get_child_node(ShadowDriveFuse* drive, const DriveNode* parent, const char* name)
{
	char* path = child_path(parent, name);
	if (!path)
		return nullptr;
	DriveNode* child = HashTable_GetItemValue(drive->paths, path);
	free(path);
	if (!child || (child->seenGeneration != parent->generation))
		return nullptr;
	return child;
}

static BOOL is_listing_fresh(const DriveNode* node)
{
	return (node->listedMs != 0) && (now_ms() - node->listedMs < LISTING_CACHE_MS);
}

static void write_node_attributes(const DriveNode* node, struct stat* attr)
{
	memset(attr, 0, sizeof(*attr));
	attr->st_ino = node->ino;
	attr->st_mode = node->isDir ? (S_IFDIR | 0755) : (S_IFREG | 0644);
	attr->st_nlink = node->isDir ? 2 : 1;
	attr->st_uid = getuid();
	attr->st_gid = getgid();
	attr->st_size = (off_t)node->size;
	attr->st_blksize = 4096;
	attr->st_blocks = (blkcnt_t)((node->size + 511) / 512);
	filetime_to_timespec(node->writeTime, &attr->st_mtim);
	filetime_to_timespec(node->accessTime, &attr->st_atim);
	filetime_to_timespec(node->changeTime, &attr->st_ctim);
}

/* the node of a listed (or new) entry of parent, made if it is new (lock held) */
static DriveNode* update_child_node(ShadowDriveFuse* drive, DriveNode* parent,
                                    const ListingEntry* entry)
{
	char* path = child_path(parent, entry->name);
	if (!path)
		return nullptr;
	DriveNode* child = HashTable_GetItemValue(drive->paths, path);
	if (!child)
	{
		if (drive->nodeCount == drive->nodeCapacity)
		{
			const size_t capacity = 2 * drive->nodeCapacity;
			DriveNode** nodes = realloc(drive->nodes, capacity * sizeof(DriveNode*));
			if (!nodes)
			{
				free(path);
				return nullptr;
			}
			drive->nodes = nodes;
			drive->nodeCapacity = capacity;
		}
		child = calloc(1, sizeof(DriveNode));
		if (child)
			child->name = _strdup(entry->name);
		if (!child || !child->name)
		{
			node_free(child);
			free(path);
			return nullptr;
		}
		child->ino = drive->nodeCount;
		child->path = path;
		path = nullptr;
		if (!path_set(drive, child))
		{
			node_free(child);
			return nullptr;
		}
		drive->nodes[drive->nodeCount++] = child;
	}
	free(path);

	child->parentIno = parent->ino;
	child->isDir = entry->isDir;
	child->size = entry->isDir ? 0 : entry->size;
	child->writeTime = entry->writeTime;
	child->accessTime = entry->accessTime;
	child->changeTime = entry->changeTime;
	child->seenGeneration = parent->generation;
	return child;
}

/* a file or folder this server just made in parent (lock held) */
static DriveNode* add_new_child_node(ShadowDriveFuse* drive, DriveNode* parent, const char* name,
                                     BOOL isDir)
{
	const UINT64 now = filetime_now();
	parent->changeSeq++;

	DriveNode* child = get_child_node(drive, parent, name);
	if (child)
	{
		child->size = 0;
		child->writeTime = now;
		child->addedMs = now_ms();
		return child;
	}

	const ListingEntry entry = {
		.name = (char*)name, .isDir = isDir, .writeTime = now, .accessTime = now, .changeTime = now
	};
	child = update_child_node(drive, parent, &entry);
	if (!child)
		return nullptr;
	child->addedMs = now_ms();
	if (!ino_list_add(&parent->children, child->ino))
		return nullptr;
	return child;
}

static BOOL has_prefix(const char* path, const char* prefix, size_t length)
{
	return strncmp(path, prefix, length) == 0;
}

/* a removed file or folder: the names below it get new inodes when they are seen again (lock
 * held) */
static void forget_path(ShadowDriveFuse* drive, DriveNode* node)
{
	char* prefix = strdup_printf("%s%s", node->path, "/");
	const size_t length = prefix ? strlen(prefix) : 0;
	for (size_t i = FUSE_ROOT_ID + 1; prefix && (i < drive->nodeCount); i++)
	{
		DriveNode* other = drive->nodes[i];
		if (!other || !path_holder(drive, other))
			continue;
		if ((other == node) || has_prefix(other->path, prefix, length))
		{
			other->seenGeneration = 0;
			(void)HashTable_Remove(drive->paths, other->path);
		}
	}
	free(prefix);

	DriveNode* parent = get_node(drive, node->parentIno);
	if (!parent || !parent->isDir)
		return;
	parent->changeSeq++;
	ino_list_remove(&parent->children, node->ino);
}

/* The kernel keeps the inode of a renamed file or folder: the node moves, and the paths of
 * everything below a folder with it (lock held) */
static void move_node(ShadowDriveFuse* drive, DriveNode* node, DriveNode* newParent,
                      const char* newName)
{
	char* oldPrefix = strdup_printf("%s%s", node->path, "/");
	char* newPath = child_path(newParent, newName);
	char* name = _strdup(newName);
	if (!oldPrefix || !newPath || !name)
	{
		free(oldPrefix);
		free(newPath);
		free(name);
		return;
	}
	const size_t oldLength = strlen(oldPrefix);

	for (size_t i = FUSE_ROOT_ID + 1; i < drive->nodeCount; i++)
	{
		DriveNode* other = drive->nodes[i];
		if (!other || !path_holder(drive, other))
			continue;
		if ((other != node) && !has_prefix(other->path, oldPrefix, oldLength))
			continue;
		char* moved = (other == node) ? _strdup(newPath)
		                              : strdup_printf("%s/%s", newPath, &other->path[oldLength]);
		if (!moved)
			continue;
		(void)HashTable_Remove(drive->paths, other->path);
		free(other->path);
		other->path = moved;
		/* a stale node with the same path is replaced */
		(void)path_set(drive, other);
	}

	DriveNode* oldParent = get_node(drive, node->parentIno);
	if (oldParent && oldParent->isDir)
	{
		ino_list_remove(&oldParent->children, node->ino);
		oldParent->changeSeq++;
	}

	free(node->name);
	node->name = name;
	node->parentIno = newParent->ino;
	node->seenGeneration = newParent->generation;
	node->changeTime = filetime_now();
	node->addedMs = now_ms();
	(void)ino_list_add(&newParent->children, node->ino);
	newParent->changeSeq++;
	free(newPath);
	free(oldPrefix);
}

static void reply_lookup(ShadowDriveFuse* drive, const DriveNode* parent, fuse_req_t req,
                         const char* name)
{
	const DriveNode* child = get_child_node(drive, parent, name);
	if (!child)
	{
		(void)fuse_reply_err(req, ENOENT);
		return;
	}
	struct fuse_entry_param entry = WINPR_C_ARRAY_INIT;
	entry.ino = child->ino;
	entry.attr_timeout = ATTR_TIMEOUT_S;
	entry.entry_timeout = ATTR_TIMEOUT_S;
	write_node_attributes(child, &entry.attr);
	(void)fuse_reply_entry(req, &entry);
}

static void reply_readdir(ShadowDriveFuse* drive, const DriveNode* node, fuse_req_t req,
                          size_t maxSize, off_t offset)
{
	char* buf = calloc(1, maxSize ? maxSize : 1);
	if (!buf)
	{
		(void)fuse_reply_err(req, ENOMEM);
		return;
	}
	size_t written = 0;
	const size_t count = 2 + node->children.count;

	/* the offset of an entry is the index of the one after it */
	for (size_t i = (offset > 0) ? (size_t)offset : 0; i < count; i++)
	{
		struct stat attr = WINPR_C_ARRAY_INIT;
		const char* name = nullptr;
		if (i < 2)
		{
			const DriveNode* dir = node;
			if ((i == 1) && (node->ino != FUSE_ROOT_ID))
				dir = get_node(drive, node->parentIno);
			name = (i == 0) ? "." : "..";
			attr.st_ino = dir ? dir->ino : FUSE_ROOT_ID;
			attr.st_mode = S_IFDIR;
		}
		else
		{
			const DriveNode* child = get_node(drive, node->children.items[i - 2]);
			if (!child)
				continue;
			name = child->name;
			write_node_attributes(child, &attr);
		}

		const size_t size =
		    fuse_add_direntry(req, &buf[written], maxSize - written, name, &attr, (off_t)(i + 1));
		if (size > maxSize - written)
			break;
		written += size;
	}
	(void)fuse_reply_buf(req, buf, written);
	free(buf);
}

/* (lock held) */
static UINT32 add_request(ShadowDriveFuse* drive, DriveRequest* request)
{
	if (drive->requestCount == drive->requestCapacity)
	{
		const size_t capacity = (drive->requestCapacity > 0) ? 2 * drive->requestCapacity : 16;
		DriveRequest** requests = realloc(drive->requests, capacity * sizeof(DriveRequest*));
		if (!requests)
			return 0;
		drive->requests = requests;
		drive->requestCapacity = capacity;
	}

	UINT32 id = 0;
	BOOL used = TRUE;
	while (used)
	{
		id = ++drive->nextRequestId;
		used = (id == 0);
		for (size_t i = 0; !used && (i < drive->requestCount); i++)
			used = (drive->requests[i]->id == id);
	}
	request->id = id;
	request->createdMs = now_ms();
	drive->requests[drive->requestCount++] = request;
	return id;
}

/* the pending request, taken out of the list (lock held) */
static DriveRequest* steal_request(ShadowDriveFuse* drive, UINT32 id, RequestType type)
{
	for (size_t i = 0; i < drive->requestCount; i++)
	{
		DriveRequest* request = drive->requests[i];
		if (request->id != id)
			continue;
		if (request->type != type)
			return nullptr;
		drive->requests[i] = drive->requests[--drive->requestCount];
		return request;
	}
	return nullptr;
}

static DriveRequest* find_request(ShadowDriveFuse* drive, UINT32 id)
{
	for (size_t i = 0; i < drive->requestCount; i++)
	{
		if (drive->requests[i]->id == id)
			return drive->requests[i];
	}
	return nullptr;
}

static ShadowDriveRequestData* request_data_new(ShadowDriveFuse* drive, UINT32 id)
{
	ShadowDriveRequestData* data = calloc(1, sizeof(ShadowDriveRequestData));
	if (data)
	{
		data->deviceId = drive->deviceId;
		data->requestId = id;
	}
	return data;
}

/* a new request: NULL if it can't be (the caller replies ENOMEM) */
static DriveRequest* request_new(RequestType type, fuse_req_t req)
{
	DriveRequest* request = calloc(1, sizeof(DriveRequest));
	if (request)
	{
		request->type = type;
		request->req = req;
	}
	return request;
}

/* Lists the folder, once for every waiter. Called with the lock held; unlocks it. */
static void queue_listing_waiter(ShadowDriveFuse* drive, DriveNode* node, ListingWaiter* waiter)
{
	if (node->listingRequestId != 0)
	{
		DriveRequest* request = find_request(drive, node->listingRequestId);
		if (request)
		{
			request->lastWaiter->next = waiter;
			request->lastWaiter = waiter;
			LeaveCriticalSection(&drive->lock);
			return;
		}
		node->listingRequestId = 0;
	}

	DriveRequest* request = request_new(REQUEST_LIST, nullptr);
	char* path = _strdup(node->path);
	const UINT32 id = (request && path) ? add_request(drive, request) : 0;
	if (id == 0)
	{
		LeaveCriticalSection(&drive->lock);
		(void)fuse_reply_err(waiter->req, ENOMEM);
		waiters_free(waiter);
		request_free(request);
		free(path);
		return;
	}
	request->ino = node->ino;
	request->changeSeq = node->changeSeq;
	request->startedMs = now_ms();
	request->waiters = waiter;
	request->lastWaiter = waiter;
	node->listingRequestId = id;
	LeaveCriticalSection(&drive->lock);

	ShadowDriveRequestData* data = request_data_new(drive, id);
	RdpdrServerContext* rdpdr = drive->rdpdr;
	if (!data || (rdpdr->DriveQueryDirectory(rdpdr, data, drive->deviceId, path) != CHANNEL_RC_OK))
	{
		free(data);
		shadow_drive_fuse_query_directory_complete(drive, id, DRIVE_STATUS_ACCESS_DENIED, nullptr);
	}
	free(path);
}

static ListingWaiter* waiter_new(WaiterType type, fuse_req_t req, const char* name, size_t size,
                                 off_t offset)
{
	ListingWaiter* waiter = calloc(1, sizeof(ListingWaiter));
	if (!waiter)
		return nullptr;
	waiter->type = type;
	waiter->req = req;
	waiter->size = size;
	waiter->offset = offset;
	if (name)
	{
		waiter->name = _strdup(name);
		if (!waiter->name)
		{
			free(waiter);
			return nullptr;
		}
	}
	return waiter;
}

static void fuse_ll_lookup(fuse_req_t req, fuse_ino_t parentIno, const char* name)
{
	ShadowDriveFuse* drive = fuse_req_userdata(req);
	EnterCriticalSection(&drive->lock);
	DriveNode* parent = get_node(drive, parentIno);
	if (!parent || !parent->isDir || drive->inShutdown || is_trash_name(parentIno, name))
	{
		LeaveCriticalSection(&drive->lock);
		(void)fuse_reply_err(req, ENOENT);
		return;
	}
	if (is_listing_fresh(parent))
	{
		reply_lookup(drive, parent, req, name);
		LeaveCriticalSection(&drive->lock);
		return;
	}
	ListingWaiter* waiter = waiter_new(WAITER_LOOKUP, req, name, 0, 0);
	if (!waiter)
	{
		LeaveCriticalSection(&drive->lock);
		(void)fuse_reply_err(req, ENOMEM);
		return;
	}
	queue_listing_waiter(drive, parent, waiter);
}

static void fuse_ll_getattr(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info* fi)
{
	WINPR_UNUSED(fi);
	ShadowDriveFuse* drive = fuse_req_userdata(req);
	struct stat attr = WINPR_C_ARRAY_INIT;
	EnterCriticalSection(&drive->lock);
	const DriveNode* node = get_node(drive, ino);
	if (node)
		write_node_attributes(node, &attr);
	LeaveCriticalSection(&drive->lock);
	if (!node)
		(void)fuse_reply_err(req, ENOENT);
	else
		(void)fuse_reply_attr(req, &attr, ATTR_TIMEOUT_S);
}

static void fuse_ll_opendir(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info* fi)
{
	ShadowDriveFuse* drive = fuse_req_userdata(req);
	EnterCriticalSection(&drive->lock);
	const DriveNode* node = get_node(drive, ino);
	const int error = !node ? ENOENT : (!node->isDir ? ENOTDIR : 0);
	LeaveCriticalSection(&drive->lock);
	if (error)
		(void)fuse_reply_err(req, error);
	else
		(void)fuse_reply_open(req, fi);
}

static void fuse_ll_readdir(fuse_req_t req, fuse_ino_t ino, size_t size, off_t offset,
                            struct fuse_file_info* fi)
{
	WINPR_UNUSED(fi);
	ShadowDriveFuse* drive = fuse_req_userdata(req);
	EnterCriticalSection(&drive->lock);
	DriveNode* node = get_node(drive, ino);
	if (!node || !node->isDir || drive->inShutdown)
	{
		LeaveCriticalSection(&drive->lock);
		(void)fuse_reply_err(req, node ? ENOTDIR : ENOENT);
		return;
	}
	/* a new read of the folder lists it again */
	if ((offset > 0) || is_listing_fresh(node))
	{
		reply_readdir(drive, node, req, size, offset);
		LeaveCriticalSection(&drive->lock);
		return;
	}
	ListingWaiter* waiter = waiter_new(WAITER_READDIR, req, nullptr, size, offset);
	if (!waiter)
	{
		LeaveCriticalSection(&drive->lock);
		(void)fuse_reply_err(req, ENOMEM);
		return;
	}
	queue_listing_waiter(drive, node, waiter);
}

static void fuse_ll_open(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info* fi)
{
	ShadowDriveFuse* drive = fuse_req_userdata(req);
	const BOOL writable = (fi->flags & O_ACCMODE) != O_RDONLY;

	EnterCriticalSection(&drive->lock);
	const DriveNode* node = get_node(drive, ino);
	if (!node || node->isDir || drive->inShutdown)
	{
		LeaveCriticalSection(&drive->lock);
		(void)fuse_reply_err(req, (node && node->isDir) ? EISDIR : ENOENT);
		return;
	}
	DriveRequest* request = request_new(REQUEST_OPEN, req);
	char* path = _strdup(node->path);
	UINT32 id = 0;
	if (request && path)
	{
		request->ino = ino;
		request->fileInfo = *fi;
		id = add_request(drive, request);
	}
	LeaveCriticalSection(&drive->lock);
	if (id == 0)
	{
		request_free(request);
		free(path);
		(void)fuse_reply_err(req, ENOMEM);
		return;
	}

	ShadowDriveRequestData* data = request_data_new(drive, id);
	RdpdrServerContext* rdpdr = drive->rdpdr;
	/* Windows clients refuse FILE_OVERWRITE */
	const UINT32 access =
	    writable ? (DRIVE_FILE_GENERIC_READ | DRIVE_FILE_GENERIC_WRITE) : DRIVE_FILE_GENERIC_READ;
	const UINT32 disposition =
	    (writable && (fi->flags & O_TRUNC)) ? DRIVE_FILE_OVERWRITE_IF : DRIVE_FILE_OPEN;
	if (!data || (rdpdr->DriveOpenFile(rdpdr, data, drive->deviceId, path, access, disposition) !=
	              CHANNEL_RC_OK))
	{
		free(data);
		shadow_drive_fuse_open_file_complete(drive, id, DRIVE_STATUS_ACCESS_DENIED, 0);
	}
	free(path);
}

/* a request that only needs its id (read, write, volume): 0 when it can't be made */
static UINT32 simple_request(ShadowDriveFuse* drive, RequestType type, fuse_req_t req,
                             fuse_ino_t ino, UINT64 offset)
{
	EnterCriticalSection(&drive->lock);
	if (drive->inShutdown)
	{
		LeaveCriticalSection(&drive->lock);
		(void)fuse_reply_err(req, EIO);
		return 0;
	}
	DriveRequest* request = request_new(type, req);
	UINT32 id = 0;
	if (request)
	{
		request->ino = ino;
		request->offset = offset;
		id = add_request(drive, request);
	}
	LeaveCriticalSection(&drive->lock);
	if (id == 0)
	{
		request_free(request);
		(void)fuse_reply_err(req, ENOMEM);
	}
	return id;
}

static void fuse_ll_read(fuse_req_t req, fuse_ino_t ino, size_t size, off_t offset,
                         struct fuse_file_info* fi)
{
	ShadowDriveFuse* drive = fuse_req_userdata(req);
	if ((offset < 0) || (size > MAX_IO_SIZE))
	{
		(void)fuse_reply_err(req, EINVAL);
		return;
	}
	const UINT32 id = simple_request(drive, REQUEST_READ, req, ino, (UINT64)offset);
	if (id == 0)
		return;
	ShadowDriveRequestData* data = request_data_new(drive, id);
	RdpdrServerContext* rdpdr = drive->rdpdr;
	if (!data || (rdpdr->DriveReadFileEx(rdpdr, data, drive->deviceId, (UINT32)fi->fh, (UINT32)size,
	                                     (UINT64)offset) != CHANNEL_RC_OK))
	{
		free(data);
		shadow_drive_fuse_read_file_complete(drive, id, DRIVE_STATUS_ACCESS_DENIED, nullptr, 0);
	}
}

static void fuse_ll_write(fuse_req_t req, fuse_ino_t ino, const char* buf, size_t size,
                          off_t offset, struct fuse_file_info* fi)
{
	ShadowDriveFuse* drive = fuse_req_userdata(req);
	if ((offset < 0) || (size > MAX_IO_SIZE))
	{
		(void)fuse_reply_err(req, EINVAL);
		return;
	}
	const UINT32 id = simple_request(drive, REQUEST_WRITE, req, ino, (UINT64)offset);
	if (id == 0)
		return;
	/* the data is copied into the request PDU at once */
	ShadowDriveRequestData* data = request_data_new(drive, id);
	RdpdrServerContext* rdpdr = drive->rdpdr;
	if (!data || (rdpdr->DriveWriteFileEx(rdpdr, data, drive->deviceId, (UINT32)fi->fh, buf,
	                                      (UINT32)size, (UINT64)offset) != CHANNEL_RC_OK))
	{
		free(data);
		shadow_drive_fuse_write_file_complete(drive, id, DRIVE_STATUS_ACCESS_DENIED, 0);
	}
}

static void fuse_ll_release(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info* fi)
{
	WINPR_UNUSED(ino);
	ShadowDriveFuse* drive = fuse_req_userdata(req);
	/* nobody waits for the close: its completion only frees the data */
	ShadowDriveRequestData* data = request_data_new(drive, 0);
	RdpdrServerContext* rdpdr = drive->rdpdr;
	if (!data ||
	    (rdpdr->DriveCloseFile(rdpdr, data, drive->deviceId, (UINT32)fi->fh) != CHANNEL_RC_OK))
	{
		free(data);
		WLog_WARN(TAG, "drive %" PRIu32 ": cannot close a file", drive->deviceId);
	}
	(void)fuse_reply_err(req, 0);
}

static void reply_statfs(ShadowDriveFuse* drive, fuse_req_t req)
{
	struct statvfs st = WINPR_C_ARRAY_INIT;
	st.f_bsize = 4096;
	st.f_frsize = 4096;
	st.f_namemax = 255;

	EnterCriticalSection(&drive->lock);
	const BOOL known = drive->volumeQueriedMs != 0;
	if (known)
	{
		st.f_blocks = drive->volumeTotal / st.f_frsize;
		st.f_bfree = drive->volumeAvailable / st.f_frsize;
		st.f_bavail = st.f_bfree;
	}
	LeaveCriticalSection(&drive->lock);

	/* the size of the drive is not known: plenty of free space, as file managers refuse to copy
	 * onto a full drive */
	if (!known)
	{
		st.f_blocks = UINT64_C(1) << 30;
		st.f_bfree = st.f_blocks;
		st.f_bavail = st.f_blocks;
	}
	(void)fuse_reply_statfs(req, &st);
}

static void fuse_ll_statfs(fuse_req_t req, fuse_ino_t ino)
{
	WINPR_UNUSED(ino);
	ShadowDriveFuse* drive = fuse_req_userdata(req);
	EnterCriticalSection(&drive->lock);
	const BOOL cached =
	    drive->inShutdown ||
	    ((drive->volumeQueriedMs != 0) && (now_ms() - drive->volumeQueriedMs < VOLUME_CACHE_MS));
	LeaveCriticalSection(&drive->lock);
	if (cached)
	{
		reply_statfs(drive, req);
		return;
	}
	const UINT32 id = simple_request(drive, REQUEST_VOLUME, req, 0, 0);
	if (id == 0)
		return;
	ShadowDriveRequestData* data = request_data_new(drive, id);
	RdpdrServerContext* rdpdr = drive->rdpdr;
	if (!data ||
	    (rdpdr->DriveQueryVolumeInformation(rdpdr, data, drive->deviceId) != CHANNEL_RC_OK))
	{
		free(data);
		shadow_drive_fuse_volume_complete(drive, id, DRIVE_STATUS_ACCESS_DENIED, 0, 0);
	}
}

static void fuse_ll_init(void* userdata, struct fuse_conn_info* conn)
{
	WINPR_UNUSED(userdata);
	/* reads and writes of up to MAX_IO_SIZE */
	conn->max_write = MAX_IO_SIZE;
}

static void fuse_ll_create(fuse_req_t req, fuse_ino_t parentIno, const char* name, mode_t mode,
                           struct fuse_file_info* fi)
{
	WINPR_UNUSED(mode);
	ShadowDriveFuse* drive = fuse_req_userdata(req);
	if (is_bad_name(name))
	{
		(void)fuse_reply_err(req, EINVAL);
		return;
	}
	UINT32 disposition = DRIVE_FILE_OPEN_IF;
	if (fi->flags & O_EXCL)
		disposition = DRIVE_FILE_CREATE;
	else if (fi->flags & O_TRUNC)
		disposition = DRIVE_FILE_OVERWRITE_IF;

	EnterCriticalSection(&drive->lock);
	const DriveNode* parent = get_node(drive, parentIno);
	if (!parent || !parent->isDir || drive->inShutdown)
	{
		LeaveCriticalSection(&drive->lock);
		(void)fuse_reply_err(req, ENOENT);
		return;
	}
	DriveRequest* request = request_new(REQUEST_OPEN, req);
	char* path = child_path(parent, name);
	UINT32 id = 0;
	if (request && path)
	{
		request->fileInfo = *fi;
		request->create = TRUE;
		request->parentIno = parentIno;
		request->name = _strdup(name);
		if (request->name)
			id = add_request(drive, request);
	}
	LeaveCriticalSection(&drive->lock);
	if (id == 0)
	{
		request_free(request);
		free(path);
		(void)fuse_reply_err(req, ENOMEM);
		return;
	}

	ShadowDriveRequestData* data = request_data_new(drive, id);
	RdpdrServerContext* rdpdr = drive->rdpdr;
	if (!data || (rdpdr->DriveOpenFile(rdpdr, data, drive->deviceId, path,
	                                   DRIVE_FILE_GENERIC_READ | DRIVE_FILE_GENERIC_WRITE,
	                                   disposition) != CHANNEL_RC_OK))
	{
		free(data);
		shadow_drive_fuse_open_file_complete(drive, id, DRIVE_STATUS_ACCESS_DENIED, 0);
	}
	free(path);
}

/* Sends a mkdir, unlink, rmdir, rename, set size or set times; the request is the drive's */
static void send_status_request(ShadowDriveFuse* drive, DriveRequest* request, const char* path,
                                const char* newPath)
{
	EnterCriticalSection(&drive->lock);
	const UINT32 id = add_request(drive, request);
	LeaveCriticalSection(&drive->lock);
	if (id == 0)
	{
		(void)fuse_reply_err(request->req, ENOMEM);
		request_free(request);
		return;
	}

	ShadowDriveRequestData* data = request_data_new(drive, id);
	RdpdrServerContext* rdpdr = drive->rdpdr;
	UINT rc = CHANNEL_RC_NO_MEMORY;
	if (data)
	{
		switch (request->statusOp)
		{
			case STATUS_OP_MKDIR:
				rc = rdpdr->DriveCreateDirectory(rdpdr, data, drive->deviceId, path);
				break;
			case STATUS_OP_UNLINK:
				rc = rdpdr->DriveDeleteFile(rdpdr, data, drive->deviceId, path);
				break;
			case STATUS_OP_RMDIR:
				rc = rdpdr->DriveDeleteDirectory(rdpdr, data, drive->deviceId, path);
				break;
			case STATUS_OP_RENAME:
				/* the client replaces an existing target */
				rc = rdpdr->DriveRenameFileEx(rdpdr, data, drive->deviceId, path, newPath, TRUE);
				break;
			case STATUS_OP_SET_SIZE:
				rc = rdpdr->DriveSetFileSize(rdpdr, data, drive->deviceId, path, request->size);
				break;
			case STATUS_OP_SET_TIMES:
				rc = rdpdr->DriveSetFileTimes(rdpdr, data, drive->deviceId, path,
				                              request->accessTime, request->writeTime);
				break;
			default:
				break;
		}
	}
	if (rc != CHANNEL_RC_OK)
	{
		free(data);
		shadow_drive_fuse_status_complete(drive, id, DRIVE_STATUS_ACCESS_DENIED);
	}
}

static void fuse_ll_setattr(fuse_req_t req, fuse_ino_t ino, struct stat* attr, int toSet,
                            struct fuse_file_info* fi)
{
	WINPR_UNUSED(fi);
	ShadowDriveFuse* drive = fuse_req_userdata(req);
	EnterCriticalSection(&drive->lock);
	const DriveNode* node = get_node(drive, ino);
	if (!node || drive->inShutdown)
	{
		LeaveCriticalSection(&drive->lock);
		(void)fuse_reply_err(req, node ? EIO : ENOENT);
		return;
	}

	const BOOL setSize = (toSet & FUSE_SET_ATTR_SIZE) && ((UINT64)attr->st_size != node->size);
	const BOOL setTimes = (toSet & (FUSE_SET_ATTR_ATIME | FUSE_SET_ATTR_ATIME_NOW |
	                                FUSE_SET_ATTR_MTIME | FUSE_SET_ATTR_MTIME_NOW)) != 0;
	if (setSize || setTimes)
	{
		DriveRequest* request = request_new(REQUEST_STATUS, req);
		char* path = _strdup(node->path);
		LeaveCriticalSection(&drive->lock);
		if (!request || !path)
		{
			request_free(request);
			free(path);
			(void)fuse_reply_err(req, ENOMEM);
			return;
		}
		request->ino = ino;
		request->statusOp = setSize ? STATUS_OP_SET_SIZE : STATUS_OP_SET_TIMES;
		request->size = (UINT64)attr->st_size;
		request->setTimes = setTimes;
		/* 0 keeps a time */
		if (toSet & FUSE_SET_ATTR_ATIME_NOW)
			request->accessTime = (INT64)filetime_now();
		else if (toSet & FUSE_SET_ATTR_ATIME)
			request->accessTime = filetime_from_timespec(&attr->st_atim);
		if (toSet & FUSE_SET_ATTR_MTIME_NOW)
			request->writeTime = (INT64)filetime_now();
		else if (toSet & FUSE_SET_ATTR_MTIME)
			request->writeTime = filetime_from_timespec(&attr->st_mtim);
		send_status_request(drive, request, path, nullptr);
		free(path);
		return;
	}

	/* mode and owner can't be set: what the client says stays */
	struct stat current = WINPR_C_ARRAY_INIT;
	write_node_attributes(node, &current);
	LeaveCriticalSection(&drive->lock);
	(void)fuse_reply_attr(req, &current, ATTR_TIMEOUT_S);
}

static void fuse_ll_flush(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info* fi)
{
	WINPR_UNUSED(ino);
	WINPR_UNUSED(fi);
	(void)fuse_reply_err(req, 0);
}

static void fuse_ll_fsync(fuse_req_t req, fuse_ino_t ino, int datasync, struct fuse_file_info* fi)
{
	WINPR_UNUSED(ino);
	WINPR_UNUSED(datasync);
	WINPR_UNUSED(fi);
	/* a write is done on the client before it is answered */
	(void)fuse_reply_err(req, 0);
}

/* the folder for a change in it, or 0 with the error (lock held) */
static DriveNode* get_parent_for_change(ShadowDriveFuse* drive, fuse_ino_t parentIno,
                                        const char* name, int* error)
{
	DriveNode* parent = get_node(drive, parentIno);
	*error = 0;
	if (drive->inShutdown)
		*error = EIO;
	else if (!parent || !parent->isDir)
		*error = ENOENT;
	else if (is_bad_name(name))
		*error = EINVAL;
	return (*error != 0) ? nullptr : parent;
}

static void start_status_op(fuse_req_t req, fuse_ino_t parentIno, const char* name, StatusOp op)
{
	ShadowDriveFuse* drive = fuse_req_userdata(req);
	int error = 0;
	EnterCriticalSection(&drive->lock);
	const DriveNode* parent = get_parent_for_change(drive, parentIno, name, &error);
	char* path = parent ? child_path(parent, name) : nullptr;
	LeaveCriticalSection(&drive->lock);
	if (!parent)
	{
		(void)fuse_reply_err(req, error);
		return;
	}

	DriveRequest* request = request_new(REQUEST_STATUS, req);
	if (request)
		request->name = _strdup(name);
	if (!path || !request || !request->name)
	{
		request_free(request);
		free(path);
		(void)fuse_reply_err(req, ENOMEM);
		return;
	}
	request->statusOp = op;
	request->parentIno = parentIno;
	send_status_request(drive, request, path, nullptr);
	free(path);
}

static void fuse_ll_mkdir(fuse_req_t req, fuse_ino_t parentIno, const char* name, mode_t mode)
{
	WINPR_UNUSED(mode);
	if (is_trash_name(parentIno, name))
	{
		(void)fuse_reply_err(req, EPERM);
		return;
	}
	start_status_op(req, parentIno, name, STATUS_OP_MKDIR);
}

static void fuse_ll_unlink(fuse_req_t req, fuse_ino_t parentIno, const char* name)
{
	start_status_op(req, parentIno, name, STATUS_OP_UNLINK);
}

static void fuse_ll_rmdir(fuse_req_t req, fuse_ino_t parentIno, const char* name)
{
	start_status_op(req, parentIno, name, STATUS_OP_RMDIR);
}

static void fuse_ll_rename(fuse_req_t req, fuse_ino_t parentIno, const char* name,
                           fuse_ino_t newParentIno, const char* newName, unsigned int flags)
{
	ShadowDriveFuse* drive = fuse_req_userdata(req);
	/* RENAME_NOREPLACE and RENAME_EXCHANGE: the client has no such rename */
	if (flags != 0)
	{
		(void)fuse_reply_err(req, EINVAL);
		return;
	}
	if (is_trash_name(newParentIno, newName))
	{
		(void)fuse_reply_err(req, EPERM);
		return;
	}

	int error = 0;
	EnterCriticalSection(&drive->lock);
	const DriveNode* parent = get_parent_for_change(drive, parentIno, name, &error);
	const DriveNode* newParent =
	    parent ? get_parent_for_change(drive, newParentIno, newName, &error) : nullptr;
	if (!newParent)
	{
		LeaveCriticalSection(&drive->lock);
		(void)fuse_reply_err(req, error);
		return;
	}
	const DriveNode* target = get_child_node(drive, newParent, newName);
	if (target && target->isDir)
	{
		LeaveCriticalSection(&drive->lock);
		(void)fuse_reply_err(req, EEXIST);
		return;
	}
	char* path = child_path(parent, name);
	char* newPath = child_path(newParent, newName);
	LeaveCriticalSection(&drive->lock);

	DriveRequest* request = request_new(REQUEST_STATUS, req);
	if (request)
	{
		request->name = _strdup(name);
		request->newName = _strdup(newName);
	}
	if (!path || !newPath || !request || !request->name || !request->newName)
	{
		request_free(request);
		free(path);
		free(newPath);
		(void)fuse_reply_err(req, ENOMEM);
		return;
	}
	request->statusOp = STATUS_OP_RENAME;
	request->parentIno = parentIno;
	request->newParentIno = newParentIno;
	send_status_request(drive, request, path, newPath);
	free(path);
	free(newPath);
}

static const struct fuse_lowlevel_ops fuse_ll_ops = {
	.init = fuse_ll_init,
	.lookup = fuse_ll_lookup,
	.getattr = fuse_ll_getattr,
	.setattr = fuse_ll_setattr,
	.mkdir = fuse_ll_mkdir,
	.unlink = fuse_ll_unlink,
	.rmdir = fuse_ll_rmdir,
	.rename = fuse_ll_rename,
	.open = fuse_ll_open,
	.read = fuse_ll_read,
	.write = fuse_ll_write,
	.flush = fuse_ll_flush,
	.release = fuse_ll_release,
	.fsync = fuse_ll_fsync,
	.opendir = fuse_ll_opendir,
	.readdir = fuse_ll_readdir,
	.statfs = fuse_ll_statfs,
	.create = fuse_ll_create,
};

static BOOL entry_add(DriveRequest* request, const FILE_DIRECTORY_INFORMATION* fdi)
{
	if (request->entryCount == request->entryCapacity)
	{
		const size_t capacity = (request->entryCapacity > 0) ? 2 * request->entryCapacity : 32;
		ListingEntry* entries = realloc(request->entries, capacity * sizeof(ListingEntry));
		if (!entries)
			return FALSE;
		request->entries = entries;
		request->entryCapacity = capacity;
	}
	ListingEntry* entry = &request->entries[request->entryCount];
	memset(entry, 0, sizeof(*entry));
	entry->name = _strdup(fdi->FileName);
	if (!entry->name)
		return FALSE;
	entry->isDir = (fdi->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
	entry->size = (UINT64)fdi->EndOfFile.QuadPart;
	entry->writeTime = (UINT64)fdi->LastWriteTime.QuadPart;
	entry->accessTime = (UINT64)fdi->LastAccessTime.QuadPart;
	entry->changeTime = (UINT64)fdi->ChangeTime.QuadPart;
	request->entryCount++;
	return TRUE;
}

void shadow_drive_fuse_query_directory_complete(ShadowDriveFuse* drive, UINT32 requestId,
                                                UINT32 ioStatus,
                                                const FILE_DIRECTORY_INFORMATION* fdi)
{
	WINPR_ASSERT(drive);
	EnterCriticalSection(&drive->lock);

	/* one entry */
	if ((ioStatus == DRIVE_STATUS_SUCCESS) && fdi)
	{
		DriveRequest* request = find_request(drive, requestId);
		const char* name = fdi->FileName;
		if (request && (request->type == REQUEST_LIST) && (name[0] != '\0') &&
		    (strcmp(name, ".") != 0) && (strcmp(name, "..") != 0) && !strchr(name, '/') &&
		    !is_trash_name(request->ino, name))
			(void)entry_add(request, fdi);
		LeaveCriticalSection(&drive->lock);
		return;
	}

	/* the listing is done, or failed */
	DriveRequest* request = steal_request(drive, requestId, REQUEST_LIST);
	if (!request)
	{
		LeaveCriticalSection(&drive->lock);
		return;
	}
	DriveNode* node = get_node(drive, request->ino);
	if (node)
		node->listingRequestId = 0;

	/* STATUS_NO_MORE_FILES ends a listing that worked */
	if (node && ((ioStatus == DRIVE_STATUS_SUCCESS) || (ioStatus == DRIVE_STATUS_NO_MORE_FILES)))
	{
		const UINT64 oldGeneration = node->generation;
		InoList old = node->children;
		node->children = (InoList)WINPR_C_ARRAY_INIT;
		node->generation++;
		node->listedMs = now_ms();

		for (size_t i = 0; i < request->entryCount; i++)
		{
			const DriveNode* child = update_child_node(drive, node, &request->entries[i]);
			if (child)
				(void)ino_list_add(&node->children, child->ino);
		}

		/* The folder changed here while the client listed it: the listing may lack new
		 * entries or hold removed ones. What was added meanwhile stays, and the next access
		 * lists the folder again. */
		if (node->changeSeq != request->changeSeq)
		{
			for (size_t i = 0; i < old.count; i++)
			{
				DriveNode* child = get_node(drive, old.items[i]);
				if (child && (child->seenGeneration == oldGeneration) &&
				    (child->addedMs >= request->startedMs) && path_holder(drive, child))
				{
					child->seenGeneration = node->generation;
					(void)ino_list_add(&node->children, child->ino);
				}
			}
			node->listedMs = 0;
		}
		free(old.items);

		for (const ListingWaiter* w = request->waiters; w; w = w->next)
		{
			if (w->type == WAITER_LOOKUP)
				reply_lookup(drive, node, w->req, w->name);
			else
				reply_readdir(drive, node, w->req, w->size, w->offset);
		}
	}
	else
	{
		const int error = errno_from_io_status(ioStatus);
		WLog_DBG(TAG, "drive %" PRIu32 ": listing %s failed: 0x%08" PRIX32, drive->deviceId,
		         node ? node->path : "?", ioStatus);
		for (const ListingWaiter* w = request->waiters; w; w = w->next)
			(void)fuse_reply_err(w->req, error ? error : EIO);
	}
	LeaveCriticalSection(&drive->lock);
	request_free(request);
}

void shadow_drive_fuse_open_file_complete(ShadowDriveFuse* drive, UINT32 requestId, UINT32 ioStatus,
                                          UINT32 fileId)
{
	WINPR_ASSERT(drive);
	EnterCriticalSection(&drive->lock);
	DriveRequest* request = steal_request(drive, requestId, REQUEST_OPEN);
	LeaveCriticalSection(&drive->lock);
	if (!request)
		return;

	if (ioStatus != DRIVE_STATUS_SUCCESS)
	{
		const int error = errno_from_io_status(ioStatus);
		(void)fuse_reply_err(request->req, error ? error : EIO);
		request_free(request);
		return;
	}

	request->fileInfo.fh = fileId;
	if (request->create)
	{
		struct fuse_entry_param entry = WINPR_C_ARRAY_INIT;
		EnterCriticalSection(&drive->lock);
		DriveNode* parent = get_node(drive, request->parentIno);
		const DriveNode* node =
		    parent ? add_new_child_node(drive, parent, request->name, FALSE) : nullptr;
		if (node)
		{
			entry.ino = node->ino;
			entry.attr_timeout = ATTR_TIMEOUT_S;
			entry.entry_timeout = ATTR_TIMEOUT_S;
			write_node_attributes(node, &entry.attr);
		}
		LeaveCriticalSection(&drive->lock);
		if (node)
			(void)fuse_reply_create(request->req, &entry, &request->fileInfo);
		else
			(void)fuse_reply_err(request->req, ENOENT);
	}
	else
	{
		if (request->fileInfo.flags & O_TRUNC)
		{
			EnterCriticalSection(&drive->lock);
			DriveNode* node = get_node(drive, request->ino);
			if (node)
				node->size = 0;
			LeaveCriticalSection(&drive->lock);
		}
		(void)fuse_reply_open(request->req, &request->fileInfo);
	}
	request_free(request);
}

void shadow_drive_fuse_read_file_complete(ShadowDriveFuse* drive, UINT32 requestId, UINT32 ioStatus,
                                          const char* buffer, UINT32 length)
{
	WINPR_ASSERT(drive);
	EnterCriticalSection(&drive->lock);
	DriveRequest* request = steal_request(drive, requestId, REQUEST_READ);
	LeaveCriticalSection(&drive->lock);
	if (!request)
		return;
	if (ioStatus == DRIVE_STATUS_SUCCESS)
		(void)fuse_reply_buf(request->req, buffer, buffer ? length : 0);
	else
		(void)fuse_reply_err(request->req, errno_from_io_status(ioStatus));
	request_free(request);
}

void shadow_drive_fuse_write_file_complete(ShadowDriveFuse* drive, UINT32 requestId,
                                           UINT32 ioStatus, UINT32 bytesWritten)
{
	WINPR_ASSERT(drive);
	EnterCriticalSection(&drive->lock);
	DriveRequest* request = steal_request(drive, requestId, REQUEST_WRITE);
	if (request && (ioStatus == DRIVE_STATUS_SUCCESS))
	{
		DriveNode* node = get_node(drive, request->ino);
		if (node)
		{
			node->size = MAX(node->size, request->offset + bytesWritten);
			node->writeTime = filetime_now();
		}
	}
	LeaveCriticalSection(&drive->lock);
	if (!request)
		return;
	if (ioStatus == DRIVE_STATUS_SUCCESS)
		(void)fuse_reply_write(request->req, bytesWritten);
	else
		(void)fuse_reply_err(request->req, errno_from_io_status(ioStatus));
	request_free(request);
}

static const char* status_op_name(StatusOp op)
{
	switch (op)
	{
		case STATUS_OP_MKDIR:
			return "mkdir";
		case STATUS_OP_UNLINK:
			return "delete";
		case STATUS_OP_RMDIR:
			return "rmdir";
		case STATUS_OP_RENAME:
			return "rename";
		case STATUS_OP_SET_SIZE:
			return "set size";
		case STATUS_OP_SET_TIMES:
			return "set times";
		default:
			return "?";
	}
}

static const char* request_name(const DriveRequest* request)
{
	switch (request->type)
	{
		case REQUEST_LIST:
			return "list";
		case REQUEST_OPEN:
			return request->create ? "create" : "open";
		case REQUEST_READ:
			return "read";
		case REQUEST_WRITE:
			return "write";
		case REQUEST_STATUS:
			return status_op_name(request->statusOp);
		case REQUEST_VOLUME:
			return "volume";
		default:
			return "?";
	}
}

static void reply_entry_of(fuse_req_t req, const DriveNode* node)
{
	struct fuse_entry_param entry = WINPR_C_ARRAY_INIT;
	entry.ino = node->ino;
	entry.attr_timeout = ATTR_TIMEOUT_S;
	entry.entry_timeout = ATTR_TIMEOUT_S;
	write_node_attributes(node, &entry.attr);
	(void)fuse_reply_entry(req, &entry);
}

void shadow_drive_fuse_status_complete(ShadowDriveFuse* drive, UINT32 requestId, UINT32 ioStatus)
{
	WINPR_ASSERT(drive);
	EnterCriticalSection(&drive->lock);
	DriveRequest* request = steal_request(drive, requestId, REQUEST_STATUS);
	if (!request)
	{
		LeaveCriticalSection(&drive->lock);
		return;
	}

	const int error = errno_from_io_status(ioStatus);
	if ((ioStatus != DRIVE_STATUS_SUCCESS) && (request->statusOp == STATUS_OP_SET_TIMES))
	{
		/* not every client sets the times of folders: not worth a failure */
		WLog_DBG(TAG, "drive %" PRIu32 ": setting times failed: 0x%08" PRIX32, drive->deviceId,
		         ioStatus);
		ioStatus = DRIVE_STATUS_SUCCESS;
	}

	DriveNode* parent = get_node(drive, request->parentIno);
	if (ioStatus != DRIVE_STATUS_SUCCESS)
	{
		DriveNode* newParent = get_node(drive, request->newParentIno);
		const DriveNode* node = request->name ? nullptr : get_node(drive, request->ino);
		WLog_WARN(TAG, "drive %" PRIu32 ": %s of \"%s\" in \"%s\" failed: 0x%08" PRIX32,
		          drive->deviceId, request_name(request),
		          request->name ? request->name : (node ? node->name : "?"),
		          parent ? parent->path : "?", ioStatus);
		/* the change may have happened anyway: the folders are listed again */
		if (parent)
			parent->listedMs = 0;
		if (newParent)
			newParent->listedMs = 0;
		LeaveCriticalSection(&drive->lock);
		(void)fuse_reply_err(request->req, error ? error : EIO);
		request_free(request);
		return;
	}

	switch (request->statusOp)
	{
		case STATUS_OP_MKDIR:
		{
			const DriveNode* node =
			    parent ? add_new_child_node(drive, parent, request->name, TRUE) : nullptr;
			if (node)
				reply_entry_of(request->req, node);
			else
				(void)fuse_reply_err(request->req, ENOENT);
			LeaveCriticalSection(&drive->lock);
			break;
		}
		case STATUS_OP_UNLINK:
		case STATUS_OP_RMDIR:
		{
			DriveNode* node = parent ? get_child_node(drive, parent, request->name) : nullptr;
			if (node)
				forget_path(drive, node);
			LeaveCriticalSection(&drive->lock);
			(void)fuse_reply_err(request->req, 0);
			break;
		}
		case STATUS_OP_RENAME:
		{
			DriveNode* newParent = get_node(drive, request->newParentIno);
			DriveNode* node = parent ? get_child_node(drive, parent, request->name) : nullptr;
			if (node && newParent)
			{
				DriveNode* target = get_child_node(drive, newParent, request->newName);
				/* a replaced target is gone, the moved one takes the name */
				if (target && (target != node))
					forget_path(drive, target);
				move_node(drive, node, newParent, request->newName);
			}
			LeaveCriticalSection(&drive->lock);
			(void)fuse_reply_err(request->req, 0);
			break;
		}
		case STATUS_OP_SET_SIZE:
		case STATUS_OP_SET_TIMES:
		{
			DriveNode* node = get_node(drive, request->ino);
			if (!node)
			{
				LeaveCriticalSection(&drive->lock);
				(void)fuse_reply_err(request->req, ENOENT);
				break;
			}
			if (request->statusOp == STATUS_OP_SET_SIZE)
			{
				node->size = request->size;
				node->writeTime = filetime_now();
				if (request->setTimes)
				{
					/* the size is set, now the times */
					char* path = _strdup(node->path);
					LeaveCriticalSection(&drive->lock);
					if (!path)
					{
						(void)fuse_reply_err(request->req, ENOMEM);
						break;
					}
					request->statusOp = STATUS_OP_SET_TIMES;
					send_status_request(drive, request, path, nullptr);
					free(path);
					return;
				}
			}
			else
			{
				if (request->accessTime != 0)
					node->accessTime = (UINT64)request->accessTime;
				if (request->writeTime != 0)
					node->writeTime = (UINT64)request->writeTime;
			}
			struct stat attr = WINPR_C_ARRAY_INIT;
			write_node_attributes(node, &attr);
			LeaveCriticalSection(&drive->lock);
			(void)fuse_reply_attr(request->req, &attr, ATTR_TIMEOUT_S);
			break;
		}
		default:
			LeaveCriticalSection(&drive->lock);
			(void)fuse_reply_err(request->req, EIO);
			break;
	}
	request_free(request);
}

void shadow_drive_fuse_volume_complete(ShadowDriveFuse* drive, UINT32 requestId, UINT32 ioStatus,
                                       UINT64 totalBytes, UINT64 availableBytes)
{
	WINPR_ASSERT(drive);
	EnterCriticalSection(&drive->lock);
	DriveRequest* request = steal_request(drive, requestId, REQUEST_VOLUME);
	if (request && (ioStatus == DRIVE_STATUS_SUCCESS))
	{
		drive->volumeTotal = totalBytes;
		drive->volumeAvailable = availableBytes;
		drive->volumeQueriedMs = now_ms();
	}
	LeaveCriticalSection(&drive->lock);
	if (!request)
		return;
	if (ioStatus != DRIVE_STATUS_SUCCESS)
		WLog_DBG(TAG, "drive %" PRIu32 ": the volume query failed: 0x%08" PRIX32, drive->deviceId,
		         ioStatus);
	reply_statfs(drive, request->req);
	request_free(request);
}

/* (lock held) */
static void fail_request(ShadowDriveFuse* drive, DriveRequest* request, int error)
{
	if (request->type == REQUEST_LIST)
	{
		DriveNode* node = get_node(drive, request->ino);
		if (node)
			node->listingRequestId = 0;
		for (const ListingWaiter* w = request->waiters; w; w = w->next)
			(void)fuse_reply_err(w->req, error);
	}
	else if (request->req)
		(void)fuse_reply_err(request->req, error);
}

/* (lock held) */
static void fail_timed_out_requests(ShadowDriveFuse* drive)
{
	const UINT64 now = now_ms();
	size_t i = 0;
	while (i < drive->requestCount)
	{
		DriveRequest* request = drive->requests[i];
		if (now - request->createdMs < REQUEST_TIMEOUT_MS)
		{
			i++;
			continue;
		}
		const DriveNode* node =
		    get_node(drive, (request->type == REQUEST_STATUS) ? request->parentIno : request->ino);
		WLog_WARN(TAG,
		          "drive %" PRIu32 ": %s request for \"%s%s%s\" got no answer within %d s: it "
		          "fails with EIO",
		          drive->deviceId, request_name(request), node ? node->path : "?",
		          (request->name && node && (node->ino != FUSE_ROOT_ID)) ? "/" : "",
		          request->name ? request->name : "", REQUEST_TIMEOUT_MS / 1000);
		if (!drive->timedOut)
		{
			WLog_WARN(TAG,
			          "drive %" PRIu32 " stopped answering: the client's drive channel may have "
			          "failed (see the rdpdr messages above)",
			          drive->deviceId);
			drive->timedOut = TRUE;
		}
		fail_request(drive, request, EIO);
		drive->requests[i] = drive->requests[--drive->requestCount];
		request_free(request);
	}
}

static DWORD WINAPI watchdog_thread(LPVOID arg)
{
	ShadowDriveFuse* drive = arg;
	/* its own thread: the one it rescues may be any of this server's */
	while (WaitForSingleObject(drive->stopEvent, WATCHDOG_INTERVAL_MS) == WAIT_TIMEOUT)
	{
		EnterCriticalSection(&drive->lock);
		if (!drive->inShutdown)
			fail_timed_out_requests(drive);
		LeaveCriticalSection(&drive->lock);
	}
	return 0;
}

/* fuse_session_loop with a way out: the wake eventfd ends it, no request to the mount needed */
static DWORD WINAPI fuse_thread(LPVOID arg)
{
	ShadowDriveFuse* drive = arg;
	struct fuse_buf buf = WINPR_C_ARRAY_INIT;
	const int fd = fuse_session_fd(drive->session);
	while (!fuse_session_exited(drive->session))
	{
		struct pollfd p[2] = { { .fd = fd, .events = POLLIN },
			                   { .fd = drive->wakeFd, .events = POLLIN } };
		if (poll(p, 2, -1) < 0)
		{
			if (errno == EINTR)
				continue;
			break;
		}
		if (p[1].revents != 0)
			break;
		if (p[0].revents & (POLLERR | POLLHUP | POLLNVAL))
			break;
		const int rc = fuse_session_receive_buf(drive->session, &buf);
		if ((rc == -EINTR) || (rc == -EAGAIN))
			continue;
		if (rc <= 0)
		{
			if (rc < 0)
				WLog_WARN(TAG, "drive %" PRIu32 ": FUSE: %s", drive->deviceId, strerror(-rc));
			break;
		}
		fuse_session_process_buf(drive->session, &buf);
	}
	free(buf.mem);
	return 0;
}

static void drive_free_tables(ShadowDriveFuse* drive)
{
	for (size_t i = 0; i < drive->requestCount; i++)
		request_free(drive->requests[i]);
	free((void*)drive->requests);
	for (size_t i = 0; i < drive->nodeCount; i++)
		node_free(drive->nodes[i]);
	free((void*)drive->nodes);
	HashTable_Free(drive->paths);
}

ShadowDriveFuse* shadow_drive_fuse_new(RdpdrServerContext* rdpdr, UINT32 deviceId,
                                       const char* mountPath)
{
	WINPR_ASSERT(rdpdr);
	WINPR_ASSERT(mountPath);

	ShadowDriveFuse* drive = calloc(1, sizeof(ShadowDriveFuse));
	if (!drive)
		return nullptr;
	drive->rdpdr = rdpdr;
	drive->deviceId = deviceId;
	drive->wakeFd = -1;
	drive->mountPath = _strdup(mountPath);
	drive->nodeCapacity = 64;
	drive->nodes = (DriveNode**)calloc(drive->nodeCapacity, sizeof(DriveNode*));
	drive->paths = HashTable_New(FALSE);
	if (!drive->mountPath || !drive->nodes || !drive->paths ||
	    !HashTable_SetupForStringData(drive->paths, FALSE) ||
	    !InitializeCriticalSectionAndSpinCount(&drive->lock, 4000))
	{
		drive_free_tables(drive);
		free(drive->mountPath);
		free(drive);
		return nullptr;
	}

	DriveNode* root = calloc(1, sizeof(DriveNode));
	if (root)
	{
		root->ino = FUSE_ROOT_ID;
		root->parentIno = FUSE_ROOT_ID;
		root->name = _strdup("");
		root->path = _strdup("/");
		root->isDir = TRUE;
		root->writeTime = root->accessTime = root->changeTime = filetime_now();
	}
	if (!root || !root->name || !root->path || !path_set(drive, root))
	{
		node_free(root);
		goto fail;
	}
	drive->nodes[FUSE_ROOT_ID] = root;
	drive->nodeCount = FUSE_ROOT_ID + 1;

	/* the source tells a later server which mounts were this one's (shadow_drive.c) */
	char options[128] = WINPR_C_ARRAY_INIT;
	(void)snprintf(options, sizeof(options), "fsname=%s%ld,subtype=freerdp-shadow",
	               SHADOW_DRIVE_SOURCE_PREFIX, (long)getpid());
	char* argv[] = { "freerdp-shadow", "-o", options, nullptr };
	struct fuse_args args = FUSE_ARGS_INIT(3, argv);
	drive->session = fuse_session_new(&args, &fuse_ll_ops, sizeof(fuse_ll_ops), drive);
	fuse_opt_free_args(&args);
	if (!drive->session)
	{
		WLog_WARN(TAG, "drive %" PRIu32 ": no FUSE session", deviceId);
		goto fail;
	}
	if (fuse_session_mount(drive->session, drive->mountPath) != 0)
	{
		WLog_WARN(TAG, "drive %" PRIu32 ": cannot mount %s (is /dev/fuse there?)", deviceId,
		          drive->mountPath);
		fuse_session_destroy(drive->session);
		drive->session = nullptr;
		goto fail;
	}

	drive->wakeFd = eventfd(0, EFD_CLOEXEC);
	drive->stopEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	if ((drive->wakeFd < 0) || !drive->stopEvent)
		goto fail;
	drive->thread = CreateThread(nullptr, 0, fuse_thread, drive, 0, nullptr);
	if (!drive->thread)
		goto fail;
	drive->watchdog = CreateThread(nullptr, 0, watchdog_thread, drive, 0, nullptr);
	if (!drive->watchdog)
		goto fail;
	return drive;

fail:
	shadow_drive_fuse_free(drive);
	return nullptr;
}

void shadow_drive_fuse_free(ShadowDriveFuse* drive)
{
	if (!drive)
		return;

	EnterCriticalSection(&drive->lock);
	drive->inShutdown = TRUE;
	/* whoever waits gets EIO: the client is gone */
	for (size_t i = 0; i < drive->requestCount; i++)
	{
		fail_request(drive, drive->requests[i], EIO);
		request_free(drive->requests[i]);
	}
	drive->requestCount = 0;
	LeaveCriticalSection(&drive->lock);

	if (drive->stopEvent)
		(void)SetEvent(drive->stopEvent);
	if (drive->watchdog)
	{
		(void)WaitForSingleObject(drive->watchdog, INFINITE);
		(void)CloseHandle(drive->watchdog);
	}
	if (drive->thread)
	{
		const uint64_t one = 1;
		if (write(drive->wakeFd, &one, sizeof(one)) != sizeof(one))
			WLog_WARN(TAG, "drive %" PRIu32 ": cannot wake the FUSE thread", drive->deviceId);
		(void)WaitForSingleObject(drive->thread, INFINITE);
		(void)CloseHandle(drive->thread);
	}
	if (drive->session)
	{
		/* requests the kernel still has fail with ENOTCONN once the session is gone */
		fuse_session_unmount(drive->session);
		fuse_session_destroy(drive->session);
	}
	if (drive->wakeFd >= 0)
		(void)close(drive->wakeFd);
	if (drive->stopEvent)
		(void)CloseHandle(drive->stopEvent);

	drive_free_tables(drive);
	DeleteCriticalSection(&drive->lock);
	free(drive->mountPath);
	free(drive);
}
