/* The server's connection IDs and its stateless resets (quic_cid.h): no ID is forgotten before it
 * is retired; a reset only for an ID that can be ours, always shorter than its cause, and never
 * more of them than the limits. */

#include <stdio.h>
#include <string.h>

#include <winpr/crt.h>
#include <winpr/winsock.h>

#include <ngtcp2/ngtcp2_crypto.h>

#include "../quic_cid.h"

#define TEST(cond)                                                                \
	do                                                                            \
	{                                                                             \
		if (!(cond))                                                              \
		{                                                                         \
			(void)fprintf(stderr, "FAIL %s:%d: %s\n", __func__, __LINE__, #cond); \
			return FALSE;                                                         \
		}                                                                         \
	} while (0)

static ngtcp2_cid make_cid(uint8_t number)
{
	uint8_t data[QUIC_SCID_LEN] = { QUIC_SCID_FIRST, number };
	ngtcp2_cid cid;
	ngtcp2_cid_init(&cid, data, sizeof(data));
	return cid;
}

static BOOL no_id_is_forgotten_before_it_is_retired(void)
{
	quicCids ids = WINPR_C_ARRAY_INIT;
	for (uint8_t x = 0; x < QUIC_CIDS_MAX; x++)
	{
		const ngtcp2_cid cid = make_cid(x);
		TEST(quic_cids_add(&ids, &cid));
	}
	const ngtcp2_cid more = make_cid(QUIC_CIDS_MAX);
	TEST(!quic_cids_add(&ids, &more)); /* no room: it says so, the others stay */
	for (uint8_t x = 0; x < QUIC_CIDS_MAX; x++)
	{
		const ngtcp2_cid cid = make_cid(x);
		TEST(quic_cids_has(&ids, cid.data, cid.datalen));
		TEST(!quic_cids_has(&ids, cid.data, cid.datalen - 1));
	}

	const ngtcp2_cid retired = make_cid(5);
	quic_cids_remove(&ids, &retired);
	quic_cids_remove(&ids, &retired); /* once more changes nothing */
	TEST(quic_cids_add(&ids, &more));
	for (uint8_t x = 0; x <= QUIC_CIDS_MAX; x++)
	{
		const ngtcp2_cid cid = make_cid(x);
		TEST(quic_cids_has(&ids, cid.data, cid.datalen) == (x != 5));
	}
	return TRUE;
}

static struct sockaddr_in host(UINT32 number, UINT16 port)
{
	struct sockaddr_in addr = WINPR_C_ARRAY_INIT;
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(0xC0000200u + number); /* 192.0.2.0/24 */
	addr.sin_port = htons(port);
	return addr;
}

static const uint8_t key[QUIC_RESET_KEY_LEN] = { 1, 2, 3 };

static BOOL a_reset_is_ours_and_shorter_than_its_cause(void)
{
	uint8_t packet[1300];
	memset(packet, 0x55, sizeof(packet));
	packet[0] = 0x41;
	packet[1] = QUIC_SCID_FIRST;
	ngtcp2_cid cid;
	ngtcp2_cid_init(&cid, &packet[1], QUIC_SCID_LEN);
	uint8_t token[NGTCP2_STATELESS_RESET_TOKENLEN];
	TEST(ngtcp2_crypto_generate_stateless_reset_token(token, key, sizeof(key), &cid) == 0);

	const struct sockaddr_in from = host(1, 4000);
	const struct sockaddr* addr = (const struct sockaddr*)&from;
	uint8_t out[QUIC_RESET_MAX];
	UINT64 now = 0; /* a clock may start there */
	for (size_t length = 0; length <= sizeof(packet); length++, now += 1000)
	{
		quicResetLimit limit = WINPR_C_ARRAY_INIT;
		const size_t n = quic_reset_answer(&limit, key, addr, now, packet, length, out);
		if (length < 22)
			TEST(n == 0);
		else
		{
			TEST((n >= 21) && (n < length) && (n <= QUIC_RESET_MAX));
			TEST((out[0] & 0xC0) == 0x40); /* looks like any packet of a connection */
			TEST(memcmp(&out[n - sizeof(token)], token, sizeof(token)) == 0);
			/* a reset is no cause for another for ever: each is shorter */
		}
	}

	/* not an ID of ours, no short header, no QUIC: silence */
	quicResetLimit limit = WINPR_C_ARRAY_INIT;
	packet[1] = QUIC_SCID_FIRST + 1;
	TEST(quic_reset_answer(&limit, key, addr, now, packet, 100, out) == 0);
	packet[1] = QUIC_SCID_FIRST;
	packet[0] = 0xC1;
	TEST(quic_reset_answer(&limit, key, addr, now, packet, 1200, out) == 0);
	packet[0] = 0x01;
	TEST(quic_reset_answer(&limit, key, addr, now, packet, 100, out) == 0);
	/* and what gets silence uses up no limit */
	packet[0] = 0x41;
	TEST(quic_reset_answer(&limit, key, addr, now, packet, 100, out) > 0);
	return TRUE;
}

static BOOL resets_are_limited(void)
{
	uint8_t packet[40] = { 0x41, QUIC_SCID_FIRST };
	uint8_t out[QUIC_RESET_MAX];
	quicResetLimit limit = WINPR_C_ARRAY_INIT;

	/* one address, whatever its port: one a second */
	size_t answers = 0;
	for (UINT64 now = 0; now < 5000; now += 10)
	{
		const struct sockaddr_in from = host(1, (UINT16)(1000 + now));
		if (quic_reset_answer(&limit, key, (const struct sockaddr*)&from, now, packet,
		                      sizeof(packet), out) > 0)
			answers++;
	}
	TEST(answers == 5);

	/* many: no more than the limit in any second */
	UINT64 when[2000] = WINPR_C_ARRAY_INIT;
	answers = 0;
	for (UINT64 x = 0; x < 20000; x++) /* 4 a millisecond, 5 s */
	{
		const UINT64 now = 10000 + x / 4;
		const struct sockaddr_in from = host((UINT32)x, 1);
		if (quic_reset_answer(&limit, key, (const struct sockaddr*)&from, now, packet,
		                      sizeof(packet), out) > 0)
		{
			TEST(answers < ARRAYSIZE(when));
			when[answers++] = now;
		}
	}
	TEST(answers == 5 * QUIC_RESETS_PER_SECOND);
	for (size_t x = QUIC_RESETS_PER_SECOND; x < answers; x++)
		TEST(when[x] - when[x - QUIC_RESETS_PER_SECOND] >= 1000);

	/* IPv6 is counted too, and another family gets nothing */
	struct sockaddr_in6 six = WINPR_C_ARRAY_INIT;
	six.sin6_family = AF_INET6;
	six.sin6_addr.s6_addr[15] = 1;
	const struct sockaddr* addr = (const struct sockaddr*)&six;
	TEST(quic_reset_answer(&limit, key, addr, 90000, packet, sizeof(packet), out) > 0);
	TEST(quic_reset_answer(&limit, key, addr, 90001, packet, sizeof(packet), out) == 0);
	const struct sockaddr none = WINPR_C_ARRAY_INIT;
	TEST(quic_reset_answer(&limit, key, &none, 90002, packet, sizeof(packet), out) == 0);
	return TRUE;
}

int TestQuicCid(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);
	if (!no_id_is_forgotten_before_it_is_retired() ||
	    !a_reset_is_ours_and_shorter_than_its_cause() || !resets_are_limited())
		return -1;
	return 0;
}
