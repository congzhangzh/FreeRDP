/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: whose event it is
 *
 * Copyright 2027 Cong Zhang <congzhangzh@gmail.com>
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
#include <initializer_list>
#include <thread>

#include "../../SDL3/sdl_events_of.hpp"
#include "../../SDL3/sdl_utils.hpp"

#define CHECK(cond)                                              \
	if (!(cond))                                                 \
	{                                                            \
		(void)fprintf(stderr, "line %d: %s\n", __LINE__, #cond); \
		return __LINE__;                                         \
	}

using namespace sdl::events;

static SDL_Event make(Uint32 type, uint32_t from)
{
	SDL_Event event = {};
	event.type = type;
	event.common.reserved = from;
	return event;
}

static int checkOwner()
{
	CHECK(owner() == seen);
	{
		const Of one(1);
		CHECK(owner() == 1);
		{
			const Of two(2);
			CHECK(owner() == 2);
		}
		CHECK(owner() == 1);
		/* another thread has its own */
		uint32_t there = 7;
		std::thread([&there] { there = owner(); }).join();
		CHECK(there == seen);
	}
	CHECK(owner() == seen);
	return 0;
}

static int checkRoute()
{
	const Uint32 question = SDL_EVENT_USER_CERT_BOX;
	/* the session's own work goes on, seen or not */
	CHECK(route(make(SDL_EVENT_USER_UPDATE, 2), true, 1, false) == To::Owner);
	CHECK(route(make(SDL_EVENT_USER_UPDATE, 2), true, 1, true) == To::Owner);
	/* an ended one's events point to nothing */
	CHECK(route(make(SDL_EVENT_USER_UPDATE, 2), false, 1, false) == To::Nobody);
	/* a question waits until the user is there */
	for (const Uint32 type : { question, static_cast<Uint32>(SDL_EVENT_USER_RETRY_DIALOG) })
	{
		CHECK(route(make(type, 2), true, 1, false) == To::Later);
		CHECK(route(make(type, 2), true, seen, false) == To::Later);
		CHECK(route(make(type, 1), true, 1, false) == To::Owner);
	}
	/* SDL's own events are the seen session's, whatever stands in that field */
	CHECK(route(make(SDL_EVENT_WINDOW_RESIZED, 9), false, 1, true) == To::Seen);
	CHECK(route(make(SDL_EVENT_WINDOW_RESIZED, 0), false, seen, false) == To::Nobody);
	/* what is typed in the list never reaches a computer */
	for (const Uint32 type :
	     { SDL_EVENT_KEY_DOWN, SDL_EVENT_KEY_UP, SDL_EVENT_TEXT_INPUT, SDL_EVENT_MOUSE_MOTION,
	       SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_EVENT_MOUSE_WHEEL, SDL_EVENT_FINGER_DOWN,
	       SDL_EVENT_FINGER_CANCELED, SDL_EVENT_PEN_DOWN, SDL_EVENT_PEN_AXIS })
	{
		CHECK(route(make(type, 0), false, 1, false) == To::Seen);
		CHECK(route(make(type, 0), false, 1, true) == To::Nobody);
	}
	/* a clipboard the phone changed is the seen one's, one a session tells is its own */
	CHECK(route(make(SDL_EVENT_CLIPBOARD_UPDATE, 0), false, 1, true) == To::Seen);
	CHECK(route(make(SDL_EVENT_CLIPBOARD_UPDATE, 1), true, 1, false) == To::Owner);
	return 0;
}

int TestSDLEventsOf(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	for (const auto check : { checkOwner, checkRoute })
	{
		if (const int rc = check())
			return rc;
	}
	return 0;
}
