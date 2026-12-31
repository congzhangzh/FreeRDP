/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * RDP over QUIC: test what a browser may send on its request stream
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

/* The source file itself: what reads the request stream is static there. A program of its own, so
 * that the other tests keep the library's copy. */
// NOLINTNEXTLINE(bugprone-suspicious-include)
#include "../quic.c"

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "line %d: not so: %s\n", __LINE__, #cond); \
			return 1;                                                        \
		}                                                                    \
	} while (0)

int main(void)
{
	const uint8_t request[] = { 0x01, 0x03, 0x00, 0x00, 0xCF }; /* HEADERS: :method CONNECT */
	const uint8_t unknown[] = { 0x21, 0x01, 0x00 };             /* a frame nobody knows */
	quicEngine* engine = calloc(1, sizeof(*engine));
	rdpQuicConn* c = calloc(1, sizeof(*c));
	CHECK(engine && c);
	c->engine = engine;
	InitializeCriticalSection(&c->lock);
	c->readEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	CHECK(c->readEvent);

	/* in two pieces; its answer is one of our small streams' */
	CHECK((quic_wt_connect_data(c, request, 4, FALSE) == 0) && !c->wtAnswered);
	CHECK((quic_wt_connect_data(c, &request[4], 1, FALSE) == 0) && c->wtAnswered);
	CHECK((c->nside == 1) && !c->wtEnd && (c->wtReqLen == 0));
	/* what we don't know is skipped, as HTTP/3 wants it */
	CHECK((quic_wt_connect_data(c, unknown, sizeof(unknown), FALSE) == 0) && !c->wtEnd);
	/* a second request: no second answer, and the session is over */
	CHECK(quic_wt_connect_data(c, request, sizeof(request), FALSE) == 0);
	CHECK(c->wtEnd && c->rxFin && (c->nside == 1));

	(void)CloseHandle(c->readEvent);
	DeleteCriticalSection(&c->lock);
	free(c->wtReq);
	free(c);
	free(engine);
	return 0;
}
