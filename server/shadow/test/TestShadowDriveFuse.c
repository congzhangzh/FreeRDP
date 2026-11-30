/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * A client drive through a real FUSE mount, against a fake client that answers the drive calls
 * from a folder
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

#ifndef _GNU_SOURCE
#define _GNU_SOURCE /* O_DIRECT */
#endif

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <winpr/file.h>

#include <freerdp/server/rdpdr.h>

#include "../drive/shadow_drive_fuse.h"

#define ST_SUCCESS 0x00000000u
#define ST_NO_MORE_FILES 0x80000006u
#define ST_ACCESS_DENIED 0xC0000022u
#define ST_NOT_FOUND 0xC0000034u
#define ST_COLLISION 0xC0000035u
#define ST_NOT_EMPTY 0xC0000101u
#define FILETIME_EPOCH_S 11644473600ll

static int failures = 0;
static ShadowDriveFuse* g_fuse = nullptr;
static char g_back[512];    /* the "client's" folder */
static int g_fds[64];       /* fileId -> fd */
static UINT32 g_lastAccess; /* what the last open asked for */
static UINT32 g_lastDisposition;
static BOOL g_silent; /* the client answers no read */

#define EXPECT(what, cond)                                                                         \
	do                                                                                             \
	{                                                                                              \
		if (!(cond))                                                                               \
		{                                                                                          \
			(void)fprintf(stderr, "FAIL %s (%s:%d, errno %d)\n", what, __FILE__, __LINE__, errno); \
			failures++;                                                                            \
		}                                                                                          \
	} while (0)

static UINT32 status_of(int error)
{
	switch (error)
	{
		case ENOENT:
			return ST_NOT_FOUND;
		case EEXIST:
			return ST_COLLISION;
		case ENOTEMPTY:
			return ST_NOT_EMPTY;
		default:
			return ST_ACCESS_DENIED;
	}
}

/* the client's path in the backing folder ("/a/b" as the server sends it, before rdpdr makes
 * it "\a\b") */
static void back_path(const char* path, char* out, size_t size)
{
	(void)snprintf(out, size, "%s%s", g_back, path);
}

static INT64 to_filetime(const struct timespec* ts)
{
	return ((INT64)ts->tv_sec + FILETIME_EPOCH_S) * 10000000ll + ts->tv_nsec / 100;
}

static UINT fake_query_directory(RdpdrServerContext* context, void* callbackData, UINT32 deviceId,
                                 const char* path)
{
	WINPR_UNUSED(context);
	WINPR_UNUSED(deviceId);
	ShadowDriveRequestData* data = callbackData;
	char dir[1024];
	back_path(path, dir, sizeof(dir));
	DIR* d = opendir(dir);
	if (!d)
	{
		shadow_drive_fuse_query_directory_complete(g_fuse, data->requestId, status_of(errno),
		                                           nullptr);
		free(data);
		return CHANNEL_RC_OK;
	}
	const struct dirent* e = nullptr;
	while ((e = readdir(d)))
	{
		char full[1536];
		(void)snprintf(full, sizeof(full), "%s/%s", dir, e->d_name);
		struct stat st;
		if (lstat(full, &st) != 0)
			continue;
		FILE_DIRECTORY_INFORMATION fdi;
		memset(&fdi, 0, sizeof(fdi));
		(void)snprintf(fdi.FileName, sizeof(fdi.FileName), "%s", e->d_name);
		fdi.FileAttributes = S_ISDIR(st.st_mode) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
		fdi.EndOfFile.QuadPart = st.st_size;
		fdi.LastWriteTime.QuadPart = to_filetime(&st.st_mtim);
		fdi.LastAccessTime.QuadPart = to_filetime(&st.st_atim);
		fdi.ChangeTime.QuadPart = to_filetime(&st.st_ctim);
		shadow_drive_fuse_query_directory_complete(g_fuse, data->requestId, ST_SUCCESS, &fdi);
	}
	(void)closedir(d);
	shadow_drive_fuse_query_directory_complete(g_fuse, data->requestId, ST_NO_MORE_FILES, nullptr);
	free(data);
	return CHANNEL_RC_OK;
}

