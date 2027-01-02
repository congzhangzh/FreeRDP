/* The round button and its panel (sdl_panel_model): places, times, presses, keys, words. */

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "../../SDL3/sdl_panel_model.hpp"

using sdl::panel::Action;
using sdl::panel::Cell;
using sdl::panel::Change;
using sdl::panel::Device;
using sdl::panel::Frame;
using sdl::panel::Kept;
using sdl::panel::Key;
using sdl::panel::Kind;
using sdl::panel::Panel;
using sdl::panel::Rect;
using sdl::panel::Side;
using sdl::panel::State;
using sdl::shell::Lang;

#define CHECK(cond)                                              \
	if (!(cond))                                                 \
	{                                                            \
		(void)fprintf(stderr, "line %d: %s\n", __LINE__, #cond); \
		return __LINE__;                                         \
	}

static float scaleNow = 1.0F;

/* 7 points a letter, 13 a Chinese or Japanese one */
static float measure(const std::string& text)
{
	float w = 0.0F;
	for (const char c : text)
	{
		const auto u = static_cast<unsigned char>(c);
		if (u < 0x80U)
			w += 7.0F;
		else if (u >= 0xE0U)
			w += 13.0F;
		else if (u >= 0xC0U)
			w += 7.0F;
	}
	return w * scaleNow;
}

static State twoScreens(Lang lang = Lang::En)
{
	State state;
	state.lang = lang;
	state.screens = { { 1, true, true }, { 2, true, true } };
	state.live = "AV1 4:2:0 8-bit \xC2\xB7 libaom (sw) \xC2\xBB dav1d (sw)";
	state.key = "Ctrl+Alt+0";
	return state;
}

static void lay(Panel& panel, const State& state = twoScreens(), float width = 1280.0F,
                float height = 720.0F, float scale = 1.0F, bool touch = false)
{
	scaleNow = scale;
	Frame frame;
	frame.width = width;
	frame.height = height;
	frame.scale = scale;
	frame.touch = touch;
	panel.setFrame(frame);
	panel.setState(state);
	panel.layout(measure);
}

static float midX(const Rect& r)
{
	return r.x + (r.w / 2.0F);
}

static float midY(const Rect& r)
{
	return r.y + (r.h / 2.0F);
}

static const Cell* find(const Panel& panel, Action action, uint32_t value = 0)
{
	for (const auto& cell : panel.cells())
	{
		if ((cell.kind == Kind::Press) && (cell.action == action) && (cell.value == value))
			return &cell;
	}
	return nullptr;
}

static std::string textOf(const Cell& cell)
{
	std::string all;
	for (const auto& line : cell.lines)
		all += line;
	return all;
}

static bool says(const Panel& panel, const std::string& text)
{
	return std::any_of(panel.cells().begin(), panel.cells().end(),
	                   [&](const Cell& cell) { return textOf(cell) == text; });
}

static Panel::Result press(Panel& panel, const Rect& r, uint64_t now)
{
	return panel.press(midX(r), midY(r), now);
}

/* a press and its release on the button */
static void click(Panel& panel, uint64_t now)
{
	const auto r = panel.button();
	std::ignore = panel.press(midX(r), midY(r), now);
	std::ignore = panel.release(midX(r), midY(r), now);
}

static int checkButtonPlace()
{
	Panel panel;
	lay(panel);
	const auto r = panel.button();
	CHECK((r.w == 36.0F) && (r.h == 36.0F));
	CHECK((r.x + r.w <= 1280.0F) && (r.x + r.w > 1270.0F));
	CHECK(midY(r) == 180.0F); /* a quarter down */
	/* round: its square's corner is the session's, and so is the window's own corner */
	CHECK(panel.covers(midX(r), midY(r)) && !panel.covers(r.x + 1.0F, r.y + 1.0F));
	CHECK(!panel.covers(1279.0F, 0.0F) && !panel.press(1279.0F, 0.0F, 0).taken);
	CHECK(!panel.covers(1260.0F, 59.0F));

	/* never in the outer 60 points, wherever it was left */
	for (const uint32_t height : { 0U, 1000U })
	{
		Panel edge(Kept{ Side::Left, height, false });
		lay(edge);
		CHECK((edge.button().y >= 60.0F) && (edge.button().y + 36.0F <= 660.0F));
		CHECK((edge.button().x >= 0.0F) && (edge.button().x < 10.0F));
	}
	/* a low window: the middle; fingers need more */
	Panel low;
	lay(low, twoScreens(), 640.0F, 100.0F);
	CHECK(midY(low.button()) == 50.0F);
	Panel touch;
	lay(touch, twoScreens(), 1280.0F, 720.0F, 1.0F, true);
	CHECK(touch.button().w == 44.0F);
	Panel large;
	lay(large, twoScreens(), 2560.0F, 1440.0F, 2.0F);
	CHECK(large.button().w == 72.0F);
	return 0;
}

static int checkFades()
{
	Panel panel;
	lay(panel);
	/* still: nothing to wait for, so nothing is drawn again */
	CHECK(panel.faded() && !panel.deadline() && !panel.tick(100000));
	CHECK(panel.wake(1000) && !panel.faded() && (panel.deadline() == 4000U));
	CHECK(!panel.tick(3999) && panel.tick(4000) && panel.faded());
	CHECK(!panel.deadline() && !panel.tick(5000));

	/* the pointer near it: bright as long as it stays, 3 s more after it left */
	const auto r = panel.button();
	auto m = panel.motion(r.x - 50.0F, midY(r), 10000);
	CHECK(m.redraw && !m.taken && !panel.faded() && !panel.deadline());
	CHECK(!panel.tick(60000) && !panel.faded());
	CHECK(!panel.motion(300.0F, 500.0F, 60000).redraw && !panel.faded());
	CHECK(panel.deadline() == 63000U);
	CHECK(panel.tick(63000) && panel.faded());
	/* elsewhere it stays as it is */
	CHECK(!panel.motion(310.0F, 500.0F, 70000).redraw && !panel.deadline());
	/* the pointer left the window from beside it */
	std::ignore = panel.motion(r.x - 5.0F, midY(r), 80000);
	std::ignore = panel.leave(80100);
	CHECK(panel.deadline() == 83100U);

	Panel pinned(Kept{}, true);
	lay(pinned);
	CHECK(!pinned.faded() && !pinned.wake(5) && !pinned.deadline() && !pinned.tick(99999));

	Panel hidden(Kept{ Side::Right, 250, true });
	lay(hidden);
	const auto h = hidden.button();
	CHECK(!hidden.wake(10) && !hidden.deadline());
	CHECK(!hidden.covers(midX(h), midY(h)) && !hidden.press(midX(h), midY(h), 20).taken);
	CHECK(!hidden.motion(midX(h), midY(h), 30).redraw && !hidden.deadline());
	return 0;
}

static int checkDrag()
{
	Panel panel;
	lay(panel);
	const auto r = panel.button();
	CHECK(panel.press(midX(r), midY(r), 0).taken && !panel.open());
	/* a shaking hand is no drag */
	CHECK(panel.motion(midX(r) + 4.0F, midY(r), 10).taken);
	auto up = panel.release(midX(r) + 4.0F, midY(r), 20);
	CHECK(up.taken && (up.change == Change::None) && panel.open());
	panel.close(30);

	std::ignore = panel.press(midX(r), midY(r), 100);
	/* the session never sees it, wherever it goes */
	CHECK(panel.motion(700.0F, 400.0F, 110).taken && panel.motion(100.0F, 400.0F, 120).redraw);
	CHECK(panel.covers(100.0F, 400.0F));
	up = panel.release(100.0F, 400.0F, 130);
	CHECK(up.taken && (up.change == Change::Place) && !panel.open());
	CHECK((panel.kept().side == Side::Left) && (panel.kept().height == 556));
	lay(panel);
	CHECK((panel.button().x < 10.0F) && (std::fabs(midY(panel.button()) - 400.0F) <= 1.0F));

	/* into the corner: it stops before it, and that is what is kept */
	std::ignore = panel.press(midX(panel.button()), midY(panel.button()), 200);
	std::ignore = panel.motion(1279.0F, 0.0F, 210);
	std::ignore = panel.release(1279.0F, 0.0F, 220);
	CHECK((panel.kept().side == Side::Right) && (panel.kept().height == 108));
	/* a release without its press is not ours */
	CHECK(!panel.release(5.0F, 5.0F, 300).taken);
	return 0;
}

static int checkRows()
{
	Panel panel;
	lay(panel);
	CHECK(panel.cells().empty());
	click(panel, 0);
	CHECK(panel.open() && !panel.focused());
	lay(panel);
	std::vector<Action> order;
	for (const auto& cell : panel.cells())
	{
		if (cell.kind == Kind::Press)
			order.push_back(cell.action);
	}
	const std::vector<Action> want = { Action::Fullscreen, Action::CtrlAltDel, Action::Disconnect,
		                               Action::Screen,     Action::Screen,     Action::Screen,
		                               Action::View,       Action::View,       Action::Statistics,
		                               Action::Side,       Action::Side,       Action::Hide };
	CHECK(order == want);
	CHECK(says(panel, "Full screen") && says(panel, "Ctrl+Alt+Del") && says(panel, "USB: Off"));
	CHECK(says(panel, "Camera: Off") && says(panel, "Key: Ctrl+Alt+0"));
	CHECK(find(panel, Action::Screen, 0)->on && !find(panel, Action::Screen, 1)->on);
	CHECK(find(panel, Action::View, 1)->on && find(panel, Action::Statistics)->state == "Off");

	/* one screen: nothing to choose; only shown screens are ticked */
	auto state = twoScreens();
	state.screens.pop_back();
	state.fullscreen = state.usb = state.statistics = true;
	lay(panel, state);
	CHECK(!find(panel, Action::Screen, 0) && !says(panel, "Show") && says(panel, "Window"));
	CHECK(says(panel, "USB: On") && find(panel, Action::Statistics)->on);
	state = twoScreens();
	state.allScreens = false;
	state.screens.at(0).shown = false;
	state.screens.at(0).enabled = false;
	lay(panel, state);
	CHECK(!find(panel, Action::Screen, 0)->on && find(panel, Action::Screen, 2)->on);
	auto r = press(panel, find(panel, Action::Screen, 1)->rect, 5);
	CHECK(r.taken && (r.action == Action::None));

	/* watching only: grey, with its reason, and the next key passes over it */
	state = twoScreens();
	state.watchOnly = true;
	lay(panel, state);
	CHECK(!find(panel, Action::CtrlAltDel)->enabled);
	CHECK(says(panel, "You can only watch in this connection."));
	r = press(panel, find(panel, Action::CtrlAltDel)->rect, 5);
	CHECK(r.taken && (r.action == Action::None) && panel.open());

	/* no key: nothing else opens the panel, so the button can't be hidden */
	state = twoScreens();
	state.key.clear();
	lay(panel, state);
	CHECK(!find(panel, Action::Hide)->enabled && says(panel, "Key: Off"));
	std::ignore = press(panel, find(panel, Action::Hide)->rect, 5);
	CHECK(!panel.hidden());
	return 0;
}

/* sound and microphone: a row each, only where the client can switch them */
static int checkDevices()
{
	Panel panel;
	panel.toggle(0);
	auto state = twoScreens();
	lay(panel, state);
	CHECK(!find(panel, Action::Sound) && !find(panel, Action::Microphone) && !says(panel, "Sound"));

	state.sound = Device{ true, true, false };
	state.microphone = Device{ false, true, false };
	lay(panel, state);
	CHECK(says(panel, "Sound") && !says(panel, "From the next connection"));
	CHECK(find(panel, Action::Sound)->on && (find(panel, Action::Sound)->state == "On"));
	CHECK(!find(panel, Action::Microphone)->on);
	CHECK(find(panel, Action::Microphone)->state == "Off");
	/* it works at once, and the panel stays */
	auto r = press(panel, find(panel, Action::Microphone)->rect, 10);
	CHECK(r.taken && (r.action == Action::Microphone) && panel.open());
	r = press(panel, find(panel, Action::Sound)->rect, 20);
	CHECK((r.action == Action::Sound) && panel.open());

	/* a server that can't do it now: grey, never silent */
	state.microphone->live = false;
	CHECK(panel.setState(state));
	CHECK(!panel.setState(state));
	panel.layout(measure);
	CHECK(!find(panel, Action::Microphone)->enabled && says(panel, "From the next connection"));
	CHECK(press(panel, find(panel, Action::Microphone)->rect, 30).action == Action::None);

	/* while it records the button is marked and does not fade */
	panel.close(100);
	CHECK(!panel.recording() && panel.tick(3100) && panel.faded());
	state.microphone = Device{ true, true, true };
	CHECK(panel.setState(state) && panel.recording() && !panel.faded());
	CHECK(!panel.wake(4000) && !panel.deadline() && !panel.tick(9000) && !panel.faded());
	state.microphone->used = false;
	CHECK(panel.setState(state) && !panel.faded() && panel.tick(9001) && panel.faded());

	CHECK(sdl::panel::panelWord("Microphone", Lang::Zh) == "麦克风");
	CHECK(sdl::panel::panelWord("From the next connection", Lang::Fr) ==
	      "À la prochaine connexion");
	return 0;
}

static int checkCameras()
{
	Panel panel;
	auto state = twoScreens();
	lay(panel, state);
	/* plugged in: a question beside the button, which is not the server's */
	state.cameras = { { "Built-in", true, false, false }, { "USB Cam", true, false, false } };
	CHECK(panel.setState(state) && !panel.setState(state));
	panel.askCamera(1, 100);
	panel.layout(measure);
	CHECK(!panel.noteLines().empty() && (panel.noteCells().size() == 2) && !panel.open());
	const auto use = panel.noteCells().at(0).rect;
	const auto later = panel.noteCells().at(1).rect;
	const auto note = panel.noteRect();
	CHECK(note.contains(use.x, use.y) && note.contains(later.x + later.w - 1, later.y + later.h));
	CHECK((note.x + note.w <= panel.button().x) && panel.covers(note.x + 1, note.y + 1));
	auto r = press(panel, use, 200);
	CHECK(r.taken && (r.action == Action::Camera) && (r.value == 1) && !panel.open());
	panel.layout(measure);
	CHECK(panel.noteCells().empty() && !panel.covers(note.x + 1, note.y + 1));

	/* not now, 8 s, pulled out again: it goes and nothing is switched on */
	panel.askCamera(1, 1000);
	panel.layout(measure);
	r = press(panel, later, 1100);
	CHECK(r.taken && (r.action == Action::None) && panel.noteCells().empty());
	panel.askCamera(1, 2000);
	panel.layout(measure);
	CHECK(!panel.tick(9999) || !panel.noteCells().empty());
	CHECK(panel.tick(10000) && panel.noteCells().empty());
	panel.askCamera(1, 11000);
	panel.layout(measure);
	state.cameras.at(1).here = false;
	CHECK(panel.setState(state) && panel.noteCells().empty());

	/* a row for each one that is plugged in; its place stays */
	state.cameras = { { "Built-in", false, false, false }, { "USB Cam", true, true, false } };
	panel.toggle(12000);
	lay(panel, state);
	CHECK(!says(panel, "Built-in") && find(panel, Action::Camera, 1)->on);
	CHECK(find(panel, Action::Camera, 1)->state == "On");
	r = press(panel, find(panel, Action::Camera, 1)->rect, 12100);
	CHECK((r.action == Action::Camera) && (r.value == 1) && panel.open());
	/* the open panel shows the row: no question */
	panel.askCamera(1, 12200);
	panel.layout(measure);
	CHECK(panel.noteCells().empty());

	panel.close(13000);
	state.cameras.at(1).used = true;
	CHECK(panel.setState(state) && panel.filming() && !panel.tick(20000) && !panel.faded());
	return 0;
}

/* USB devices: like the cameras, and a question before one that is being written to goes */
static int checkUsb()
{
	Panel panel;
	auto state = twoScreens();
	state.usbDevices = { { "Stick", true, false },
		                 { "Scanner", false, false },
		                 { "USB Drive", true, false } };
	panel.toggle(0);
	lay(panel, state);
	CHECK(find(panel, Action::Usb, 0)->state == "Off" && !find(panel, Action::Usb, 1));
	CHECK(says(panel, "USB: Stick") && says(panel, "USB Drive") && !says(panel, "USB: Off"));
	auto r = press(panel, find(panel, Action::Usb, 0)->rect, 10);
	CHECK((r.action == Action::Usb) && (r.value == 0) && panel.open());
	state.usbDevices.at(0).on = true;
	CHECK(panel.setState(state) && !panel.setState(state));
	panel.layout(measure);
	CHECK(find(panel, Action::Usb, 0)->on);

	/* the question closes the open panel; nothing goes without the yes */
	panel.askWriting(0, 100);
	CHECK(!panel.open() && panel.questioned());
	panel.layout(measure);
	CHECK((panel.noteCells().size() == 2) && panel.noteCells().at(0).on);
	r = press(panel, panel.noteCells().at(1).rect, 200);
	CHECK(r.taken && (r.action == Action::None) && !panel.questioned());
	panel.askWriting(0, 300);
	panel.layout(measure);
	r = press(panel, panel.noteCells().at(0).rect, 400);
	CHECK((r.action == Action::UsbAnyway) && (r.value == 0) && !panel.questioned());

	/* plugged in: the same note as a camera's; gone, or used by now: no question left */
	state.usbDevices.at(1).here = true;
	CHECK(panel.setState(state));
	panel.askUsb(1, 1000);
	panel.layout(measure);
	r = press(panel, panel.noteCells().at(0).rect, 1100);
	CHECK((r.action == Action::Usb) && (r.value == 1));
	panel.askUsb(1, 1200);
	state.usbDevices.at(1).here = false;
	CHECK(panel.setState(state) && !panel.questioned());
	panel.askUsb(7, 1300);
	CHECK(!panel.questioned());

	/* what can't be used is said, in grey */
	panel.toggle(2000);
	state.usbClosed = 3;
	state.usbDevices.clear();
	lay(panel, state);
	CHECK(says(panel, "USB: Off"));
	CHECK(std::any_of(panel.cells().begin(), panel.cells().end(), [](const Cell& cell)
	                  { return textOf(cell).find("may not open 3 of") != std::string::npos; }));
	state.usbDevices = { { "Stick", true, false } };
	state.usbState = sdl::panel::Usb::Refused;
	lay(panel, state);
	CHECK(!find(panel, Action::Usb, 0) && says(panel, "USB: Off"));
	CHECK(std::any_of(panel.cells().begin(), panel.cells().end(),
	                  [](const Cell& cell)
	                  {
		                  return !cell.enabled &&
		                         (textOf(cell).find("This server takes") != std::string::npos);
	                  }));
	CHECK(!says(panel, "From the next connection"));
	/* no list, the user named what is shared; and no USB at all: not a word */
	state.usbState = sdl::panel::Usb::Unlisted;
	state.usb = true;
	lay(panel, state);
	CHECK(says(panel, "USB: On"));
	state.usbState = sdl::panel::Usb::None;
	state.usb = false;
	lay(panel, state);
	CHECK(std::none_of(panel.cells().begin(), panel.cells().end(), [](const Cell& cell)
	                   { return textOf(cell).find("USB") != std::string::npos; }));
	return 0;
}

/* the server may hold back what it is to write: a disk goes only after "eject it there first" */
static int checkEject()
{
	Panel panel;
	auto state = twoScreens();
	state.usbDevices = { { "Stick", true, true, true }, { "Scanner", true, true, false } };
	panel.toggle(0);
	lay(panel, state);
	const auto rowSays = [&](uint32_t place, const char* what)
	{ return textOf(*find(panel, Action::Usb, place)).find(what) != std::string::npos; };

	/* no disk: off at once */
	auto r = press(panel, find(panel, Action::Usb, 1)->rect, 10);
	CHECK((r.action == Action::Usb) && (r.value == 1));
	/* the first press only asks, the second one does it */
	r = press(panel, find(panel, Action::Usb, 0)->rect, 20);
	CHECK(r.redraw && (r.action == Action::None) && panel.open());
	panel.layout(measure);
	CHECK(find(panel, Action::Usb, 0)->danger && rowSays(0, "Eject"));
	r = press(panel, find(panel, Action::Usb, 0)->rect, 30);
	CHECK((r.action == Action::UsbAnyway) && (r.value == 0));
	/* forgotten after 8 s, or by another press */
	CHECK(press(panel, find(panel, Action::Usb, 0)->rect, 1000).action == Action::None);
	CHECK(!panel.tick(1000 + Panel::confirmMs) && panel.tick(1000 + Panel::askMs));
	panel.layout(measure);
	CHECK(!find(panel, Action::Usb, 0)->danger && !rowSays(0, "Eject"));
	CHECK(press(panel, find(panel, Action::Usb, 0)->rect, 10000).action == Action::None);
	CHECK(press(panel, find(panel, Action::Usb, 1)->rect, 10010).action == Action::Usb);
	CHECK(press(panel, find(panel, Action::Usb, 0)->rect, 10020).action == Action::None);

	/* Disconnect: the same two presses, other words */
	CHECK(press(panel, find(panel, Action::Disconnect)->rect, 10030).action == Action::None);
	panel.layout(measure);
	CHECK(find(panel, Action::Disconnect)->danger && !find(panel, Action::Usb, 0)->danger);
	CHECK(textOf(*find(panel, Action::Disconnect)).find("Stick") != std::string::npos);
	CHECK(press(panel, find(panel, Action::Disconnect)->rect, 10040).action == Action::Disconnect);
	CHECK(!panel.open());

	/* the window closes: a question, once. The program's end that follows at once is the same
	 * request; a second one later goes through */
	CHECK(!panel.mayLeave(20000) && panel.questioned() && !panel.mayLeave(20001));
	panel.layout(measure);
	CHECK((panel.noteCells().size() == 2) && (textOf(panel.noteCells().at(0)) == "Disconnect") &&
	      panel.questioned());
	CHECK(press(panel, panel.noteCells().at(0).rect, 20100).action == Action::Disconnect);
	CHECK(!panel.mayLeave(30000));
	panel.layout(measure);
	CHECK(press(panel, panel.noteCells().at(1).rect, 30100).action == Action::None);
	CHECK(!panel.questioned() && !panel.mayLeave(31000) && panel.mayLeave(32000));
	/* an answer never given asks again the next time */
	CHECK(panel.tick(31000 + Panel::askMs) && !panel.questioned() && !panel.mayLeave(50000));
	/* taken away meanwhile: nothing left to ask, and nothing to wait for */
	state.usbDevices.at(0).on = false;
	CHECK(panel.setState(state) && !panel.questioned() && panel.mayLeave(50001));
	return 0;
}

static int checkPresses()
{
	Panel panel;
	lay(panel);
	/* full screen and Ctrl+Alt+Del close it, the others leave it open */
	const std::vector<std::pair<Action, uint32_t>> all = { { Action::Fullscreen, 0 },
		                                                   { Action::CtrlAltDel, 0 },
		                                                   { Action::Screen, 2 },
		                                                   { Action::View, 0 },
		                                                   { Action::Statistics, 0 } };
	for (const auto& [action, value] : all)
	{
		if (!panel.open())
			panel.toggle(0);
		lay(panel);
		const auto r = press(panel, find(panel, action, value)->rect, 10);
		CHECK(r.taken && (r.action == action) && (r.value == value));
		CHECK(panel.open() == ((action != Action::Fullscreen) && (action != Action::CtrlAltDel)));
	}
	/* what is chosen already does nothing */
	lay(panel);
	CHECK(press(panel, find(panel, Action::View, 1)->rect, 10).action == Action::None);

	/* disconnect asks, for 3 s; another row takes the question back */
	auto r = press(panel, find(panel, Action::Disconnect)->rect, 1000);
	CHECK((r.action == Action::None) && panel.asking() && (panel.deadline() == 4000U));
	lay(panel);
	CHECK(says(panel, "Disconnect? Press again") && find(panel, Action::Disconnect)->danger);
	CHECK(panel.tick(4000) && !panel.asking() && !panel.deadline());
	std::ignore = press(panel, find(panel, Action::Disconnect)->rect, 5000);
	std::ignore = press(panel, find(panel, Action::Statistics)->rect, 5100);
	CHECK(!panel.asking());
	std::ignore = press(panel, find(panel, Action::Disconnect)->rect, 6000);
	r = press(panel, find(panel, Action::Disconnect)->rect, 6500);
	CHECK((r.action == Action::Disconnect) && !panel.open());

	/* beside it: closes, and the server sees no click */
	panel.toggle(7000);
	lay(panel);
	CHECK(panel.covers(5.0F, 5.0F));
	r = panel.press(5.0F, 5.0F, 7100);
	CHECK(r.taken && r.redraw && (r.action == Action::None) && !panel.open());
	CHECK(!panel.covers(5.0F, 5.0F));
	/* between two rows: nothing, and it stays */
	panel.toggle(7200);
	lay(panel);
	r = panel.press(panel.box().x + 1.0F, panel.box().y + 1.0F, 7300);
	CHECK(r.taken && (r.action == Action::None) && panel.open());
	/* the button closes it too */
	click(panel, 7400);
	CHECK(!panel.open());
	return 0;
}

static int checkHideAndSide()
{
	Panel panel;
	panel.toggle(0);
	lay(panel);
	CHECK(panel.box().x + panel.box().w <= panel.button().x);
	auto r = press(panel, find(panel, Action::Side, 1)->rect, 10);
	CHECK((r.change == Change::Place) && (r.action == Action::None) && panel.open());
	lay(panel);
	CHECK((panel.button().x < 10.0F) && (panel.box().x >= panel.button().x + 36.0F));

	r = press(panel, find(panel, Action::Hide)->rect, 1000);
	CHECK((r.change == Change::Hidden) && panel.hidden() && panel.open());
	lay(panel);
	CHECK(panel.noteLines().size() == 1);
	CHECK(panel.noteLines().at(0) == "The button is hidden. Ctrl+Alt+0 opens this panel.");
	CHECK(!panel.tick(8999) && panel.tick(9000));
	lay(panel);
	CHECK(panel.noteLines().empty() && (panel.noteRect().w == 0.0F));
	/* the key still opens it, and the same row brings the button back, without a note */
	panel.close(9100);
	panel.toggle(9200);
	lay(panel);
	CHECK(find(panel, Action::Hide)->on);
	r = press(panel, find(panel, Action::Hide)->rect, 9300);
	CHECK((r.change == Change::Hidden) && !panel.hidden());
	lay(panel);
	CHECK(panel.noteLines().empty());
	return 0;
}

static int checkCodecs()
{
	using sdl::panel::Codecs;
	using sdl::panel::Form;
	const std::vector<std::pair<Action, uint32_t>> all = {
		{ Action::Codec, 0 },    { Action::Codec, 2 },    { Action::Codec, 3 },
		{ Action::Codec, 4 },    { Action::Codec, 1 },    { Action::Colour, 0 },
		{ Action::Colour, 420 }, { Action::Colour, 444 }, { Action::Depth, 0 },
		{ Action::Depth, 8 },    { Action::Depth, 10 }
	};
	const auto enabled = [&](const Panel& panel)
	{
		std::string marks;
		for (const auto& [action, value] : all)
		{
			const auto* cell = find(panel, action, value);
			marks += !cell ? '?' : (cell->enabled ? 'x' : '-');
		}
		return marks;
	};

	/* no word of it without the state: a phone, a browser */
	Panel panel;
	panel.toggle(0);
	auto state = twoScreens();
	lay(panel, state);
	CHECK((enabled(panel) == "???????????") && !says(panel, "Colour"));

	/* HEVC in every form but 4:2:0 10-bit, AV1 4:2:0 8-bit, H.264 in both colours; no AV2 */
	Codecs codecs;
	codecs.live = true;
	codecs.can = { { 2, 420, 8 }, { 2, 444, 8 }, { 2, 444, 10 },
		           { 3, 420, 8 }, { 1, 420, 8 }, { 1, 444, 8 } };
	codecs.inUse = "HEVC 4:2:0 8-bit";
	state.codecs = codecs;
	CHECK(panel.setState(state) && !panel.setState(state));
	panel.layout(measure);
	CHECK(says(panel, "Codec") && says(panel, "Colour") && says(panel, "Depth"));
	CHECK(says(panel, "In use: HEVC 4:2:0 8-bit") && !says(panel, "From the next connection"));
	CHECK(enabled(panel) == "xxx-xxxxxxx");
	CHECK(find(panel, Action::Codec, 0)->on && find(panel, Action::Colour, 0)->on);
	CHECK(!find(panel, Action::Codec, 2)->on && find(panel, Action::Depth, 0)->on);

	/* each row offers only what goes with the two others */
	state.codecs->chosen = Form{ 2, 420, 0 };
	lay(panel, state);
	CHECK(enabled(panel) == "xxx-xxxxxx-");
	state.codecs->chosen = Form{ 0, 0, 10 };
	lay(panel, state);
	CHECK(enabled(panel) == "xx---x-xxxx");
	state.codecs->chosen = Form{ 3, 0, 0 };
	lay(panel, state);
	CHECK(enabled(panel) == "xxx-xxx-xx-");

	/* a press at once, the panel stays; what is chosen already asks nothing */
	auto r = press(panel, find(panel, Action::Codec, 2)->rect, 10);
	CHECK((r.action == Action::Codec) && (r.value == 2) && panel.open());
	CHECK(state.codecs->with(r.action, r.value) == (Form{ 2, 0, 0 }));
	CHECK(state.codecs->with(Action::Colour, 420) == (Form{ 3, 420, 0 }));
	CHECK(press(panel, find(panel, Action::Codec, 3)->rect, 11).action == Action::None);
	CHECK(press(panel, find(panel, Action::Colour, 444)->rect, 12).action == Action::None);

	/* one is on its way: nothing else can be pressed. Nothing else comes with it */
	state.codecs->waiting = true;
	CHECK(panel.setState(state));
	panel.layout(measure);
	CHECK((enabled(panel) == "-----------") && !says(panel, "From the next connection"));
	state.codecs->waiting = false;

	/* another server: grey, and it says when */
	state.codecs->live = false;
	state.codecs->inUse.clear();
	lay(panel, state);
	CHECK((enabled(panel) == "-----------") && says(panel, "From the next connection"));
	CHECK(press(panel, find(panel, Action::Codec, 2)->rect, 13).action == Action::None);

	/* the button to keep it: only when another program can, only for a choice of this session */
	CHECK(!find(panel, Action::Keep, 0));
	state.codecs->keeps = true;
	lay(panel, state);
	CHECK(find(panel, Action::Keep, 0) && !find(panel, Action::Keep, 0)->enabled);
	state.codecs->live = true;
	lay(panel, state);
	CHECK(!find(panel, Action::Keep, 0)->enabled);
	state.codecs->keepable = true;
	CHECK(panel.setState(state));
	panel.layout(measure);
	CHECK(find(panel, Action::Keep, 0)->enabled && says(panel, "Keep for this computer"));
	r = press(panel, find(panel, Action::Keep, 0)->rect, 14);
	CHECK((r.action == Action::Keep) && panel.open());
	state.codecs->waiting = true;
	lay(panel, state);
	CHECK(!find(panel, Action::Keep, 0)->enabled);

	using sdl::panel::formText;
	CHECK(formText({ 2, 444, 10 }, Lang::En) == "HEVC 4:4:4 10-bit");
	CHECK(formText({ 0, 444, 0 }, Lang::Zh) == "4:4:4");
	CHECK((formText({}, Lang::En) == "Automatic") && (formText({}, Lang::Zh) == "自动"));
	return 0;
}

static int checkKeys()
{
	Panel panel;
	lay(panel);
	CHECK(!panel.key(Key::Next, 0).taken);
	panel.toggle(0);
	lay(panel);
	/* opened by the key: the first row is marked, every enabled one is reached, both ways */
	CHECK(panel.focused() && (panel.cells().at(*panel.focused()).action == Action::Fullscreen));
	std::vector<size_t> seen;
	for (int i = 0; i < 12; i++)
	{
		seen.push_back(*panel.focused());
		CHECK(panel.key(Key::Next, 1).redraw);
		lay(panel);
	}
	CHECK(*panel.focused() == seen.at(0));
	std::sort(seen.begin(), seen.end());
	CHECK(std::unique(seen.begin(), seen.end()) == seen.end());
	std::ignore = panel.key(Key::Previous, 1);
	CHECK(panel.cells().at(*panel.focused()).action == Action::Hide);
	auto r = panel.key(Key::Press, 2);
	CHECK(panel.hidden() && (r.change == Change::Hidden));
	r = panel.key(Key::Close, 3);
	CHECK(r.taken && r.redraw && !panel.open());

	/* disconnect by keys: twice */
	panel.toggle(10);
	lay(panel);
	std::ignore = panel.key(Key::Next, 11);
	std::ignore = panel.key(Key::Next, 12);
	CHECK(panel.key(Key::Press, 13).action == Action::None);
	lay(panel);
	CHECK(panel.key(Key::Press, 14).action == Action::Disconnect);
	/* opened with the pointer: nothing is marked before a key moves */
	click(panel, 20);

	/* a grey row is passed over, both ways */
	Panel watching;
	auto state = twoScreens();
	state.watchOnly = true;
	watching.toggle(0);
	lay(watching, state);
	CHECK(!find(watching, Action::CtrlAltDel)->enabled);
	for (const auto way : { Key::Next, Key::Previous })
	{
		for (size_t i = 0; i < 2 * watching.cells().size(); i++)
		{
			CHECK(watching.key(way, 1).redraw && watching.focused());
			CHECK(watching.cells().at(*watching.focused()).enabled);
		}
	}
	return 0;
}

/* every size, scale and language: inside the window, no text wider than its place, everything
 * reached with the keys */
static int checkFits()
{
	struct Size
	{
		float w;
		float h;
		float scale;
		bool touch;
	};
	for (const auto& size : { Size{ 640, 480, 1, false },
	                          { 640, 480, 2, false },
	                          { 1280, 720, 1, false },
	                          { 3840, 2160, 2, false },
	                          { 390, 844, 1, true },
	                          { 844, 390, 1, true },
	                          { 1170, 2532, 3, true } })
	{
		for (const auto lang : { Lang::En, Lang::Zh, Lang::Ja, Lang::Fr })
		{
			auto state = twoScreens(lang);
			state.watchOnly = true;
			for (uint32_t n = 3; n <= 6; n++)
				state.screens.push_back({ n, true, true });
			Panel panel;
			panel.toggle(0);
			const auto again = [&]() { lay(panel, state, size.w, size.h, size.scale, size.touch); };
			again();
			const auto box = panel.box();
			CHECK((box.x >= 0.0F) && (box.y >= 0.0F));
			CHECK((box.x + box.w <= size.w) && (box.y + box.h <= size.h));
			for (const auto& cell : panel.cells())
			{
				CHECK(!cell.lines.empty());
				CHECK((cell.rect.x >= box.x) && (cell.rect.x + cell.rect.w <= box.x + box.w));
				float room = cell.rect.w;
				if (cell.kind == Kind::Press)
					room -= 20.0F * size.scale;
				if (!cell.state.empty())
					room -= measure(cell.state) + (10.0F * size.scale);
				for (const auto& line : cell.lines)
					CHECK(measure(line) <= room + 1.0F);
				CHECK(static_cast<float>(cell.lines.size()) * 19.0F * size.scale <=
				      cell.rect.h + 1.0F);
				if (size.touch && (cell.kind == Kind::Press))
					CHECK(cell.rect.h >= 44.0F * size.scale);
			}
			/* no two rows over each other */
			for (size_t i = 0; i < panel.cells().size(); i++)
			{
				for (size_t j = i + 1; j < panel.cells().size(); j++)
				{
					const auto& a = panel.cells().at(i).rect;
					const auto& b = panel.cells().at(j).rect;
					CHECK((a.x + a.w <= b.x) || (b.x + b.w <= a.x) || (a.y + a.h <= b.y) ||
					      (b.y + b.h <= a.y));
				}
			}
			for (size_t i = 0; i < panel.cells().size(); i++)
			{
				std::ignore = panel.key(Key::Next, 1);
				again();
				CHECK(panel.focused().has_value());
				const auto& r = panel.cells().at(*panel.focused()).rect;
				CHECK((r.y >= box.y) && (r.y + r.h <= box.y + box.h));
			}
		}
	}
	return 0;
}

static int checkScroll()
{
	Panel panel;
	panel.toggle(0);
	lay(panel, twoScreens(), 640.0F, 300.0F);
	const auto top = panel.cells().at(0).rect.y;
	const auto mark = panel.scrollMark();
	CHECK((mark.h > 0.0F) && (mark.h < panel.box().h));
	auto r = panel.wheel(300.0F, 100.0F, 1.0F);
	CHECK(r.taken && r.redraw);
	lay(panel, twoScreens(), 640.0F, 300.0F);
	CHECK((panel.cells().at(0).rect.y < top) && (panel.scrollMark().y > mark.y));
	/* a row scrolled out of the panel is not pressed through its edge */
	const auto gone = panel.cells().at(0).rect;
	CHECK(gone.y < panel.box().y);
	CHECK(panel.press(midX(gone), panel.box().y - 1.0F, 5).action == Action::None);
	panel.toggle(6);
	if (!panel.open())
		panel.toggle(7);
	lay(panel);
	CHECK((panel.scrollMark().h == 0.0F) && !panel.wheel(5.0F, 5.0F, 1.0F).redraw);
	panel.close(8);
	CHECK(!panel.wheel(5.0F, 5.0F, 1.0F).taken);
	return 0;
}

static Panel::Result tap(Panel& panel, const Rect& r, uint64_t now);

static int checkPhone()
{
	Panel panel;
	click(panel, 0);
	panel.toggle(0);
	lay(panel, twoScreens(), 390.0F, 844.0F, 1.0F, true);
	const auto box = panel.box();
	CHECK((box.x == 0.0F) && (box.w == 390.0F) && (box.y + box.h == 844.0F));
	CHECK(find(panel, Action::Keyboard) && find(panel, Action::Finger));
	CHECK(!find(panel, Action::Fullscreen) && !find(panel, Action::Hide));
	CHECK(panel.cells().at(0).action == Action::Keyboard);
	/* the way to the other computers, only where there is a list of them */
	CHECK(!find(panel, Action::Computers));
	auto state = twoScreens(Lang::Zh);
	state.computers = true;
	lay(panel, state, 390.0F, 844.0F, 1.0F, true);
	const auto* computers = find(panel, Action::Computers);
	CHECK(computers && (textOf(*computers) == "\xE8\xAE\xA1\xE7\xAE\x97\xE6\x9C\xBA"));
	CHECK((tap(panel, computers->rect, 10).action == Action::Computers) && !panel.open());
	return 0;
}

/* a finger down, moved, lifted */
static Panel::Result slide(Panel& panel, float x, float fromY, float toY, uint64_t now)
{
	std::ignore = panel.press(x, fromY, now);
	std::ignore = panel.motion(x, toY, now);
	return panel.release(x, toY, now);
}

static Panel::Result tap(Panel& panel, const Rect& r, uint64_t now)
{
	std::ignore = panel.press(midX(r), midY(r), now);
	return panel.release(midX(r), midY(r), now);
}

/* the button for the on-screen keyboard: only without a real one, always above it */
static int checkKeyboardButton()
{
	Panel desk;
	lay(desk);
	CHECK(desk.keyboardButton().w == 0.0F);

	Panel panel;
	lay(panel, twoScreens(), 390.0F, 844.0F, 1.0F, true);
	const auto first = panel.button();
	const auto second = panel.keyboardButton();
	CHECK((second.w == 44.0F) && (second.x == first.x) && (second.y >= first.y + first.h));
	CHECK(panel.covers(midX(second), midY(second)));
	auto r = tap(panel, second, 1);
	CHECK(r.taken && (r.action == Action::Keyboard) && !panel.open());
	/* dragged by it, they move together and nothing is pressed */
	r = slide(panel, midX(second), midY(second), midY(second) + 200.0F, 2);
	CHECK(r.taken && (r.action == Action::None) && (r.change == Change::Place));
	lay(panel, twoScreens(), 390.0F, 844.0F, 1.0F, true);
	CHECK(std::fabs(panel.button().y - (first.y + 200.0F)) <= 1.0F);
	/* one that the system took does nothing */
	std::ignore = panel.press(midX(panel.button()), midY(panel.button()), 3);
	CHECK((panel.release(-1.0F, -1.0F, 3).action == Action::None) && !panel.open());

	auto typing = twoScreens();
	typing.typing = true;
	lay(panel, typing, 390.0F, 844.0F, 1.0F, true);
	CHECK((panel.keyboardButton().w == 0.0F) && !panel.covers(midX(second), midY(second)));

	/* the keyboard is there: both stand above it, upright and lying down */
	auto shown = twoScreens();
	shown.keyboard = true;
	for (const auto& [w, h, covered] :
	     { std::make_tuple(390.0F, 844.0F, 380.0F), std::make_tuple(844.0F, 390.0F, 240.0F) })
	{
		shown.covered = covered;
		for (const uint32_t height : { 0U, 250U, 1000U })
		{
			Panel at(Kept{ Side::Right, height, false });
			lay(at, shown, w, h, 1.0F, true);
			CHECK(at.button().y >= 0.0F);
			CHECK(at.keyboardButton().y + 44.0F <= h - covered);
		}
	}
	return 0;
}

/* on a phone the open panel never covers what closes it, and a finger scrolls it */
static int checkFingers()
{
	bool scrolled = false;
	for (const auto& [w, h] : { std::make_pair(390.0F, 844.0F), std::make_pair(844.0F, 390.0F) })
	{
		for (const uint32_t height : { 0U, 250U, 500U, 700U, 1000U })
		{
			Panel panel(Kept{ Side::Right, height, false });
			panel.toggle(0);
			auto state = twoScreens();
			state.files = true;
			state.lenses = { "Back", "Front" };
			state.lens = 1;
			const auto again = [&]() { lay(panel, state, w, h, 1.0F, true); };
			again();
			const auto box = panel.box();
			CHECK((box.y >= 0.0F) && (box.y + box.h <= h) && (box.h >= 120.0F));
			for (const auto& b : { panel.button(), panel.keyboardButton() })
				CHECK((b.x >= box.x + box.w) || (b.x + b.w <= box.x) || (b.y >= box.y + box.h) ||
				      (b.y + b.h <= box.y));

			/* from a row: it scrolls, the row is not pressed */
			const auto leave = panel.cells().at(0).rect;
			CHECK(panel.cells().at(0).action == Action::Keyboard);
			auto r = slide(panel, midX(leave), midY(leave), midY(leave) - 60.0F, 1);
			CHECK(r.taken && (r.action == Action::None) && panel.open());
			again();
			/* as far as the finger went, nothing when all of it is seen */
			const float moved = leave.y - panel.cells().at(0).rect.y;
			const bool more = panel.scrollMark().h > 0.0F;
			CHECK((moved > 0.0F) == more);
			CHECK((moved >= 0.0F) && (moved <= 60.0F));
			scrolled = scrolled || (moved == 60.0F);
			/* to the end: the last row can be reached, no further */
			r = slide(panel, box.x + 30.0F, box.y + 10.0F, box.y - 5000.0F, 2);
			again();
			const auto& last = panel.cells().back().rect;
			CHECK((last.y + last.h <= box.y + box.h) && (last.y + last.h > box.y + box.h - 30.0F));
			/* the button closes it */
			std::ignore = tap(panel, panel.button(), 3);
			CHECK(!panel.open());
		}
	}

	CHECK(scrolled);

	/* what a tap does; the panel makes way for what needs the picture */
	Panel panel;
	auto state = twoScreens();
	state.files = true;
	state.lenses = { "Back", "Front" };
	state.lens = 1;
	const auto press = [&](Action action, uint32_t value)
	{
		if (!panel.open())
			panel.toggle(0);
		lay(panel, state, 800.0F, 2000.0F, 1.0F, true);
		for (const auto& cell : panel.cells())
		{
			if ((cell.action == action) && (cell.value == value))
				return tap(panel, cell.rect, 1);
		}
		return Panel::Result{};
	};
	for (const auto action : { Action::Keyboard, Action::Finger, Action::Files })
		CHECK((press(action, 0).action == action) && !panel.open());
	auto r = press(Action::Lens, 0);
	CHECK((r.action == Action::Lens) && (r.value == 0) && panel.open());
	CHECK(press(Action::Lens, 1).action == Action::None); /* it is so already */
	/* between the two views neither is on, and both can be picked */
	state.fit = false;
	state.between = true;
	CHECK(press(Action::View, 0).action == Action::View);
	CHECK(press(Action::View, 1).action == Action::View);
	state.fit = true;
	state.between = false;
	state.canActual = false;
	CHECK(press(Action::View, 0).action == Action::None);
	/* files are being copied: said before the second press ends the session */
	state.copying = true;
	CHECK(press(Action::Disconnect, 0).action == Action::None);
	lay(panel, state, 800.0F, 2000.0F, 1.0F, true);
	const auto* asks = find(panel, Action::Disconnect);
	CHECK(asks && asks->danger && (textOf(*asks).rfind("Files are still being copied.", 0) == 0));
	CHECK(press(Action::Disconnect, 0).action == Action::Disconnect);
	return 0;
}

static int checkKept()
{
	using sdl::panel::fromText;
	using sdl::panel::toText;
	const Kept left{ Side::Left, 612, true };
	const auto back = fromText(toText(left));
	CHECK((back.side == Side::Left) && (back.height == 612) && back.hidden);
	for (const std::string broken :
	     { "", "side=up\nheight=-3\nhidden=maybe\n", "height=99999999999999\n", "height=\n",
	       "\x01\x02\xFF", "{ \"side\": \"left\" }" })
	{
		const auto kept = fromText(broken);
		CHECK((kept.side == Side::Right) && (kept.height == 250) && !kept.hidden);
	}
	CHECK(fromText("height=5000").height == 1000);

	const auto start = [](const Kept& kept, const char* value, bool key)
	{ return sdl::panel::startWith(kept, sdl::topbar::parseOption(value), key); };
	const Kept hidden{ Side::Left, 400, true };
	/* nothing given: as it was left, but never without any way in */
	CHECK(sdl::panel::startWith(hidden, std::nullopt, true).hidden);
	CHECK(!sdl::panel::startWith(hidden, std::nullopt, false).hidden);
	/* every old value */
	CHECK(!start(hidden, "on", true).hidden && !start(hidden, "", true).hidden);
	CHECK(start({}, "off", true).hidden && start({}, "off", false).hidden);
	CHECK(!start(hidden, "pin", true).hidden);
	CHECK(start(hidden, "on", true).side == Side::Left);
	CHECK(start(hidden, "pin,right", true).side == Side::Right);
	CHECK(start({}, "on,left", true).side == Side::Left);
	CHECK(start({}, "on", true).side == Side::Right);

	/* only what the user changed is kept, not the command line's */
	const Kept run = start({ Side::Right, 300, false }, "off,left", true);
	auto kept = sdl::panel::changed({ Side::Right, 300, false }, run, Change::None);
	CHECK((kept.side == Side::Right) && !kept.hidden);
	kept = sdl::panel::changed({ Side::Right, 300, false }, run, Change::Place);
	CHECK((kept.side == Side::Left) && !kept.hidden);
	kept = sdl::panel::changed({ Side::Right, 300, false }, run, Change::Hidden);
	CHECK((kept.side == Side::Right) && kept.hidden);
	return 0;
}

static int checkWords()
{
	using sdl::panel::panelWord;
	for (const char* english : { "Keyboard",
	                             "Files",
	                             "Files are still being copied. Press again to disconnect",
	                             "Touch",
	                             "Pointer",
	                             "Full screen",
	                             "Window",
	                             "Disconnect",
	                             "Disconnect? Press again",
	                             "You can only watch in this connection.",
	                             "Screen",
	                             "Show",
	                             "All screens",
	                             "Screen {n}",
	                             "Picture",
	                             "Fit",
	                             "Actual size",
	                             "Connection",
	                             "Live statistics",
	                             "Devices",
	                             "Camera",
	                             "On",
	                             "Off",
	                             "This button",
	                             "Side",
	                             "Right",
	                             "Left",
	                             "Hide the button",
	                             "{device} is still being written to. Take it away anyway?",
	                             "Take it away",
	                             "{device} can't be opened.",
	                             "The remote computer doesn't take {device}.",
	                             "USB: this program may not open {n} of this computer's devices.",
	                             "Colour",
	                             "Depth",
	                             "Automatic",
	                             "In use",
	                             "there",
	                             "here",
	                             "graphics card",
	                             "processor",
	                             "The server can't send {form}. Still {old}.",
	                             "The server stopped sending {form}. Now {new}.",
	                             "Key: {key}",
	                             "The button is hidden. {key} opens this panel." })
	{
		CHECK(panelWord(english, Lang::En) == english);
		for (const auto lang : { Lang::Zh, Lang::Ja, Lang::Fr })
		{
			const auto other = panelWord(english, lang);
			CHECK(!other.empty() && (other != english));
			for (const char* mark : { "{n}", "{key}", "{device}", "{form}", "{old}", "{new}" })
				CHECK((other.find(mark) == std::string::npos) ==
				      (std::string(english).find(mark) == std::string::npos));
		}
	}
	using sdl::panel::languageOf;
	CHECK((languageOf("zh") == Lang::Zh) && (languageOf("ja") == Lang::Ja));
	CHECK((languageOf("fr") == Lang::Fr) && (languageOf("de") == Lang::En));
	Panel panel;
	panel.toggle(0);
	lay(panel, twoScreens(Lang::Fr));
	CHECK(says(panel, "Raccourci : Ctrl+Alt+0") && says(panel, "USB : Désactivé"));
	lay(panel, twoScreens(Lang::Zh));
	CHECK(says(panel, "摄像头：关") && says(panel, "屏幕 2"));
	return 0;
}

int TestSDLPanel(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	for (const auto check :
	     { checkButtonPlace, checkFades, checkDrag, checkRows, checkDevices, checkCodecs,
	       checkCameras, checkUsb, checkEject, checkPresses, checkHideAndSide, checkKeys, checkFits,
	       checkScroll, checkPhone, checkKeyboardButton, checkFingers, checkKept, checkWords })
	{
		if (const int rc = check())
			return rc;
	}
	return 0;
}
