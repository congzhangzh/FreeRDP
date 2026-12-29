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

#ifndef FREERDP_SESSION_HUB_OFFER_H
#define FREERDP_SESSION_HUB_OFFER_H

#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>

/* Before two devices speak without the hub each tells the other where it can be reached: its own
 * addresses, and the one under which the hub sees it. They say it through the seal (hub_seal.h):
 * the hub introduces them and learns no address that it doesn't know already.
 *
 * Then both knock at all the other's places at once: a router lets in what answers something that
 * went out. A knock shows a secret from the other's offer, so nobody else gets an answer. It only
 * finds the way: who is there is shown by the keys, in the line that follows. */

#define HUB_PLACES 24
#define HUB_KNOCK_SECRET 16
#define HUB_KNOCK (1 + HUB_KNOCK_SECRET)
#define HUB_OFFER_TEXT 2048

typedef struct
{
	struct sockaddr_storage address;
	int tcp;
} hubPlace;

typedef struct
{
	uint8_t secret[HUB_KNOCK_SECRET]; /* who knocks here has to show it */
	int tcp;                          /* no UDP: its line to the hub is on TCP */
	hubPlace places[HUB_PLACES];
	size_t count;
} hubOffer;

socklen_t hub_address_len(const struct sockaddr_storage* address);
int hub_address_same(const struct sockaddr_storage* a, const struct sockaddr_storage* b);
/** IPv4 inside IPv6 (::ffff:192.0.2.1) as the IPv4 it is. */
void hub_address_plain(struct sockaddr_storage* address);
/** "192.0.2.1 3395". @return 0, or -1 */
int hub_address_read(const char* host, const char* port, struct sockaddr_storage* address);
int hub_address_write(const struct sockaddr_storage* address, char* out, size_t size);

/** No place twice, and none that can't be another computer's (loopback, multicast, link-local).
 * @return 0, or -1: not taken */
int hub_offer_add(hubOffer* offer, const struct sockaddr_storage* address, int tcp);
/** The addresses of this computer's own networks, with this port. */
void hub_offer_own(hubOffer* offer, uint16_t port, int tcp);

/** Lines of text; the last one is "end". @return the length, or 0: no room */
size_t hub_offer_write(const hubOffer* offer, char* out, size_t size);
/** @return 0, or -1: this is no offer. A place that hub_offer_add() doesn't take is left out. */
int hub_offer_read(hubOffer* offer, const char* text);

/** answer: to a knock; else a knock */
void hub_knock_write(uint8_t out[HUB_KNOCK], int answer, const uint8_t secret[HUB_KNOCK_SECRET]);
/** @return 0: none, or not with this secret; 1: somebody knocks; 2: our knock is answered */
int hub_knock_read(const uint8_t* data, size_t len, const uint8_t secret[HUB_KNOCK_SECRET]);

#endif /* FREERDP_SESSION_HUB_OFFER_H */
