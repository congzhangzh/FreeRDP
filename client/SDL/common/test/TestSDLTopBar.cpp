#include <cmath>
#include <cstdio>
#include <tuple>
#include <string>
#include <vector>

#include "../../SDL3/sdl_topbar_model.hpp"

using sdl::shell::Lang;
using sdl::topbar::Action;
using sdl::topbar::State;
using sdl::topbar::TopBar;

#define CHECK(cond)                                              \
	if (!(cond))                                                 \
	{                                                            \
		(void)fprintf(stderr, "line %d: %s\n", __LINE__, #cond); \
		return __LINE__;                                         \
	}

/* 8 pixels a character: enough to place things */
static float measure(const std::string& text)
{
	return 8.0F * static_cast<float>(text.size());
}

static State twoScreens()
{
	State state;
	state.screensTold = true;
	state.screens =
	    sdl::overlay::parseScreens("1: 1280x720 at 0,0 (primary); 2: 1280x720 at 1280,0 (shared)");
	state.live = "AV1 4:2:0 8-bit \xC2\xB7 libaom (sw) \xC2\xBB dav1d (sw)";
	return state;
}

static TopBar laidOut(bool pinned = false, const State& state = twoScreens())
{
	TopBar bar(pinned);
	bar.setFrame(1280.0F, 1.0F);
	bar.setState(state);
	bar.layout(measure);
	return bar;
}

static const sdl::topbar::Item* find(const TopBar& bar, Action action)
{
	for (const auto& item : bar.items())
	{
		if (item.action == action)
			return &item;
	}
	return nullptr;
}

static float midX(const sdl::topbar::Rect& r)
{
	return r.x + r.w / 2.0F;
}

static float midY(const sdl::topbar::Rect& r)
{
	return r.y + r.h / 2.0F;
}

/* Hidden: nothing of it, anywhere; the top edge stays the remote desktop's own (Boss Cong,
 * 2026-12-03: no handle, no thin strip) */
static int checkHidden()
{
	auto bar = laidOut();
	CHECK(!bar.open());
	CHECK(!bar.drawsBar(true) && !bar.drawsBar(false));
	for (const float x : { 10.0F, 640.0F, 1270.0F })
	{
		CHECK(!bar.motion(x, 1.0F, 0));
		CHECK(!bar.takes(x, 1.0F) && !bar.covers(x, 1.0F));
		CHECK(!bar.press(x, 1.0F, 0).taken);
	}
	/* resting on the top edge opens nothing, however long */
	CHECK(!bar.deadline());
	CHECK(!bar.tick(100000));
	CHECK(!bar.open());
	return 0;
}

/* No key of its own (Alt+Shift+Enter is full screen, Boss Cong 2026-12-04): shown by a full
 * screen change, unpinned it hides hideMs (3 s) later unless the pointer is on it */
static int checkShown()
{
	CHECK(TopBar::hideMs == 3000);
	auto bar = laidOut();
	CHECK(bar.reveal(10000) && bar.open() && !bar.pinned());
	CHECK(bar.drawsBar(true));
	/* the pointer not on it: hides 3 s later, not before */
	CHECK(bar.deadline() == 10000 + TopBar::hideMs);
	CHECK(!bar.tick(10000 + TopBar::hideMs - 1));
	CHECK(bar.open());
	CHECK(bar.tick(10000 + TopBar::hideMs));
	CHECK(!bar.open() && !bar.drawsBar(true));

	/* the pointer comes onto it: stays */
	CHECK(bar.reveal(20000));
	const auto box = bar.bar();
	std::ignore = bar.motion(box.x + 1.0F, midY(box), 20500);
	CHECK(!bar.deadline());
	CHECK(!bar.tick(30000));
	CHECK(bar.open());
	return 0;
}

/* The grab's note: drawn under the bar's row, the bar shown or not, gone noteMs later */
static int checkNote()
{
	auto bar = laidOut();
	CHECK(bar.noteText().empty() && !bar.drawsBar(true));
	bar.note("Keyboard and mouse grabbed \xC2\xB7 Ctrl+Alt releases", 1000);
	bar.layout(measure);
	CHECK(!bar.open() && bar.drawsBar(true) && !bar.drawsBar(false));
	const auto r = bar.noteRect();
	CHECK((r.w > 0.0F) && (r.h > 0.0F) && (r.y >= bar.bar().h));
	CHECK(std::fabs((r.x + r.w / 2.0F) - 640.0F) <= 1.0F);
	/* a note takes no click: the session gets it */
	CHECK(!bar.takes(r.x + 1.0F, midY(r)));
	CHECK(bar.deadline() == 1000 + TopBar::noteMs);
	CHECK(!bar.tick(1000 + TopBar::noteMs - 1));
	CHECK(bar.tick(1000 + TopBar::noteMs));
	CHECK(bar.noteText().empty() && !bar.drawsBar(true) && !bar.deadline());

	/* with the bar shown, each keeps its own time */
	CHECK(bar.reveal(5000));
	bar.note("x", 5000);
	CHECK(bar.deadline() == 5000 + TopBar::noteMs);
	CHECK(bar.tick(5000 + TopBar::noteMs) && bar.open() && bar.noteText().empty());
	CHECK(bar.tick(5000 + TopBar::hideMs) && !bar.open());

	/* a note with a time of its own, and the next one without */
	bar.note("slow", 20000, 10000);
	CHECK(bar.deadline() == 30000);
	CHECK(!bar.tick(29999) && bar.tick(30000) && bar.noteText().empty());
	bar.note("x", 40000);
	CHECK(bar.deadline() == 40000 + TopBar::noteMs);
	return 0;
}

/* Entering full screen shows a hidden bar, hidden again 3 s later; a shown one is left alone */
static int checkFullscreenReveal()
{
	auto bar = laidOut();
	CHECK(bar.reveal(500) && bar.open() && !bar.pinned());
	CHECK(bar.deadline() == 500 + TopBar::hideMs);
	CHECK(!bar.reveal(600)); /* already shown: no new 3 s */
	CHECK(bar.deadline() == 500 + TopBar::hideMs);
	CHECK(bar.tick(500 + TopBar::hideMs) && !bar.open());
	auto pinned = laidOut(true);
	CHECK(!pinned.reveal(0) && pinned.open() && pinned.pinned() && !pinned.deadline());
	return 0;
}

/* Open: stays while the pointer is on it, hides hideMs after it left, unless pinned */
static int checkHide()
{
	auto bar = laidOut();
	std::ignore = bar.reveal(0);
	const auto box = bar.bar();
	CHECK(bar.covers(box.x + 1.0F, midY(box)));
	CHECK(!bar.covers(box.x + 1.0F, box.y + box.h + 1.0F));

	std::ignore = bar.motion(box.x + 1.0F, midY(box), 100);
	CHECK(!bar.deadline());
	std::ignore = bar.motion(box.x + 1.0F, 300.0F, 200);
	CHECK(bar.deadline() == 200 + TopBar::hideMs);
	/* back in time: stays */
	std::ignore = bar.motion(box.x + 1.0F, midY(box), 900);
	CHECK(!bar.tick(5000));
	CHECK(bar.open());
	/* gone for good */
	std::ignore = bar.motion(box.x + 1.0F, 300.0F, 6000);
	CHECK(!bar.tick(6000 + TopBar::hideMs - 1));
	CHECK(bar.tick(6000 + TopBar::hideMs));
	CHECK(!bar.open());

	/* the pointer leaving the window counts as leaving the bar */
	auto left = laidOut();
	std::ignore = left.reveal(0);
	std::ignore = left.leave(50);
	CHECK(left.tick(50 + TopBar::hideMs));
	CHECK(!left.open());

	/* pinned: open from the start (/sdl-topbar:pin), never hides */
	auto pinned = laidOut(true);
	CHECK(pinned.open() && pinned.pinned());
	std::ignore = pinned.motion(10.0F, 500.0F, 0);
	std::ignore = pinned.leave(10);
	CHECK(!pinned.deadline());
	CHECK(!pinned.tick(100000));
	CHECK(pinned.open());
	CHECK(find(pinned, Action::Pin)->on && (find(pinned, Action::Pin)->text == "Pinned"));

	/* unpinned by its item: then it hides like any */
	const auto pin = find(pinned, Action::Pin)->rect;
	const auto click = pinned.press(midX(pin), midY(pin), 200);
	CHECK(click.taken && (click.action == Action::Pin) && !pinned.pinned());
	std::ignore = pinned.motion(10.0F, 500.0F, 300);
	CHECK(pinned.tick(300 + TopBar::hideMs));
	CHECK(!pinned.open());
	return 0;
}

/* The items, their words and what a press on each runs */
static int checkItems()
{
	auto bar = laidOut(true);
	std::vector<Action> order;
	for (const auto& item : bar.items())
		order.push_back(item.action);
	CHECK(order == std::vector<Action>({ Action::Screens, Action::View, Action::Info,
	                                     Action::Fullscreen, Action::Usb, Action::Camera,
	                                     Action::CtrlAltDel, Action::Disconnect, Action::Pin }));
	/* side by side, centred, inside the window */
	const auto box = bar.bar();
	CHECK((box.x > 0.0F) && (box.x + box.w <= 1280.0F));
	CHECK(midX(box) == 640.0F);
	for (size_t i = 1; i < bar.items().size(); i++)
		CHECK(bar.items().at(i).rect.x >=
		      bar.items().at(i - 1).rect.x + bar.items().at(i - 1).rect.w);

	CHECK(find(bar, Action::Screens)->text == "Screens 1 of 2");
	CHECK(find(bar, Action::View)->text == "View: fit");
	CHECK(find(bar, Action::Info)->text ==
	      "AV1 4:2:0 8-bit \xC2\xB7 libaom (sw) \xC2\xBB dav1d (sw)");
	CHECK(find(bar, Action::Fullscreen)->text == "Full screen");
	CHECK(find(bar, Action::Usb)->text == "USB: off");

	for (const auto action : { Action::View, Action::Info, Action::Fullscreen, Action::CtrlAltDel })
	{
		const auto r = find(bar, action)->rect;
		const auto click = bar.press(midX(r), midY(r), 0);
		CHECK(click.taken && (click.action == action));
	}
	/* state only: taken, nothing run */
	for (const auto action : { Action::Usb, Action::Camera })
	{
		const auto r = find(bar, action)->rect;
		const auto click = bar.press(midX(r), midY(r), 0);
		CHECK(click.taken && (click.action == Action::None));
	}
	/* a press in the session under an open bar is the server's */
	const auto session = bar.press(640.0F, 400.0F, 0);
	CHECK(!session.taken && (session.action == Action::None));

	/* the state's words */
	State other = twoScreens();
	other.fit = false;
	other.fullscreen = true;
	other.info = true;
	other.usb = true;
	other.camera = true;
	other.live.clear();
	bar.setState(other);
	bar.layout(measure);
	CHECK(find(bar, Action::View)->text == "View: 1:1");
	CHECK(find(bar, Action::Fullscreen)->text == "Window");
	CHECK((find(bar, Action::Info)->text == "Info") && find(bar, Action::Info)->on);
	CHECK((find(bar, Action::Usb)->text == "USB: on") && find(bar, Action::Usb)->on);
	CHECK(find(bar, Action::Camera)->text == "Camera: on");
	return 0;
}

/* about what iOS's font needs at 16 points, 3 pixels a point */
static float phoneMeasure(const std::string& text)
{
	float w = 0.0F;
	for (const char c : text)
	{
		const auto u = static_cast<unsigned char>(c);
		if (u < 0x80)
			w += 25.0F;
		else if (u >= 0xE0)
			w += 48.0F; /* a Chinese or Japanese character */
		else if (u >= 0xC0)
			w += 25.0F;
	}
	return w;
}

static State phoneState(Lang lang = Lang::En)
{
	State state = twoScreens();
	state.touch = true;
	state.ownView = true;
	state.canActual = true;
	state.lang = lang;
	return state;
}

/* an iPhone 16 upright, its camera island above */
static void upright(TopBar& bar)
{
	bar.setFrame(1179.0F, 3.0F);
	bar.setHeight(2556.0F);
	bar.setSafe(0.0F, 177.0F, 0.0F);
	bar.layout(phoneMeasure);
}

static void onItsSide(TopBar& bar)
{
	bar.setFrame(2556.0F, 3.0F);
	bar.setHeight(1179.0F);
	bar.setSafe(177.0F, 0.0F, 177.0F);
	bar.layout(phoneMeasure);
}

static std::vector<Action> actions(const std::vector<sdl::topbar::Item>& items)
{
	std::vector<Action> list;
	for (const auto& item : items)
		list.push_back(item.action);
	return list;
}

/* a finger taps it: down, up, laid out again as the painter does */
static TopBar::Click tap(TopBar& bar, const sdl::topbar::Rect& r, uint64_t now = 0)
{
	std::ignore = bar.hold(midX(r), midY(r));
	const auto click = bar.release(midX(r), midY(r), now);
	bar.layout(phoneMeasure);
	return click;
}

static const sdl::topbar::Item* row(const TopBar& bar, const std::string& text)
{
	for (const auto& item : bar.menuItems())
	{
		if (item.text == text)
			return &item;
	}
	return nullptr;
}

/* a phone: five places, the rest under More */
static int checkTouch()
{
	TopBar bar(true);
	auto state = phoneState();
	state.files = true;
	bar.setState(state);
	upright(bar);
	CHECK(actions(bar.items()) ==
	      std::vector<Action>(
	          { Action::Keyboard, Action::Finger, Action::Screens, Action::Files, Action::More }));
	CHECK(tap(bar, find(bar, Action::Keyboard)->rect).action == Action::Keyboard);
	CHECK(tap(bar, find(bar, Action::Files)->rect).action == Action::Files);
	CHECK(find(bar, Action::Finger)->text == "Touch");
	CHECK(tap(bar, find(bar, Action::Finger)->rect).action == Action::Finger);

	/* it says the mode that is on; nothing to offer, no place */
	state.pointer = true;
	state.keyboard = true;
	state.files = false;
	state.screens.resize(1);
	bar.setState(state);
	upright(bar);
	CHECK(actions(bar.items()) ==
	      std::vector<Action>({ Action::Keyboard, Action::Finger, Action::More }));
	CHECK(find(bar, Action::Finger)->text == "Pointer");
	CHECK(find(bar, Action::Keyboard)->on);

	/* More */
	bar.setState(phoneState());
	upright(bar);
	CHECK(tap(bar, find(bar, Action::More)->rect).action == Action::None);
	CHECK(bar.menuOpen() && find(bar, Action::More)->on);
	CHECK(actions(bar.menuItems()) ==
	      std::vector<Action>({ Action::View, Action::View, Action::Info, Action::CtrlAltDel,
	                            Action::Pin, Action::Disconnect }));
	CHECK(row(bar, "Fit to the screen")->on && !row(bar, "Actual size (1:1)")->on);
	CHECK(row(bar, "Keep the bar visible")->on && row(bar, "Disconnect")->danger);
	/* the view that is on: the list closes, nothing changes */
	CHECK(tap(bar, row(bar, "Fit to the screen")->rect).action == Action::None);
	CHECK(!bar.menuOpen());
	std::ignore = tap(bar, find(bar, Action::More)->rect);
	const auto view = tap(bar, row(bar, "Actual size (1:1)")->rect);
	CHECK((view.action == Action::View) && !view.fit);
	/* enlarged by two fingers: neither is on, both can be had */
	state = phoneState();
	state.fit = false;
	bar.setState(state);
	upright(bar);
	std::ignore = tap(bar, find(bar, Action::More)->rect);
	CHECK(!row(bar, "Fit to the screen")->on && !row(bar, "Actual size (1:1)")->on);
	CHECK(tap(bar, row(bar, "Fit to the screen")->rect).fit);

	/* two taps end the session, no second question */
	std::ignore = tap(bar, find(bar, Action::More)->rect);
	CHECK(tap(bar, row(bar, "Disconnect")->rect).action == Action::Disconnect);
	/* but one while a file is copied, asked as long as the list is open */
	state = phoneState();
	state.copying = true;
	bar.setState(state);
	upright(bar);
	std::ignore = tap(bar, find(bar, Action::More)->rect, 1000);
	CHECK(tap(bar, row(bar, "Disconnect")->rect, 1000).action == Action::None);
	CHECK(bar.asking() && bar.menuOpen() && !bar.deadline() && !bar.tick(60000));
	const auto* question = row(bar, "Files are still being copied. Disconnect anyway?");
	CHECK(question && !question->enabled);
	CHECK(tap(bar, question->rect, 60000).action == Action::None);
	CHECK(tap(bar, row(bar, "Disconnect")->rect, 60001).action == Action::Disconnect);
	std::ignore = tap(bar, find(bar, Action::More)->rect, 70000);
	std::ignore = tap(bar, row(bar, "Disconnect")->rect, 70000);
	std::ignore = tap(bar, { 600.0F, 2000.0F, 1.0F, 1.0F }, 70001);
	CHECK(!bar.asking() && !bar.menuOpen());

	/* a desktop keeps its bar */
	auto desktop = laidOut(true);
	CHECK(find(desktop, Action::Keyboard) == nullptr);
	CHECK(find(desktop, Action::More) == nullptr);
	CHECK(find(desktop, Action::Fullscreen) != nullptr);
	return 0;
}

/* the screens of this phone's own view */
static int checkTouchScreens()
{
	TopBar bar(true);
	auto state = phoneState();
	CHECK(state.screens.size() == 2);
	state.screens.at(0).primary = true;
	state.screens.at(1).height = 800;
	state.screens.at(0).shared = true;
	state.screens.at(1).shared = false;
	bar.setState(state);
	upright(bar);
	std::ignore = tap(bar, find(bar, Action::Screens)->rect);
	CHECK(bar.menuItems().size() == 3);
	CHECK(row(bar, "All screens")->on);
	CHECK(row(bar, "Screen 1 \xC2\xB7 1280 \xC3\x97 720 \xC2\xB7 main")->enabled);
	const auto* closed =
	    row(bar, "Screen 2 \xC2\xB7 1280 \xC3\x97 800 \xC2\xB7 not shared by the server");
	CHECK(closed && !closed->enabled);
	CHECK(tap(bar, closed->rect).action == Action::None);
	CHECK(bar.menuOpen());
	const auto click = tap(bar, bar.menuItems().at(1).rect);
	CHECK((click.action == Action::Screen) && (click.screen == 1) && !bar.menuOpen());
	/* one list at a time */
	std::ignore = tap(bar, find(bar, Action::Screens)->rect);
	std::ignore = tap(bar, find(bar, Action::More)->rect);
	CHECK(bar.menuOpen() && row(bar, "Info"));
	std::ignore = tap(bar, find(bar, Action::More)->rect);
	CHECK(!bar.menuOpen());
	/* an open list keeps every touch from the server */
	CHECK(!bar.takes(600.0F, 2000.0F));
	std::ignore = tap(bar, find(bar, Action::More)->rect);
	CHECK(bar.takes(600.0F, 2000.0F));
	/* fit is as large as 1:1 already */
	state.canActual = false;
	bar.setState(state);
	upright(bar);
	CHECK(bar.menuOpen() && !row(bar, "Actual size (1:1)")->enabled);
	/* a finger that slides off what it held does nothing */
	const auto info = row(bar, "Info")->rect;
	std::ignore = bar.hold(midX(info), midY(info));
	CHECK(bar.menuHovered().has_value());
	CHECK(bar.release(600.0F, 2300.0F, 0).action == Action::None);
	CHECK(bar.menuOpen() && !bar.menuHovered());
	return 0;
}

/* "Keep the bar visible" off: it hides, and a handle brings it back */
static int checkTouchHides()
{
	TopBar bar(true);
	bar.setState(phoneState());
	upright(bar);
	std::ignore = tap(bar, find(bar, Action::More)->rect, 1000);
	CHECK(tap(bar, row(bar, "Keep the bar visible")->rect, 1000).action == Action::Pin);
	CHECK(!bar.pinned() && bar.open());
	/* an open list does not hide under the finger */
	std::ignore = tap(bar, find(bar, Action::More)->rect, 2000);
	CHECK(!bar.deadline() && !bar.tick(90000) && bar.open());
	std::ignore = tap(bar, { 600.0F, 2000.0F, 1.0F, 1.0F }, 90000);
	CHECK(bar.deadline() == 90000 + TopBar::hideMs);
	CHECK(bar.tick(90000 + TopBar::hideMs) && !bar.open());
	for (auto* turn : { upright, onItsSide })
	{
		turn(bar);
		CHECK(bar.drawsBar(true) && !bar.drawsBar(false));
		CHECK(actions(bar.items()) == std::vector<Action>({ Action::Handle }));
		const auto handle = bar.bar();
		CHECK((handle.w >= 180.0F) && (handle.h >= 60.0F) && (handle.w < 300.0F));
		CHECK(bar.takes(midX(handle), midY(handle)) && !bar.takes(200.0F, midY(handle)));
	}
	CHECK(tap(bar, bar.bar(), 100000).action == Action::None);
	CHECK(bar.open() && (bar.items().size() == 4));
	CHECK(bar.deadline() == 100000 + TopBar::hideMs);
	return 0;
}

/* every language, upright and on its side: as high as a finger needs, nothing outside the safe
 * area, nothing over another, every text whole */
static int checkTouchFits()
{
	for (const auto lang : { Lang::En, Lang::Zh, Lang::Ja, Lang::Fr })
	{
		for (auto* turn : { upright, onItsSide })
		{
			for (size_t screens : { 2, 5, 16 })
			{
				auto state = phoneState(lang);
				state.files = true;
				state.copying = true;
				state.screens.resize(1);
				while (state.screens.size() < screens)
				{
					auto screen = state.screens.front();
					screen.number = static_cast<uint32_t>(state.screens.size()) + 1;
					screen.primary = false;
					screen.shared = false;
					state.screens.push_back(screen);
				}
				TopBar bar(true);
				bar.setState(state);
				bar.note(sdl::topbar::fingerNote(true, lang), 0);
				turn(bar);
				const bool side = turn == onItsSide;
				const float left = side ? 177.0F : 0.0F;
				const float right = side ? (2556.0F - 177.0F) : 1179.0F;
				const float top = side ? 0.0F : 177.0F;
				const float end = side ? 1179.0F : 2556.0F;
				const auto inside = [&](const sdl::topbar::Rect& r)
				{
					return (r.x >= left) && (r.x + r.w <= right) && (r.y >= top) &&
					       (r.y + r.h <= end) && (std::floor(r.x) == r.x);
				};
				CHECK(inside(bar.bar()) && inside(bar.noteRect()));
				CHECK(bar.items().size() == 5);
				float x = bar.bar().x;
				for (const auto& item : bar.items())
				{
					CHECK((item.rect.x == x) && (item.rect.h == 132.0F) && (item.rect.w >= 132.0F));
					/* its word is drawn at 11 points under its picture */
					CHECK((phoneMeasure(item.text) * 11.0F / 16.0F) <= item.rect.w);
					x += item.rect.w;
				}
				for (const auto place : { Action::Screens, Action::More })
				{
					std::ignore = tap(bar, find(bar, place)->rect);
					if (place == Action::More)
						std::ignore = tap(bar, bar.menuItems().back().rect); /* it asks */
					turn(bar);
					CHECK(bar.menuOpen() && (bar.menuItems().size() >= 3));
					/* 17 rows do not fit a phone on its side */
					if ((screens < 16) || !side)
						CHECK(inside(bar.menu()));
					float y = bar.menu().y;
					CHECK(y >= bar.bar().y + bar.bar().h);
					for (const auto& item : bar.menuItems())
					{
						CHECK((item.rect.y == y) && (item.rect.h >= 90.0F));
						y += item.rect.h;
						std::string whole;
						for (const auto& line : item.lines)
						{
							CHECK(phoneMeasure(line) <= item.rect.w);
							whole += line;
						}
						CHECK(whole.size() + item.lines.size() >= item.text.size());
					}
				}
			}
		}
	}
	return 0;
}

static int checkWrapped()
{
	using Lines = std::vector<std::string>;
	const auto letters = [](const std::string& text)
	{
		float n = 0.0F;
		for (const char c : text)
			n += ((static_cast<unsigned char>(c) & 0xC0U) != 0x80U) ? 1.0F : 0.0F;
		return n;
	};
	using sdl::topbar::wrapped;
	CHECK(wrapped("one two three", 7.0F, letters) == Lines({ "one two", "three" }) ||
	      wrapped("one two three", 7.0F, letters) == Lines({ "one", "two", "three" }));
	CHECK(wrapped("one two", 20.0F, letters) == Lines({ "one two" }));
	CHECK(wrapped("", 20.0F, letters).empty());
	/* a word wider than the row stays whole */
	CHECK(wrapped("a wonderful b", 5.0F, letters) == Lines({ "a", "wonderful", "b" }));
	/* no mark at a line's start */
	for (float width = 4.0F; width < 30.0F; width += 1.0F)
	{
		const std::string text = "滑动可移动指针，轻点即单击。拖动：轻点后立即再次按住并滑动。";
		std::string whole;
		for (const auto& line : wrapped(text, width, letters))
		{
			CHECK(letters(line) <= width);
			CHECK((line.rfind("，", 0) != 0) && (line.rfind("。", 0) != 0) &&
			      (line.rfind("：", 0) != 0));
			whole += line;
		}
		CHECK(whole == text);
	}
	return 0;
}

/* the phone's cameras: a row of More, then the list of them */
static int checkTouchCameras()
{
	TopBar bar(true);
	auto state = phoneState();
	const auto openMore = [&]()
	{
		bar.setState(state);
		upright(bar);
		if (!bar.menuOpen())
			tap(bar, find(bar, Action::More)->rect);
	};

	/* nothing to choose from: no row */
	openMore();
	for (const auto& item : bar.menuItems())
		CHECK(item.action != Action::Cameras);
	state.lenses = { "Back Camera" };
	state.lens = 0;
	openMore();
	for (const auto& item : bar.menuItems())
		CHECK(item.action != Action::Cameras);

	state.lenses = { "Back Camera", "Front Camera", "Back Ultra Wide Camera" };
	state.lens = 1;
	openMore();
	const auto* cameras = row(bar, "Camera: Front Camera");
	CHECK(cameras && (cameras->action == Action::Cameras));
	CHECK(tap(bar, cameras->rect).action == Action::None);
	CHECK(bar.menuOpen() && (bar.menuItems().size() == 3));
	CHECK(find(bar, Action::More)->on);
	CHECK(!row(bar, "Back Camera")->on && row(bar, "Front Camera")->on);
	const auto click = tap(bar, row(bar, "Back Ultra Wide Camera")->rect);
	CHECK((click.action == Action::Lens) && (click.screen == 2));
	CHECK(!bar.menuOpen());

	/* the chosen one is gone: no name, nothing ticked */
	state.lens.reset();
	openMore();
	cameras = row(bar, "Camera");
	CHECK(cameras);
	tap(bar, cameras->rect);
	CHECK(bar.menuItems().size() == 3);
	for (const auto& item : bar.menuItems())
		CHECK(!item.on);

	/* all gone while their list is open: it closes */
	state.lenses.clear();
	bar.setState(state);
	upright(bar);
	CHECK(!bar.menuOpen());
	return 0;
}

/* the owner's words */
static int checkTouchWords()
{
	using sdl::topbar::barWord;
	CHECK(barWord("Disconnect", Lang::Zh) == "断开");
	CHECK(barWord("Pointer", Lang::Ja) == "ポインター");
	CHECK(barWord("Files", Lang::Fr) == "Fichiers");
	CHECK(barWord("More", Lang::En) == "More");
	CHECK(barWord("Ctrl+Alt+Del", Lang::Fr) == "Ctrl+Alt+Del");
	for (const auto lang : { Lang::Zh, Lang::Ja, Lang::Fr })
	{
		for (const bool pointer : { true, false })
			CHECK(sdl::topbar::fingerNote(pointer, lang) !=
			      sdl::topbar::fingerNote(pointer, Lang::En));
	}
	/* the same English in the connection list: the same word there */
	for (const char* english : { "Keyboard", "Touch", "Pointer", "Screens", "Files", "More",
	                             "All screens", "main", "Fit to the screen", "Actual size (1:1)",
	                             "Info", "Keep the bar visible", "Disconnect", "Camera" })
	{
		for (const auto lang : { Lang::Zh, Lang::Ja, Lang::Fr })
		{
			CHECK(barWord(english, lang) != "");
			const auto list = sdl::shell::word(english, lang);
			CHECK((list == english) || (list == barWord(english, lang)));
		}
	}
	auto screen = twoScreens().screens.front();
	screen.primary = true;
	screen.shared = true;
	CHECK(sdl::topbar::touchScreenText(screen, Lang::Zh) == "屏幕 1 · 1280 × 720 · 主屏幕");
	/* a sentence stays longer than a word */
	TopBar bar(true);
	bar.setState(phoneState());
	bar.note("Files", 0);
	CHECK(bar.deadline() == TopBar::noteMs);
	bar.note(sdl::topbar::fingerNote(true, Lang::En), 0);
	CHECK(*bar.deadline() >= 4500);
	return 0;
}

/* Disconnect asks once: a stray press never ends the session */
static int checkDisconnect()
{
	auto bar = laidOut(true);
	auto r = find(bar, Action::Disconnect)->rect;
	auto click = bar.press(midX(r), midY(r), 1000);
	CHECK(click.taken && click.redraw && (click.action == Action::None));
	CHECK(bar.asking());
	bar.layout(measure);
	CHECK(find(bar, Action::Disconnect)->text == "Disconnect? yes");
	CHECK(bar.deadline() == 1000 + TopBar::confirmMs);
	r = find(bar, Action::Disconnect)->rect;
	click = bar.press(midX(r), midY(r), 2000);
	CHECK(click.action == Action::Disconnect);
	CHECK(!bar.asking());

	/* the question lapses */
	std::ignore = bar.press(midX(r), midY(r), 10000);
	CHECK(!bar.tick(10000 + TopBar::confirmMs - 1));
	CHECK(bar.tick(10000 + TopBar::confirmMs));
	CHECK(!bar.asking());
	bar.layout(measure);
	CHECK(find(bar, Action::Disconnect)->text == "Disconnect");
	r = find(bar, Action::Disconnect)->rect;
	CHECK(bar.press(midX(r), midY(r), 20000).action == Action::None);

	/* another item, or the session, takes the question back */
	const auto view = find(bar, Action::View)->rect;
	std::ignore = bar.press(midX(view), midY(view), 20001);
	CHECK(!bar.asking());
	std::ignore = bar.press(midX(r), midY(r), 30000);
	std::ignore = bar.press(640.0F, 500.0F, 30001);
	CHECK(!bar.asking());
	return 0;
}

/* The server's screens: a list under its item, a press picks one or all */
static int checkScreens()
{
	auto bar = laidOut(true);
	auto r = find(bar, Action::Screens)->rect;
	auto click = bar.press(midX(r), midY(r), 0);
	CHECK(click.taken && (click.action == Action::None) && bar.menuOpen());
	bar.layout(measure);
	const auto& menu = bar.menuItems();
	CHECK(menu.size() == 3);
	CHECK((menu.at(0).text == "All screens") && (menu.at(0).screen == 0) && !menu.at(0).on);
	CHECK((menu.at(1).text == "1: 1280 \xC3\x97 720 at 0,0 \xC2\xB7 primary") &&
	      (menu.at(1).screen == 1) && !menu.at(1).on);
	CHECK((menu.at(2).text == "2: 1280 \xC3\x97 720 at 1280,0") && menu.at(2).on);
	/* under the item, below the bar */
	CHECK(bar.menu().y >= bar.bar().y + bar.bar().h);
	CHECK(bar.menu().x == r.x);
	CHECK(bar.covers(midX(menu.at(1).rect), midY(menu.at(1).rect)));

	const auto one = menu.at(1).rect;
	click = bar.press(midX(one), midY(one), 10);
	CHECK(click.taken && (click.action == Action::Screen) && (click.screen == 1));
	CHECK(!bar.menuOpen());

	/* all of them */
	std::ignore = bar.press(midX(r), midY(r), 20);
	bar.layout(measure);
	const auto all = bar.menuItems().at(0).rect;
	click = bar.press(midX(all), midY(all), 30);
	CHECK((click.action == Action::Screen) && (click.screen == 0));

	/* its item again, or the session, closes the list */
	std::ignore = bar.press(midX(r), midY(r), 40);
	CHECK(bar.menuOpen());
	std::ignore = bar.press(midX(r), midY(r), 50);
	CHECK(!bar.menuOpen());
	std::ignore = bar.press(midX(r), midY(r), 60);
	click = bar.press(640.0F, 600.0F, 70);
	CHECK(!click.taken && !bar.menuOpen());

	/* a server that doesn't tell its screens: said, and no list */
	State none;
	auto old = laidOut(true, none);
	const auto* item = find(old, Action::Screens);
	CHECK((item->text == "Screens: not told") && !item->enabled);
	click = old.press(midX(item->rect), midY(item->rect), 0);
	CHECK(click.taken && (click.action == Action::None) && !old.menuOpen());
	return 0;
}

/* This device's own view of the screens: what it shows is ticked, not what the server sends, and
 * a screen outside the server's picture is gray with the reason */
static int checkOwnScreens()
{
	State state;
	state.screensTold = true;
	state.screens = sdl::overlay::parseScreens("1: 1280x720 at 0,0 (primary, shared); 2: 1280x720 "
	                                           "at 1280,0 (shared); 3: 800x600 at 2560,0");
	state.ownView = true;
	auto bar = laidOut(true, state);
	CHECK(find(bar, Action::Screens)->text == "Screens: all");
	CHECK(find(bar, Action::View)->enabled);

	state.ownScreen = 2;
	bar.setState(state);
	bar.layout(measure);
	CHECK(find(bar, Action::Screens)->text == "Screen 2 of 3");
	/* one screen is always fitted */
	CHECK(!find(bar, Action::View)->enabled);
	const auto r = find(bar, Action::Screens)->rect;
	std::ignore = bar.press(midX(r), midY(r), 0);
	bar.layout(measure);
	const auto menu = bar.menuItems();
	CHECK(menu.size() == 4);
	CHECK(!menu.at(0).on && !menu.at(1).on && menu.at(2).on && !menu.at(3).on);
	CHECK(menu.at(0).enabled && menu.at(1).enabled && menu.at(2).enabled && !menu.at(3).enabled);
	CHECK(menu.at(3).text == "3: 800 \xC3\x97 600 at 2560,0 \xC2\xB7 not shared by the server");

	/* the gray one does nothing, and the list stays open */
	auto click = bar.press(midX(menu.at(3).rect), midY(menu.at(3).rect), 10);
	CHECK(click.taken && (click.action == Action::None) && bar.menuOpen());
	click = bar.press(midX(menu.at(1).rect), midY(menu.at(1).rect), 20);
	CHECK((click.action == Action::Screen) && (click.screen == 1) && !bar.menuOpen());
	return 0;
}

/* The live pair, short */
static int checkShortPair()
{
	CHECK(sdl::topbar::shortPair(
	          "HEVC 4:4:4 10-bit: Kvazaar (software) \xC2\xBB libavcodec (software)") ==
	      "HEVC 4:4:4 10-bit \xC2\xB7 Kvazaar (sw) \xC2\xBB libavcodec (sw)");
	CHECK(sdl::topbar::shortPair(
	          "HEVC 4:4:4 8-bit: Kvazaar (software) \xC2\xBB VideoToolbox (hardware)") ==
	      "HEVC 4:4:4 8-bit \xC2\xB7 Kvazaar (sw) \xC2\xBB VideoToolbox (hw)");
	/* his RTX 5070, AV1 4:4:4 (2026-12-05): the bar said "libaom » dav1d", neither software nor
	 * hardware */
	CHECK(sdl::topbar::shortPair("AV1 4:4:4 8-bit: libaom (software) \xC2\xBB dav1d (software)") ==
	      "AV1 4:4:4 8-bit \xC2\xB7 libaom (sw) \xC2\xBB dav1d (sw)");
	CHECK(sdl::topbar::shortPair("HEVC 4:4:4 8-bit: Kvazaar \xC2\xBB no picture yet") ==
	      "HEVC 4:4:4 8-bit \xC2\xB7 Kvazaar \xC2\xBB no picture yet");
	CHECK(sdl::topbar::shortPair("").empty());
	return 0;
}

/* A window narrower than the bar: it starts at the left edge */
static int checkNarrow()
{
	TopBar bar(true);
	bar.setFrame(300.0F, 2.0F);
	bar.setState(twoScreens());
	bar.layout(measure);
	CHECK(bar.bar().x == 0.0F);
	CHECK(bar.bar().h == 52.0F);

	/* an odd width, a fractional scale: everything on whole pixels (text between two pixels
	 * blurs) */
	TopBar odd(true);
	odd.setFrame(1281.0F, 1.25F);
	odd.setState(twoScreens());
	odd.layout([](const std::string& text) { return 7.3F * static_cast<float>(text.size()); });
	std::vector<sdl::topbar::Rect> rects = { odd.bar() };
	for (const auto& item : odd.items())
		rects.push_back(item.rect);
	for (const auto& r : rects)
		CHECK((std::floor(r.x) == r.x) && (std::floor(r.w) == r.w) && (std::floor(r.h) == r.h));
	return 0;
}

/* A window per screen (/server-screens:...,windows, /multimon): one bar state for all of them;
 * the shown bar is drawn in the pointer's window only, the others draw nothing of it */
static int checkEachWindow()
{
	auto bar = laidOut();
	CHECK(!bar.drawsBar(true) && !bar.drawsBar(false));
	std::ignore = bar.reveal(0);
	CHECK(bar.drawsBar(true) && !bar.drawsBar(false));
	auto pinned = laidOut(true);
	CHECK(pinned.drawsBar(true) && !pinned.drawsBar(false));
	return 0;
}

/* /sdl-topbar:...,left|right: the bar against that edge; the top centre stays the default */
static int checkPlaces()
{
	using sdl::topbar::Option;
	using sdl::topbar::parseOption;
	using sdl::topbar::Place;
	const auto is = [](const std::optional<Option>& o, bool on, bool pinned, Place place)
	{ return o && (o->on == on) && (o->pinned == pinned) && (o->place == place); };
	CHECK(is(parseOption(""), true, false, Place::Centre));
	CHECK(is(parseOption("on"), true, false, Place::Centre));
	CHECK(is(parseOption("off"), false, false, Place::Centre));
	CHECK(is(parseOption("pin"), true, true, Place::Centre));
	CHECK(is(parseOption("pin,right"), true, true, Place::Right));
	CHECK(is(parseOption("on,left"), true, false, Place::Left));
	CHECK(is(parseOption("left"), true, false, Place::Left));
	CHECK(is(parseOption("right,pin"), true, true, Place::Right));
	for (const char* bad : { "pin,", ",pin", "pin,on", "left,right", "centre", "Left", "pin,,left",
	                         "top", "pin right" })
		CHECK(!parseOption(bad));

	/* the bar: against its edge */
	for (const auto place : { Place::Left, Place::Right, Place::Centre })
	{
		TopBar bar(true, place);
		bar.setFrame(1280.0F, 1.0F);
		bar.setState(twoScreens());
		bar.layout(measure);
		CHECK(bar.place() == place);
		const auto b = bar.bar();
		if (place == Place::Left)
		{
			CHECK(b.x == 0.0F);
		}
		else if (place == Place::Right)
		{
			CHECK(b.x + b.w == 1280.0F);
		}
		else
		{
			CHECK(std::abs((b.x + b.w / 2.0F) - 640.0F) <= 1.0F);
		}
		CHECK(b.x == std::floor(b.x)); /* whole pixels */
		/* its items follow it: the first starts where the bar does */
		CHECK(bar.items().front().rect.x == b.x);
	}

	return 0;
}

int TestSDLTopBar(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	for (auto* check :
	     { checkHidden,     checkShown,        checkNote,         checkFullscreenReveal,
	       checkHide,       checkItems,        checkDisconnect,   checkScreens,
	       checkOwnScreens, checkShortPair,    checkNarrow,       checkEachWindow,
	       checkPlaces,     checkTouch,        checkTouchScreens, checkTouchHides,
	       checkTouchFits,  checkTouchCameras, checkWrapped,      checkTouchWords })
	{
		const int rc = check();
		if (rc != 0)
			return rc;
	}
	return 0;
}
