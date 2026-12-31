/* The session manager's tickets (sesman_ticket.h): one use, thirty days, eight for one user without
 * a loss for another, kept over a restart in a file only its owner can read, in which neither a
 * ticket nor a name can be found. */

#define _GNU_SOURCE /* memmem */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../sesman_key.h"
#include "../sesman_ticket.h"

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return -1;                                                       \
		}                                                                    \
	} while (0)

#define NOW 1800000000ull
#define DAY (24ull * 3600ull)
#define ANN 1000
#define ROOT 0

typedef uint8_t Ticket[QUICTICKET_LEN];

static int test_use(void)
{
	Ticket a;
	Ticket b;
	sesman_ticket_init(NOW);
	memset(a, 0, sizeof(a));
	CHECK(sesman_ticket_use(a, NOW) == -1);
	CHECK(sesman_ticket_new(ANN, a, NOW));
	CHECK(sesman_ticket_new(ROOT, b, NOW));
	CHECK(quicticket_is(a, sizeof(a)) && quicticket_is(b, sizeof(b)));
	CHECK(memcmp(a, b, sizeof(a)) != 0);
	CHECK(sesman_ticket_use(a, NOW + 5) == ANN);
	CHECK(sesman_ticket_use(a, NOW + 5) == -1);
	CHECK(sesman_ticket_use(b, NOW + 5) == ROOT);

	/* one bit of it is another one */
	CHECK(sesman_ticket_new(ANN, a, NOW));
	a[QUICTICKET_LEN - 1] ^= 1;
	CHECK(sesman_ticket_use(a, NOW) == -1);
	a[QUICTICKET_LEN - 1] ^= 1;
	CHECK(sesman_ticket_use(a, NOW + QUICTICKET_DAYS * DAY + 1) == -1);
	CHECK(sesman_ticket_use(a, NOW) == -1);
	return 0;
}

static int test_many(void)
{
	Ticket ann[SESMAN_TICKET_PER_USER + 2];
	Ticket other;
	sesman_ticket_init(NOW);
	CHECK(sesman_ticket_new(ROOT, other, NOW));
	for (size_t x = 0; x < SESMAN_TICKET_PER_USER + 2; x++)
		CHECK(sesman_ticket_new(ANN, ann[x], NOW + 1 + x));
	CHECK(sesman_ticket_use(ann[0], NOW + 20) == -1);
	CHECK(sesman_ticket_use(ann[1], NOW + 20) == -1);
	for (size_t x = 2; x < SESMAN_TICKET_PER_USER + 2; x++)
		CHECK(sesman_ticket_use(ann[x], NOW + 20) == ANN);
	CHECK(sesman_ticket_use(other, NOW + 20) == ROOT);

	/* full: the oldest of all goes */
	CHECK(sesman_ticket_new(ANN, other, NOW));
	for (uid_t x = 0; x < SESMAN_TICKET_MAX; x++)
		CHECK(sesman_ticket_new(2000 + x, ann[0], NOW + 1));
	CHECK(sesman_ticket_use(other, NOW + 2) == -1);
	CHECK(sesman_ticket_use(ann[0], NOW + 2) == 2000 + SESMAN_TICKET_MAX - 1);
	return 0;
}

static bool holds(const uint8_t* data, size_t length, const void* what, size_t size)
{
	return memmem(data, length, what, size) != NULL;
}

static int test_file(const char* dir)
{
	static uint8_t data[65536];
	char path[512];
	struct stat st;
	Ticket a;
	Ticket b;
	Ticket c;
	(void)snprintf(path, sizeof(path), "%s/%s", dir, SESMAN_TICKET_FILE);
	CHECK(sesman_key_init(dir) != SESMAN_KEY_NONE);
	sesman_ticket_init(NOW);
	sesman_ticket_save();
	CHECK(lstat(path, &st) != 0); /* nothing to keep yet */
	CHECK(sesman_ticket_new(ANN, a, NOW) && sesman_ticket_new(ANN, b, NOW));
	sesman_ticket_save();
	CHECK(sesman_ticket_new(ANN, c, NOW)); /* not written any more */
	CHECK((lstat(path, &st) == 0) && S_ISREG(st.st_mode) && ((st.st_mode & 07777) == 0600));

	FILE* fp = fopen(path, "rb");
	CHECK(fp);
	const size_t length = fread(data, 1, sizeof(data), fp);
	(void)fclose(fp);
	CHECK(length == (size_t)st.st_size);
	CHECK(!holds(data, length, &a[1], 8) && !holds(data, length, &b[1], 8));

	/* another session manager */
	sesman_ticket_init(NOW + 60);
	CHECK(sesman_ticket_use(c, NOW + 60) == -1);
	CHECK(sesman_ticket_use(a, NOW + 60) == ANN);
	sesman_ticket_save();
	sesman_ticket_init(NOW + 60);
	CHECK(sesman_ticket_use(a, NOW + 60) == -1);
	CHECK(sesman_ticket_use(b, NOW + 60) == ANN);

	/* a file that others can read, or a damaged one, counts as none */
	CHECK(sesman_ticket_new(ANN, a, NOW));
	sesman_ticket_save();
	CHECK(chmod(path, 0644) == 0);
	sesman_ticket_init(NOW);
	CHECK(sesman_ticket_use(a, NOW) == -1);
	CHECK(sesman_ticket_new(ANN, a, NOW));
	sesman_ticket_save();
	CHECK((lstat(path, &st) == 0) && ((st.st_mode & 07777) == 0600));
	CHECK(truncate(path, 100) == 0);
	sesman_ticket_init(NOW);
	CHECK(sesman_ticket_use(a, NOW) == -1);

	/* the folder is gone: they last as long as this process */
	(void)sesman_key_init(NULL);
	sesman_ticket_init(NOW);
	CHECK(sesman_ticket_new(ANN, a, NOW));
	sesman_ticket_save();
	CHECK(sesman_ticket_use(a, NOW) == ANN);
	return 0;
}

int TestSesmanTicket(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	const char* tmp = getenv("TMPDIR");
	char dir[256];
	char path[512];
	(void)snprintf(dir, sizeof(dir), "%s/TestSesmanTicketXXXXXX", tmp ? tmp : "/tmp");
	if (!mkdtemp(dir))
		return -1;
	(void)sesman_key_init(NULL);
	const int rc = ((test_use() == 0) && (test_many() == 0) && (test_file(dir) == 0)) ? 0 : -1;
	(void)snprintf(path, sizeof(path), "%s/%s", dir, SESMAN_TICKET_FILE);
	(void)unlink(path);
	(void)snprintf(path, sizeof(path), "%s/%s", dir, SESMAN_KEY_FILE);
	(void)unlink(path);
	(void)rmdir(dir);
	return rc;
}
