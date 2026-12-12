/* The session manager's UDP relay messages (sesman_udp.c): the preamble a shadow server reads
 * before RDP, and the offers the session manager takes or refuses. The shadow server runs as
 * the user, so every refusal rule is checked here. */

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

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

/* sends data with count copies of fd (count 0: none) */
static int send_fds(int sock, const void* data, size_t len, int fd, size_t count)
{
	union
	{
		struct cmsghdr align;
		char buf[CMSG_SPACE(4 * sizeof(int))];
	} control;
	memset(&control, 0, sizeof(control));
	struct iovec iov = { .iov_base = (void*)data, .iov_len = len };
	struct msghdr msg = { .msg_iov = &iov, .msg_iovlen = 1 };
	if (count > 0)
	{
		msg.msg_control = control.buf;
		msg.msg_controllen = CMSG_SPACE(count * sizeof(int));
		struct cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
		cmsg->cmsg_level = SOL_SOCKET;
		cmsg->cmsg_type = SCM_RIGHTS;
		cmsg->cmsg_len = CMSG_LEN(count * sizeof(int));
		for (size_t x = 0; x < count; x++)
			memcpy(CMSG_DATA(cmsg) + x * sizeof(int), &fd, sizeof(int));
	}
	return (sendmsg(sock, &msg, MSG_NOSIGNAL) == (ssize_t)len) ? 0 : -1;
}

static int open_fds(void)
{
	int n = 0;
	for (int fd = 0; fd < 1024; fd++)
		if (fcntl(fd, F_GETFD) != -1)
			n++;
	return n;
}

static int test_preamble(void)
{
	int s[2];
	int ctl[2];
	CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, s) == 0);
	CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, ctl) == 0);

	/* a preamble, then RDP: the preamble is read, the TPKT byte is left */
	CHECK(sesman_udp_send_preamble(s[0], ctl[1]));
	CHECK(write(s[0], "\x03\x00", 2) == 2);
	int got = -1;
	CHECK(sesman_udp_read_preamble(s[1], 1000, &got) == 1);
	CHECK(got >= 0);
	CHECK((fcntl(got, F_GETFD) & FD_CLOEXEC) != 0);
	uint8_t next = 0;
	CHECK(read(s[1], &next, 1) == 1);
	CHECK(next == 0x03);
	CHECK(read(s[1], &next, 1) == 1);
	/* the descriptor is the control socket: what goes in one end comes out of it */
	CHECK(write(ctl[0], "x", 1) == 1);
	CHECK(read(got, &next, 1) == 1);
	CHECK(next == 'x');
	close(got);

	/* control-only (a pre-start): 2, the control socket, nothing after it */
	CHECK(sesman_udp_send_control_preamble(s[0], ctl[1]));
	CHECK(sesman_udp_read_preamble(s[1], 1000, &got) == 2);
	CHECK(got >= 0);
	CHECK(write(ctl[0], "y", 1) == 1);
	CHECK(read(got, &next, 1) == 1);
	CHECK(next == 'y');
	close(got);
	CHECK(sesman_udp_read_preamble(s[1], 50, &got) == 0); /* nothing more came */

	/* RDP without a preamble (a session manager without UDP): nothing read */
	CHECK(write(s[0], "\x03\x00", 2) == 2);
	CHECK(sesman_udp_read_preamble(s[1], 1000, &got) == 0);
	CHECK(got == -1);
	uint8_t two[2] = { 0 };
	CHECK(read(s[1], two, 2) == 2);
	CHECK(two[0] == 0x03);

	/* nothing in time */
	CHECK(sesman_udp_read_preamble(s[1], 50, &got) == 0);

	/* the magic, then the wrong bytes: broken, and the descriptor that came is closed */
	const int before = open_fds();
	const uint8_t wrong[SESMAN_UDP_PREAMBLE_LEN] = {
		SESMAN_UDP_MAGIC, 'S', 'M', 'U', 'D', 'P', 0, 9
	};
	CHECK(send_fds(s[0], wrong, sizeof(wrong), ctl[1], 1) == 0);
	CHECK(sesman_udp_read_preamble(s[1], 1000, &got) == -1);
	CHECK(got == -1);
	CHECK(open_fds() == before);

	/* the right bytes with no descriptor, or with two */
	const uint8_t right[SESMAN_UDP_PREAMBLE_LEN] = { SESMAN_UDP_MAGIC,  'S', 'M', 'U', 'D', 'P', 0,
		                                             SESMAN_UDP_VERSION };
	CHECK(send_fds(s[0], right, sizeof(right), -1, 0) == 0);
	CHECK(sesman_udp_read_preamble(s[1], 1000, &got) == -1);
	CHECK(send_fds(s[0], right, sizeof(right), ctl[1], 2) == 0);
	CHECK(sesman_udp_read_preamble(s[1], 1000, &got) == -1);
	CHECK(open_fds() == before);

	/* cut short: the magic, then the other end goes */
	CHECK(send_fds(s[0], right, 3, ctl[1], 1) == 0);
	close(s[0]);
	CHECK(sesman_udp_read_preamble(s[1], 200, &got) == -1);
	CHECK(open_fds() == before - 1);
	close(s[1]);
	close(ctl[0]);
	close(ctl[1]);
	return 0;
}

typedef struct
{
	int ctl;
	int rc;
	uint8_t hash[SESMAN_UDP_HASH_LEN];
	int fd;
} Parent;