static UINT fake_open(RdpdrServerContext* context, void* callbackData, UINT32 deviceId,
                      const char* path, UINT32 desiredAccess, UINT32 createDisposition)
{
	WINPR_UNUSED(context);
	ShadowDriveRequestData* data = callbackData;
	g_lastAccess = desiredAccess;
	g_lastDisposition = createDisposition;
	char file[1024];
	back_path(path, file, sizeof(file));
	int flags = (desiredAccess & 0x00000002u) ? O_RDWR : O_RDONLY;
	switch (createDisposition)
	{
		case 2:
			flags |= O_CREAT | O_EXCL;
			break;
		case 3:
			flags |= O_CREAT;
			break;
		case 5:
			flags |= O_CREAT | O_TRUNC;
			break;
		default:
			break;
	}
	const int fd = open(file, flags | O_CLOEXEC, 0644);
	UINT32 id = 0;
	if (fd >= 0)
	{
		for (id = 1; (id < 64) && (g_fds[id] >= 0); id++)
			;
		if (id < 64)
			g_fds[id] = fd;
	}
	shadow_drive_fuse_open_file_complete(g_fuse, data->requestId,
	                                     (fd >= 0) ? ST_SUCCESS : status_of(errno), id);
	WINPR_UNUSED(deviceId);
	free(data);
	return CHANNEL_RC_OK;
}

static UINT fake_read(RdpdrServerContext* context, void* callbackData, UINT32 deviceId,
                      UINT32 fileId, UINT32 length, UINT64 offset)
{
	WINPR_UNUSED(context);
	WINPR_UNUSED(deviceId);
	ShadowDriveRequestData* data = callbackData;
	if (g_silent)
	{
		free(data);
		return CHANNEL_RC_OK;
	}
	char* buf = malloc(length ? length : 1);
	const ssize_t n = buf ? pread(g_fds[fileId], buf, length, (off_t)offset) : -1;
	shadow_drive_fuse_read_file_complete(g_fuse, data->requestId,
	                                     (n >= 0) ? ST_SUCCESS : ST_ACCESS_DENIED, buf,
	                                     (n >= 0) ? (UINT32)n : 0);
	free(buf);
	free(data);
	return CHANNEL_RC_OK;
}

static UINT fake_write(RdpdrServerContext* context, void* callbackData, UINT32 deviceId,
                       UINT32 fileId, const char* buffer, UINT32 length, UINT64 offset)
{
	WINPR_UNUSED(context);
	WINPR_UNUSED(deviceId);
	ShadowDriveRequestData* data = callbackData;
	const ssize_t n = pwrite(g_fds[fileId], buffer, length, (off_t)offset);
	shadow_drive_fuse_write_file_complete(g_fuse, data->requestId,
	                                      (n >= 0) ? ST_SUCCESS : ST_ACCESS_DENIED,
	                                      (n >= 0) ? (UINT32)n : 0);
	free(data);
	return CHANNEL_RC_OK;
}

static UINT fake_close(RdpdrServerContext* context, void* callbackData, UINT32 deviceId,
                       UINT32 fileId)
{
	WINPR_UNUSED(context);
	WINPR_UNUSED(deviceId);
	if ((fileId > 0) && (fileId < 64) && (g_fds[fileId] >= 0))
	{
		(void)close(g_fds[fileId]);
		g_fds[fileId] = -1;
	}
	free(callbackData);
	return CHANNEL_RC_OK;
}

/* a status call: the result of an errno-style rc */
static UINT status_done(void* callbackData, int rc)
{
	ShadowDriveRequestData* data = callbackData;
	shadow_drive_fuse_status_complete(g_fuse, data->requestId,
	                                  (rc == 0) ? ST_SUCCESS : status_of(errno));
	free(data);
	return CHANNEL_RC_OK;
}

static UINT fake_mkdir(RdpdrServerContext* context, void* callbackData, UINT32 deviceId,
                       const char* path)
{
	WINPR_UNUSED(context);
	WINPR_UNUSED(deviceId);
	char p[1024];
	back_path(path, p, sizeof(p));
	return status_done(callbackData, mkdir(p, 0755));
}

static UINT fake_rmdir(RdpdrServerContext* context, void* callbackData, UINT32 deviceId,
                       const char* path)
{
	WINPR_UNUSED(context);
	WINPR_UNUSED(deviceId);
	char p[1024];
	back_path(path, p, sizeof(p));
	return status_done(callbackData, rmdir(p));
}

static UINT fake_unlink(RdpdrServerContext* context, void* callbackData, UINT32 deviceId,
                        const char* path)
{
	WINPR_UNUSED(context);
	WINPR_UNUSED(deviceId);
	char p[1024];
	back_path(path, p, sizeof(p));
	return status_done(callbackData, unlink(p));
}

