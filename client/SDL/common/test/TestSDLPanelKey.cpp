/* The round button's key and who owns the keys around it (sdl_grab_model). */

#include <cstdint>
#include <cstdio>
#include <string>

#include "../../SDL3/sdl_grab_model.hpp"
#include "../../SDL3/sdl_panel_model.hpp"

#define CHECK(cond)                                              \
	if (!(cond))                                                 \
	{                                                            \
		(void)fprintf(stderr, "line %d: %s\n", __LINE__, #cond); \
		return __LINE__;                                         \
	}

/* Ctrl+Alt+0: the left Alt only, AltGr+0 is a character */
static int panelKey()
{
	using sdl::grab::isPanelKey;
	using sdl::grab::PanelMods;
	const PanelMods own{ true, true, false, false, false, false };
	CHECK(isPanelKey(own, true));
	CHECK(!isPanelKey(own, false));
	CHECK(!isPanelKey({ true, false, false, false, false, false }, true));
	CHECK(!isPanelKey({ false, true, false, false, false, false }, true));
	/* Windows' AltGr, X11's and Wayland's, and one held beside the left Alt */
	CHECK(!isPanelKey({ true, false, true, false, false, false }, true));
	CHECK(!isPanelKey({ false, false, false, true, false, false }, true));
	CHECK(!isPanelKey({ true, true, true, false, false, false }, true));
	CHECK(!isPanelKey({ true, true, false, true, false, false }, true));
	CHECK(!isPanelKey({ true, true, false, false, true, false }, true));
	CHECK(!isPanelKey({ true, true, false, false, false, true }, true));
	return 0;
}

/* Every computer has the button and its key, written as its keyboard is labelled */
static int computers()
{
#if (defined(__linux__) && !defined(__ANDROID__)) || defined(_WIN32)
	CHECK(sdl::panel::replacesTopBar);
	CHECK(std::string(sdl::panel::keyPrefix) == "Ctrl+Alt+");
#elif defined(__APPLE__) && !TARGET_OS_IPHONE
	CHECK(sdl::panel::replacesTopBar);
	CHECK(std::string(sdl::panel::keyPrefix) == "Ctrl+Option+");
#endif
	return 0;
}

/* The server never sees half of a press */
static int owner()
{
	constexpr uint32_t CTRL = 0x1D;
	constexpr uint32_t ALT = 0x38;
	constexpr uint32_t ZERO = 0x0B;
	constexpr uint32_t A = 0x1E;
	constexpr uint32_t C = 0x2E;
	sdl::grab::KeyOwner o;
	/* closed: the server's */
	CHECK(!o.key(A, false, true, false) && !o.key(A, false, false, false));

	/* Ctrl+Alt went to the server, the panel opens: their releases are ours */
	CHECK(!o.key(CTRL, true, true, false) && !o.key(ALT, true, true, false));
	o.takeAll();
	CHECK(o.key(ZERO, false, true, true) && o.key(ZERO, false, true, true));
	CHECK(o.key(ZERO, false, false, true));
	CHECK(o.key(ALT, true, false, true) && o.key(CTRL, true, false, true));

	/* closed by the key, everything still held: nothing of it arrives, late as it comes */
	CHECK(o.key(CTRL, true, true, true) && o.key(ALT, true, true, true));
	CHECK(o.key(ZERO, false, true, true));
	CHECK(o.key(ZERO, false, true, false)); /* a repeat after closing */
	CHECK(o.key(ZERO, false, false, false));
	/* Ctrl still held: the server knows it as up, a C must not come as a plain c */
	CHECK(o.key(ALT, true, false, false));
	CHECK(o.key(C, false, true, false) && o.key(C, false, false, false));
	CHECK(o.key(C, false, true, false)); /* let go of after Ctrl */
	CHECK(o.key(CTRL, true, false, false));
	CHECK(o.key(C, false, false, false));
	/* all let go: the server's again */
	CHECK(!o.key(C, false, true, false) && !o.key(C, false, false, false));
	CHECK(!o.key(CTRL, true, true, false) && !o.key(C, false, true, false));
	CHECK(!o.key(C, false, false, false) && !o.key(CTRL, true, false, false));

	/* a letter held while the panel opens and closes: its repeats and release are ours, the
	 * next letter is the server's */
	CHECK(!o.key(A, false, true, false));
	o.takeAll();
	CHECK(o.key(A, false, true, false) && !o.key(C, false, true, false));
	CHECK(o.key(A, false, false, false) && !o.key(C, false, false, false));

	/* the panel can't open: its key is the client's all the same, Ctrl and Alt stay the server's */
	CHECK(!o.key(CTRL, true, true, false) && !o.key(ALT, true, true, false));
	CHECK(!o.key(ZERO, false, true, false));
	o.take(ZERO);
	CHECK(o.key(ZERO, false, true, false) && o.key(ZERO, false, false, false));
	CHECK(!o.key(C, false, true, false) && !o.key(C, false, false, false));
	CHECK(!o.key(ALT, true, false, false) && !o.key(CTRL, true, false, false));

	/* the line broke with keys held: nothing is left over */
	CHECK(o.key(CTRL, true, true, true));
	o.reset();
	CHECK(!o.key(C, false, true, false));
	return 0;
}

int TestSDLPanelKey(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	for (const auto check : { panelKey, computers, owner })
	{
		if (const int rc = check())
			return rc;
	}
	return 0;
}