static void* parent(void* arg)
{
	Parent* p = arg;
	p->rc = sesman_udp_read_offer(p->ctl, p->hash, &p->fd);
	(void)sesman_udp_answer(p->ctl, (p->rc == 1) || (p->rc == 2));
	return NULL;
}

/* a QUIC claim: "QUIC" and one message socket, told from a tunnel's offer; "QUIZ" is neither */
static int test_claim(void)
{
	int ctl[2];
	int pair[2];
	CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, ctl) == 0);
	CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, pair) == 0);

	Parent p = { .ctl = ctl[0], .fd = -1 };
	memset(p.hash, 0xAB, sizeof(p.hash));
	pthread_t t;
	CHECK(pthread_create(&t, NULL, parent, &p) == 0);
	const bool claimed = sesman_udp_claim_quic(ctl[1], pair[1], 2000);
	CHECK(pthread_join(t, NULL) == 0);
	CHECK(claimed);
	CHECK(p.rc == 2);
	CHECK(p.hash[0] == 0xAB); /* untouched */
	CHECK((fcntl(p.fd, F_GETFD) & FD_CLOEXEC) != 0);
	CHECK(write(pair[0], "dg", 2) == 2);
	char dg[4] = { 0 };
	CHECK(read(p.fd, dg, sizeof(dg)) == 2);
	close(p.fd);

	int fd = -1;
	uint8_t h[SESMAN_UDP_HASH_LEN];
	CHECK(send_fds(ctl[1], "QUIZ", 4, pair[1], 1) == 0);
	CHECK(sesman_udp_read_offer(ctl[0], h, &fd) == -1);
	CHECK(fd == -1);
	CHECK(send_fds(ctl[1], "QUIC", 4, -1, 0) == 0);
	CHECK(sesman_udp_read_offer(ctl[0], h, &fd) == -1);

	close(ctl[0]);
	close(ctl[1]);
	close(pair[0]);
	close(pair[1]);
	return 0;
}

static int test_offer(void)
{
	int ctl[2];
	int pair[2];
	CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, ctl) == 0);
	CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, pair) == 0);
	uint8_t hash[SESMAN_UDP_HASH_LEN];
	for (size_t x = 0; x < sizeof(hash); x++)
		hash[x] = (uint8_t)(x * 7 + 1);

	/* an offer taken: the session manager gets the hash and a working descriptor */
	Parent p = { .ctl = ctl[0], .fd = -1 };
	pthread_t t;
	CHECK(pthread_create(&t, NULL, parent, &p) == 0);
	const bool relayed = sesman_udp_offer(ctl[1], hash, pair[1], 2000);
	CHECK(pthread_join(t, NULL) == 0);
	CHECK(relayed);
	CHECK(p.rc == 1);
	CHECK(memcmp(p.hash, hash, sizeof(hash)) == 0);
	CHECK((fcntl(p.fd, F_GETFD) & FD_CLOEXEC) != 0);
	CHECK(write(pair[0], "dg", 2) == 2);
	char dg[4] = { 0 };
	CHECK(read(p.fd, dg, sizeof(dg)) == 2);
	close(p.fd);

	/* no answer in time: not relayed */
	CHECK(!sesman_udp_offer(ctl[1], hash, pair[1], 50));
	int fd = -1;
	uint8_t h[SESMAN_UDP_HASH_LEN];
	CHECK(sesman_udp_read_offer(ctl[0], h, &fd) == 1);
	close(fd);

	const int before = open_fds();
	/* 31 bytes, 33 bytes, no descriptor, two descriptors */
	CHECK(send_fds(ctl[1], hash, SESMAN_UDP_HASH_LEN - 1, pair[1], 1) == 0);
	CHECK(sesman_udp_read_offer(ctl[0], h, &fd) == -1);
	uint8_t longer[SESMAN_UDP_HASH_LEN + 8] = { 0 };
	CHECK(send_fds(ctl[1], longer, sizeof(longer), pair[1], 1) == 0);
	CHECK(sesman_udp_read_offer(ctl[0], h, &fd) == -1);
	CHECK(send_fds(ctl[1], hash, SESMAN_UDP_HASH_LEN, -1, 0) == 0);
	CHECK(sesman_udp_read_offer(ctl[0], h, &fd) == -1);
	CHECK(send_fds(ctl[1], hash, SESMAN_UDP_HASH_LEN, pair[1], 2) == 0);
	CHECK(sesman_udp_read_offer(ctl[0], h, &fd) == -1);
	CHECK(fd == -1);
	/* a stream socket is no relay end: refused, and closed */
	int stream[2];
	CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, stream) == 0);
	CHECK(send_fds(ctl[1], hash, SESMAN_UDP_HASH_LEN, stream[0], 1) == 0);
	CHECK(sesman_udp_read_offer(ctl[0], h, &fd) == -1);
	close(stream[0]);
	close(stream[1]);
	CHECK(open_fds() == before);

	/* the shadow server's end goes: 0 */
	close(ctl[1]);
	CHECK(sesman_udp_read_offer(ctl[0], h, &fd) == 0);
	close(ctl[0]);
	close(pair[0]);
	close(pair[1]);
	return 0;
}

int TestSesmanUdp(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	if (test_preamble() != 0)
		return -1;
	if (test_offer() != 0)
		return -1;
	if (test_claim() != 0)
		return -1;
	return 0;
}
