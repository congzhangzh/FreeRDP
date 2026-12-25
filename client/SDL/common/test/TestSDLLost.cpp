/* The lines of a lost connection (sdl_lost_model): words, places, clicks, keys. */

#include <cstdio>
#include <string>

#include "../../SDL3/sdl_lost_model.hpp"

using sdl::lost::Action;
using sdl::lost::Frame;
using sdl::lost::Key;
using sdl::lost::Line;
using sdl::lost::Rect;

#define CHECK(cond)                                              \
	if (!(cond))                                                 \
	{                                                            \
		(void)fprintf(stderr, "line %d: %s\n", __LINE__, #cond); \
		return __LINE__;                                         \
	}

namespace
{
	constexpr uint32_t tab = 43;
	constexpr uint32_t enter = 40;
	constexpr uint32_t letter = 4;

	/* 7 points a letter, at the frame's scale */
	sdl::lost::Measure font(float scale)
	{
		return [scale](const std::string& text)
		{
			float w = 0.0F;
			for (const char c : text)
				w += ((static_cast<unsigned char>(c) & 0xC0U) == 0x80U) ? 0.0F : 7.0F * scale;
			return w;
		};
	}

	Frame window(float width, float scale = 1.0F, bool touch = false)
	{
		Frame frame;
		frame.width = width;
		frame.height = 600.0F * scale;
		frame.scale = scale;
		frame.touch = touch;
		return frame;
	}

	void show(Line& line, CLIENT_LOST_STATE state, const Frame& frame = window(1000.0F))
	{
		(void)line.setState(state);
		line.layout(frame, font(frame.scale));
	}

	bool inside(const Rect& in, const Rect& out)
	{
		return (in.w > 0.0F) && (in.h > 0.0F) && (in.x >= out.x) && (in.y >= out.y) &&
		       (in.x + in.w <= out.x + out.w) && (in.y + in.h <= out.y + out.h);
	}

	bool apart(const Rect& a, const Rect& b)
	{
		return (a.x + a.w <= b.x) || (b.x + b.w <= a.x) || (a.y + a.h <= b.y) || (b.y + b.h <= a.y);
	}

	Action tap(Line& line, uint32_t code, Key key, uint64_t now)
	{
		const auto action = line.keyDown(code, key, now).action;
		(void)line.keyUp(code);
		return action;
	}

	Action click(Line& line, size_t button)
	{
		const auto r = line.buttons().at(button).rect;
		(void)line.press(r.x + 1.0F, r.y + 1.0F);
		return line.release(r.x + 2.0F, r.y + 2.0F).action;
	}
}

static int words()
{
	Line line;
	line.layout(window(1000.0F), font(1.0F));
	CHECK(!line.visible() && !line.takesInput() && !line.darker() && line.buttons().empty());

	CHECK(line.setState(CLIENT_LOST_QUIET) && !line.setState(CLIENT_LOST_QUIET));
	show(line, CLIENT_LOST_QUIET);
	CHECK(line.words().size() == 1 && line.words()[0] == "No answer from the server…");
	CHECK(line.buttons().empty() && !line.darker() && line.takesInput());

	show(line, CLIENT_LOST_GONE);
	CHECK(line.words().size() == 1 && line.words()[0] == "Connection lost. Connecting again…");
	CHECK(line.buttons().size() == 1 && line.buttons()[0].text == "Stop");
	CHECK(line.darker() && line.takesInput());

	show(line, CLIENT_LOST_BACK);
	CHECK(line.words().size() == 1 && line.words()[0] == "Connected again");
	CHECK(line.buttons().empty() && !line.darker() && line.visible());

	show(line, CLIENT_LOST_ENDED);
	CHECK(line.words().size() == 1 && line.words()[0] == "Could not connect again.");
	CHECK(line.buttons().size() == 2 && line.buttons()[0].text == "Connect again" &&
	      line.buttons()[1].text == "Close");
	CHECK(line.darker() && line.takesInput());
	return 0;
}

static int places()
{
	for (const auto state :
	     { CLIENT_LOST_QUIET, CLIENT_LOST_GONE, CLIENT_LOST_BACK, CLIENT_LOST_ENDED })
	{
		for (const float width : { 1920.0F, 1000.0F, 420.0F, 320.0F, 240.0F })
		{
			for (const float scale : { 1.0F, 1.25F, 2.0F })
			{
				for (const bool touch : { false, true })
				{
					auto frame = window(width * scale, scale, touch);
					frame.top = 30.0F;
					frame.left = 20.0F;
					Line line;
					show(line, state, frame);
					const Rect free = { frame.left, frame.top, frame.width - frame.left,
						                frame.height - frame.top };
					CHECK(inside(line.box(), free));
					CHECK(inside(line.wordsPlace(), line.box()));
					/* at the top edge, in the middle */
					CHECK(line.box().y <= frame.top + (8.0F * scale) + 1.0F);
					const float left = line.box().x - free.x;
					const float right = free.x + free.w - line.box().x - line.box().w;
					CHECK((left - right < 2.0F) && (right - left < 2.0F));
					std::string all;
					for (const auto& w : line.words())
					{
						CHECK(font(scale)(w) <= line.wordsPlace().w);
						all += (all.empty() ? "" : " ") + w;
					}
					Line wide;
					show(wide, state);
					CHECK(all == wide.words()[0]);
					for (size_t i = 0; i < line.buttons().size(); i++)
					{
						const auto& b = line.buttons()[i];
						CHECK(inside(b.rect, line.box()) && apart(b.rect, line.wordsPlace()));
						CHECK(font(scale)(b.text) < b.rect.w);
						CHECK(!touch || (b.rect.h >= 44.0F * scale));
						CHECK((i == 0) || apart(b.rect, line.buttons()[i - 1].rect));
					}
				}
			}
		}
	}
	/* one row where there is room, else the buttons are under the words */
	Line line;
	show(line, CLIENT_LOST_ENDED);
	CHECK(line.buttons()[0].rect.y < line.wordsPlace().y + line.wordsPlace().h);
	show(line, CLIENT_LOST_ENDED, window(300.0F));
	CHECK(line.buttons()[0].rect.y >= line.wordsPlace().y + line.wordsPlace().h);
	return 0;
}

static int mouse()
{
	Line line;
	show(line, CLIENT_LOST_GONE);
	CHECK(click(line, 0) == Action::Stop);
	/* beside the button nothing happens, and the server gets nothing */
	auto r = line.press(500.0F, 500.0F);
	CHECK(r.taken && r.action == Action::None);
	const auto stop = line.buttons()[0].rect;
	r = line.release(stop.x + 1.0F, stop.y + 1.0F);
	CHECK(r.taken && r.action == Action::None);
	/* slid off the button */
	(void)line.press(stop.x + 1.0F, stop.y + 1.0F);
	CHECK(line.release(500.0F, 500.0F).action == Action::None);
	r = line.motion(stop.x + 1.0F, stop.y + 1.0F);
	CHECK(r.taken && r.redraw && line.hovered(0));
	CHECK(line.motion(500.0F, 500.0F).redraw && !line.hovered(0));

	show(line, CLIENT_LOST_ENDED);
	CHECK(click(line, 0) == Action::Again);
	CHECK(click(line, 1) == Action::Close);

	/* pressed on Stop, let go after the state changed: on none of the new buttons */
	show(line, CLIENT_LOST_GONE);
	(void)line.press(line.buttons()[0].rect.x + 1.0F, line.buttons()[0].rect.y + 1.0F);
	show(line, CLIENT_LOST_ENDED);
	for (const auto& b : line.buttons())
	{
		Line copy = line;
		CHECK(copy.release(b.rect.x + 1.0F, b.rect.y + 1.0F).action == Action::None);
	}
	return 0;
}

/* Tab and Enter are what people type in a shell */
static int stopByKeys()
{
	Line line;
	show(line, CLIENT_LOST_GONE);
	CHECK(!line.chosen(0));
	CHECK(tap(line, enter, Key::Press, 0) == Action::None);
	CHECK(tap(line, enter, Key::Press, 5000) == Action::None);

	CHECK(tap(line, tab, Key::Next, 10000) == Action::None && line.chosen(0));
	CHECK(tap(line, enter, Key::Press, 10999) == Action::None && !line.chosen(0));
	/* the early Enter took the choice away */
	CHECK(tap(line, enter, Key::Press, 12500) == Action::None);

	(void)tap(line, tab, Key::Next, 20000);
	CHECK(tap(line, letter, Key::Other, 21000) == Action::None && !line.chosen(0));
	CHECK(tap(line, enter, Key::Press, 22000) == Action::None);

	/* a second Tab counts anew */
	(void)tap(line, tab, Key::Next, 30000);
	(void)tap(line, tab, Key::Next, 30900);
	CHECK(tap(line, enter, Key::Press, 31500) == Action::None);

	(void)tap(line, tab, Key::Next, 40000);
	CHECK(tap(line, enter, Key::Press, 41000) == Action::Stop);
	return 0;
}

static int backTakesNothing()
{
	Line line;
	show(line, CLIENT_LOST_BACK);
	const auto box = line.box();
	const float x = box.x + 5.0F;
	const float y = box.y + 5.0F;
	CHECK(line.visible() && !line.takesInput());
	CHECK(!line.motion(x, y).taken && !line.press(x, y).taken && !line.release(x, y).taken);
	CHECK(!line.keyDown(letter, Key::Other, 0).taken && !line.keyUp(letter).taken);
	CHECK(!line.keyDown(enter, Key::Press, 0).taken && !line.keyUp(enter).taken);

	/* what went down under the line stays ours until it is let go, then it is the server's */
	show(line, CLIENT_LOST_GONE);
	CHECK(line.keyDown(letter, Key::Other, 0).taken && line.press(500.0F, 500.0F).taken);
	show(line, CLIENT_LOST_BACK);
	CHECK(line.keyDown(letter, Key::Other, 10).taken && line.keyUp(letter).taken);
	CHECK(line.release(500.0F, 500.0F).taken);
	CHECK(!line.keyDown(letter, Key::Other, 20).taken && !line.keyUp(letter).taken);
	CHECK(!line.press(500.0F, 500.0F).taken && !line.release(500.0F, 500.0F).taken);
	return 0;
}

static int onePressOneThing()
{
	Line line;
	show(line, CLIENT_LOST_GONE);
	(void)tap(line, tab, Key::Next, 0);
	CHECK(line.keyDown(enter, Key::Press, 2000).action == Action::Stop);
	show(line, CLIENT_LOST_ENDED);
	CHECK(line.chosen(0));
	/* still held: the system repeats it */
	for (uint64_t now = 2030; now < 5000; now += 30)
	{
		const auto r = line.keyDown(enter, Key::Press, now);
		CHECK(r.taken && r.action == Action::None);
	}
	CHECK(line.keyUp(enter).taken);
	CHECK(tap(line, enter, Key::Press, 5000) == Action::Again);

	/* held since before any line */
	(void)line.setState(CLIENT_LOST_FINE);
	CHECK(!line.keyDown(enter, Key::Press, 6000).taken);
	show(line, CLIENT_LOST_ENDED);
	auto r = line.keyDown(enter, Key::Press, 6030);
	CHECK(r.taken && r.action == Action::None);
	/* the window lost the keyboard meanwhile, the key was let go elsewhere */
	line.keysGone();
	CHECK(tap(line, enter, Key::Press, 7000) == Action::Again);

	(void)tap(line, tab, Key::Next, 7100);
	CHECK(line.chosen(1) && tap(line, enter, Key::Press, 7110) == Action::Close);
	(void)tap(line, tab, Key::Previous, 7200);
	CHECK(line.chosen(0));
	return 0;
}

int TestSDLLost(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	for (const auto test : { words, places, mouse, stopByKeys, backTakesNothing, onePressOneThing })
	{
		const int rc = test();
		if (rc != 0)
			return rc;
	}
	(void)printf("lost: words, places, mouse, Stop by keys, back takes nothing, one press\n");
	return 0;
}
