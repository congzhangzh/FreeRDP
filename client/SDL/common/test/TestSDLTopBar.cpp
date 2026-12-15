#include <cmath>
#include <cstdio>
#include <tuple>
#include <string>
#include <vector>

#include "../../SDL3/sdl_topbar_model.hpp"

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

/* a phone or a tablet: the keyboard first, no full screen (it always is), no state-only items */
static int checkTouch()
{
	State state = twoScreens();
	state.touch = true;
	/* an iPhone in landscape: 874 points wide, 3 pixels a point */
	TopBar bar(true);
	bar.setFrame(2622.0F, 3.0F);
	bar.setState(state);
	bar.layout(measure);
	std::vector<Action> order;
	for (const auto& item : bar.items())
		order.push_back(item.action);
	CHECK(order ==
	      std::vector<Action>({ Action::Keyboard, Action::Screens, Action::View, Action::Info,
	                            Action::CtrlAltDel, Action::Disconnect, Action::Pin }));
	const auto box = bar.bar();
	CHECK((box.x > 0.0F) && (box.x + box.w <= 2622.0F));

	const auto* keyboard = find(bar, Action::Keyboard);
	CHECK(keyboard && (keyboard->text == "Keyboard") && !keyboard->on && keyboard->enabled);
	const auto click = bar.press(midX(keyboard->rect), midY(keyboard->rect), 0);
	CHECK(click.taken && (click.action == Action::Keyboard));

	/* shown: drawn as switched on */
	state.keyboard = true;
	bar.setState(state);
	bar.layout(measure);
	CHECK(find(bar, Action::Keyboard)->on);

	/* a desktop keeps its bar */
	auto desktop = laidOut(true);
	CHECK(find(desktop, Action::Keyboard) == nullptr);
	CHECK(find(desktop, Action::Fullscreen) != nullptr);
	return 0;
}

/* an iPhone: the bar stays out of the camera island and the rounded corners; upright it is too
 * wide, the Info item is short and the painter is told by how much */
static int checkSafeArea()
{
	State state = twoScreens();
	state.touch = true;
	state.live = "HEVC 4:2:0 10-bit - Kvazaar (sw) > libavcodec (sw)";
	TopBar bar(true);
	bar.setState(state);

	/* landscape, 874 x 402 points, 3 pixels a point: 59 points of island side and corner */
	bar.setFrame(2622.0F, 3.0F);
	bar.setSafe(177.0F, 0.0F, 177.0F);
	bar.layout(measure);
	auto box = bar.bar();
	CHECK((box.x >= 177.0F) && (box.x + box.w <= 2622.0F - 177.0F) && (box.y == 0.0F));
	CHECK(bar.tooWide() <= 1.0F);

	/* upright, 402 points wide, the island 59 points from the top */
	bar.setFrame(1206.0F, 3.0F);
	bar.setSafe(0.0F, 177.0F, 0.0F);
	bar.note("a note", 0);
	bar.layout(measure);
	box = bar.bar();
	CHECK(box.y == 177.0F);
	for (const auto& item : bar.items())
		CHECK(item.rect.y == 177.0F);
	CHECK(find(bar, Action::Info)->text == "Info");
	CHECK(std::fabs(bar.tooWide() - box.w / 1206.0F) < 0.001F);
	CHECK(bar.noteRect().y > 177.0F);
	/* a finger on an item, below the island, presses it */
	const auto* view = find(bar, Action::View);
	CHECK(bar.press(midX(view->rect), midY(view->rect), 0).action == Action::View);
	/* the screens' menu opens under the bar, not under the island */
	const auto* screens = find(bar, Action::Screens);
	std::ignore = bar.press(midX(screens->rect), midY(screens->rect), 0);
	bar.layout(measure);
	CHECK(bar.menuOpen() && (bar.menu().y > 177.0F));

	/* no safe insets (a desktop window): the long Info text, the bar at the top */
	bar.setFrame(8000.0F, 1.0F);
	bar.setSafe(0.0F, 0.0F, 0.0F);
	bar.layout(measure);
	CHECK(bar.bar().y == 0.0F);
	CHECK(find(bar, Action::Info)->text == state.live);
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
	for (auto* check : { checkHidden, checkShown, checkNote, checkFullscreenReveal, checkHide,
	                     checkItems, checkDisconnect, checkScreens, checkOwnScreens, checkShortPair,
	                     checkNarrow, checkEachWindow, checkPlaces, checkTouch, checkSafeArea })
	{
		const int rc = check();
		if (rc != 0)
			return rc;
	}
	return 0;
}
