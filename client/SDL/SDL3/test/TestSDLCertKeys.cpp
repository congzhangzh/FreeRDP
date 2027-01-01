/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the keys in the certificate box (sdl_cert_keys.hpp)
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
#include <initializer_list>

#include "../sdl_cert_keys.hpp"

using sdl::CertKeys;
using Key = CertKeys::Key;
using Button = CertKeys::Button;

static int fails = 0;

static void check(bool ok, const char* what)
{
	if (!ok)
	{
		(void)fprintf(stderr, "FAIL  %s\n", what);
		fails++;
	}
}

/* a box whose first picture came at 5000 ms */
static CertKeys box(bool changed)
{
	CertKeys keys(changed);
	keys.shown(5000);
	return keys;
}

static void changed()
{
	for (const auto key : { Key::Enter, Key::Space, Key::Escape, Key::Tab, Key::Other })
	{
		CertKeys early(true);
		check(early.down(key, false, 90000) == Button::None,
		      "not on the screen yet: no key counts");
		auto keys = box(true);
		check(keys.down(key, false, 5000) == Button::None, "just shown: no key counts");
		check(keys.down(key, false, 5999) == Button::None, "the first second: no key counts");
		(void)keys.down(Key::Tab, false, 7000);
		check(keys.chosen() == Button::Cancel, "the first second: Tab didn't move either");
		check(keys.down(key, false, 4000) == Button::None, "a time before the box: no key counts");
	}
	auto keys = box(true);
	check(keys.down(Key::Escape, false, 6000) == Button::Cancel, "after a second Escape cancels");
	check(keys.chosen() == Button::Cancel, "cancel is chosen from the start");
	check(keys.down(Key::Enter, false, 60000) == Button::Cancel, "Enter alone cancels");
	check(keys.down(Key::Space, false, 62000) == Button::Cancel, "Space alone cancels");

	keys = box(true);
	check(keys.down(Key::Tab, false, 60000) == Button::None, "Tab presses nothing");
	check(keys.chosen() == Button::Cancel, "the first Tab stays at Cancel");
	for (const auto key : { Key::Enter, Key::Space })
	{
		auto early = keys;
		check(early.down(key, false, 60999) == Button::None, "too early after the Tab: nothing");
		auto late = keys;
		check(late.down(key, false, 61000) == Button::Cancel, "a second after the Tab: it counts");
	}

	(void)keys.down(Key::Tab, false, 62000);
	check(keys.chosen() == Button::Permanent, "the second Tab goes on to the first button");
	(void)keys.down(Key::Tab, false, 62900);
	check(keys.chosen() == Button::Temporary, "the third Tab goes to the second button");
	check(keys.down(Key::Enter, false, 63100) == Button::None, "every Tab starts the second anew");
	check(keys.down(Key::Enter, false, 64100) == Button::Temporary, "then Enter presses it");

	auto back = box(true);
	(void)back.down(Key::BackTab, false, 7000);
	check(back.chosen() == Button::Cancel, "the first Shift+Tab stays there too");
	(void)back.down(Key::BackTab, false, 7100);
	check(back.chosen() == Button::Temporary, "the next one goes back");

	auto twice = box(true);
	twice.shown(50000);
	check(twice.down(Key::Escape, false, 6000) == Button::Cancel, "only the first picture counts");
}

/* somebody types on, 25 keys a second, while the box opens and for 20 s after it */
static void typing()
{
	auto keys = box(true);
	const Key text[] = { Key::Other, Key::Tab, Key::Enter, Key::Space, Key::Enter };
	bool pressed = false;
	for (std::uint64_t i = 0; i < 625; i++)
	{
		const auto key = text[i % 5];
		pressed = pressed || (keys.down(key, false, i * 40) != Button::None);
		keys.up(key);
	}
	check(!pressed, "text with Tab, Enter and Space in it presses no button");

	auto word = box(true);
	(void)word.down(Key::Other, false, 10000);
	check(word.down(Key::Enter, false, 10900) == Button::None,
	      "Enter right after a letter is typing: not even cancel");
}

/* one key every 1.2 s, by somebody who looks at the keyboard; the last button pressed */
static Button slowly(std::initializer_list<Key> text)
{
	auto keys = box(true);
	auto pressed = Button::None;
	std::uint64_t now = 10000;
	for (const auto key : text)
	{
		const auto button = keys.down(key, false, now);
		if (button != Button::None)
			pressed = button;
		keys.up(key);
		now += 1200;
	}
	return pressed;
}

