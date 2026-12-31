/* A server that waits for a login without a desktop (shadow_door.h). The other end of the control
 * socket is the session manager here, the threads are clients after their login. */

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <winpr/synch.h>
#include <winpr/sysinfo.h>
#include <winpr/thread.h>

#include "../shadow_door.h"

#define TEST(cond)                                                           \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return FALSE;                                                    \
		}                                                                    \
	} while (0)

typedef struct
{
	rdpShadowDoor* door;
	HANDLE stop;
	UINT32 ms;
	SHADOW_DOOR_ANSWER answer;
	HANDLE thread;
} Client;

static DWORD WINAPI client_thread(LPVOID arg)
{
	Client* client = arg;
	client->answer = shadow_door_wait(client->door, client->stop, client->ms);
	return 0;
}

static BOOL client_start(Client* client, rdpShadowDoor* door, HANDLE stop, UINT32 ms)
{
	client->door = door;
	client->stop = stop;
	client->ms = ms;
	client->thread = CreateThread(nullptr, 0, client_thread, client, 0, nullptr);
	return client->thread != nullptr;
}

static BOOL client_ends(Client* client, SHADOW_DOOR_ANSWER answer)
{
	TEST(WaitForSingleObject(client->thread, 10000) == WAIT_OBJECT_0);
	(void)CloseHandle(client->thread);
	TEST(client->answer == answer);
	return TRUE;
}

/* the session manager reads one question within a second */
static BOOL asked(int ctl)
{
	char word[8] = WINPR_C_ARRAY_INIT;
	for (int x = 0; x < 100; x++)
	{
		if (recv(ctl, word, sizeof(word), MSG_DONTWAIT) == SESMAN_DOOR_ASK_LEN)
			return memcmp(word, SESMAN_DOOR_ASK, SESMAN_DOOR_ASK_LEN) == 0;
		Sleep(10);
	}
	return FALSE;
}

static BOOL quiet(int ctl)
{
	char word = 0;
	Sleep(50);
	return recv(ctl, &word, 1, MSG_DONTWAIT) < 0;
}

static BOOL test_desktop(HANDLE stop)
{
	int ctl[2];
	SesmanDoorDesktop told;
	const SesmanDoorDesktop gnome = { .kind = SESMAN_DOOR_GNOME, .size = "1920x1080" };
	TEST(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, ctl) == 0);
	rdpShadowDoor* door = shadow_door_new();
	TEST(door);
	TEST(!shadow_door_event(door));
	shadow_door_take(door, ctl[1], TRUE);
	TEST(shadow_door_event(door));
	TEST(shadow_door_check(door, GetTickCount64(), &told) == SHADOW_DOOR_NOTHING);

	/* a second control socket is not kept */
	int other[2];
	TEST(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, other) == 0);
	shadow_door_take(door, other[1], TRUE);
	TEST(fcntl(other[1], F_GETFD) == -1);
	close(other[0]);
	TEST(shadow_door_check(door, GetTickCount64(), &told) == SHADOW_DOOR_NOTHING);

	/* another user logged in: the server is told once, it counts its clients itself */
	TEST(sesman_door_leave(ctl[0]));
	TEST(shadow_door_check(door, GetTickCount64(), &told) == SHADOW_DOOR_LEAVE);
	TEST(shadow_door_check(door, GetTickCount64(), &told) == SHADOW_DOOR_NOTHING);

	/* nobody logged in: nothing is asked */
	TEST(quiet(ctl[0]));

	/* two clients, one question; the desktop does not start: both are told */
	Client a = WINPR_C_ARRAY_INIT;
	Client b = WINPR_C_ARRAY_INIT;
	TEST(client_start(&a, door, stop, 10000));
	TEST(asked(ctl[0]));
	TEST(client_start(&b, door, stop, 10000));
	TEST(quiet(ctl[0]));
	/* asked to go meanwhile: they still wait */
	TEST(sesman_door_leave(ctl[0]));
	TEST(shadow_door_check(door, GetTickCount64(), &told) == SHADOW_DOOR_LEAVE);
	TEST(WaitForSingleObject(a.thread, 50) == WAIT_TIMEOUT);
	TEST(sesman_door_answer(ctl[0], nullptr));
	TEST(shadow_door_check(door, GetTickCount64(), &told) == SHADOW_DOOR_NOTHING);
	TEST(client_ends(&a, SHADOW_DOOR_NO_DESKTOP));
	TEST(client_ends(&b, SHADOW_DOOR_NO_DESKTOP));

	/* no answer in time, then the next login asks again */
	const UINT64 start = GetTickCount64();
	TEST(client_start(&a, door, stop, 100));
	TEST(asked(ctl[0]));
	TEST(client_ends(&a, SHADOW_DOOR_NO_DESKTOP));
	TEST(GetTickCount64() - start >= 100);
	TEST(client_start(&a, door, stop, 10000));
	TEST(asked(ctl[0]));

	/* the desktop is there: the client waits until the server has opened it */
	TEST(sesman_door_answer(ctl[0], &gnome));
	TEST(shadow_door_check(door, GetTickCount64(), &told) == SHADOW_DOOR_GO);
	TEST(strcmp(told.size, "1920x1080") == 0);
	TEST(!shadow_door_is_open(door));
	TEST(WaitForSingleObject(a.thread, 50) == WAIT_TIMEOUT);
	shadow_door_opened(door, TRUE);
	TEST(client_ends(&a, SHADOW_DOOR_OPEN));
	TEST(shadow_door_is_open(door));
	/* from now on nobody waits, and nothing is asked */
	TEST(shadow_door_wait(door, stop, 0) == SHADOW_DOOR_OPEN);
	TEST(shadow_door_check(door, GetTickCount64(), &told) == SHADOW_DOOR_NOTHING);
	TEST(!shadow_door_event(door));
	close(ctl[0]);
	shadow_door_free(door);
	return TRUE;
}