static UINT fake_rename(RdpdrServerContext* context, void* callbackData, UINT32 deviceId,
                        const char* oldPath, const char* newPath, BOOL replace)
{
	WINPR_UNUSED(context);
	WINPR_UNUSED(deviceId);
	char a[1024];
	char b[1024];
	back_path(oldPath, a, sizeof(a));
	back_path(newPath, b, sizeof(b));
	struct stat st;
	if (!replace && (lstat(b, &st) == 0))
	{
		errno = EEXIST;
		return status_done(callbackData, -1);
	}
	return status_done(callbackData, rename(a, b));
}

static UINT fake_set_size(RdpdrServerContext* context, void* callbackData, UINT32 deviceId,
                          const char* path, UINT64 size)
{
	WINPR_UNUSED(context);
	WINPR_UNUSED(deviceId);
	char p[1024];
	back_path(path, p, sizeof(p));
	return status_done(callbackData, truncate(p, (off_t)size));
}

static UINT fake_set_times(RdpdrServerContext* context, void* callbackData, UINT32 deviceId,
                           const char* path, INT64 lastAccessTime, INT64 lastWriteTime)
{
	WINPR_UNUSED(context);
	WINPR_UNUSED(deviceId);
	char p[1024];
	back_path(path, p, sizeof(p));
	struct timespec ts[2] = { { .tv_nsec = UTIME_OMIT }, { .tv_nsec = UTIME_OMIT } };
	if (lastAccessTime != 0)
	{
		ts[0].tv_sec = (time_t)(lastAccessTime / 10000000ll - FILETIME_EPOCH_S);
		ts[0].tv_nsec = (long)(lastAccessTime % 10000000ll) * 100;
	}
	if (lastWriteTime != 0)
	{
		ts[1].tv_sec = (time_t)(lastWriteTime / 10000000ll - FILETIME_EPOCH_S);
		ts[1].tv_nsec = (long)(lastWriteTime % 10000000ll) * 100;
	}
	return status_done(callbackData, utimensat(AT_FDCWD, p, ts, 0));
}

static UINT fake_volume(RdpdrServerContext* context, void* callbackData, UINT32 deviceId)
{
	WINPR_UNUSED(context);
	WINPR_UNUSED(deviceId);
	ShadowDriveRequestData* data = callbackData;
	struct statvfs st;
	const int rc = statvfs(g_back, &st);
	shadow_drive_fuse_volume_complete(
	    g_fuse, data->requestId, (rc == 0) ? ST_SUCCESS : ST_ACCESS_DENIED,
	    (UINT64)st.f_blocks * st.f_frsize, (UINT64)st.f_bavail * st.f_frsize);
	free(data);
	return CHANNEL_RC_OK;
}

static BOOL mounted_at(const char* path)
{
	FILE* fp = fopen("/proc/self/mountinfo", "r");
	char line[4096];
	BOOL found = FALSE;
	const size_t length = strlen(path);
	while (fp && !found && fgets(line, sizeof(line), fp))
	{
		const char* p = strstr(line, path);
		found = p && (p[length] == ' ') && strstr(line, "freerdp-shadow:");
	}
	if (fp)
		(void)fclose(fp);
	return found;
}

static BOOL write_all(const char* path, const char* data, size_t size, int flags)
{
	const int fd = open(path, O_WRONLY | O_CREAT | flags, 0644);
	if (fd < 0)
		return FALSE;
	size_t done = 0;
	while (done < size)
	{
		const ssize_t n = write(fd, &data[done], size - done);
		if (n <= 0)
			break;
		done += (size_t)n;
	}
	return (close(fd) == 0) && (done == size);
}

static BOOL same_content(const char* path, const char* data, size_t size)
{
	char* buf = malloc(size + 1);
	const int fd = open(path, O_RDONLY);
	size_t got = 0;
	while (buf && (fd >= 0) && (got <= size))
	{
		const ssize_t n = read(fd, &buf[got], size + 1 - got);
		if (n <= 0)
			break;
		got += (size_t)n;
	}
	const BOOL same = buf && (got == size) && (memcmp(buf, data, size) == 0);
	if (fd >= 0)
		(void)close(fd);
	free(buf);
	return same;
}

static BOOL listed(const char* dir, const char* name)
{
	DIR* d = opendir(dir);
	BOOL found = FALSE;
	const struct dirent* e = nullptr;
	while (d && !found && (e = readdir(d)))
		found = strcmp(e->d_name, name) == 0;
	if (d)
		(void)closedir(d);
	return found;
}

