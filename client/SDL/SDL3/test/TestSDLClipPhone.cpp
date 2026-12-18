/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: what is new on an iPhone's clipboard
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
#include <cstdio>

#include "../sdl_clip_phone.hpp"

#define CHECK(x)                                                  \
	do                                                            \
	{                                                             \
		if (!(x))                                                 \
		{                                                         \
			(void)fprintf(stderr, "line %d: %s\n", __LINE__, #x); \
			return 1;                                             \
		}                                                         \
	} while (0)

/* text copied in another app: told once, at the return to the app */
static int copiedOnThePhone()
{
	PhoneClipboard clip;
	CHECK(!clip.ours(0));
	CHECK(clip.tell(7, false, true)); /* connected: the first list, with nothing to offer */
	CHECK(!clip.tell(7, false, false));
	CHECK(clip.tell(8, true, false));
	CHECK(!clip.ours(8));
	CHECK(!clip.tell(8, true, false)); /* away and back, nothing copied */
	CHECK(clip.tell(9, true, false));  /* copied again */
	return 0;
}

/* what the server copied never goes back to it */
static int copiedOnTheServer()
{
	PhoneClipboard clip;
	CHECK(clip.tell(3, true, true)); /* copied before the connection: in its first list */
	clip.setByUs(4);
	CHECK(clip.ours(4));
	CHECK(!clip.tell(4, true, false));
	/* then a copy on the phone: it isn't the server's any more */
	CHECK(!clip.ours(5));
	CHECK(clip.tell(5, true, false));
	/* and the server's again */
	clip.setByUs(6);
	CHECK(!clip.tell(6, true, false));
	return 0;
}

/* a picture can't be sent: the server keeps its own clipboard, a text after it is told */
static int copiedPicture()
{
	PhoneClipboard clip;
	CHECK(clip.tell(1, true, true));
	CHECK(!clip.tell(2, false, false));
	CHECK(!clip.ours(2));
	CHECK(clip.tell(3, true, false));
	return 0;
}

/* a new connection gets a list even when the last one was told of the same copy */
static int connectedAgain()
{
	PhoneClipboard clip;
	CHECK(clip.tell(1, true, true));
	CHECK(clip.tell(2, true, false));
	CHECK(clip.tell(2, true, true));
	clip.setByUs(3);
	CHECK(clip.ours(3));
	CHECK(clip.tell(3, true, true));
	return 0;
}

int main()
{
	const int rc = copiedOnThePhone() + copiedOnTheServer() + copiedPicture() + connectedAgain();
	if (rc == 0)
		(void)printf("[TestSDLClipPhone] all checks passed\n");
	return rc;
}
