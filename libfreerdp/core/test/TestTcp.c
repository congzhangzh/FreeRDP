/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * TCP connection tests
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

#include <winpr/winsock.h>

#include "../tcp.h"

/* A BIO that takes nothing while it is blocked, like the socket of a peer that does not read. */
typedef struct
{
	BOOL blocked;
	size_t written;
} tcp_test_sink;

static int tcp_test_bio_create(BIO* bio)
{
	BIO_set_init(bio, 1);
	return 1;
}

static int tcp_test_bio_write(BIO* bio, const char* buf, int len)
{
	tcp_test_sink* sink = (tcp_test_sink*)BIO_get_data(bio);

	BIO_clear_retry_flags(bio);
	if (!sink || !buf || (len < 0))
		return -1;

	if (sink->blocked)
	{
		BIO_set_retry_write(bio);
		return -1;
	}

	sink->written += (size_t)len;
	return len;
}

static long tcp_test_bio_ctrl(WINPR_ATTR_UNUSED BIO* bio, int cmd, WINPR_ATTR_UNUSED long larg,
                              WINPR_ATTR_UNUSED void* parg)
{
	return (cmd == BIO_CTRL_FLUSH) ? 1 : 0;
}

WINPR_ATTR_NODISCARD
static BIO* tcp_test_buffered_bio(const BIO_METHOD* method, tcp_test_sink* sink)
{
	BIO* sinkBio = BIO_new(method);
	BIO* bio = BIO_new(BIO_s_buffered_socket());
	if (!sinkBio || !bio)
	{
		BIO_free(sinkBio);
		BIO_free(bio);
		return nullptr;
	}

	BIO_set_data(sinkBio, sink);
	return BIO_push(bio, sinkBio);
}

/* Writes up to count chunks of size bytes, returns how many of them the BIO took. */
WINPR_ATTR_NODISCARD
static size_t tcp_test_write(BIO* bio, size_t size, size_t count)
{
	const char data[16384] = WINPR_C_ARRAY_INIT;
	const int len = WINPR_ASSERTING_INT_CAST(int, size);

	WINPR_ASSERT(size <= sizeof(data));
	for (size_t x = 0; x < count; x++)
	{
		if (BIO_write(bio, data, len) != len)
			return x;
	}
	return count;
}

/* The output nobody waits for, the replies written while reading (see BIO_set_replying), must
 * not pile up in the buffered socket BIO for a peer that does not read. */
static BOOL test_buffered_reply_limit(void)
{
	BOOL rc = FALSE;
	const size_t replySize = 27; /* a TLS 1.3 KeyUpdate record */
	const size_t maxReplies = 4ull * 1024ull * 1024ull / replySize;
	tcp_test_sink sink = WINPR_C_ARRAY_INIT;
	BIO* bio = nullptr;
	BIO_METHOD* method = BIO_meth_new(BIO_TYPE_START, "tcp-test-sink");

	if (!method)
		return FALSE;
	BIO_meth_set_write(method, tcp_test_bio_write);
	BIO_meth_set_ctrl(method, tcp_test_bio_ctrl);
	BIO_meth_set_create(method, tcp_test_bio_create);

	bio = tcp_test_buffered_bio(method, &sink);
	if (!bio)
		goto out;

	/* the writers of PDUs see to the buffer themselves: what they write is taken */
	sink.blocked = TRUE;
	if (tcp_test_write(bio, 16384, 64) != 64)
	{
		(void)fprintf(stderr, "a write to a blocked peer was not buffered\n");
		goto out;
	}

	/* some replies on top of that are no error, but they are bounded */
	(void)BIO_set_replying(bio, TRUE);
	{
		const size_t replies = tcp_test_write(bio, replySize, maxReplies);
		if (replies < 16)
		{
			(void)fprintf(stderr, "only %" PRIuz " replies were buffered\n", replies);
			goto out;
		}
		if ((replies >= maxReplies) || BIO_should_retry(bio))
		{
			(void)fprintf(stderr, "%" PRIuz " replies were buffered for a blocked peer\n", replies);
			goto out;
		}
	}
	if (sink.written != 0)
	{
		(void)fprintf(stderr, "the blocked peer was written to\n");
		goto out;
	}

	/* a peer that reads gets any number of replies, also after it was blocked for a while */
	BIO_free_all(bio);
	sink.written = 0;
	bio = tcp_test_buffered_bio(method, &sink);
	if (!bio)
		goto out;

	(void)BIO_set_replying(bio, TRUE);
	if (tcp_test_write(bio, replySize, 16) != 16)
		goto out;
	sink.blocked = FALSE;
	if ((tcp_test_write(bio, replySize, maxReplies) != maxReplies) ||
	    (sink.written != (16 + maxReplies) * replySize))
	{
		(void)fprintf(stderr, "replies to a peer that reads failed or were lost\n");
		goto out;
	}

	/* without the mark nothing is bounded */
	sink.blocked = TRUE;
	(void)BIO_set_replying(bio, FALSE);
	if (tcp_test_write(bio, replySize, maxReplies) != maxReplies)
	{
		(void)fprintf(stderr, "a write that is no reply failed\n");
		goto out;
	}

	rc = TRUE;

out:
	BIO_free_all(bio);
	BIO_meth_free(method);
	return rc;
}

int TestTcp(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	WSADATA wsaData = WINPR_C_ARRAY_INIT;
	if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0)
	{
		(void)fprintf(stderr, "WSAStartup failed\n");
		return -1;
	}

	const BOOL rc = test_buffered_reply_limit();
	(void)WSACleanup();
	return rc ? 0 : -1;
}
