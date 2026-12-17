/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: a mouse on an iPhone, without one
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

#include "../../SDL3/sdl_phone_mouse.hpp"

#include <cstdio>
#include <string>
#include <vector>

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return -1;                                                       \
		}                                                                    \
	} while (0)

using namespace sdl::mouse;

/* "move 10,20 +1": what is sent, in order */
static std::string did(const std::vector<Action>& actions)
{
	std::string s;
	for (const auto& a : actions)
	{
		char t[64] = {};
		const int b = a.button;
		const int x = static_cast<int>(a.at.x);
		const int y = static_cast<int>(a.at.y);
		switch (a.kind)
		{
			case Action::Kind::Move:
				(void)snprintf(t, sizeof(t), "move %d,%d", x, y);
				break;
			case Action::Kind::Jump:
				(void)snprintf(t, sizeof(t), "at %d,%d", x, y);
				break;
			case Action::Kind::Press:
				(void)snprintf(t, sizeof(t), "+%d@%d,%d", b, x, y);
				break;
			case Action::Kind::Release:
				(void)snprintf(t, sizeof(t), "-%d@%d,%d", b, x, y);
				break;
			case Action::Kind::Slide:
				(void)snprintf(t, sizeof(t), "slide %d,%d", x, y);
				break;
			case Action::Kind::PressOwn:
				(void)snprintf(t, sizeof(t), "+%d own", b);
				break;
			case Action::Kind::ReleaseOwn:
				(void)snprintf(t, sizeof(t), "-%d own", b);
				break;
			case Action::Kind::Replay:
				(void)snprintf(t, sizeof(t), "finger %d", static_cast<int>(a.finger));
				break;
			case Action::Kind::Forget:
				(void)snprintf(t, sizeof(t), "no finger %d", static_cast<int>(a.finger));
				break;
			case Action::Kind::Edge:
				(void)snprintf(t, sizeof(t), "edge %d,%d", x, y);
				break;
			case Action::Kind::Lost:
				(void)snprintf(t, sizeof(t), "lost %d", b);
				break;
		}
		s += (s.empty() ? "" : " ") + std::string(t);
	}
	return s;
}

static std::string finger(Phone& m, Finger phase, float x, float y, uint64_t now, int64_t id = 7)
{
	auto verdict = Verdict::Pass;
	const auto s = did(m.finger(id, phase, { x, y }, now, verdict));
	const std::string v =
	    (verdict == Verdict::Pass) ? "pass" : ((verdict == Verdict::Hold) ? "hold" : "ours");
	return s.empty() ? v : (v + ": " + s);
}

static Phone moved(bool locked)
{
	Phone m;
	m.here(true);
	for (int i = 0; i < 40; i++)
		m.told({ 10, 0 });
	if (locked)
		m.locked(true, 10);
	return m;
}

/* no mouse, or one whose pointer iOS took away: a finger is a finger at once */
static int checkFingers()
{
	Phone m;
	CHECK(finger(m, Finger::Down, 5, 5, 100) == "pass");
	CHECK(finger(m, Finger::Motion, 6, 5, 110) == "pass");
	CHECK(finger(m, Finger::Up, 6, 5, 120) == "pass");
	CHECK(!m.deadline() && !m.wantsLock() && !m.systemPointer() && !m.ownPointer());

	auto l = moved(true);
	CHECK(l.way() == Way::Lock);
	CHECK(finger(l, Finger::Down, 5, 5, 100) == "pass");
	CHECK(!l.deadline());
	return 0;
}

/* iOS tells its pointer's place: that is where everything goes, and the only cursor */
static int checkHover()
{
	Phone m;
	m.here(true);
	CHECK(!m.wantsLock());
	m.told({ 100, 0 });
	CHECK(did(m.hover({ 10, 20 }, 1000)) == "at 10,20");
	CHECK(did(m.hover({ 10, 20 }, 1001)).empty());
	CHECK(did(m.hover({ 12, 20 }, 1002)) == "move 12,20");
	CHECK(did(m.hover({ 10, 20 }, 1003)) == "move 10,20");
	CHECK((m.way() == Way::Hover) && m.systemPointer() && !m.ownPointer() && !m.wantsLock());
	/* the movements of a mouse that tells its place move nothing */
	for (int i = 0; i < 20; i++)
		m.told({ 10, 0 });
	CHECK(did(m.slide({ 5, 5 })).empty());
	CHECK(m.way() == Way::Hover);

	/* the button alone, a drag by hover */
	CHECK(did(m.button(1, true, 1100)) == "+1@10,20");
	CHECK(did(m.hover({ 30, 20 }, 1300)) == "move 30,20");
	CHECK(did(m.button(1, false, 1400)) == "-1@30,20");
	/* a press ends the hover before its button is told */
	m.hoverEnd(1500);
	CHECK(did(m.tick(1505)).empty());
	CHECK(did(m.button(3, true, 1510)) == "+3@30,20");
	CHECK(did(m.button(3, false, 1550)) == "-3@30,20");
	/* no finger came of them: said once that is sure */
	CHECK(m.deadline() && (*m.deadline() == 1510 + Phone::twinMs));
	CHECK(did(m.tick(1610)).empty());
	CHECK(m.pair() && !m.pair()->together && !m.deadline());
	return 0;
}

