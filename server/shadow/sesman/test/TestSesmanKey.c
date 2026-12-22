/* The key of QUIC's stateless resets (sesman_key.h): kept over a restart in a file only its owner
 * can read, from its first moment; a new one in place of a damaged file or one that others could
 * read, and never a reason to stop; one key per user; nothing of it in a forked child. And whose
 * server used it last, which only an undamaged file of the same master key can say. */

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../sesman_key.h"

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return -1;                                                       \
		}                                                                    \
	} while (0)

static bool same(const uint8_t a[SESMAN_KEY_LEN], const uint8_t b[SESMAN_KEY_LEN])
{
	return memcmp(a, b, SESMAN_KEY_LEN) == 0;
}

static int write_file(const char* path, const void* data, size_t length, mode_t mode)
{
	(void)unlink(path);
	const int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
	CHECK(fd >= 0);
	CHECK(write(fd, data, length) == (ssize_t)length);
	CHECK(fchmod(fd, mode) == 0);
	CHECK(close(fd) == 0);
	return 0;
}

static int check_file(const char* path)
{
	struct stat st;
	CHECK(lstat(path, &st) == 0);
	CHECK(S_ISREG(st.st_mode));
	CHECK((st.st_mode & 07777) == 0600);
	CHECK(st.st_size == SESMAN_KEY_LEN);
	return 0;
}

static int test_key(const char* dir)
{
	char path[512];
	char fresh[512];
	char target[512];
	(void)snprintf(path, sizeof(path), "%s/%s", dir, SESMAN_KEY_FILE);
	(void)snprintf(fresh, sizeof(fresh), "%s/%s.new", dir, SESMAN_KEY_FILE);
	(void)snprintf(target, sizeof(target), "%s/target", dir);
	uint8_t first[SESMAN_KEY_LEN];
	uint8_t key[SESMAN_KEY_LEN];

	/* nobody asked for a key yet */
	CHECK(!sesman_key_for_user(1000, key));

	/* the first start, with what a crash may have left and a umask that hides nothing */
	CHECK(write_file(fresh, "left", 4, 0644) == 0);
	const mode_t mask = umask(0);
	const SesmanKeyState created = sesman_key_init(dir);
	(void)umask(mask);
	CHECK(created == SESMAN_KEY_CREATED);
	CHECK(check_file(path) == 0);
	CHECK(access(fresh, F_OK) != 0);
	CHECK(sesman_key_for_user(1000, first));

	/* each user their own, none of them the master key */
	CHECK(sesman_key_for_user(1000, key) && same(first, key));
	CHECK(sesman_key_for_user(1001, key) && !same(first, key));
	uint8_t master[SESMAN_KEY_LEN];
	const int fd = open(path, O_RDONLY);
	CHECK(fd >= 0);
	CHECK(read(fd, master, sizeof(master)) == (ssize_t)sizeof(master));
	close(fd);
	CHECK(!same(first, master));

	/* a restart keeps it */
	CHECK(sesman_key_init(dir) == SESMAN_KEY_READ);
	CHECK(sesman_key_for_user(1000, key) && same(first, key));

	/* damaged, open to others, or a link: a new one, and the next start reads that */
	for (int x = 0; x < 4; x++)
	{
		if (x == 0)
			CHECK(write_file(path, master, sizeof(master) - 1, 0600) == 0);
		else if (x == 1)
			CHECK(write_file(path, master, 0, 0600) == 0);
		else if (x == 2)
			CHECK(write_file(path, master, sizeof(master), 0640) == 0);
		else
		{
			CHECK(write_file(target, master, sizeof(master), 0600) == 0);
			CHECK(unlink(path) == 0);
			CHECK(symlink(target, path) == 0);
		}
		CHECK(sesman_key_init(dir) == SESMAN_KEY_REPLACED);
		CHECK(check_file(path) == 0);
		uint8_t next[SESMAN_KEY_LEN];
		CHECK(sesman_key_for_user(1000, next) && !same(first, next));
		CHECK(sesman_key_init(dir) == SESMAN_KEY_READ);
		CHECK(sesman_key_for_user(1000, key) && same(next, key));
	}
	CHECK(check_file(target) == 0); /* the link's target was not touched */

#if defined(MADV_WIPEONFORK)
	const pid_t pid = fork();
	CHECK(pid >= 0);
	if (pid == 0)
		_exit(sesman_key_for_user(1000, key) ? 1 : 0);
	int status = 0;
	CHECK(waitpid(pid, &status, 0) == pid);
	CHECK(WIFEXITED(status) && (WEXITSTATUS(status) == 0));
	CHECK(sesman_key_for_user(1000, key));
#endif

	/* a directory others may write to, one that is not there, none: a key, but not kept */
	CHECK(chmod(dir, 0770) == 0);
	CHECK(sesman_key_init(dir) == SESMAN_KEY_UNSAVED);
	CHECK(sesman_key_for_user(1000, first));
	CHECK(sesman_key_init(fresh) == SESMAN_KEY_UNSAVED);
	CHECK(sesman_key_init(NULL) == SESMAN_KEY_UNSAVED);
	CHECK(sesman_key_for_user(1000, key) && !same(first, key));
	CHECK(chmod(dir, 0700) == 0);
	CHECK(sesman_key_init(dir) == SESMAN_KEY_READ);
	return 0;
}

