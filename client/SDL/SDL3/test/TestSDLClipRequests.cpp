/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the clipboard requests the server has not answered yet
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
#include <string>
#include <tuple>

#include "../sdl_clip_requests.hpp"

#define CHECK(x)                                                  \
	do                                                            \
	{                                                             \
		if (!(x))                                                 \
		{                                                         \
			(void)fprintf(stderr, "line %d: %s\n", __LINE__, #x); \
			return 1;                                             \
		}                                                         \
	} while (0)

/* as the client's ClipRequest: can be copied, not assigned */
struct TestRequest
{
	TestRequest(const char* kind) : mime(kind)
	{
	}
	TestRequest(const TestRequest&) = default;
	TestRequest& operator=(const TestRequest&) = delete;

	bool operator==(const char* kind) const
	{
		return mime == kind;
	}

	std::string mime;
};

int main()
{
	using Answer = ClipRequestQueue<TestRequest>::Answer;
	ClipRequestQueue<TestRequest> queue;

	/* nothing asked: an answer belongs to nobody */
	CHECK(queue.empty());
	CHECK(queue.answered(1000) == Answer::Awaited);

	/* the usual way */
	std::ignore = queue.push("text");
	CHECK(queue.answered(1000) == Answer::Awaited);
	CHECK(queue.front() == "text");
	queue.pop();
	CHECK(queue.empty());

	/* the picture's wait ends, text is asked: the picture's answer is not the text's */
	const auto picture = queue.push("picture");
	queue.giveUp(picture, 900);
	std::ignore = queue.push("text");
	CHECK(queue.answered(1000) == Answer::Late);
	CHECK(queue.front() == "picture"); /* kept for the next paste */
	queue.pop();
	CHECK(queue.answered(1000) == Answer::Awaited);
	CHECK(queue.front() == "text");
	queue.pop();
	CHECK(queue.empty());

	/* pasted again while the picture is on its way: the same request, its answer is used */
	{
		const auto isPicture = [](const TestRequest& r) { return r == "picture"; };
		CHECK(queue.revive(isPicture) == 0);
		const auto first = queue.push("picture");
		CHECK(queue.revive(isPicture) == first); /* somebody waits for it: wait with them */
		queue.giveUp(first, 900);
		CHECK(queue.revive([](const TestRequest& r) { return r == "text"; }) == 0);
		CHECK(queue.revive(isPicture) == first);
		CHECK(queue.answered(1000) == Answer::Awaited);
		CHECK(queue.front() == "picture");

		/* not the picture of an older offer */
		queue.giveUp(first, 900);
		queue.newOffer();
		CHECK(queue.revive(isPicture) == 0);
		CHECK(queue.answered(1000) == Answer::Stale);
		CHECK(queue.empty());
	}

	/* a picture wanted as BMP and as PNG: one request, one answer for both */
	{
		const auto isPicture = [](const std::string& type) { return type.rfind("image/", 0) == 0; };
		struct Typed
		{
			Typed(int id, const char* type) : format(id), types(type)
			{
			}
			int format;
			ClipRequestTypes types;
		};
		ClipRequestQueue<Typed> typed;
		const auto ask = [&typed, &isPicture](int format, const char* type)
		{
			const auto there = typed.revive(
			    [format, type, &isPicture](Typed& request)
			    { return (request.format == format) && request.types.serves(type, isPicture); });
			return (there != 0) ? there : typed.push({ format, type });
		};
		const auto bmp = ask(8, "image/bmp");
		CHECK(ask(8, "image/png") == bmp);
		CHECK(ask(8, "image/png") == bmp);
		CHECK(ask(8, "image/bmp") == bmp);
		CHECK(typed.front().types.all() == (std::vector<std::string>{ "image/bmp", "image/png" }));
		CHECK(typed.front().types.first() == "image/bmp");

		/* another format of the server, text and files: requests of their own */
		const auto other = ask(17, "image/png");
		CHECK(other != bmp);
		const auto text = ask(13, "text/plain");
		CHECK(ask(13, "text/plain") == text);
		const auto utf8 = ask(13, "text/plain;charset=utf-8");
		CHECK(utf8 != text);
		CHECK(ask(13, "image/png") != text);

		/* a failed answer is everybody's, and nothing of it is kept: the next one asks again */
		CHECK(typed.answered(1000) == ClipRequestQueue<Typed>::Answer::Awaited);
		typed.finish(false);
		CHECK(typed.result(bmp) == false);
		const auto again = ask(8, "image/png");
		CHECK(again != bmp);

		/* the server has something newer: its PNG does not wait for the older picture */
		typed.newOffer();
		CHECK(ask(8, "image/bmp") != again);
	}

	/* two pastes wait, the later one looks first: each gets its own answer */
	{
		const auto text = queue.push("text");
		const auto image = queue.push("picture");
		CHECK(!queue.result(text) && !queue.result(image));
		CHECK(queue.answered(1000) == Answer::Awaited);
		queue.finish(true);
		CHECK(!queue.result(image));
		CHECK(queue.result(text) == true);
		CHECK(queue.answered(1000) == Answer::Awaited);
		queue.finish(false);
		CHECK(queue.result(image) == false);
		CHECK(queue.result(text) == true);
		CHECK(queue.empty());

		/* one of the two who wait for the same gives up: the other still gets it */
		const auto both = queue.push("picture");
		queue.giveUp(both, 900);
		CHECK(queue.answered(1000) == Answer::Late);
		queue.finish(true);
		CHECK(queue.result(both) == true);

		/* not after a newer offer or on a new connection */
		queue.newOffer();
		CHECK(!queue.result(both));
		const auto last = queue.push("text");
		queue.finish(true);
		CHECK(queue.result(last) == true);
		queue.clear();
		CHECK(!queue.result(last));
	}

	/* a newer offer while somebody waits: the old picture is not the new offer's */
	std::ignore = queue.push("picture");
	queue.newOffer();
	std::ignore = queue.push("picture");
	CHECK(queue.answered(1000) == Answer::Stale);
	CHECK(queue.answered(1000) == Answer::Awaited);
	queue.pop();
	CHECK(queue.empty());

	/* the one given up is not the first: the first still gets its answer */
	std::ignore = queue.push("files");
	const auto second = queue.push("picture");
	queue.giveUp(second, 900);
	CHECK(queue.answered(1000) == Answer::Awaited);
	CHECK(queue.front() == "files");
	queue.pop();
	CHECK(queue.answered(1000) == Answer::Late);
	queue.pop();
	CHECK(queue.empty());

	/* a request that could not be sent takes itself out, not the first one */
	std::ignore = queue.push("files");
	queue.cancel(queue.push("text"));
	CHECK(queue.front() == "files");

	/* a new connection: no answer comes to the old one's requests */
	queue.giveUp(queue.push("picture"), 900);
	queue.clear();
	CHECK(queue.empty());
	std::ignore = queue.push("text");
	CHECK(queue.answered(1000) == Answer::Awaited);
	queue.pop();

	/* a server that never answers the picture: the next answers are right again after a while */
	queue.giveUp(queue.push("picture"), 1000);
	std::ignore = queue.push("text");
	CHECK(queue.answered(1001 + ClipRequestQueue<TestRequest>::ForgetMs) == Answer::Awaited);
	CHECK(queue.front() == "text");
	return 0;
}
