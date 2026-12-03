/* Who holds a UDP port (shadow_udp_holder.c), for the WARN when the QUIC socket cannot be bound:
 * a socket of this process is found with its pid, address and port; a port nobody holds is not. */

#include <stdio.h>
#include <string.h>

#include <winpr/wtypes.h>

#include "../shadow_udp_holder.h"

#if defined(__linux__)
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

static int udp_socket(struct sockaddr_in* sin)
{
	const int fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (fd < 0)
		return -1;
	memset(sin, 0, sizeof(*sin));
	sin->sin_family = AF_INET;
	sin->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	socklen_t len = sizeof(*sin);
	if ((bind(fd, (struct sockaddr*)sin, sizeof(*sin)) != 0) ||
	    (getsockname(fd, (struct sockaddr*)sin, &len) != 0))
	{
		(void)close(fd);
		return -1;
	}
	return fd;
}
#endif

int TestShadowUdpHolder(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
#if defined(__linux__)
	struct sockaddr_in sin;
	const int fd = udp_socket(&sin);
	if (fd < 0)
	{
		printf("no UDP socket on 127.0.0.1: skipped\n");
		return 0;
	}
	const UINT16 port = ntohs(sin.sin_port);
	char out[512];
	char want[96];
	(void)snprintf(want, sizeof(want), "pid %ld (", (long)getpid());
	char where[64];
	(void)snprintf(where, sizeof(where), "on 127.0.0.1:%u", port);
	const BOOL held = shadow_udp_port_holder(port, out, sizeof(out));
	(void)close(fd);
	printf("held: %s\n", out);
	if (!held || !strstr(out, want) || !strstr(out, where))
	{
		printf("FAIL: port %u held by this process, got '%s'\n", port, out);
		return -1;
	}

	/* the same port, closed: nobody holds it (unless another took it at once: then by another pid)
	 */
	char after[512];
	if (shadow_udp_port_holder(port, after, sizeof(after)) && strstr(after, want))
	{
		printf("FAIL: port %u closed, still named: '%s'\n", port, after);
		return -1;
	}
#endif
	return 0;
}
