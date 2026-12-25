/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: one result for each question (sdl_questions.hpp)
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
#include <atomic>
#include <cstdio>
#include <thread>

#include "../sdl_questions.hpp"

using sdl::Questions;
using Result = Questions::Result;

static int fails = 0;

static void check(bool ok, const char* what)
{
	if (!ok)
	{
		(void)fprintf(stderr, "FAIL  %s\n", what);
		fails++;
	}
}

static bool never()
{
	return false;
}

/* both threads are here, then both go on */
class Barrier
{
  public:
	void arrive()
	{
		_here++;
		while (_here < 2)
			std::this_thread::yield();
	}

  private:
	std::atomic<int> _here = 0;
};

static void orders()
{
	Questions questions;
	std::atomic<bool> stop = false;
	const auto stopped = [&stop]() { return stop.load(); };

	/* the stop, then the click */
	auto n = questions.ask();
	check((n != 0) && questions.open(n), "a new question is open");
	stop = true;
	check(questions.wait(n, stopped) == Result::Stopped, "stop: the thread goes on at once");
	check(!questions.open(n), "stop: the box has to go away");
	check(!questions.answer(n, Result::Permanent), "a click after the stop is too late");

	/* the stop, the click, and only then the thread looks */
	stop = false;
	n = questions.ask();
	stop = true;
	(void)questions.answer(n, Result::Permanent);
	check(questions.wait(n, stopped) == Result::Stopped, "stop, then the click: no connection");

	/* the click, the stop, and only then the thread looks */
	stop = false;
	n = questions.ask();
	check(questions.answer(n, Result::Temporary), "the click is in time");
	check(!questions.open(n), "answered: the box has to go away");
	stop = true;
	check(questions.wait(n, stopped) == Result::Stopped, "the click, then stop: no connection");

	/* the click alone; a stop afterwards is the connection's own business */
	stop = false;
	n = questions.ask();
	check(questions.answer(n, Result::Temporary), "the click alone");
	check(questions.wait(n, stopped) == Result::Temporary, "the click alone: accepted");
	check(questions.wait(n, stopped) == Result::Stopped, "a question is over after its result");

	/* the stop comes while the thread takes the answer: true only from the second look on */
	int looks = 0;
	n = questions.ask();
	(void)questions.answer(n, Result::Permanent);
	check(questions.wait(n, [&looks]() { return ++looks >= 1; }) == Result::Stopped,
	      "answered: the thread still asks whether to stop");

	/* a stop that is taken back between two looks */
	looks = 0;
	n = questions.ask();
	check(questions.wait(n, [&looks]() { return ++looks == 1; }) == Result::Stopped,
	      "a stop taken back: never Open");

	n = questions.ask();
	check(questions.answer(n, Result::NotAsked), "the box can't be made");
	check(questions.wait(n, never) == Result::NotAsked, "the box can't be made: not asked");
	check(!questions.answer(n + 1, Result::Permanent), "nobody asked this question");
	n = questions.ask();
	check(!questions.answer(n, Result::Open), "Open is no answer");
	check(questions.open(n), "Open is no answer: the question stays");
}

static void numbers()
{
	Questions questions;
	const auto old = questions.ask();
	(void)questions.wait(old, []() { return true; });
	const auto now = questions.ask();
	check(now != old, "every question has its own number");
	check(!questions.answer(old, Result::Permanent), "an answer to the old question is dropped");
	check(questions.open(now), "it doesn't reach the new one");
	const auto other = questions.ask();
	check(questions.answer(other, Result::Declined), "two questions at a time: the second");
	check(questions.open(now), "two questions at a time: the first stays open");
	check(questions.answer(now, Result::Temporary), "two questions at a time: the first");
	check(questions.wait(other, never) == Result::Declined, "each gets its own: the second");
	check(questions.wait(now, never) == Result::Temporary, "each gets its own: the first");
}

static void threads()
{
	int bad = 0;
	int accepted = 0;
	for (int i = 0; i < 2000; i++)
	{
		Questions questions;
		std::atomic<bool> stop = false;
		Barrier barrier;
		const auto n = questions.ask();
		bool first = false;
		bool second = false;
		const bool withStop = (i % 2) != 0;
		std::thread window(
		    [&]()
		    {
			    barrier.arrive();
			    first = questions.answer(n, Result::Temporary);
			    second = questions.answer(n, Result::Declined);
			    if (!withStop)
				    return;
			    stop = true;
		    });
		barrier.arrive();
		const auto result = questions.wait(n, [&stop]() { return stop.load(); });
		window.join();
		if (result == Result::Temporary)
			accepted++;
		/* the first answer wins, or the stop after it; a later answer never */
		if (!first || second ||
		    ((result != Result::Temporary) && !(withStop && (result == Result::Stopped))))
			bad++;
	}
	check(bad == 0, "two threads: the first answer or the stop, never the later answer");
	check(accepted >= 1000, "two threads: without a stop every first answer arrives");

	bad = 0;
	for (int i = 0; i < 2000; i++)
	{
		Questions questions;
		Barrier barrier;
		const auto n = questions.ask();
		bool yes = false;
		std::thread window(
		    [&]()
		    {
			    barrier.arrive();
			    yes = questions.answer(n, Result::Permanent);
		    });
		barrier.arrive();
		const bool no = questions.answer(n, Result::Declined);
		window.join();
		const auto result = questions.wait(n, never);
		if ((yes == no) || (result != (yes ? Result::Permanent : Result::Declined)))
			bad++;
	}
	check(bad == 0, "two answers at once: one is told that it was too late");
}

int main()
{
	orders();
	numbers();
	threads();

	check(Questions::accepts(Result::Permanent) == 1, "permanent: accept and remember");
	check(Questions::accepts(Result::Temporary) == 2, "temporary: accept once");
	for (const auto result : { Result::Open, Result::Declined, Result::Stopped, Result::NotAsked })
		check(Questions::accepts(result) == 0, "anything else: no connection");

	if (fails == 0)
		(void)printf("TestSDLQuestions: all passed\n");
	return fails == 0 ? 0 : 1;
}
