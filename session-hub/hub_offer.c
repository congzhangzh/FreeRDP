/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: where a device can be reached, for a line without the hub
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

#if defined(_WIN32)
#include "hub_os.h"
#include <iphlpapi.h>
#else
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/crypto.h>

#include "hub_offer.h"

#define OWN_PLACES 4 /* of each family */

/* No packet of QUIC begins so: its second bit is always set (RFC 9000, 17) */
#define KNOCK 0x01
#define KNOCK_ANSWER 0x02

socklen_t hub_address_len(const struct sockaddr_storage* address)
{
	return address->ss_family == AF_INET ? sizeof(struct sockaddr_in) : sizeof(struct sockaddr_in6);
}

int hub_address_same(const struct sockaddr_storage* a, const struct sockaddr_storage* b)
{
	if (a->ss_family != b->ss_family)
		return 0;
	if (a->ss_family == AF_INET)
	{
		const struct sockaddr_in* x = (const struct sockaddr_in*)a;
		const struct sockaddr_in* y = (const struct sockaddr_in*)b;
		return (x->sin_port == y->sin_port) && (x->sin_addr.s_addr == y->sin_addr.s_addr);
	}
	const struct sockaddr_in6* x = (const struct sockaddr_in6*)a;
	const struct sockaddr_in6* y = (const struct sockaddr_in6*)b;
	return (x->sin6_port == y->sin6_port) &&
	       (memcmp(&x->sin6_addr, &y->sin6_addr, sizeof(x->sin6_addr)) == 0);
}

void hub_address_plain(struct sockaddr_storage* address)
{
	const struct sockaddr_in6 six = *(const struct sockaddr_in6*)address;
	if ((address->ss_family != AF_INET6) || !IN6_IS_ADDR_V4MAPPED(&six.sin6_addr))
		return;
	struct sockaddr_in four = { .sin_family = AF_INET, .sin_port = six.sin6_port };
	memcpy(&four.sin_addr, &six.sin6_addr.s6_addr[12], sizeof(four.sin_addr));
	memset(address, 0, sizeof(*address));
	memcpy(address, &four, sizeof(four));
}

int hub_address_read(const char* host, const char* port, struct sockaddr_storage* address)
{
	const struct addrinfo hints = { .ai_family = AF_UNSPEC,
		                            .ai_socktype = SOCK_DGRAM,
		                            .ai_flags = AI_NUMERICHOST | AI_NUMERICSERV };
	struct addrinfo* found = NULL;
	if (getaddrinfo(host, port, &hints, &found) != 0)
		return -1;
	memset(address, 0, sizeof(*address));
	memcpy(address, found->ai_addr, found->ai_addrlen);
	freeaddrinfo(found);
	return 0;
}

int hub_address_write(const struct sockaddr_storage* address, char* out, size_t size)
{
	char host[INET6_ADDRSTRLEN] = "";
	const int four = address->ss_family == AF_INET;
	const void* at = four ? (const void*)&((const struct sockaddr_in*)address)->sin_addr
	                      : (const void*)&((const struct sockaddr_in6*)address)->sin6_addr;
	const uint16_t port = four ? ((const struct sockaddr_in*)address)->sin_port
	                           : ((const struct sockaddr_in6*)address)->sin6_port;
	if (!inet_ntop(address->ss_family, at, host, sizeof(host)))
		return -1;
	const int n = snprintf(out, size, "%s %u", host, (unsigned)ntohs(port));
	return (n > 0) && ((size_t)n < size) ? 0 : -1;
}

/* can this be another computer's? */
static int offer_fits(const struct sockaddr_storage* address)
{
	if (address->ss_family == AF_INET)
	{
		const struct sockaddr_in* four = (const struct sockaddr_in*)address;
		const uint32_t at = ntohl(four->sin_addr.s_addr);
		return (four->sin_port != 0) && ((at >> 24) != 0) && ((at >> 24) != 127) &&
		       ((at >> 16) != 0xa9fe) && ((at >> 24) < 224);
	}
	if (address->ss_family != AF_INET6)
		return 0;
	const struct sockaddr_in6* six = (const struct sockaddr_in6*)address;
	const struct in6_addr* at = &six->sin6_addr;
	return (six->sin6_port != 0) && !IN6_IS_ADDR_UNSPECIFIED(at) && !IN6_IS_ADDR_LOOPBACK(at) &&
	       !IN6_IS_ADDR_LINKLOCAL(at) && !IN6_IS_ADDR_MULTICAST(at) && !IN6_IS_ADDR_V4COMPAT(at);
}

int hub_offer_add(hubOffer* offer, const struct sockaddr_storage* address, int tcp)
{
	struct sockaddr_storage plain = *address;
	hub_address_plain(&plain);
	if (!offer_fits(&plain))
		return -1;
	for (size_t x = 0; x < offer->count; x++)
	{
		if ((offer->places[x].tcp == tcp) && hub_address_same(&offer->places[x].address, &plain))
			return 0;
	}
	if (offer->count == HUB_PLACES)
		return -1;
	offer->places[offer->count++] = (hubPlace){ .address = plain, .tcp = tcp };
	return 0;
}

static void offer_own_one(hubOffer* offer, const struct sockaddr* own, uint16_t port, int tcp,
                          int taken[2])
{
	struct sockaddr_storage address = { 0 };
	const int six = own->sa_family == AF_INET6;
	if ((!six && (own->sa_family != AF_INET)) || (taken[six] == OWN_PLACES))
		return;
	memcpy(&address, own, six ? sizeof(struct sockaddr_in6) : sizeof(struct sockaddr_in));
	if (six)
		((struct sockaddr_in6*)&address)->sin6_port = htons(port);
	else
		((struct sockaddr_in*)&address)->sin_port = htons(port);
	taken[six] += hub_offer_add(offer, &address, tcp) == 0;
}