static BOOL test_limits(void)
{
	rdpShadowDoor* door = shadow_door_new();
	TEST(door);
	TEST(shadow_door_has_room(door, 0));
	TEST(shadow_door_has_room(door, 15));
	TEST(!shadow_door_has_room(door, 16));
	TEST(!shadow_door_has_room(door, 17));
	TEST(shadow_door_login_by(door, 5000) == 125000);

	/* only after a login that was checked: -1 is a wrong password, and also no check at all */
	TEST(shadow_door_lets_in(door, 0));
	TEST(shadow_door_lets_in(door, 1));
	TEST(!shadow_door_lets_in(door, -1));

	/* a server with its desktop has its own limits */
	shadow_door_opened(door, TRUE);
	TEST(shadow_door_lets_in(door, -1));
	TEST(shadow_door_has_room(door, 16));
	TEST(shadow_door_login_by(door, 5000) == 0);
	shadow_door_free(door);
	return TRUE;
}

static BOOL test_ends(HANDLE stop)
{
	int ctl[2];
	SesmanDoorDesktop told;

	/* no session manager comes */
	rdpShadowDoor* door = shadow_door_new();
	TEST(door);
	const UINT64 now = GetTickCount64();
	TEST(shadow_door_check(door, now + 29000, &told) == SHADOW_DOOR_NOTHING);
	TEST(shadow_door_check(door, now + 30000, &told) == SHADOW_DOOR_OVER);
	/* a login then has nobody to ask */
	TEST(shadow_door_wait(door, stop, 10000) == SHADOW_DOOR_NO_DESKTOP);
	shadow_door_free(door);

	/* it did not give this server QUIC */
	TEST(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, ctl) == 0);
	door = shadow_door_new();
	TEST(door);
	shadow_door_take(door, ctl[1], FALSE);
	TEST(shadow_door_check(door, GetTickCount64(), &told) == SHADOW_DOOR_OVER);
	close(ctl[0]);
	shadow_door_free(door);

	/* it goes while a client waits */
	TEST(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, ctl) == 0);
	door = shadow_door_new();
	TEST(door);
	shadow_door_take(door, ctl[1], TRUE);
	Client a = WINPR_C_ARRAY_INIT;
	TEST(client_start(&a, door, stop, 10000));
	TEST(asked(ctl[0]));
	close(ctl[0]);
	TEST(WaitForSingleObject(shadow_door_event(door), 1000) == WAIT_OBJECT_0);
	TEST(shadow_door_check(door, GetTickCount64(), &told) == SHADOW_DOOR_OVER);
	shadow_door_opened(door, FALSE);
	TEST(client_ends(&a, SHADOW_DOOR_ENDS));
	shadow_door_free(door);

	/* the server is stopped while a client waits */
	TEST(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, ctl) == 0);
	door = shadow_door_new();
	TEST(door);
	shadow_door_take(door, ctl[1], TRUE);
	TEST(client_start(&a, door, stop, 10000));
	TEST(asked(ctl[0]));
	(void)SetEvent(stop);
	TEST(client_ends(&a, SHADOW_DOOR_ENDS));
	(void)ResetEvent(stop);
	close(ctl[0]);
	shadow_door_free(door);
	return TRUE;
}

/* the kernel's word for a program that was replaced on disk, here as the links' targets */
static BOOL test_replaced(void)
{
	char dir[] = "/tmp/TestShadowDoor.XXXXXX";
	char path[64] = WINPR_C_ARRAY_INIT;
	TEST(mkdtemp(dir));
	(void)snprintf(path, sizeof(path), "%s/exe", dir);
	TEST(!shadow_door_is_replaced(path));
	TEST(symlink("/usr/bin/freerdp-shadow-cli", path) == 0);
	TEST(!shadow_door_is_replaced(path));
	TEST(unlink(path) == 0);
	TEST(symlink("/usr/bin/freerdp-shadow-cli (deleted)", path) == 0);
	TEST(shadow_door_is_replaced(path));
	TEST((unlink(path) == 0) && (rmdir(dir) == 0));
	TEST(!shadow_door_is_replaced("/proc/self/exe"));
	return TRUE;
}

/* what the desktop's subsystem reads */
static BOOL test_env(void)
{
	TEST(setenv("TEST_SHADOW_DOOR", "own", 1) == 0);
	TEST(strcmp(shadow_subsystem_env("TEST_SHADOW_DOOR"), "own") == 0);
	TEST(shadow_subsystem_set_env("TEST_SHADOW_DOOR", "told"));
	TEST(strcmp(shadow_subsystem_env("TEST_SHADOW_DOOR"), "told") == 0);
	TEST(shadow_subsystem_set_env("TEST_SHADOW_DOOR", ""));
	TEST(!shadow_subsystem_env("TEST_SHADOW_DOOR"));
	TEST(!shadow_subsystem_env("TEST_SHADOW_DOOR_NONE"));
	TEST(!shadow_subsystem_set_env("", "x"));
	return TRUE;
}

int TestShadowDoor(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	HANDLE stop = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	if (!stop)
		return -1;
	const BOOL rc =
	    test_desktop(stop) && test_limits() && test_ends(stop) && test_env() && test_replaced();
	(void)CloseHandle(stop);
	return rc ? 0 : -1;
}