/* one press told as a button and as a finger is one click, whichever comes first */
static int checkTwins()
{
	Phone m;
	m.here(true);
	CHECK(did(m.hover({ 50, 60 }, 1000)) == "at 50,60");
	CHECK(did(m.button(1, true, 1100)) == "+1@50,60");
	CHECK(finger(m, Finger::Down, 51, 60, 1110) == "ours: at 51,60");
	CHECK(finger(m, Finger::Motion, 80, 90, 1200) == "ours: at 80,90");
	CHECK(finger(m, Finger::Up, 80, 90, 1300) == "ours");
	CHECK(did(m.button(1, false, 1310)) == "-1@80,90");

	CHECK(finger(m, Finger::Down, 80, 91, 2000) == "hold");
	CHECK(m.deadline() && (*m.deadline() == 2000 + Phone::holdMs));
	CHECK(did(m.button(1, true, 2020)) == "no finger 7 at 80,91 +1@80,91");
	CHECK(finger(m, Finger::Up, 80, 91, 2100) == "ours");
	CHECK(did(m.button(1, false, 2100)) == "-1@80,91");

	/* a click so short that its finger is up before the button is told */
	CHECK(finger(m, Finger::Down, 80, 91, 3000) == "hold");
	CHECK(finger(m, Finger::Up, 80, 91, 3010) == "hold");
	CHECK(did(m.button(1, true, 3020)) == "no finger 7 +1@80,91");
	CHECK(did(m.button(1, false, 3030)) == "-1@80,91");
	CHECK(!m.deadline());

	/* a real finger elsewhere does not wait, the pointer is the finger's then */
	CHECK(did(m.hover({ 10, 10 }, 4000)) == "move 10,10");
	CHECK(finger(m, Finger::Down, 200, 300, 4100, 8) == "pass");
	CHECK(!m.systemPointer());
	CHECK(finger(m, Finger::Up, 200, 300, 4200, 8) == "pass");
	CHECK(did(m.hover({ 11, 10 }, 4300)) == "move 11,10");
	CHECK(m.systemPointer());

	/* one at the pointer waits once; no button came of it: it was a finger */
	CHECK(finger(m, Finger::Down, 11, 10, 5000, 9) == "hold");
	CHECK(finger(m, Finger::Motion, 14, 10, 5020, 9) == "hold");
	CHECK(did(m.tick(5030)).empty());
	CHECK(did(m.tick(5060)) == "finger 9");
	CHECK(finger(m, Finger::Motion, 20, 10, 5070, 9) == "pass");
	CHECK(finger(m, Finger::Up, 20, 10, 5080, 9) == "pass");
	return 0;
}

/* pressed where iOS tells no place (its keyboard, its home bar): nothing is clicked by guess */
static int checkOutside()
{
	Phone m;
	m.here(true);
	CHECK(did(m.hover({ 50, 800 }, 1000)) == "at 50,800");
	/* it left: what lies beyond that edge comes in, once it is no press that ended the hover */
	m.hoverEnd(1100);
	CHECK(m.deadline() && (*m.deadline() == 1100 + Phone::twinMs));
	CHECK(did(m.tick(1200)) == "edge 50,800");
	CHECK(did(m.button(1, true, 2000)).empty());
	CHECK(did(m.button(1, false, 2050)).empty());
	CHECK(m.deadline() && (*m.deadline() == 2000 + Phone::twinMs));
	CHECK(did(m.tick(2100)) == "lost 1");
	CHECK(!m.deadline());

	/* a finger of that press has the place: the last line under the home bar */
	CHECK(did(m.button(1, true, 3000)).empty());
	CHECK(finger(m, Finger::Down, 70, 870, 3010) == "ours: at 70,870 +1@70,870");
	CHECK(finger(m, Finger::Up, 70, 870, 3100) == "ours");
	CHECK(did(m.button(1, false, 3100)) == "-1@70,870");

	/* and so has iOS's pointer, told after the button; the click was over already */
	CHECK(did(m.button(1, true, 4000)).empty());
	CHECK(did(m.button(1, false, 4010)).empty());
	CHECK(did(m.hover({ 71, 871 }, 4020)) == "at 71,871 +1@71,871 -1@71,871");
	return 0;
}