/* a restart: what the files say */
static bool last_is(const char* dir, int64_t uid)
{
	uint8_t key[SESMAN_KEY_LEN];
	uint8_t expected[SESMAN_KEY_LEN];
	(void)sesman_key_init(dir);
	if ((sesman_key_last() != uid) || (sesman_key_for_last(key) != (uid >= 0)))
		return false;
	return (uid < 0) || (sesman_key_for_user((uid_t)uid, expected) && same(key, expected));
}

static int test_last(const char* dir)
{
	char path[512];
	char master[512];
	(void)snprintf(path, sizeof(path), "%s/%s", dir, SESMAN_KEY_LAST_FILE);
	(void)snprintf(master, sizeof(master), "%s/%s", dir, SESMAN_KEY_FILE);

	CHECK(last_is(dir, -1)); /* nobody served yet */
	sesman_key_set_last(1000);
	CHECK(sesman_key_last() == 1000);
	struct stat st;
	CHECK(lstat(path, &st) == 0);
	CHECK(S_ISREG(st.st_mode) && ((st.st_mode & 07777) == 0600));
	CHECK(last_is(dir, 1000));
	sesman_key_set_last(0x12345678);
	CHECK(last_is(dir, 0x12345678));

	uint8_t good[64];
	const int fd = open(path, O_RDONLY);
	CHECK(fd >= 0);
	const ssize_t length = read(fd, good, sizeof(good));
	close(fd);
	CHECK(length == 4 + SESMAN_KEY_LEN);
	/* any byte changed, cut short, longer, open to others: nobody, never somebody else */
	for (ssize_t x = 0; x < length; x++)
	{
		uint8_t bad[sizeof(good)];
		memcpy(bad, good, sizeof(bad));
		bad[x] ^= 1;
		CHECK(write_file(path, bad, (size_t)length, 0600) == 0);
		CHECK(last_is(dir, -1));
	}
	CHECK(write_file(path, good, 4, 0600) == 0);
	CHECK(last_is(dir, -1));
	CHECK(write_file(path, good, (size_t)length + 1, 0600) == 0);
	CHECK(last_is(dir, -1));
	CHECK(write_file(path, good, (size_t)length, 0644) == 0);
	CHECK(last_is(dir, -1));
	CHECK(write_file(path, good, (size_t)length, 0600) == 0);
	CHECK(last_is(dir, 0x12345678));

	/* a claim whose user is not known: the one before is forgotten, on disk too */
	sesman_key_set_last(-1);
	CHECK(access(path, F_OK) != 0);
	CHECK(last_is(dir, -1));

	/* another master key: its last user's connections had other tokens */
	sesman_key_set_last(1000);
	CHECK(last_is(dir, 1000));
	CHECK(unlink(master) == 0);
	CHECK(last_is(dir, -1));

	/* without a directory it lasts as long as the process */
	CHECK(last_is(NULL, -1));
	sesman_key_set_last(1000);
	CHECK(sesman_key_last() == 1000);
	CHECK(last_is(NULL, -1));
	return 0;
}

int TestSesmanKey(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	const char* base = getenv("TMPDIR");
	char dir[256];
	(void)snprintf(dir, sizeof(dir), "%s/TestSesmanKey.XXXXXX", (base && base[0]) ? base : "/tmp");
	CHECK(mkdtemp(dir));
	int rc = test_key(dir);
	if (rc == 0)
		rc = test_last(dir);

	static const char* const names[] = { SESMAN_KEY_FILE, SESMAN_KEY_FILE ".new", "target",
		                                 SESMAN_KEY_LAST_FILE, SESMAN_KEY_LAST_FILE ".new" };
	for (size_t x = 0; x < sizeof(names) / sizeof(names[0]); x++)
	{
		char path[512];
		(void)snprintf(path, sizeof(path), "%s/%s", dir, names[x]);
		(void)unlink(path);
	}
	(void)rmdir(dir);
	return rc;
}