#if defined(_WIN32)
void hub_offer_own(hubOffer* offer, uint16_t port, int tcp)
{
	const ULONG no = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER |
	                 GAA_FLAG_SKIP_FRIENDLY_NAME;
	ULONG size = 64 * 1024;
	int taken[2] = { 0 };
	IP_ADAPTER_ADDRESSES* all = malloc(size);
	if (all && (GetAdaptersAddresses(AF_UNSPEC, no, NULL, all, &size) == ERROR_BUFFER_OVERFLOW))
	{
		free(all);
		all = malloc(size);
	}
	if (!all || (GetAdaptersAddresses(AF_UNSPEC, no, NULL, all, &size) != NO_ERROR))
	{
		free(all);
		return;
	}
	for (const IP_ADAPTER_ADDRESSES* at = all; at; at = at->Next)
	{
		if ((at->OperStatus != IfOperStatusUp) || (at->IfType == IF_TYPE_SOFTWARE_LOOPBACK))
			continue;
		for (const IP_ADAPTER_UNICAST_ADDRESS* one = at->FirstUnicastAddress; one; one = one->Next)
			offer_own_one(offer, one->Address.lpSockaddr, port, tcp, taken);
	}
	free(all);
}
#else
void hub_offer_own(hubOffer* offer, uint16_t port, int tcp)
{
	struct ifaddrs* all = NULL;
	int taken[2] = { 0 };
	if (getifaddrs(&all) != 0)
		return;
	for (const struct ifaddrs* at = all; at; at = at->ifa_next)
	{
		if (at->ifa_addr && (at->ifa_flags & IFF_UP) && !(at->ifa_flags & IFF_LOOPBACK))
			offer_own_one(offer, at->ifa_addr, port, tcp, taken);
	}
	freeifaddrs(all);
}
#endif

size_t hub_offer_write(const hubOffer* offer, char* out, size_t size)
{
	char secret[2 * HUB_KNOCK_SECRET + 1] = "";
	for (size_t x = 0; x < HUB_KNOCK_SECRET; x++)
		(void)snprintf(&secret[2 * x], 3, "%02x", offer->secret[x]);
	int n = snprintf(out, size, "way 1 %s %s\n", secret, offer->tcp ? "tcp" : "udp");
	OPENSSL_cleanse(secret, sizeof(secret));
	for (size_t x = 0; (x < offer->count) && (n > 0) && ((size_t)n < size); x++)
	{
		char at[INET6_ADDRSTRLEN + 8];
		if (hub_address_write(&offer->places[x].address, at, sizeof(at)) != 0)
			return 0;
		n += snprintf(&out[n], size - (size_t)n, "at %s %s\n", offer->places[x].tcp ? "tcp" : "udp",
		              at);
	}
	if ((n <= 0) || ((size_t)n >= size))
		return 0;
	n += snprintf(&out[n], size - (size_t)n, "end\n");
	return (size_t)n < size ? (size_t)n : 0;
}

/* "udp" or "tcp". @return 0, 1, or -1: neither */
static int offer_kind(const char* word)
{
	return strcmp(word, "tcp") == 0 ? 1 : strcmp(word, "udp") == 0 ? 0 : -1;
}

int hub_offer_read(hubOffer* offer, const char* text)
{
	char secret[2 * HUB_KNOCK_SECRET + 1] = "";
	char kind[4] = "";
	memset(offer, 0, sizeof(*offer));
	if ((sscanf(text, "way 1 %32[0-9a-f] %3s", secret, kind) != 2) ||
	    (strlen(secret) != 2 * HUB_KNOCK_SECRET) || (offer_kind(kind) < 0))
		return -1;
	offer->tcp = offer_kind(kind);
	for (size_t x = 0; x < HUB_KNOCK_SECRET; x++)
	{
		const char two[3] = { secret[2 * x], secret[2 * x + 1], '\0' };
		offer->secret[x] = (uint8_t)strtoul(two, NULL, 16);
	}
	OPENSSL_cleanse(secret, sizeof(secret));
	while ((text = strchr(text, '\n')))
	{
		char host[INET6_ADDRSTRLEN];
		char port[6];
		struct sockaddr_storage address;
		text++;
		if (strcmp(text, "end\n") == 0)
			return 0;
		if ((sscanf(text, "at %3s %45s %5s", kind, host, port) != 3) || (offer_kind(kind) < 0) ||
		    (hub_address_read(host, port, &address) != 0))
			return -1;
		(void)hub_offer_add(offer, &address, offer_kind(kind));
	}
	return -1;
}

void hub_knock_write(uint8_t out[HUB_KNOCK], int answer, const uint8_t secret[HUB_KNOCK_SECRET])
{
	out[0] = answer ? KNOCK_ANSWER : KNOCK;
	memcpy(&out[1], secret, HUB_KNOCK_SECRET);
}

int hub_knock_read(const uint8_t* data, size_t len, const uint8_t secret[HUB_KNOCK_SECRET])
{
	if ((len != HUB_KNOCK) || ((data[0] != KNOCK) && (data[0] != KNOCK_ANSWER)) ||
	    (CRYPTO_memcmp(&data[1], secret, HUB_KNOCK_SECRET) != 0))
		return 0;
	return data[0] == KNOCK ? 1 : 2;
}