/* AssistiveTouch off, iOS takes its pointer away: the client's, as before */
static int checkLock()
{
	Phone m;
	m.here(true);
	m.told({ 200, 0 });
	CHECK((m.way() == Way::Unknown) && !m.wantsLock());
	m.told({ 200, 0 });
	CHECK((m.way() == Way::Movements) && m.wantsLock() && m.ownPointer());
	m.locked(true, 1000);
	CHECK((m.way() == Way::Lock) && m.wantsLock() && m.ownPointer() && !m.systemPointer());
	CHECK(did(m.slide({ 4, 5 })) == "slide 4,5");
	CHECK(did(m.button(1, true, 1100)) == "+1 own");
	CHECK(did(m.button(1, false, 1200)) == "-1 own");
	/* a place told before the lock */
	CHECK(did(m.hover({ 10, 10 }, 1300)).empty());
	CHECK(did(m.hover({ 11, 10 }, 1310)).empty());
	CHECK(m.way() == Way::Lock);
	/* iOS's pointer moves all the same: it is the one */
	CHECK(did(m.hover({ 15, 10 }, 1600)) == "at 15,10");
	CHECK((m.way() == Way::Hover) && m.systemPointer() && !m.wantsLock());
	/* the lock is lost: again what the first press says */
	auto l = moved(true);
	l.locked(false, 2000);
	CHECK((l.way() == Way::Movements) && l.wantsLock());
	l.locked(true, 3000);
	CHECK(l.way() == Way::Lock);
	return 0;
}

/* neither a lock nor places: the first press tells whether iOS has a pointer */
static int checkMovements()
{
	/* it came alone: AssistiveTouch is off, the client's pointer is the one, later ones at once */
	auto m = moved(false);
	CHECK((m.way() == Way::Movements) && m.ownPointer());
	CHECK(did(m.slide({ 4, 5 })) == "slide 4,5");
	CHECK(did(m.button(1, true, 1000)).empty());
	CHECK(did(m.button(1, false, 1050)).empty());
	CHECK(did(m.tick(1100)) == "+1 own -1 own");
	CHECK(did(m.button(1, true, 2000)) == "+1 own");
	CHECK(did(m.button(1, false, 2050)) == "-1 own");
	CHECK(m.ownPointer() && !m.systemPointer());

	/* it was a finger too: iOS's pointer is the only one, clicks go where it is */
	auto a = moved(false);
	CHECK(did(a.button(1, true, 1000)).empty());
	CHECK(finger(a, Finger::Down, 90, 91, 1010) == "ours: at 90,91 +1@90,91");
	CHECK(!a.ownPointer() && a.systemPointer());
	CHECK(finger(a, Finger::Up, 90, 91, 1100) == "ours");
	CHECK(did(a.button(1, false, 1100)) == "-1@90,91");
	CHECK(did(a.slide({ 4, 5 })).empty());
	CHECK(finger(a, Finger::Down, 20, 21, 2000) == "hold");
	CHECK(did(a.button(1, true, 2010)) == "no finger 7 at 20,21 +1@20,21");
	CHECK(did(a.button(1, false, 2100)) == "-1@20,21");
	finger(a, Finger::Up, 20, 21, 2100);
	CHECK(did(a.button(1, true, 3000)).empty());
	CHECK(did(a.tick(3100)) == "lost 1");

	/* a place comes late (the mouse was over the keyboard at first) */
	CHECK(did(a.hover({ 1, 2 }, 4000)) == "at 1,2");
	CHECK((a.way() == Way::Hover) && !a.wantsLock());
	return 0;
}

/* The first press of all, while nobody knows whose pointer shows: one click, at iOS's pointer when
 * a finger comes with it, and nothing at the client's drifted one before that is known. */
