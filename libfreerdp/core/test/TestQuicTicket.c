/* The client's side of the tickets for its next QUIC connections (quicticket.h): where one stands
 * in a first packet, and the file that keeps them: the newest is taken first and only once, four at
 * most, none older than thirty days, per server, port and user. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <winpr/crt.h>
#include <winpr/file.h>
#include <winpr/path.h>
#include <winpr/sysinfo.h>
#include <winpr/thread.h>

#include <freerdp/settings.h>

#include "../quicticket.h"

#define TEST(cond)                                                           \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return FALSE;                                                    \
		}                                                                    \
	} while (0)

#define NOW 1800000000ull
#define DAY (24ull * 3600ull)

static BOOL test_find(void)
{
	BYTE first[UDPOTHER_QUIC_MIN_INITIAL] = { 0xC3, 0, 0, 0, 1 };
	first[5] = 18;
	first[24] = 8;
	first[33] = QUICTICKET_LEN;
	first[34] = QUICTICKET_MARK;
	TEST(quicticket_find(first, sizeof(first)) == &first[34]);
	TEST(!quicticket_find(first, sizeof(first) - 1)); /* no first packet is that short */
	first[34] = 0xB7;                                 /* a Retry's */
	TEST(!quicticket_find(first, sizeof(first)));
	first[34] = QUICTICKET_MARK;
	first[33] = QUICTICKET_LEN + 1;
	TEST(!quicticket_find(first, sizeof(first)));
	first[33] = 0;
	TEST(!quicticket_find(first, sizeof(first)));
	/* an ID longer than there are */
	first[33] = QUICTICKET_LEN;
	first[24] = 21;
	TEST(!quicticket_find(first, sizeof(first)));
	first[5] = 255;
	TEST(!quicticket_find(first, sizeof(first)));
	/* other packets and other versions */
	first[5] = 18;
	first[24] = 8;
	first[0] = 0xF3;
	TEST(!quicticket_find(first, sizeof(first)));
	first[0] = 0xC3;
	first[4] = 2;
	TEST(!quicticket_find(first, sizeof(first)));
	return TRUE;
}

static BOOL add(const char* path, BYTE number, UINT64 when)
{
	BYTE ticket[QUICTICKET_LEN];
	memset(ticket, number, sizeof(ticket));
	ticket[0] = QUICTICKET_MARK;
	return quicticket_add(path, ticket, when);
}

/* the number of the one that is taken, 0: none */
static int take(const char* path, UINT64 when)
{
	BYTE ticket[QUICTICKET_LEN] = WINPR_C_ARRAY_INIT;
	return quicticket_take(path, ticket, when) ? ticket[1] : 0;
}

static BOOL test_keep(const char* path)
{
	TEST(take(path, NOW) == 0);
	TEST(add(path, 1, NOW));
	TEST(add(path, 2, NOW + 1));
	TEST(take(path, NOW + 2) == 2);
	TEST(take(path, NOW + 2) == 1);
	TEST(take(path, NOW + 2) == 0);
	TEST(!winpr_PathFileExists(path));

	for (BYTE x = 1; x <= 6; x++)
		TEST(add(path, x, NOW));
	for (int x = 6; x >= 3; x--)
		TEST(take(path, NOW) == x);
	TEST(take(path, NOW) == 0);

	TEST(add(path, 7, NOW));
	TEST(add(path, 8, NOW + DAY));
	TEST(take(path, NOW + QUICTICKET_DAYS * DAY + 1) == 8);
	TEST(take(path, NOW + QUICTICKET_DAYS * DAY + 1) == 0);

	/* damaged, and cut short */
	FILE* fp = winpr_fopen(path, "wb");
	TEST(fp);
	for (int x = 0; x < 60; x++)
		(void)fputc('x', fp);
	(void)fclose(fp);
	TEST(take(path, NOW) == 0);
	TEST(add(path, 9, NOW));
	TEST(take(path, NOW) == 9);
	return TRUE;
}

static BOOL test_paths(rdpSettings* settings, const char* config)
{
	/* nobody known yet: no tickets, and none for a test without settings */
	TEST(freerdp_settings_set_string(settings, FreeRDP_ConfigPath, config));
	TEST(!quicticket_path(nullptr, "host", 3389));
	TEST(!quicticket_path(settings, "host", 3389));
	TEST(freerdp_settings_set_string(settings, FreeRDP_Username, "ann"));

	char* a = quicticket_path(settings, "Host", 3389);
	char* b = quicticket_path(settings, "host", 3389);
	char* c = quicticket_path(settings, "host", 3390);
	TEST(freerdp_settings_set_string(settings, FreeRDP_Username, "bob"));
	char* d = quicticket_path(settings, "host", 3389);
	TEST(a && b && c && d);
	(void)printf("%s\n", a);
	TEST(strcmp(a, b) == 0);
	TEST(strcmp(b, c) != 0);
	TEST(strcmp(b, d) != 0);
	TEST(!strstr(a, "ann") && !strstr(a, "host"));
	const BOOL rc = test_keep(a);
	free(a);
	free(b);
	free(c);
	free(d);
	return rc;
}

int TestQuicTicket(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	char name[64] = WINPR_C_ARRAY_INIT;
	(void)_snprintf(name, sizeof(name), "TestQuicTicket-%" PRIu32 "-%" PRIu64,
	                GetCurrentProcessId(), GetTickCount64());
	char* config = GetKnownSubPath(KNOWN_PATH_TEMP, name);
	rdpSettings* settings = freerdp_settings_new(0);
	const BOOL ok = config && settings && test_find() && test_paths(settings, config);
	freerdp_settings_free(settings);
	if (config)
		(void)winpr_RemoveDirectory_RecursiveA(config);
	free(config);
	return ok ? 0 : -1;
}