static void slowTyping()
{
	const auto letter = Key::Other;
	check(slowly({ Key::Tab, letter, letter, Key::Tab, letter, Key::Enter }) == Button::Cancel,
	      "slowly: Tab a b Tab c Enter trusts nobody");
	check(slowly({ Key::Tab, letter, Key::Enter }) == Button::Cancel,
	      "slowly: Tab a Enter trusts nobody");
	check(slowly({ Key::Tab, Key::Tab, letter, Key::Space }) == Button::Cancel,
	      "slowly: Tab Tab a Space trusts nobody");
	check(slowly({ Key::Tab, Key::Tab, Key::Enter }) == Button::Permanent,
	      "slowly: Tab Tab Enter presses the button");
	check(slowly({ Key::Tab, Key::Tab, letter, Key::Tab, Key::Enter }) == Button::Cancel,
	      "after another key the next Tab goes to Cancel again");
}

static void modifiers()
{
	auto keys = box(true);
	(void)keys.down(Key::Tab, false, 10000);
	(void)keys.down(Key::Modifier, false, 10100);
	(void)keys.down(Key::BackTab, false, 10200);
	keys.up(Key::BackTab);
	keys.up(Key::Modifier);
	check(keys.chosen() == Button::Temporary, "Shift+Tab goes back, Shift alone changes nothing");
	(void)keys.down(Key::Modifier, false, 11100);
	check(keys.down(Key::Enter, false, 11200) == Button::Temporary, "a modifier is no typing");

	/* a second of nothing: a key that came too early starts it anew */
	auto early = box(true);
	(void)early.down(Key::Tab, false, 10000);
	(void)early.down(Key::Enter, false, 10900);
	check(early.down(Key::Enter, false, 11100) == Button::None,
	      "a too early Enter: another second");
	check(early.down(Key::Enter, false, 12100) == Button::Cancel, "then Enter counts");

	auto held = box(true);
	held.held(Key::Other);
	(void)held.down(Key::Tab, false, 10000);
	(void)held.down(Key::Other, false, 10100);
	check(held.chosen() == Button::Cancel,
	      "one letter held: another one still takes the choice back");
	(void)held.down(Key::Tab, false, 10200);
	(void)held.down(Key::Other, true, 10300);
	check(held.chosen() == Button::Cancel, "the repeat of a letter is typing too");

	auto first = box(false);
	(void)first.down(Key::Other, false, 5000);
	check(first.chosen() == Button::Cancel, "first connect: a letter changes nothing");
}

/* what SDL says of a key */
static void names()
{
	const auto key = CertKeys::key;
	check(key(SDLK_TAB, SDL_KMOD_NONE) == Key::Tab, "Tab");
	check(key(SDLK_TAB, SDL_KMOD_LSHIFT) == Key::BackTab, "left Shift+Tab");
	check(key(SDLK_TAB, SDL_KMOD_RSHIFT) == Key::BackTab, "right Shift+Tab");
	check(key(SDLK_LEFT_TAB, SDL_KMOD_LSHIFT) == Key::BackTab, "X11's own name of Shift+Tab");
	check(key(SDLK_RETURN, SDL_KMOD_NONE) == Key::Enter, "Enter");
	check(key(SDLK_KP_ENTER, SDL_KMOD_NUM) == Key::Enter, "the number pad's Enter, Num Lock on");
	check(key(SDLK_SPACE, SDL_KMOD_CAPS) == Key::Space, "Space, Caps Lock on");
	check(key(SDLK_ESCAPE, SDL_KMOD_NONE) == Key::Escape, "Escape");
	for (const auto mod : { SDL_KMOD_LCTRL, SDL_KMOD_RCTRL, SDL_KMOD_LALT, SDL_KMOD_RALT,
	                        SDL_KMOD_LGUI, SDL_KMOD_RGUI, SDL_KMOD_MODE })
	{
		for (const auto code : { SDLK_TAB, SDLK_LEFT_TAB, SDLK_RETURN, SDLK_KP_ENTER, SDLK_SPACE })
			check(key(code, mod) == Key::Other, "with Ctrl, Alt or Super it is another key");
	}
	for (const auto code :
	     { SDLK_LSHIFT, SDLK_RSHIFT, SDLK_LCTRL, SDLK_RCTRL, SDLK_LALT, SDLK_RALT, SDLK_LGUI,
	       SDLK_RGUI, SDLK_MODE, SDLK_CAPSLOCK, SDLK_NUMLOCKCLEAR, SDLK_SCROLLLOCK })
		check(key(code, SDL_KMOD_LSHIFT) == Key::Modifier, "a modifier alone");
	for (const auto code : { SDLK_A, SDLK_0, SDLK_F1, SDLK_LEFT, SDLK_BACKSPACE, SDLK_UNKNOWN })
		check(key(code, SDL_KMOD_NONE) == Key::Other, "any other key");
}