static int checkFirstPress()
{
	/* a drag, the button first */
	auto b = moved(false);
	CHECK(did(b.slide({ 4, 5 })) == "slide 4,5");
	CHECK(did(b.button(1, true, 1000)).empty());
	CHECK(did(b.slide({ 9, 9 })).empty());
	CHECK(did(b.tick(1060)).empty());
	CHECK(finger(b, Finger::Down, 90, 91, 1090) == "ours: at 90,91 +1@90,91");
	CHECK(b.pair() && b.pair()->together && b.pair()->buttonFirst && (b.pair()->apart == 90));
	CHECK(did(b.slide({ 9, 9 })).empty());
	CHECK(finger(b, Finger::Motion, 120, 130, 1150) == "ours: at 120,130");
	CHECK(did(b.button(1, false, 1300)) == "-1@120,130");
	CHECK(finger(b, Finger::Up, 120, 130, 1310) == "ours");
	CHECK(did(b.tick(2000)).empty() && !b.deadline());

	/* a drag, the finger first */
	auto f = moved(false);
	CHECK(finger(f, Finger::Down, 90, 91, 1000) == "hold");
	CHECK(finger(f, Finger::Motion, 95, 91, 1050) == "hold");
	CHECK(did(f.tick(1070)).empty());
	CHECK(did(f.button(1, true, 1090)) == "no finger 7 at 95,91 +1@95,91");
	CHECK(f.pair() && f.pair()->together && !f.pair()->buttonFirst && (f.pair()->apart == 90));
	CHECK(finger(f, Finger::Motion, 120, 130, 1150) == "ours: at 120,130");
	CHECK(finger(f, Finger::Up, 121, 130, 1290) == "ours: at 121,130");
	CHECK(did(f.button(1, false, 1300)) == "-1@121,130");
	CHECK(did(f.tick(2000)).empty() && !f.deadline());

	/* a drag and no finger: it starts where the pointer was, and catches up */
	auto a = moved(false);
	CHECK(did(a.button(1, true, 1000)).empty());
	CHECK(did(a.slide({ 5, 1 })).empty());
	CHECK(did(a.slide({ 5, 1 })).empty());
	CHECK(did(a.tick(1100)) == "+1 own slide 10,2");
	CHECK(a.pair() && !a.pair()->together);
	CHECK(did(a.slide({ 3, 0 })) == "slide 3,0");
	CHECK(did(a.button(1, false, 1300)) == "-1 own");

	/* a real finger then: as late as that, once */
	auto r = moved(false);
	CHECK(finger(r, Finger::Down, 90, 91, 1000) == "hold");
	CHECK(did(r.tick(1100)) == "finger 7");
	CHECK(finger(r, Finger::Up, 90, 91, 1150) == "pass");
	CHECK(finger(r, Finger::Down, 90, 91, 2000) == "pass");
	return 0;
}

/* the mouse goes, the app goes, AssistiveTouch is switched */
static int checkChanges()
{
	Phone m;
	m.here(true);
	CHECK(did(m.hover({ 50, 60 }, 1000)) == "at 50,60");
	CHECK(did(m.button(1, true, 1100)) == "+1@50,60");
	CHECK(did(m.letGo()).empty());
	CHECK(did(m.button(1, false, 1200)).empty());
	/* over the keyboard for long, the places are only waited for */
	for (int i = 0; i < 100; i++)
		m.told({ 10, 0 });
	CHECK(m.way() == Way::Hover);
	/* back in the app, and no places any more: AssistiveTouch was switched off */
	m.again();
	for (int i = 0; i < 40; i++)
		m.told({ 10, 0 });
	CHECK((m.way() == Way::Movements) && m.ownPointer());
	m.here(false);
	CHECK((m.way() == Way::Unknown) && !m.wantsLock() && !m.systemPointer() && !m.ownPointer());
	CHECK(finger(m, Finger::Down, 5, 5, 9000) == "pass");

	Phone held;
	held.here(true);
	CHECK(finger(held, Finger::Down, 5, 5, 1000) == "hold");
	CHECK(did(held.letGo()) == "no finger 7");
	CHECK(!held.deadline());
	return 0;
}

int TestSDLPhoneMouse(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	if (checkFingers() || checkHover() || checkTwins() || checkOutside() || checkLock() ||
	    checkMovements() || checkFirstPress() || checkChanges())
		return -1;
	return 0;
}