int TestShadowDriveFuse(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	if ((access("/dev/fuse", R_OK | W_OK) != 0) ||
	    (system("command -v fusermount3 >/dev/null") != 0))
	{
		(void)printf("TestShadowDriveFuse: no /dev/fuse or fusermount3 here: skipped\n");
		return 0;
	}

	const char* tmp = getenv("TMPDIR");
	char base[400];
	(void)snprintf(base, sizeof(base), "%s/TestShadowDriveFuse.XXXXXX",
	               (tmp && tmp[0]) ? tmp : "/tmp");
	if (!mkdtemp(base))
	{
		(void)fprintf(stderr, "FAIL mkdtemp %s\n", base);
		return -1;
	}
	char mnt[512];
	(void)snprintf(g_back, sizeof(g_back), "%s/client", base);
	(void)snprintf(mnt, sizeof(mnt), "%s/mount", base);
	EXPECT("folders", (mkdir(g_back, 0700) == 0) && (mkdir(mnt, 0700) == 0));
	for (size_t i = 0; i < 64; i++)
		g_fds[i] = -1;

	RdpdrServerContext* rdpdr = calloc(1, sizeof(RdpdrServerContext));
	if (!rdpdr)
		return -1;
	rdpdr->DriveQueryDirectory = fake_query_directory;
	rdpdr->DriveOpenFile = fake_open;
	rdpdr->DriveReadFileEx = fake_read;
	rdpdr->DriveWriteFileEx = fake_write;
	rdpdr->DriveCloseFile = fake_close;
	rdpdr->DriveCreateDirectory = fake_mkdir;
	rdpdr->DriveDeleteDirectory = fake_rmdir;
	rdpdr->DriveDeleteFile = fake_unlink;
	rdpdr->DriveRenameFileEx = fake_rename;
	rdpdr->DriveSetFileSize = fake_set_size;
	rdpdr->DriveSetFileTimes = fake_set_times;
	rdpdr->DriveQueryVolumeInformation = fake_volume;

	g_fuse = shadow_drive_fuse_new(rdpdr, 7, mnt);
	EXPECT("mounted", g_fuse && mounted_at(mnt));
	if (!g_fuse)
	{
		free(rdpdr);
		return -1;
	}

	char a[600];
	char b[600];
	char c[600];
	char sub[600];

	/* a file the client already has shows */
	(void)snprintf(b, sizeof(b), "%s/old.txt", g_back);
	EXPECT("client file", write_all(b, "old", 3, O_TRUNC));
	EXPECT("listed", listed(mnt, "old.txt"));
	(void)snprintf(a, sizeof(a), "%s/old.txt", mnt);
	EXPECT("its content", same_content(a, "old", 3));

	/* write and read back 3 MiB (larger than one request) */
	const size_t size = 3u * 1024u * 1024u + 17u;
	char* data = malloc(size);
	for (size_t i = 0; data && (i < size); i++)
		data[i] = (char)(i * 131u + (i >> 13));
	(void)snprintf(a, sizeof(a), "%s/big.bin", mnt);
	(void)snprintf(b, sizeof(b), "%s/big.bin", g_back);
	EXPECT("write 3 MiB", data && write_all(a, data, size, O_TRUNC));
	EXPECT("the client has it", data && same_content(b, data, size));
	EXPECT("read it back", data && same_content(a, data, size));
	struct stat st;
	EXPECT("its size", (stat(a, &st) == 0) && ((size_t)st.st_size == size));

	/* overwrite: O_TRUNC is FILE_OVERWRITE_IF, never FILE_OVERWRITE */
	EXPECT("truncate on open", write_all(a, "x", 1, O_TRUNC) && same_content(b, "x", 1));
	EXPECT("overwrite disposition", g_lastDisposition == 5);

	/* past 4 GiB: one byte at 5 GiB (a sparse file) */
	{
		const int fd = open(a, O_WRONLY);
		const off_t far = (off_t)5 * 1024 * 1024 * 1024;
		EXPECT("write at 5 GiB", (fd >= 0) && (pwrite(fd, "z", 1, far) == 1));
		if (fd >= 0)
			(void)close(fd);
		struct stat bs;
		EXPECT("the client's size", (stat(b, &bs) == 0) && (bs.st_size == far + 1));
		const int rfd = open(a, O_RDONLY);
		char z = 0;
		EXPECT("read at 5 GiB", (rfd >= 0) && (pread(rfd, &z, 1, far) == 1) && (z == 'z'));
		if (rfd >= 0)
			(void)close(rfd);
	}

	/* set the size and the times */
	EXPECT("truncate", truncate(a, 10) == 0);
	EXPECT("the client's size 10", (stat(b, &st) == 0) && (st.st_size == 10));
	{
		struct timespec ts[2] = { { .tv_sec = 1000000000 }, { .tv_sec = 1200000000 } };
		EXPECT("utimens", utimensat(AT_FDCWD, a, ts, 0) == 0);
		EXPECT("the client's mtime", (stat(b, &st) == 0) && (st.st_mtim.tv_sec == 1200000000));
	}

	/* mkdir, a file in it, rename into it, rename over a file, delete, rmdir */
	(void)snprintf(sub, sizeof(sub), "%s/sub", mnt);
	EXPECT("mkdir", mkdir(sub, 0755) == 0);
	(void)snprintf(c, sizeof(c), "%s/sub", g_back);
	EXPECT("the client's folder", (stat(c, &st) == 0) && S_ISDIR(st.st_mode));
	(void)snprintf(c, sizeof(c), "%s/sub/c.txt", mnt);
	EXPECT("rename into it", rename(a, c) == 0);
	(void)snprintf(b, sizeof(b), "%s/sub/c.txt", g_back);
	EXPECT("the client moved it", (stat(b, &st) == 0) && (st.st_size == 10));
	EXPECT("old name gone", !listed(mnt, "big.bin"));
	EXPECT("new name listed", listed(sub, "c.txt"));
	(void)snprintf(a, sizeof(a), "%s/old.txt", mnt);
	EXPECT("rename over a file", rename(a, c) == 0);
	EXPECT("the client replaced it", same_content(b, "old", 3));
	EXPECT("read the moved file", same_content(c, "old", 3));
	EXPECT("unlink", unlink(c) == 0);
	EXPECT("the client deleted it", (stat(b, &st) != 0) && (errno == ENOENT));
	EXPECT("rmdir", rmdir(sub) == 0);

	/* refused: the trash, a name the client can't hold, O_EXCL on an existing file */
	(void)snprintf(a, sizeof(a), "%s/.Trash-%u", mnt, (unsigned)getuid());
	EXPECT("no trash", (mkdir(a, 0700) != 0) && (errno == EPERM));
	(void)snprintf(a, sizeof(a), "%s/a:b", mnt);
	EXPECT("no ':'", (open(a, O_WRONLY | O_CREAT, 0644) < 0) && (errno == EINVAL));
	(void)snprintf(a, sizeof(a), "%s/x.txt", mnt);
	EXPECT("create", write_all(a, "1", 1, O_EXCL));
	EXPECT("O_EXCL on it", (open(a, O_WRONLY | O_CREAT | O_EXCL, 0644) < 0) && (errno == EEXIST));
	EXPECT("missing", (open(c, O_RDONLY) < 0) && (errno == ENOENT));

	/* a client that stops answering: the read fails with EIO after 60 s, nothing hangs
	 * (about a minute: only with SHADOW_DRIVE_TEST_TIMEOUT=1) */
	{
		const char* slow = getenv("SHADOW_DRIVE_TEST_TIMEOUT");
		if (slow && (strcmp(slow, "1") == 0))
		{
			const int fd = open(a, O_RDONLY | O_DIRECT);
			char buf[4096];
			g_silent = TRUE;
			const time_t start = time(nullptr);
			const ssize_t n = (fd >= 0) ? pread(fd, buf, sizeof(buf), 0) : 0;
			const int error = errno;
			const time_t took = time(nullptr) - start;
			g_silent = FALSE;
			if (fd >= 0)
				(void)close(fd);
			(void)printf("TestShadowDriveFuse: a read with no answer: %zd, errno %d, after %ld s\n",
			             n, error, (long)took);
			EXPECT("no answer: EIO", (n < 0) && (error == EIO));
			EXPECT("after 60-66 s", (took >= 59) && (took <= 67));
		}
	}

	/* the volume */
	{
		struct statvfs vs;
		struct statvfs cs;
		EXPECT("statvfs",
		       (statvfs(mnt, &vs) == 0) && (statvfs(g_back, &cs) == 0) &&
		           (vs.f_blocks * vs.f_frsize / 4096 == (UINT64)cs.f_blocks * cs.f_frsize / 4096));
	}

	/* the client goes: unmounted */
	shadow_drive_fuse_free(g_fuse);
	g_fuse = nullptr;
	EXPECT("unmounted", !mounted_at(mnt));
	EXPECT("mount folder empty again", !listed(mnt, "x.txt"));

	free(data);
	free(rdpdr);
	/* the test's own folders */
	(void)snprintf(a, sizeof(a), "%s/x.txt", g_back);
	(void)unlink(a);
	(void)snprintf(a, sizeof(a), "%s/big.bin", g_back);
	(void)unlink(a);
	(void)rmdir(g_back);
	(void)rmdir(mnt);
	(void)rmdir(base);

	if (failures == 0)
		(void)printf("TestShadowDriveFuse: all passed\n");
	return (failures == 0) ? 0 : -1;
}
