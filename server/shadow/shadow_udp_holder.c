/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Who holds a UDP port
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

#include <stdio.h>
#include <string.h>

#include "shadow_udp_holder.h"

#if defined(__linux__)
#include <dirent.h>
#include <pwd.h>
#include <stdlib.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>

/* the process with "socket:[<inode>]" among its open files: 0 when none this user may read */
static long udp_holder_pid(unsigned long inode)
{
	char want[48];
	(void)snprintf(want, sizeof(want), "socket:[%lu]", inode);
	DIR* proc = opendir("/proc");
	if (!proc)
		return 0;
	long found = 0;
	for (struct dirent* p = readdir(proc); p && !found; p = readdir(proc))
	{
		char* end = nullptr;
		const long pid = strtol(p->d_name, &end, 10);
		if ((pid <= 0) || !end || (*end != '\0'))
			continue;
		char dir[64];
		(void)snprintf(dir, sizeof(dir), "/proc/%ld/fd", pid);
		DIR* fds = opendir(dir);
		if (!fds)
			continue; /* another user's: not ours to read */
		for (struct dirent* f = readdir(fds); f; f = readdir(fds))
		{
			char path[128];
			char link[64];
			(void)snprintf(path, sizeof(path), "%s/%s", dir, f->d_name);
			const ssize_t n = readlink(path, link, sizeof(link) - 1);
			if (n <= 0)
				continue;
			link[n] = '\0';
			if (strcmp(link, want) == 0)
			{
				found = pid;
				break;
			}
		}
		(void)closedir(fds);
	}
	(void)closedir(proc);
	return found;
}

/* /proc/net/udp's local address: the kernel prints each 32-bit word of it in host order */
static BOOL udp_holder_address(const char* hex, int family, char* out, size_t size)
{
	BYTE raw[16] = { 0 };
	const size_t words = (family == AF_INET) ? 1 : 4;
	if (strlen(hex) != words * 8)
		return FALSE;
	for (size_t x = 0; x < words; x++)
	{
		char word[9] = { 0 };
		memcpy(word, hex + x * 8, 8);
		const UINT32 value = (UINT32)strtoul(word, nullptr, 16);
		memcpy(raw + x * 4, &value, sizeof(value));
	}
	char text[INET6_ADDRSTRLEN] = { 0 };
	if (!inet_ntop(family, raw, text, sizeof(text)))
		return FALSE;
	(void)snprintf(out, size, (family == AF_INET6) ? "[%s]" : "%s", text);
	return TRUE;
}

BOOL shadow_udp_port_holder(UINT16 port, char* out, size_t size)
{
	if (!out || (size == 0))
		return FALSE;
	out[0] = '\0';
	const struct
	{
		const char* path;
		int family;
	} tables[] = { { "/proc/net/udp", AF_INET }, { "/proc/net/udp6", AF_INET6 } };

	size_t used = 0;
	BOOL any = FALSE;
	for (size_t t = 0; t < ARRAYSIZE(tables); t++)
	{
		FILE* fp = fopen(tables[t].path, "r");
		if (!fp)
			continue;
		char line[512];
		(void)fgets(line, sizeof(line), fp); /* the header */
		while (fgets(line, sizeof(line), fp))
		{
			char hex[40] = { 0 };
			unsigned localPort = 0;
			unsigned uid = 0;
			unsigned long inode = 0;
			/* sl local rem st tx:rx tr:when retrnsmt uid timeout inode */
			if ((sscanf(line, " %*u: %39[0-9A-Fa-f]:%x %*s %*s %*s %*s %*s %u %*d %lu", hex,
			            &localPort, &uid, &inode) != 4) ||
			    (localPort != port))
				continue;

			char address[INET6_ADDRSTRLEN + 2] = { 0 };
			if (!udp_holder_address(hex, tables[t].family, address, sizeof(address)))
				(void)snprintf(address, sizeof(address), "?");

			char user[64] = { 0 };
			struct passwd pwd = { 0 };
			struct passwd* pw = nullptr;
			char buf[1024];
			if ((getpwuid_r((uid_t)uid, &pwd, buf, sizeof(buf), &pw) == 0) && pw && pw->pw_name)
				(void)snprintf(user, sizeof(user), "%s", pw->pw_name);
			else
				(void)snprintf(user, sizeof(user), "uid %u", uid);

			char entry[256];
			const long pid = inode ? udp_holder_pid(inode) : 0;
			if (pid > 0)
			{
				char comm[32] = { 0 };
				char commPath[64];
				(void)snprintf(commPath, sizeof(commPath), "/proc/%ld/comm", pid);
				FILE* cf = fopen(commPath, "r");
				if (cf)
				{
					if (fgets(comm, sizeof(comm), cf))
						comm[strcspn(comm, "\n")] = '\0';
					(void)fclose(cf);
				}
				(void)snprintf(entry, sizeof(entry), "pid %ld (%s, user %s) on %s:%u", pid,
				               comm[0] ? comm : "?", user, address, localPort);
			}
			else
				(void)snprintf(entry, sizeof(entry), "a process of user %s on %s:%u", user, address,
				               localPort);

			const int n = snprintf(out + used, size - used, "%s%s", any ? "; " : "", entry);
			if ((n > 0) && ((size_t)n < size - used))
				used += (size_t)n;
			any = TRUE;
		}
		(void)fclose(fp);
	}
	return any;
}
#else
BOOL shadow_udp_port_holder(UINT16 port, char* out, size_t size)
{
	WINPR_UNUSED(port);
	if (out && (size > 0))
		out[0] = '\0';
	return FALSE;
}
#endif