static void owner()
{
	sdl::Owner keys;
	const std::uint32_t enter = 40;
	const std::uint32_t a = 4;
	check(!keys.box(false, a, true, false), "no box: the session's key");
	check(!keys.box(true, a, false, false),
	      "down in the session, let go in the box: its end is told");
	check(keys.box(true, enter, true, false), "down in the box");
	check(keys.has(enter) && keys.any(), "and known there");
	check(keys.box(false, enter, true, true), "held until the box is gone: no repeat gets out");
	check(keys.box(false, enter, false, false), "nor its end");
	check(!keys.box(false, enter, true, false), "pressed anew: the session's");
	check(!keys.box(false, enter, true, true), "with its repeats");
	check(!keys.box(false, enter, false, false), "and its end");
	check(!keys.box(false, a, true, false), "the session's again");
	check(keys.box(true, a, true, true), "a repeat while the box is open: not the session's");
	check(!keys.has(a) && !keys.any(), "it stays the session's");
	check(!keys.box(true, a, false, false), "but the end is");
	(void)keys.box(true, enter, true, false);
	check(!keys.box(false, enter, true, false), "an end that never came: the next press counts");
	check(!keys.box(false, enter, false, false), "and its end is the session's");

	/* the box closes, SDL lets go of all keys, and the desktop goes on repeating the held one */
	(void)keys.box(true, enter, true, false);
	check(keys.box(false, enter, false, false, true, 5000), "SDL's own end is the box's");
	check(keys.box(false, enter, true, false, false, 5600), "still held: not the session's");
	check(keys.box(false, enter, true, true, false, 5640), "nor its repeats");
	check(keys.box(false, enter, false, false, false, 5700), "nor its real end");
	check(!keys.box(false, enter, true, false, false, 5800), "pressed anew: the session's");
	check(!keys.box(false, enter, false, false, false, 5900), "and its end");
	(void)keys.box(true, enter, true, false);
	(void)keys.box(false, enter, false, false, true, 7000);
	check(!keys.box(false, enter, true, false, false, 8000),
	      "let go unseen: a second later it counts");
	check(!keys.box(false, enter, false, false, false, 8100), "with its end");
	(void)keys.box(false, a, true, false);
	check(!keys.box(true, a, false, false, true, 9000),
	      "the session's key: SDL's end is told there");
	check(!keys.box(false, a, true, false, false, 9100), "and it stays the session's");
}

/** A key held since before the box: SDL lets go of it when the box gets the keyboard, and the
 *  desktop goes on repeating it */
static void heldThrough()
{
	for (const bool known : { true, false })
	{
		CertKeys keys(false);
		if (known)
			keys.held(Key::Enter);
		keys.shown(1000);
		keys.up(Key::Enter, true, 1100);
		check(keys.down(Key::Enter, false, 1700) == Button::None, "still held: no button");
		check(keys.down(Key::Enter, true, 1740) == Button::None, "nor its repeats");
		check(keys.down(Key::Enter, false, 1780) == Button::None, "nor another start");
		keys.up(Key::Enter);
		check(keys.down(Key::Enter, false, 1900) == Button::Cancel, "pressed anew: it counts");
	}
	CertKeys keys(false);
	keys.shown(1000);
	keys.up(Key::Enter, true, 1100);
	check(keys.down(Key::Enter, false, 2100) == Button::Cancel,
	      "let go unseen: a second later it counts");
}

