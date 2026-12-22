/* The connection dialog shows the server's notices during the session (ASTATS_PDU_NOTICE). Its
 * button, Enter and the window's own close only close a notice: they never end the session, as
 * they do for the connection's own messages (checked here too, so the test sees an abort when
 * there is one). A video driver of SDL without a display: "offscreen", on macOS "dummy", as
 * "offscreen" makes no window there. */
#include <cstdio>
#include <cstdarg>

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>

#include <freerdp/freerdp.h>

#include "../dialogs/sdl_connection_dialog.hpp"
#include "../sdl_context.hpp"
#include "../sdl_types.hpp"
#include "../sdl_utils.hpp"
#include "../sdl_window.hpp"

/* the client's functions the dialog calls, as the test sees them */
static bool g_quit = false;

bool sdl_push_quit()
{
	g_quit = true;
	return true;
}

bool sdl_push_user_event(WINPR_ATTR_UNUSED Uint32 type, ...)
{
	return true;
}

BOOL sdl_log_error_ex(Sint32 res, wLog* log, const char* what, const char* file, size_t line,
                      const char* fkt)
{
	WINPR_UNUSED(file);
	WLog_Print(log, WLOG_ERROR, "[%s:%" PRIuz "][%s]: %" PRId32 ", %s", fkt, line, what, res,
	           SDL_GetError());
	return res < 0;
}

SdlWindow* SdlContext::getFirstWindow()
{
	return nullptr;
}

/* never called: getFirstWindow() has none */
SDL_Window* SdlWindow::window() const
{
	return nullptr;
}

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			rc = -1;                                                         \
		}                                                                    \
	} while (0)

static SDL_WindowID dialog_window()
{
	int count = 0;
	SDL_Window** windows = SDL_GetWindows(&count);
	const SDL_WindowID id = ((count == 1) && windows) ? SDL_GetWindowID(windows[0]) : 0;
	SDL_free(static_cast<void*>(windows));
	return id;
}

static void key_up(SDLConnectionDialog& dialog, SDL_Keycode key)
{
	SDL_Event ev = {};
	ev.type = SDL_EVENT_KEY_UP;
	ev.key.key = key;
	ev.key.windowID = dialog_window();
	std::ignore = dialog.handle(ev);
}

static void close_window(SDLConnectionDialog& dialog)
{
	SDL_Event ev = {};
	ev.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
	ev.window.windowID = dialog_window();
	std::ignore = dialog.handle(ev);
}

int main([[maybe_unused]] int argc, [[maybe_unused]] char* argv[])
{
	int rc = 0;
#if defined(SDL_PLATFORM_MACOS)
	const char* driver = "dummy";
#else
	const char* driver = "offscreen";
#endif
	if (!SDL_SetHint(SDL_HINT_VIDEO_DRIVER, driver) || !SDL_Init(SDL_INIT_VIDEO) || !TTF_Init())
	{
		(void)fprintf(stderr, "SDL: %s\n", SDL_GetError());
		return -1;
	}
	freerdp* instance = freerdp_new();
	CHECK(instance);
	if (instance)
		instance->ContextSize = sizeof(sdl_rdp_context); /* its SdlContext stays nullptr */
	CHECK(instance && freerdp_context_new(instance));
	rdpContext* context = instance ? instance->context : nullptr;
	if (context)
	{
		SDLConnectionDialog dialog(context);
		const char* text = "USB: alice may not attach devices on this server (group freerdp-usb)";

		/* a notice: shown, and Enter only closes it */
		CHECK(dialog.showNotice("%s", text));
		CHECK(dialog.visible());
		CHECK(dialog_window() != 0);
		key_up(dialog, SDLK_RETURN);
		CHECK(!dialog.visible());
		CHECK(!g_quit);
		CHECK(!freerdp_shall_disconnect_context(context));

		/* the window's own close, and Escape: the same */
		CHECK(dialog.showNotice("%s", text));
		close_window(dialog);
		CHECK(!dialog.visible());
		CHECK(dialog.showNotice("%s", text));
		key_up(dialog, SDLK_ESCAPE);
		CHECK(!dialog.visible());
		CHECK(!g_quit);
		CHECK(!freerdp_shall_disconnect_context(context));

		/* the connection's own message keeps its cancel: Enter ends the connection */
		CHECK(dialog.showInfo("%s", "The connection is being established"));
		CHECK(dialog.visible());
		key_up(dialog, SDLK_RETURN);
		CHECK(g_quit);
		CHECK(freerdp_shall_disconnect_context(context));
	}
	if (instance)
	{
		freerdp_context_free(instance);
		freerdp_free(instance);
	}
	TTF_Quit();
	SDL_Quit();
	return rc;
}
