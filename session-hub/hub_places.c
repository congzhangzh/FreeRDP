/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: who may wait at the door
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

#include <netinet/in.h>
#include <string.h>

#include "hub_places.h"

int hub_same_host(const struct sockaddr* a, const struct sockaddr* b)
{
	if (a->sa_family != b->sa_family)
		return 0;
	if (a->sa_family == AF_INET)
		return ((const struct sockaddr_in*)a)->sin_addr.s_addr ==
		       ((const struct sockaddr_in*)b)->sin_addr.s_addr;
	if (a->sa_family != AF_INET6)
		return 0;
	const struct in6_addr* x = &((const struct sockaddr_in6*)a)->sin6_addr;
	const struct in6_addr* y = &((const struct sockaddr_in6*)b)->sin6_addr;
	/* IPv4 inside IPv6 (::ffff:192.0.2.1): there the first 64 bits are the same for everybody */
	const size_t len = IN6_IS_ADDR_V4MAPPED(x) || IN6_IS_ADDR_V4MAPPED(y) ? sizeof(*x) : 8;
	return memcmp(x, y, len) == 0;
}

void hub_waiting_add(hubWaiting* waiting, const struct sockaddr* line, int listed,
                     const struct sockaddr* from)
{
	if (hub_same_host(line, from))
		waiting->one++;
	if (!listed)
		waiting->all++;
}

int hub_waiting_room(const hubWaiting* waiting)
{
	return (waiting->one < HUB_WAITING_ONE) && (waiting->all < HUB_WAITING);
}