static void clicks()
{
	for (const bool changed : { true, false })
	{
		for (const auto button : { Button::Permanent, Button::Temporary })
		{
			CertKeys keys(changed);
			keys.press(button, 5000);
			check(keys.release(button) == Button::None, "not on the screen yet: no trust");
			keys.shown(5000);
			keys.press(button, 5999);
			check(keys.release(button) == Button::None,
			      "pressed within the first second: no trust");
			keys.press(button, 6000);
			check(keys.release(button) == button, "pressed after a second: it counts");
			check(keys.release(button) == Button::None, "let go twice: once");
			keys.press(button, 7000);
			check(keys.release(Button::Cancel) == Button::None,
			      "let go on another button: nothing");
			keys.press(button, 8000);
			check(keys.release(Button::None) == Button::None, "let go beside the buttons: nothing");
			keys.press(Button::None, 9000);
			check(keys.release(button) == Button::None, "pressed beside the buttons: nothing");
		}
		CertKeys keys(changed);
		keys.press(Button::Cancel, 5000);
		check(keys.release(Button::Cancel) == Button::Cancel, "cancel always counts");
	}
}

static void text()
{
	auto keys = box(true);
	(void)keys.down(Key::Tab, false, 10000);
	keys.text(" ");
	keys.text(nullptr);
	keys.text("");
	check(keys.chosen() == Button::Cancel, "no text, empty text, a space's own: nothing changes");
	keys.text("\xE4\xBE\x8B");
	(void)keys.down(Key::Tab, false, 11000);
	check(keys.chosen() == Button::Cancel, "text without keys is typing: Tab begins anew");
	auto first = box(false);
	first.text("a");
	check(first.chosen() == Button::Cancel, "first connect: text changes nothing");
}

static void heldKeys()
{
	auto keys = box(true);
	keys.held(Key::Escape);
	check(keys.down(Key::Escape, true, 9000) == Button::None, "a repeat doesn't count");
	check(keys.down(Key::Escape, false, 9000) == Button::None, "held since before the box");
	keys.up(Key::Escape);
	check(keys.down(Key::Escape, false, 9100) == Button::Cancel,
	      "let go and pressed again: counts");

	auto tab = box(true);
	tab.held(Key::Tab);
	(void)tab.down(Key::BackTab, false, 9000);
	(void)tab.down(Key::BackTab, false, 9000);
	check(tab.chosen() == Button::Cancel, "Tab held: Shift+Tab is the same key");
	tab.up(Key::BackTab);
	(void)tab.down(Key::Tab, false, 9000);
	(void)tab.down(Key::Tab, false, 9000);
	check(tab.chosen() == Button::Permanent, "let go with Shift: Tab counts again");

	auto early = box(true);
	(void)early.down(Key::Escape, false, 5500);
	check(early.down(Key::Escape, true, 6500) == Button::None, "pressed too early and held on");

	auto first = box(false);
	first.held(Key::Enter);
	check(first.down(Key::Enter, false, 5000) == Button::None, "first connect: a held Enter waits");
	first.up(Key::Enter);
	check(first.down(Key::Enter, false, 5010) == Button::Cancel, "first connect: then it counts");
}

static void firstConnect()
{
	auto keys = box(false);
	check(keys.chosen() == Button::Cancel, "first connect: cancel is chosen");
	check(keys.down(Key::Enter, false, 5000) == Button::Cancel, "first connect: Enter cancels");
	check(keys.down(Key::Space, false, 5000) == Button::Cancel, "first connect: Space cancels");
	check(keys.down(Key::Escape, false, 5000) == Button::Cancel, "first connect: Escape cancels");
	(void)keys.down(Key::Tab, false, 5000);
	check(keys.chosen() == Button::Permanent, "first connect: Tab goes to the first button");
	(void)keys.down(Key::Tab, false, 5000);
	check(keys.down(Key::Enter, false, 5001) == Button::Temporary,
	      "first connect: Enter after another Tab trusts once");
	check(keys.down(Key::Other, false, 5001) == Button::None, "any other key presses nothing");

	CertKeys early(false);
	check(early.down(Key::Enter, false, 5000) == Button::None,
	      "first connect: not on the screen yet");
}

int main()
{
	changed();
	typing();
	slowTyping();
	modifiers();
	names();
	owner();
	heldThrough();
	clicks();
	text();
	heldKeys();
	firstConnect();
	if (fails == 0)
		(void)printf("TestSDLCertKeys: all passed\n");
	return fails == 0 ? 0 : 1;
}
