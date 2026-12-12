/* The pre-start list (sesman_prestart.h) */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../sesman_prestart.h"

#define CHECK(cond)                                                                        \
	do                                                                                     \
	{                                                                                      \
		if (!(cond))                                                                       \
		{                                                                                  \
			(void)fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
			return -1;                                                                     \
		}                                                                                  \
	} while (0)

int TestSesmanPrestart(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	SesmanPrestartUsers u;

	const char* text = "# written by the installer\n"
	                   "alice\n"
	                   "  bob.smith  \r\n"
	                   "\n"
	                   "alice\n"     /* once */
	                   "-rf\n"       /* not a name */
	                   "a b\n"       /* not a name */
	                   "dom\\user\n" /* not a name */
	                   "carol_2";    /* no newline at the end */
	sesman_prestart_parse(text, strlen(text), &u);
	CHECK(u.count == 3);
	CHECK(strcmp(u.name[0], "alice") == 0);
	CHECK(strcmp(u.name[1], "bob.smith") == 0);
	CHECK(strcmp(u.name[2], "carol_2") == 0);
	CHECK(u.skipped == 3);

	/* too long, too many */
	char big[4096] = { 0 };
	size_t n = 0;
	n += (size_t)snprintf(&big[n], sizeof(big) - n, "%s\n",
	                      "a23456789012345678901234567890123"); /* 33 */
	for (int x = 0; x < 20; x++)
		n += (size_t)snprintf(&big[n], sizeof(big) - n, "user%d\n", x);
	sesman_prestart_parse(big, n, &u);
	CHECK(u.count == SESMAN_PRESTART_USERS_MAX);
	CHECK(u.skipped == 1 + (20 - SESMAN_PRESTART_USERS_MAX));

	/* empty, nothing but comments */
	sesman_prestart_parse("", 0, &u);
	CHECK(u.count == 0);
	sesman_prestart_parse("#x\n#y", 5, &u);
	CHECK(u.count == 0);

	/* as the installer's reader: trimmed, blank and comment lines skipped, also indented */
	const char* spaced = "  # indented comment\n \t \n\tdave\t\r\n";
	sesman_prestart_parse(spaced, strlen(spaced), &u);
	CHECK((u.count == 1) && (strcmp(u.name[0], "dave") == 0) && (u.skipped == 0));

	/* a missing file has none; a file is read */
	CHECK(sesman_prestart_read("/nonexistent/prestart", &u) && (u.count == 0));
	char path[] = "/tmp/TestSesmanPrestart.XXXXXX";
	const int fd = mkstemp(path);
	CHECK(fd >= 0);
	CHECK(write(fd, "dave\n", 5) == 5);
	(void)close(fd);
	CHECK(sesman_prestart_read(path, &u) && (u.count == 1) && (strcmp(u.name[0], "dave") == 0));
	(void)unlink(path);
	return 0;
}
