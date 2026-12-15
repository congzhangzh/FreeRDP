/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the drawn pointer, without a screen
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

#include "../../SDL3/sdl_drawn_pointer.hpp"

#include <cmath>
#include <cstdio>

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return -1;                                                       \
		}                                                                    \
	} while (0)

using namespace sdl::view;

static bool near(float a, float b)
{
	return std::fabs(a - b) < 0.01F;
}

static int checkWords()
{
	CHECK(parseFinger("touch") == Finger::Touch);
	CHECK(parseFinger("pointer") == Finger::Pointer);
	for (const char* bad : { "", "Touch", "mouse", "pointer " })
		CHECK(!parseFinger(bad));
	CHECK(parseFinger(fingerWord(Finger::Pointer)) == Finger::Pointer);
	CHECK(parseFinger(fingerWord(Finger::Touch)) == Finger::Touch);
	return 0;
}

static int checkSlide()
{
	const Size window{ 1000, 500 };
	const Part all{ 0, 0, { 2000, 1000 } };
	const sdl::hidpi::Fit half{ 0.5F, 0.5F, 0.0F, 0.0F };
	DrawnPointer p;
	CHECK(!p.placed());
	p.place({ 1000.0F, 500.0F });
	CHECK(p.placed());
	/* window pixels: twice as many in the session */
	p.slide({ 10.0F, -20.0F }, half, all, window, 0);
	CHECK(near(p.at().x, 1020.0F) && near(p.at().y, 460.0F));
	/* a slow finger's parts of a pixel add up */
	for (int i = 0; i < 100; i++)
		p.slide({ 0.1F, 0.0F }, half, all, window, 0);
	CHECK(std::fabs(p.at().x - 1040.0F) < 0.5F);
	/* never outside the session */
	p.slide({ 9999.0F, 9999.0F }, half, all, window, 0);
	CHECK(near(p.at().x, 1999.0F) && near(p.at().y, 999.0F));
	p.slide({ -9999.0F, -9999.0F }, half, all, window, 0);
	CHECK(near(p.at().x, 0.0F) && near(p.at().y, 0.0F));

	/* one screen is shown: never on the one beside it */
	const Part second{ 2000, 100, { 1000, 500 } };
	const sdl::hidpi::Fit part{ 1.0F, 1.0F, -2000.0F, -100.0F };
	p.slide({ 5.0F, 5.0F }, part, second, window, 0);
	CHECK(near(p.at().x, 2005.0F) && near(p.at().y, 105.0F));
	p.slide({ -50.0F, 9999.0F }, part, second, window, 0);
	CHECK(near(p.at().x, 2000.0F) && near(p.at().y, 599.0F));

	/* the picture was moved away from it: it comes to the window's edge, then it slides */
	const sdl::hidpi::Fit enlarged{ 2.0F, 2.0F, -2000.0F, -1000.0F };
	p.place({ 10.0F, 700.0F });
	p.slide({ 20.0F, 0.0F }, enlarged, all, window, 0);
	CHECK(near(p.at().x, 1010.0F) && near(p.at().y, 700.0F));

	/* a window without a size says nothing */
	p.slide({ 20.0F, 0.0F }, enlarged, all, { 0, 0 }, 0);
	p.slide({ 20.0F, 0.0F }, { 0.0F, 0.0F, 0.0F, 0.0F }, all, window, 0);
	CHECK(near(p.at().x, 1010.0F) && near(p.at().y, 700.0F));
	return 0;
}

/* the server's answer to our own moves comes late, with the places they left */
static int checkEcho()
{
	const Size window{ 1000, 500 };
	const Part all{ 0, 0, { 1000, 500 } };
	const sdl::hidpi::Fit whole{ 1.0F, 1.0F, 0.0F, 0.0F };
	DrawnPointer p;
	/* nobody said where it is: the middle of the window, whatever its size is by then */
	CHECK(near(p.atOr(whole, window).x, 500.0F) && near(p.atOr(whole, window).y, 250.0F));
	CHECK(near(p.atOr(whole, { 200, 100 }).x, 100.0F) && !p.placed());
	/* the server's word before any slide is taken */
	CHECK(p.tell({ 40.0F, 50.0F }, 10));
	CHECK(near(p.atOr(whole, window).x, 40.0F));
	p.slide({ 100.0F, 0.0F }, whole, all, window, 5000);
	CHECK(!p.tell({ 90.0F, 50.0F }, 5080));
	p.slide({ 100.0F, 0.0F }, whole, all, window, 5100);
	CHECK(!p.tell({ 140.0F, 50.0F }, 5500));
	CHECK(near(p.at().x, 240.0F));
	/* a program there moves it later: taken */
	CHECK(p.tell({ 700.0F, 60.0F }, 7000));
	CHECK(near(p.at().x, 700.0F));
	/* the first slide starts in the middle */
	DrawnPointer q;
	q.slide({ 10.0F, 0.0F }, whole, all, window, 0);
	CHECK(near(q.at().x, 510.0F) && near(q.at().y, 250.0F));
	return 0;
}

static int checkPicture()
{
	const auto a = arrow();
	CHECK((a.size.width > 0) && (a.size.height > 0));
	CHECK(a.pixels.size() == (static_cast<size_t>(a.size.width) * a.size.height * 4));
	CHECK(a.pixels[3] == 0xFF); /* its point is its first pixel, where it clicks */
	CHECK((a.spot.x == 0.0F) && (a.spot.y == 0.0F));

	/* as large as the session is shown, its hot spot where it points */
	const auto big = pointerRect({ 100.0F, 200.0F }, { 8.0F, 16.0F }, { 32, 32 }, 3.0F, 3.0F);
	CHECK(near(big.width, 96.0F) && near(big.height, 96.0F));
	CHECK(near(big.x, 76.0F) && near(big.y, 152.0F));
	/* a desktop shown small: the pointer stays 24 points high */
	const auto small = pointerRect({ 100.0F, 200.0F }, { 8.0F, 16.0F }, { 32, 32 }, 0.5F, 3.0F);
	CHECK(near(small.height, 72.0F) && near(small.width, 72.0F));
	CHECK(near(small.x + (8.0F * 72.0F / 32.0F), 100.0F));
	CHECK(near(small.y + (16.0F * 72.0F / 32.0F), 200.0F));
	/* a tiny one is not blown up to that: a dot stays a dot */
	const auto dot = pointerRect({ 0.0F, 0.0F }, {}, { 4, 4 }, 0.5F, 3.0F);
	CHECK(near(dot.height, 9.0F));
	return 0;
}

int TestSDLDrawnPointer(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	if (checkWords() != 0)
		return -1;
	if (checkSlide() != 0)
		return -1;
	if (checkEcho() != 0)
		return -1;
	return checkPicture();
}
