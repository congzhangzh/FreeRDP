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
	state.live = "AV1 4:2:0 8-bit \xC2\xB7 libaom \xC2\xBB dav1d";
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

/* The handle, not the edge: the remote desktop's own top bar stays reachable */
static int checkHandle()
{
	auto bar = laidOut();
	const auto handle = bar.handle();
	CHECK(!bar.open());
	CHECK((handle.y == 0.0F) && (handle.w > 0.0F) && (handle.h > 0.0F));
	CHECK(midX(handle) == 640.0F);

	/* the top edge away from the handle: nothing, and the session keeps the pointer */
	CHECK(!bar.motion(10.0F, 0.0F, 0));
	CHECK(!bar.tick(5000));
	CHECK(!bar.open());
	CHECK(!bar.takes(10.0F, 0.0F));
	CHECK(!bar.press(10.0F, 0.0F, 5000).taken);

	/* resting on the handle: opens after openMs, not before */
	CHECK(!bar.motion(midX(handle), 1.0F, 10000));
	CHECK(bar.deadline() == 10000 + TopBar::openMs);
	CHECK(!bar.tick(10000 + TopBar::openMs - 1));
	CHECK(!bar.open());
	CHECK(bar.tick(10000 + TopBar::openMs));
	CHECK(bar.open());

	/* passing over it is no rest */
	auto passing = laidOut();
	CHECK(!passing.motion(midX(handle), 1.0F, 0));
	CHECK(!passing.motion(midX(handle), 40.0F, 100));
	CHECK(!passing.deadline());
	CHECK(!passing.tick(1000));
	CHECK(!passing.open());

	/* the closed handle: its press is the bar's, its motion still the server's */
	auto clicked = laidOut();
	CHECK(clicked.takes(midX(handle), 1.0F));
	CHECK(!clicked.covers(midX(handle), 1.0F));
	const auto click = clicked.press(midX(handle), 1.0F, 0);
	CHECK(click.taken && click.redraw && (click.action == Action::None));
	CHECK(clicked.open());
	return 0;
}

