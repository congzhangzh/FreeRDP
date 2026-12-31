/* The words between the session manager and a shadow server that waits without a desktop
 * (sesman_door.h) */

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "../sesman_door.h"
#include "../sesman_udp.h"

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return -1;                                                       \
		}                                                                    \
	} while (0)

/* the preamble's version 3: the server keeps the control socket and asks on it */
static int test_ask(void)
{
	int s[2];
	int ctl[2];
	CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, s) == 0);
	CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, ctl) == 0);
	CHECK(sesman_udp_name_senders(ctl[0]));
	CHECK(sesman_udp_send_door_preamble(s[0], ctl[1]));
	int kept = -1;
	CHECK(sesman_udp_read_preamble(s[1], 1000, &kept) == 3);
	CHECK(kept >= 0);

	uint8_t hash[SESMAN_UDP_HASH_LEN] = { 0 };
	int fd = -1;
	int64_t uid = -1;
	CHECK(sesman_door_ask(kept));
	CHECK(sesman_udp_read_offer(ctl[0], hash, &fd, &uid) == 3);
	CHECK(fd == -1);
	CHECK(uid == (int64_t)geteuid());

	/* nearly the word */
	CHECK(send(kept, "DESKS", 5, 0) == 5);
	CHECK(sesman_udp_read_offer(ctl[0], hash, &fd, &uid) == -1);
	CHECK(send(kept, "DES", 3, 0) == 3);
	CHECK(sesman_udp_read_offer(ctl[0], hash, &fd, &uid) == -1);
	close(kept);
	close(ctl[1]);
	CHECK(sesman_udp_read_offer(ctl[0], hash, &fd, &uid) == 0);
	close(ctl[0]);
	close(s[0]);
	close(s[1]);
	return 0;
}

static int test_answer(void)
{
	int ctl[2];
	CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, ctl) == 0);
	SesmanDoorDesktop got;
	const SesmanDoorDesktop gnome = { .kind = SESMAN_DOOR_GNOME, .size = "1920x1080" };
	const SesmanDoorDesktop plasma = { .kind = SESMAN_DOOR_PLASMA,
		                               .headless = true,
		                               .wayland = "wayland-1" };
	CHECK(sesman_door_answer(ctl[0], &gnome));
	CHECK(sesman_door_receive(ctl[1], &got) == 1);
	CHECK((got.kind == SESMAN_DOOR_GNOME) && !got.headless);
	CHECK((strcmp(got.size, "1920x1080") == 0) && !got.wayland[0]);
	CHECK(sesman_door_answer(ctl[0], &plasma));
	CHECK(sesman_door_receive(ctl[1], &got) == 1);
	CHECK((got.kind == SESMAN_DOOR_PLASMA) && got.headless);
	CHECK(!got.size[0] && (strcmp(got.wayland, "wayland-1") == 0));

	/* no desktop */
	CHECK(sesman_door_answer(ctl[0], NULL));
	CHECK(sesman_door_receive(ctl[1], &got) == 0);

	/* another user needs the port */
	CHECK(sesman_door_leave(ctl[0]));
	CHECK(sesman_door_receive(ctl[1], &got) == 2);

	/* what is no desktop is not told: nothing was sent */
	const char* sizes[] = { "1920", "1920x", "x1080", "1920x1080x", "192000x1080", "-1x10" };
	for (size_t x = 0; x < sizeof(sizes) / sizeof(sizes[0]); x++)
	{
		SesmanDoorDesktop wrong = gnome;
		(void)snprintf(wrong.size, sizeof(wrong.size), "%s", sizes[x]);
		CHECK(!sesman_door_answer(ctl[0], &wrong));
	}
	const char* names[] = { "/tmp/x", "../x", ".x", "a b" };
	for (size_t x = 0; x < sizeof(names) / sizeof(names[0]); x++)
	{
		SesmanDoorDesktop wrong = plasma;
		(void)snprintf(wrong.wayland, sizeof(wrong.wayland), "%s", names[x]);
		CHECK(!sesman_door_answer(ctl[0], &wrong));
	}
	SesmanDoorDesktop none = gnome;
	none.kind = (SesmanDoorKind)0;
	CHECK(!sesman_door_answer(ctl[0], &none));
	char left = 0;
	CHECK(recv(ctl[1], &left, 1, MSG_DONTWAIT) == -1);

	/* another message, then an end */
	CHECK(send(ctl[0], "G", 1, 0) == 1);
	CHECK(sesman_door_receive(ctl[1], &got) == -1);
	CHECK(got.kind == 0);
	close(ctl[0]);
	CHECK(sesman_door_receive(ctl[1], &got) == -1);
	close(ctl[1]);
	return 0;
}

int TestSesmanDoor(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	return ((test_ask() == 0) && (test_answer() == 0)) ? 0 : -1;
}
