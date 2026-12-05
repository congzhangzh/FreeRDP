#include <cstdint>
#include <cstdio>

#include "../../SDL3/sdl_grab_model.hpp"

using sdl::grab::CtrlAltTap;
using sdl::grab::Held;
using sdl::grab::Key;
using sdl::grab::Mods;

#define CHECK(cond)                                              \
	if (!(cond))                                                 \
	{                                                            \
		(void)fprintf(stderr, "line %d: %s\n", __LINE__, #cond); \
		return __LINE__;                                         \
	}

static int keys()
{
	const Mods altShift{ true, true, false, false };
	CHECK(sdl::grab::isFullscreenKey(altShift, true));
	CHECK(!sdl::grab::isFullscreenKey(altShift, false));
	CHECK(!sdl::grab::isFullscreenKey({ true, false, false, false }, true));
	CHECK(!sdl::grab::isFullscreenKey({ false, true, false, false }, true));
	CHECK(!sdl::grab::isFullscreenKey({ true, true, true, false }, true));
	CHECK(!sdl::grab::isFullscreenKey({ true, true, false, true }, true));
	CHECK(sdl::grab::isGrabKey(altShift, true));
	CHECK(!sdl::grab::isGrabKey(altShift, false));
	CHECK(!sdl::grab::isGrabKey({ true, true, true, false }, true));
	return 0;
}

static int tap()
{
	constexpr uint32_t LC = 0x1D;
	constexpr uint32_t RC = 0x11D;
	constexpr uint32_t LA = 0x38;
	constexpr uint32_t DEL = 0x153;
	/* Ctrl, Alt, release Alt: a tap; the Ctrl released later ends nothing */
	CtrlAltTap t;
	CHECK(!t.key(Key::Ctrl, LC, true));
	CHECK(!t.key(Key::Alt, LA, true));
	CHECK(t.key(Key::Alt, LA, false));
	CHECK(!t.key(Key::Ctrl, LC, false));

	/* Alt first, Ctrl released first, repeats between: a tap */
	CHECK(!t.key(Key::Alt, LA, true));
	CHECK(!t.key(Key::Ctrl, LC, true));
	CHECK(!t.key(Key::Ctrl, LC, true));
	CHECK(!t.key(Key::Alt, LA, true));
	CHECK(t.key(Key::Ctrl, LC, false));
	CHECK(!t.key(Key::Alt, LA, false));

	/* Ctrl+Alt+Del: no tap, the Delete is the server's */
	CHECK(!t.key(Key::Ctrl, LC, true));
	CHECK(!t.key(Key::Alt, LA, true));
	CHECK(!t.key(Key::Other, DEL, true));
	CHECK(!t.key(Key::Other, DEL, false));
	CHECK(!t.key(Key::Alt, LA, false));
	CHECK(!t.key(Key::Ctrl, LC, false));

	/* the next tap after it counts again */
	CHECK(!t.key(Key::Ctrl, LC, true));
	CHECK(!t.key(Key::Alt, LA, true));
	CHECK(t.key(Key::Ctrl, LC, false));
	CHECK(!t.key(Key::Alt, LA, false));

	/* Ctrl alone, Alt alone: no tap */
	CHECK(!t.key(Key::Ctrl, LC, true));
	CHECK(!t.key(Key::Ctrl, LC, false));
	CHECK(!t.key(Key::Alt, LA, true));
	CHECK(!t.key(Key::Alt, LA, false));

	/* Ctrl+C, Ctrl still held, then Alt and a release: spoiled until both are up */
	CHECK(!t.key(Key::Ctrl, LC, true));
	CHECK(!t.key(Key::Other, DEL, true));
	CHECK(!t.key(Key::Other, DEL, false));
	CHECK(!t.key(Key::Alt, LA, true));
	CHECK(!t.key(Key::Alt, LA, false));
	CHECK(!t.key(Key::Ctrl, LC, false));

	/* a key typed before the modifiers does not spoil the tap */
	CHECK(!t.key(Key::Other, DEL, true));
	CHECK(!t.key(Key::Other, DEL, false));
	CHECK(!t.key(Key::Ctrl, LC, true));
	CHECK(!t.key(Key::Alt, LA, true));
	CHECK(t.key(Key::Alt, LA, false));
	CHECK(!t.key(Key::Ctrl, LC, false));

	/* both Ctrl keys and an Alt: the first release ends the tap, once */
	CHECK(!t.key(Key::Ctrl, LC, true));
	CHECK(!t.key(Key::Ctrl, RC, true));
	CHECK(!t.key(Key::Alt, LA, true));
	CHECK(t.key(Key::Ctrl, LC, false));
	CHECK(!t.key(Key::Ctrl, RC, false));
	CHECK(!t.key(Key::Alt, LA, false));

	/* an up without its down (pressed before the grab) is harmless */
	CHECK(!t.key(Key::Alt, LA, false));
	CHECK(!t.key(Key::Ctrl, LC, true));
	CHECK(!t.key(Key::Alt, LA, true));
	CHECK(t.key(Key::Alt, LA, false));
	CHECK(!t.key(Key::Ctrl, LC, false));
	return 0;
}

static int held()
{
	Held h;
	CHECK(h.empty());
	h.key(0x1D, true);
	h.key(0x38, true);
	h.key(0x1E, true);
	h.key(0x1E, false);
	h.button(0x1000, false, true); /* PTR_FLAGS_BUTTON1 */
	h.button(0x0001, true, true);  /* PTR_XFLAGS_BUTTON1 */
	h.button(0x0001, true, false);
	h.button(0x2000, false, true);
	CHECK(!h.empty());
	const auto k = h.takeKeys();
	CHECK(k.size() == 2);
	CHECK(k.at(0) == 0x1D);
	CHECK(k.at(1) == 0x38);
	const auto b = h.takeButtons();
	CHECK(b.size() == 2);
	CHECK((b.at(0).flag == 0x1000) && !b.at(0).extended);
	CHECK((b.at(1).flag == 0x2000) && !b.at(1).extended);
	CHECK(h.empty());
	CHECK(h.takeKeys().empty());

	h.button(0x0002, true, true);
	const auto x = h.takeButtons();
	CHECK((x.size() == 1) && (x.at(0).flag == 0x0002) && x.at(0).extended);
	return 0;
}

int TestSDLGrab(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	if (const int rc = keys())
		return rc;
	if (const int rc = tap())
		return rc;
	if (const int rc = held())
		return rc;
	return 0;
}