/* Open: stays while the pointer is on it, hides hideMs after it left, unless pinned */
static int checkHide()
{
	auto bar = laidOut();
	std::ignore = bar.press(midX(bar.handle()), 1.0F, 0);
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
	std::ignore = left.press(midX(left.handle()), 1.0F, 0);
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
	CHECK(find(bar, Action::Info)->text == "AV1 4:2:0 8-bit \xC2\xB7 libaom \xC2\xBB dav1d");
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

/* The live pair, short */
static int checkShortPair()
{
	CHECK(sdl::topbar::shortPair(
	          "HEVC 4:4:4 10-bit: Kvazaar (software) \xC2\xBB libavcodec (software)") ==
	      "HEVC 4:4:4 10-bit \xC2\xB7 Kvazaar \xC2\xBB libavcodec");
	CHECK(sdl::topbar::shortPair(
	          "HEVC 4:4:4 8-bit: Kvazaar (software) \xC2\xBB VideoToolbox (hardware)") ==
	      "HEVC 4:4:4 8-bit \xC2\xB7 Kvazaar \xC2\xBB VideoToolbox (hw)");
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
	CHECK(bar.handle().w == 112.0F);
	CHECK(bar.bar().h == 52.0F);

	/* an odd width, a fractional scale: everything on whole pixels (text between two pixels
	 * blurs) */
	TopBar odd(true);
	odd.setFrame(1281.0F, 1.25F);
	odd.setState(twoScreens());
	odd.layout([](const std::string& text) { return 7.3F * static_cast<float>(text.size()); });
	std::vector<sdl::topbar::Rect> rects = { odd.handle(), odd.bar() };
	for (const auto& item : odd.items())
		rects.push_back(item.rect);
	for (const auto& r : rects)
		CHECK((std::floor(r.x) == r.x) && (std::floor(r.w) == r.w) && (std::floor(r.h) == r.h));
	return 0;
}

/* A window per screen (/server-screens:...,windows, /multimon): each window has its own handle,
 * placed for its own width; the open bar is drawn only in the window the pointer is in, and the
 * others' handles never move the bar's own frame (the product owner, 20261203.2: with a pin, only
 * the second window showed anything) */
static int checkEachWindow()
{
	/* the handle another window draws is where the bar's own window has it, for its width */
	auto bar = laidOut();
	CHECK(TopBar::handleRect(1280.0F, 1.0F).x == bar.handle().x);
	CHECK(TopBar::handleRect(1280.0F, 1.0F).w == bar.handle().w);
	const auto wide = TopBar::handleRect(1920.0F, 1.0F);
	CHECK(midX(wide) == 960.0F);
	CHECK(midX(bar.handle()) == 640.0F); /* untouched by another window's */
	const auto hidpi = TopBar::handleRect(2560.0F, 2.0F);
	CHECK((hidpi.w == 2.0F * bar.handle().w) && (hidpi.h == 2.0F * bar.handle().h));
	CHECK(midX(hidpi) == 1280.0F);
	CHECK((hidpi.x == std::floor(hidpi.x)) && (wide.x == std::floor(wide.x))); /* whole pixels */
	CHECK(TopBar::handleRect(0.0F, 0.0F).w > 0.0F);

	/* closed: every window draws its handle, the bar's own too */
	CHECK(bar.drawFor(true) == TopBar::Draw::Handle);
	CHECK(bar.drawFor(false) == TopBar::Draw::Handle);
	/* open: the bar in the pointer's window only */
	std::ignore = bar.motion(midX(bar.handle()), 1.0F, 0);
	std::ignore = bar.tick(TopBar::openMs);
	CHECK(bar.open());
	CHECK(bar.drawFor(true) == TopBar::Draw::Bar);
	CHECK(bar.drawFor(false) == TopBar::Draw::Handle);
	/* pinned: open from the start, the same rule */
	auto pinned = laidOut(true);
	CHECK(pinned.drawFor(true) == TopBar::Draw::Bar);
	CHECK(pinned.drawFor(false) == TopBar::Draw::Handle);
	return 0;
}

/* /sdl-topbar:...,left|right: the handle near that corner, the bar against that edge; the top
 * centre stays the default (the product owner: the centred handle sits over GNOME's clock) */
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

	/* the handle: a corner keeps cornerGap from its edge, in whole pixels, at any scale */
	const float gap = TopBar::cornerGap;
	CHECK(TopBar::handleRect(1280.0F, 1.0F, Place::Left).x == gap);
	const auto right = TopBar::handleRect(1280.0F, 1.0F, Place::Right);
	CHECK(right.x + right.w == 1280.0F - gap);
	const auto right2 = TopBar::handleRect(2560.0F, 2.0F, Place::Right);
	CHECK(right2.x + right2.w == 2560.0F - 2.0F * gap);
	CHECK(midX(TopBar::handleRect(1280.0F, 1.0F, Place::Centre)) == 640.0F);
	/* too narrow for a corner and its gap: centred */
	CHECK(midX(TopBar::handleRect(150.0F, 1.0F, Place::Left)) == 75.0F);

	/* the bar: against its edge; its own handle where handleRect puts it */
	for (const auto place : { Place::Left, Place::Right, Place::Centre })
	{
		TopBar bar(true, place);
		bar.setFrame(1280.0F, 1.0F);
		bar.setState(twoScreens());
		bar.layout(measure);
		CHECK(bar.place() == place);
		CHECK(bar.handle().x == TopBar::handleRect(1280.0F, 1.0F, place).x);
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

	/* a corner's handle opens the bar like the centre's */
	TopBar bar(false, Place::Right);
	bar.setFrame(1280.0F, 1.0F);
	bar.setState(twoScreens());
	bar.layout(measure);
	std::ignore = bar.motion(midX(bar.handle()), 1.0F, 0);
	CHECK(bar.tick(TopBar::openMs) && bar.open());
	return 0;
}

int TestSDLTopBar(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	for (auto* check : { checkHandle, checkHide, checkItems, checkDisconnect, checkScreens,
	                     checkShortPair, checkNarrow, checkEachWindow, checkPlaces })
	{
		const int rc = check();
		if (rc != 0)
			return rc;
	}
	return 0;
}
