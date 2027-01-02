/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client
 *
 * Copyright 2022 Armin Novak <armin.novak@thincast.com>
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
#pragma once

#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <vector>
#include <set>
#include <mutex>
#include <queue>
#include <thread>
#include <atomic>

#include <freerdp/freerdp.h>
#include <freerdp/client/window_info_service.h>
#include <freerdp/client/rdpgfx.h>

#include <SDL3/SDL.h>

#include <sdl_common_utils.hpp>

#include "sdl_window.hpp"
#include "sdl_gpu_video.hpp"
#include "sdl_disp.hpp"
#include "sdl_clip.hpp"
#include "sdl_devices.hpp"
#include "sdl_input.hpp"
#include "sdl_rail.hpp"
#include "sdl_overlay.hpp"
#include "sdl_slow_link.hpp"
#include "sdl_topbar_model.hpp"
#include "sdl_lost_model.hpp"
#include "sdl_codec_model.hpp"
#include "sdl_panel_model.hpp"
#include "sdl_touch_gestures.hpp"
#include "sdl_view_screen.hpp"
#include "sdl_drawn_pointer.hpp"
#include "sdl_key_row.hpp"
#include "sdl_not_asked.hpp"
#include "sdl_phone_mouse.hpp"
#include "sdl_view_zoom.hpp"
#include "sdl_wheel.hpp"
#include "sdl_server_layout.hpp"

#include "dialogs/sdl_cert_box.hpp"
#include "dialogs/sdl_connection_dialog_wrapper.hpp"

namespace sdl::control
{
	class Session;
}

class SdlContext
{
  public:
	enum CursorType
	{
		CURSOR_NULL,
		CURSOR_DEFAULT,
		CURSOR_IMAGE
	};

	explicit SdlContext(rdpContext* context);
	SdlContext(const SdlContext& other) = delete;
	~SdlContext();
	SdlContext(SdlContext&& other) = delete;

	SdlContext& operator=(const SdlContext& other) = delete;
	SdlContext& operator=(SdlContext&& other) = delete;

	[[nodiscard]] bool redraw(bool suppress = false) const;

	/** Several sessions at once (an iPhone, sdl_sessions_ios.cpp): this one's number, from 1. */
	[[nodiscard]] uint32_t session() const;
	/** SDL's thread: the user goes to another session, which needs the phone's one window. This one
	 * goes on without window, picture, sound and microphone. */
	void park();
	[[nodiscard]] bool parked() const;
	/** The user ended it: its thread may still wait, between two tries to connect again */
	[[nodiscard]] bool leaving() const;
	/** SDL's thread: the user is back */
	[[nodiscard]] bool show();
	/** SDL's thread: the computer list is over the session, or away again. The sound goes on. */
	void cover(bool covered);

	void setConnected(bool val);
	[[nodiscard]] bool isConnected() const;

	/** /control, before the session starts: no visible window, no dialog (what one would ask
	 * fails the connect, the reason logged), no input grab; the session tells control how it
	 * stands and gives it the statistics */
	void setControl(sdl::control::Session* control);

	/** @return the session runs for /control: nothing shows */
	[[nodiscard]] bool headless() const;
	[[nodiscard]] sdl::control::Session* control() const;
	[[nodiscard]] bool abortConnect() const;
	/** SDL's thread: the user ends the session (closes the window or the program, a key). Asked
	 * once first when the server has a disk of this computer. @param id the window, 0: none */
	[[nodiscard]] bool userLeaves(SDL_WindowID id = 0);
	/* The user asked to stop (a termination signal, a quit, the disconnect hotkey, a window
	 * closed): async-signal-safe, it only sets a lock-free flag. */
	void requestStop() const;
	[[nodiscard]] bool stopRequested() const;
	void cleanup();

	[[nodiscard]] bool resizeable() const;
	[[nodiscard]] bool toggleResizeable();
	/** /sdl-view: fit <-> actual (hotkey SDL_View), the window redrawn */
	[[nodiscard]] bool toggleView();
	[[nodiscard]] bool setResizeable(bool enable);

	[[nodiscard]] bool fullscreen() const;
	[[nodiscard]] bool toggleFullscreen();
	/** SDL's thread, entering or leaving full screen: a hidden bar shows for a while */
	void topBarReveal();
	/** SDL's thread, a short note under the bar's place (the grab's "Ctrl+Alt releases") */
	void topBarNote(const std::string& text, uint64_t forMs = sdl::topbar::TopBar::noteMs);
	/** SDL's thread, on SDL_EVENT_USER_SLOW_LINK: the log and a note in the session, no window:
	 * nothing takes the keyboard or a click */
	void slowLink(uint32_t averageMs);
	/** SDL's thread: a window entered or left full screen, whatever asked for it (the client,
	 * the window manager): the bar shows, a lone window's state follows */
	void fullscreenChanged(SDL_WindowID id, bool enter);
	[[nodiscard]] bool setFullscreen(bool enter, bool forceOriginalDisplay = false);
	/** SDL's thread, the /multimon windows (more than one) in or out of full screen. Out: ONE
	 * normal window on the pointer's display shows all the server's screens side by side,
	 * scaled, the others hidden; the server's layout stays (Boss Cong, 2026-12-04). In: full
	 * screen on every display as at the start. */
	void multimonFullscreen(bool enter, bool forceOriginalDisplay);
	/** /multimon out of full screen: one window shows the whole session, no layout is sent */
	[[nodiscard]] bool multimonWindowed() const;
	/** The grab confines the pointer to the window: not across the /multimon windows in full
	 * screen, which the pointer goes between */
	[[nodiscard]] bool confinesPointer() const;

	[[nodiscard]] bool setMinimized();

	/** The stats and info overlay, SDL's thread */
	[[nodiscard]] bool toggleOverlay();
	/** The round button and its panel (sdl_context_panel.cpp), SDL's thread */
	[[nodiscard]] bool hasPanel() const;
	/** The key: opens the panel in the window that has the keyboard, or closes it */
	[[nodiscard]] bool panelToggle(SDL_WindowID id);
	[[nodiscard]] bool panelKey(sdl::panel::Key key);

	/** Any thread: show what became of the connection (client_lost_state()). From the first line on
	 * the input is held back; freerdp_input_hold(FALSE) is the caller's, before it shows
	 * CLIENT_LOST_BACK or CLIENT_LOST_FINE.
	 * @return false when nothing can be shown (no font, the windows are gone): this call held
	 * nothing back, go on as if there were no lines */
	bool lostShow(CLIENT_LOST_STATE state);
	/** Any thread: Stop or Connect again was pressed since the last call */
	[[nodiscard]] sdl::lost::Action lostAsked();
	/** SDL's thread, on SDL_EVENT_USER_LOST */
	void lostTick();
	/** The session's thread. A connection begins: whether it is watched, and from its first picture
	 * on a silent server shows as a line */
	void lostBegin();
	/** The session's thread, for its wait: the events that end it, how long it may take */
	[[nodiscard]] DWORD lostEvents(HANDLE* handles, DWORD room) const;
	[[nodiscard]] DWORD lostWait() const;
	enum class LostNext
	{
		Go,     /**< there is a connection, or the app ends: freerdp_shall_disconnect_context() */
		Plain,  /**< there is none; what follows is the same as without lines */
		Refused /**< a login that is never tried again: the session ends, a window says why */
	};
	/** The session's thread, after its wait, as long as the connection is there. When that is given
	 * up, this returns with a new one, or when the user or the server ended it */
	[[nodiscard]] LostNext lostWatch();
	/** The session's thread: the connection ended by itself. As lostWatch() */
	[[nodiscard]] LostNext lostClosed();
	/** The session's thread: the connection is over, what follows is not the lines'. Input that is
	 * held stays held until lostBegin() */
	void lostOver();
	[[nodiscard]] bool lostKey(sdl::lost::Key key, bool repeat);
	/** Another session than the one the panel was opened in, or none: closes it */
	void panelFresh();
	/** SDL's thread, on SDL_EVENT_USER_TOPBAR: the top bar's timers */
	void topBarTick();
	/** SDL's thread, on SDL_EVENT_USER_SCREENS: name the windows of
	 * /server-screens:...,windows after the server's screens */
	void nameScreenWindows();
	/** SDL's thread, on SDL_EVENT_USER_SCREENS: with a closed screen, the windows are laid out
	 * again (a new picture can come before its list, matched by place to the old one: a closed
	 * screen's number on another monitor); else only named */
	void screenListChanged();
	/** This device's own view (/sdl-screen): show one of the server's screens, 0 for all. The
	 * server is not told. SDL's thread */
	[[nodiscard]] bool pickScreen(uint32_t number);
	/** This device's own view shows one screen (or will, once the server told its list): the
	 * window's size is not asked of the server. SDL's thread */
	[[nodiscard]] bool holdsSize() const;
	/** A window per screen closed by the user: its screen leaves the pick (true), or the
	 * session ends (false: the last window, or not a screen's window) */
	[[nodiscard]] bool closeScreenWindow(SDL_WindowID id);
	[[nodiscard]] bool showOverlay(bool on);
	[[nodiscard]] bool updateOverlay();

	[[nodiscard]] bool grabMouse() const;
	[[nodiscard]] bool toggleGrabMouse();
	[[nodiscard]] bool setGrabMouse(bool enter);

	[[nodiscard]] bool grabKeyboard() const;
	[[nodiscard]] bool toggleGrabKeyboard();
	[[nodiscard]] bool setGrabKeyboard(bool enter);

	[[nodiscard]] rdpContext* context() const;
	[[nodiscard]] rdpClientContext* common() const;

	[[nodiscard]] bool setCursor(CursorType type);
	[[nodiscard]] bool setCursor(const rdpPointer* cursor);
	[[nodiscard]] rdpPointer* cursor() const;
	[[nodiscard]] bool restoreCursor();

	void setMonitorIds(const std::vector<SDL_DisplayID>& ids);
	[[nodiscard]] const std::vector<SDL_DisplayID>& monitorIds() const;
	[[nodiscard]] int64_t monitorId(uint32_t index) const;

	void push(std::vector<SDL_Rect>&& rects);
	[[nodiscard]] std::vector<SDL_Rect> pop();

	/* The main loop's SDL_EVENT_USER_UPDATE, at most one in SDL's queue: its pass takes every
	 * batch pushed until then. requestUpdate() after push(), updateTaken() before the pass
	 * drains with pop(): a batch pushed after the drain finds no event pending and asks anew. */
	[[nodiscard]] bool requestUpdate();
	void updateTaken();

	void setHasCursor(bool val);
	[[nodiscard]] std::optional<bool> allowScreenSaver() const;
	[[nodiscard]] bool hasCursor() const;

	void setMetadata();

	[[nodiscard]] int start();
	[[nodiscard]] int join();
	[[nodiscard]] bool shallAbort(bool ignoreDialogs = false);

	[[nodiscard]] bool createWindows();

	/** The server's monitor layout (GFX Reset Graphics): wrapGfx() on the channel's thread when
	 * the GFX channel connects, after the common handler set up gdi; unwrapGfx() when it closes.
	 * takeServerLayout() on SDL's thread, on SDL_EVENT_USER_SERVER_LAYOUT. */
	void wrapGfx(RdpgfxClientContext* gfx);
	void unwrapGfx();
	void takeServerLayout();
	[[nodiscard]] const std::optional<sdl_server_layout::Layout>& serverLayout() const;
	/** SDL's thread: the layout the server was last asked for (core data, then each Display
	 * Control layout), to tell a server's echo from its own monitors */
	void noteSentLayout(std::vector<sdl_server_layout::Rect> sent);
	/** the session size the client asked for last: the core data's, then each layout sent */
	void noteAskedSize(int32_t width, int32_t height);
	/** @return true while the windows show the server's monitors (SDL's thread) */
	[[nodiscard]] bool followsServer() const;

	/** main thread: recomputes what rdpContext::windowInfoService tells about the session
	 *  window after it was created, resized or rescaled, and tells the subscriber */
	void updateWindowInfo();
	/** any thread: a RemoteApp window (`remoteId`) was created, moved, resized or deleted; its
	 *  window info is refreshed on the main thread (flushWindowInfo) */
	void railWindowInfoChanged(uint64_t remoteId);
	/** main thread: refreshes the RemoteApp windows' info railWindowInfoChanged() queued */
	void flushWindowInfo();

	/** main thread: draws the mapped renderers (rdpContext::bitmapRenderService) where the
	 *  Geometry Tracking channel puts them */
	[[nodiscard]] bool presentRenderers();
	[[nodiscard]] bool hasRenderers();

	/* rdpContext::bitmapRenderService's renderers (sdl_render_service.cpp), any thread */
	[[nodiscard]] Uint64 rendererAdd(UINT64 mappingId, IWTSBitmapRendererCallback* callback);
	[[nodiscard]] bool rendererFrame(Uint64 id, const BYTE* data, UINT32 width, UINT32 height,
	                                 LONG stride);
	void rendererRemove(Uint64 id);

	[[nodiscard]] bool updateWindowList();
	[[nodiscard]] bool updateWindow(SDL_WindowID id);

	[[nodiscard]] bool drawToWindows(const std::vector<SDL_Rect>& rects = {});
	/** @param viewOnly the session's picture is the one drawn last, only its place in the window
	 * changed (a zoom): nothing is uploaded again */
	[[nodiscard]] bool drawToWindow(SdlWindow& window, const std::vector<SDL_Rect>& rects = {},
	                                bool viewOnly = false);
	[[nodiscard]] bool minimizeAllWindows();
	[[nodiscard]] int exitCode() const;
	/** Why the session failed, in one line; empty when it ended normally (or by the user) */
	[[nodiscard]] std::string endReason() const;
	/** A certificate was refused: why, in plain words (it becomes the end reason) */
	void refuseCertificate(const std::string& why);

	/** RDP thread, iOS: a certificate seen for the first time, the user decides (a page over the
	 * session window; it goes away when the connection ends first). Asked once per certificate and
	 * connection: an answer holds when QUIC is followed by TCP.
	 * @return true: trust and remember it */
	[[nodiscard]] bool askCertificate(const std::string& server, const std::string& sha256);
	/** RDP thread: the user's answer to the last question for a certificate, forgotten once
	 * connected. After a no the same question is not asked again by the next automatic try */
	void setLoginCertDeclined(bool declined);
	[[nodiscard]] bool loginCertDeclined() const;
	/** RDP thread: the last question for the user could not be shown (nobody said no), forgotten
	 * once connected. It is not asked again by the next automatic try, and the end says why */
	void setNotAsked(sdl::not_asked::Question question);
	[[nodiscard]] sdl::not_asked::Question notAsked() const;
	[[nodiscard]] SDL_PixelFormat pixelFormat() const;

	[[nodiscard]] const SdlWindow* getWindowForId(SDL_WindowID id) const;
	[[nodiscard]] SdlWindow* getWindowForId(SDL_WindowID id);
	[[nodiscard]] bool allWindowsHidden() const;
	/** The one answer to "does the server send the picture now?": not while every window is hidden,
	 *  a phone's app in the background too (its sound goes on). What shows the picture without a
	 *  window (a floating video) changes this answer, nothing else. */
	[[nodiscard]] bool pictureWanted() const;
	/** SDL's thread, on SDL_EVENT_USER_FLOATING: the picture goes to the floating window of a
	 * phone, or back to the session's own */
	[[nodiscard]] bool floatingChanged();
	[[nodiscard]] SdlWindow* getFirstWindow();

	[[nodiscard]] bool addDisplayWindow(SDL_DisplayID id);
	[[nodiscard]] bool removeDisplayWindow(SDL_DisplayID id);
	/** /multimon: measure display id again after it changed its scale, mode or place, place the
	 * displays again and give each window its part of the new layout (for the display channel) */
	[[nodiscard]] bool refreshDisplay(SDL_DisplayID id);
	/** /multimon: display @a id was plugged in (@a added) or removed while connected; the
	 * session's displays follow (sdl_monitor_refresh::sessionDisplays), a display that joins gets
	 * its window, and the layout is made again, for the display channel to send */
	[[nodiscard]] bool changeDisplaySet(SDL_DisplayID id, bool added);
	/** whether display @a id is one of the session's */
	[[nodiscard]] bool inSession(SDL_DisplayID id) const;
	/** /multimon without a /monitors: list: a display plugged in joins the session */
	void setFollowAllDisplays(bool follow);
	[[nodiscard]] bool followAllDisplays() const;
	[[nodiscard]] bool detectDisplays();
	[[nodiscard]] rdpMonitor getDisplay(SDL_DisplayID id) const;
	[[nodiscard]] std::vector<SDL_DisplayID> getDisplayIds() const;
	void applyMonitorScaleOverride(rdpMonitor& monitor) const;

	[[nodiscard]] sdlDispContext& getDisplayChannelContext();
	[[nodiscard]] sdlInput& getInputChannelContext();
	[[nodiscard]] sdlClip& getClipboardChannelContext();
	[[nodiscard]] SdlDevices& getDevices();
	/** Any thread: a device's switch or its use changed */
	void devicesChanged();
	[[nodiscard]] SdlRail& getRailChannelContext();
	[[nodiscard]] SdlOverlay& getOverlay();
	/** Fingers as a mouse, for a server without the touch channel */
	[[nodiscard]] sdl::touch::Gestures& touchGestures();
	/** @return the session's pixel under the window's pixel @p pos (render coordinates) as the
	 * picture is shown now, the nearest one for a finger beside the picture */
	[[nodiscard]] SDL_Point touchToSession(SDL_WindowID id, const SDL_FPoint& pos) const;
	/** What one finger is here: a touch where it is (the default), or a laptop's touchpad that
	 * slides the pointer the client draws. SDL's thread */
	[[nodiscard]] bool setFinger(sdl::view::Finger finger);
	[[nodiscard]] sdl::view::Finger finger() const;
	/** @return the session's pixel a finger's action is at: under @p pos (render coordinates), or
	 * the pointer's */
	[[nodiscard]] SDL_Point fingerPlace(SDL_WindowID id, const SDL_FPoint& pos);
	/** The pointer moves by @p by (render coordinates), an enlarged picture follows it. Drawn
	 * once the waiting finger events are in. */
	void slidePointer(SDL_WindowID id, const SDL_FPoint& by);
	/** SDL's thread, on SDL_EVENT_USER_FINGERS: what the fingers do after a time */
	[[nodiscard]] bool fingerTick();
	/** Starts the timer for what is due next: the fingers' or a held key's repeat */
	void fingerSchedule();
	/** SDL's thread, on SDL_EVENT_USER_KEYROW: a finger on a key of the key row, or off it */
	[[nodiscard]] bool keyRowTouch(size_t index, bool down);
	/** SDL's thread, on SDL_EVENT_USER_KEYBOARD: the on-screen keyboard covers that many points at
	 * the window's bottom. The picture comes above it by itself, and back when it goes away: only
	 * the view, the server is not told. */
	[[nodiscard]] bool keyboardCovers(int points);
	/** The session's pixel pressed last, by a finger or a button: what the keyboard is for */
	void pressed(const SDL_Point& at);
	/** SDL's thread, on SDL_EVENT_USER_MOUSE: what iOS told of an iPhone's mouse */
	[[nodiscard]] bool mouseTold(const SDL_UserEvent& ev);
	/** A key of the keyboard or a click was sent: Ctrl, Alt, Shift, Win of the row go up */
	[[nodiscard]] bool keyRowUsed();
	/** The client shows the server's pointer itself, the system has none to give it to */
	[[nodiscard]] bool drawsPointer() const;
	/** two fingers on a phone: the picture under @p from goes to @p to, @p factor times as large
	 * (render coordinates). Only the view: the session keeps its size, the server is not told.
	 * Drawn once the waiting finger events are in. */
	void zoomView(SDL_WindowID id, const SDL_FPoint& from, const SDL_FPoint& to, float factor);
	/** The on-screen keyboard (iPhone, iPad) of a session window shown or hidden */
	[[nodiscard]] bool toggleScreenKeyboard(SDL_WindowID id);
	/** A finger on the shown bar presses it, as a pointer would. @return true if it is the bar's */
	[[nodiscard]] bool topBarFinger(const SDL_TouchFingerEvent& ev, float x, float y);

	[[nodiscard]] SdlConnectionDialogWrapper& getDialog();
	[[nodiscard]] SdlCertBox& certBox();

	[[nodiscard]] wLog* getWLog();

	[[nodiscard]] bool moveMouseTo(const SDL_FPoint& pos);

	/** A place in a window as a place in the session, nothing when no session window has it */
	[[nodiscard]] std::optional<SDL_FPoint> screenToPixel(SDL_WindowID id, const SDL_FPoint& pos);

	[[nodiscard]] SDL_FPoint pixelToScreen(SDL_WindowID id, const SDL_FPoint& pos);
	/** A cursor's hot spot (x, y) and size, not a place in the window */
	[[nodiscard]] SDL_FRect pixelToScreen(SDL_WindowID id, const SDL_FRect& pos,
	                                      bool round = false);

	[[nodiscard]] bool handleEvent(const SDL_Event& ev);

	[[nodiscard]] COMMAND_LINE_ARGUMENT_A* args();
	[[nodiscard]] size_t argsCount() const;

	[[nodiscard]] static int argumentHandler(const COMMAND_LINE_ARGUMENT_A* arg, void* custom);

	[[nodiscard]] CriticalSection& lock();

	[[nodiscard]] std::vector<rdpPointer*>& pointers();
	[[nodiscard]] bool contains(const rdpPointer* ptr) const;

	[[nodiscard]] bool credentialsRead() const;
	void setCredentialsRead();

	/* the wheel rotation not yet sent, one axis each */
	[[nodiscard]] SdlWheelAxis& wheelAxis(bool horizontal);

	/** main thread: draw the video the decoders kept on the GPU (FREERDP_GPU_PRESENT) */
	void drainGpuVideo();
	/** before SDL_Init: the GPU video's probe and SDL's hints */
	void decideGpuVideo();

  private:
	/** a window out of full screen: the session's shape in most of its display, in the middle.
	 * @return false when a size is not known or refused */
	[[nodiscard]] bool placeWindowed(SdlWindow& window);
	/** a lone window started with /f leaves full screen: the first time it gets a size its frame
	 * has room for (it was created as large as the display); from then on its size is the
	 * user's, who may drag it */
	void firstWindowed(SdlWindow& window);
	/** /multimon: the displays placed again, the layout made from the session's displays and
	 * each window's part of it (after a display changed, was plugged in or removed) */
	[[nodiscard]] bool applyDisplays();

	/** The window that shows the overlay, nullptr for none (RemoteApp) */
	[[nodiscard]] SdlWindow* overlayWindow();
	[[nodiscard]] bool resizeToScale(SdlWindow* window);
	[[nodiscard]] bool useLocalScale() const;
	/** the session fitted to @p window (fit() over the window's real pixels), for a view that
	 *  scales locally (useLocalScale()), with the zoom; with a screen picked that screen is
	 *  fitted, and the rest of the session lies beside it */
	[[nodiscard]] sdl::hidpi::Fit localFit(SdlWindow& window, int32_t sessionWidth,
	                                       int32_t sessionHeight) const;
	/** the window's real pixels localFit() goes by */
	[[nodiscard]] static sdl::view::Size fitSize(SdlWindow& window);
	/** what the window shows before the zoom: @p size (viewPart()'s) whole in the window */
	[[nodiscard]] sdl::hidpi::Fit wholeFit(SdlWindow& window, sdl::view::Size size) const;
	/** the part of a session of this size the view shows: the picked screen, or all of it */
	[[nodiscard]] sdl::view::Part viewPart(int32_t sessionWidth, int32_t sessionHeight) const;
	/** the picked screen's part worked out again, for the server's list and the picture now
	 * @return true when another part shows: it is to be drawn (redrawView()) */
	bool updateScreenView();
	/** the bar's Screens picks on this device, and nothing is asked of the server */
	[[nodiscard]] bool ownView() const;
	/** /multimon in full screen: each window shows a part as its source (SdlWindow::ownSource) */
	[[nodiscard]] bool perMonitor() const;
	/** /multimon in full screen on several displays: each has its own pick, none is kept */
	[[nodiscard]] bool severalPicks() const;
	/** the picks of the displays are dropped: full screen was left or entered */
	void dropPicks();
	/** @return the window shows this pixel of the session (/multimon in full screen) */
	[[nodiscard]] bool showsPoint(const SdlWindow& window, const SDL_FPoint& pos) const;
	/** a finger: handleEvent() without the redraw of a zoom */
	[[nodiscard]] bool handleFinger(const SDL_TouchFingerEvent& ev);
	/** the zoomed picture drawn, unless more finger moves wait */
	[[nodiscard]] bool flushZoom();
	/** _gpuVideo.notShown(), and when that turned the GPU-only video off, the whole session
	 *  asked for again (what the GPU showed is not in the GDI primary) */
	void gpuVideoNotShown(const char* why);
	/** how the session is drawn now (sdl::hidpi::draw) */
	[[nodiscard]] sdl::hidpi::Draw drawMode() const;
	/** the settings, the session's size and the one asked for, that decide it */
	[[nodiscard]] sdl::hidpi::DrawInput drawInput() const;
	/** /sdl-view:actual: the pan that shows the session's part under the pointer (window
	 * pixels), true when it moved (the window is then redrawn) */
	[[nodiscard]] bool updatePan(SDL_WindowID id, float x, float y);
	/** the pan of /sdl-view:actual in a window, inside what the session allows now */
	[[nodiscard]] SDL_Point panOf(const SdlWindow& window) const;
	/** clears every window and draws the whole session again (a new view or pan) */
	[[nodiscard]] bool redrawView();
	/** where the session is drawn in the window: its offset (/multimon) and scale (local scale,
	 * /sdl-hidpi:scale:N) */
	[[nodiscard]] sdl::hidpi::Mapping mapping(const SdlWindow& window) const;

	[[nodiscard]] static BOOL loadChannels(freerdp* instance);
	[[nodiscard]] static BOOL preConnect(freerdp* instance);
	[[nodiscard]] static BOOL networkCharacteristics(rdpAutoDetect* autodetect,
	                                                 RDP_TRANSPORT_TYPE transport,
	                                                 UINT16 sequenceNumber,
	                                                 const rdpNetworkCharacteristicsResult* result);
	[[nodiscard]] static BOOL postConnect(freerdp* instance);
	static void postDisconnect(freerdp* instance);
	static void postFinalDisconnect(freerdp* instance);
	[[nodiscard]] static BOOL getAccessToken(freerdp* instance, AccessTokenType tokenType,
	                                         char** token, size_t count, ...);
	[[nodiscard]] static BOOL desktopResize(rdpContext* context);
	[[nodiscard]] static BOOL playSound(rdpContext* context, const PLAY_SOUND_UPDATE* play_sound);
	[[nodiscard]] static BOOL beginPaint(rdpContext* context);
	[[nodiscard]] static BOOL endPaint(rdpContext* context);
	[[nodiscard]] static DWORD WINAPI rdpThreadRun(SdlContext* sdl);

	[[nodiscard]] bool eventToPixelCoordinates(SDL_WindowID id, SDL_Event& ev);

	[[nodiscard]] SDL_FPoint applyLocalScaling(const SDL_FPoint& val) const;
	/** @a delta: a motion (xrel, dx), scaled only; else a place, the session's offset too */
	void removeLocalScaling(float& x, float& y, bool delta = false) const;
	/** window pixels of an event to session pixels: local scale or /sdl-hidpi:scale:N */
	void removeScaling(SDL_WindowID id, float& x, float& y, bool delta = false) const;

	[[nodiscard]] bool handleEvent(const SDL_WindowEvent& ev);
	[[nodiscard]] bool handleEvent(const SDL_DisplayEvent& ev);
	[[nodiscard]] bool handleEvent(const SDL_MouseButtonEvent& ev);
	[[nodiscard]] bool handleEvent(const SDL_MouseMotionEvent& ev);
	[[nodiscard]] bool handleEvent(const SDL_MouseWheelEvent& ev);
	[[nodiscard]] bool handleEvent(const SDL_TouchFingerEvent& ev);

	void addOrUpdateDisplay(SDL_DisplayID id);
	void deleteDisplay(SDL_DisplayID id);

	[[nodiscard]] bool createPrimary();
	[[nodiscard]] std::string windowTitle() const;
	[[nodiscard]] bool waitForWindowsCreated();

	void sdl_client_cleanup(int exit_code, const std::string& error_msg);
	[[nodiscard]] int sdl_client_thread_connect(std::string& error_msg);
	[[nodiscard]] int sdl_client_thread_run(std::string& error_msg);

	[[nodiscard]] int error_info_to_error(DWORD* pcode, char** msg, size_t* len) const;

	void applyMonitorOffset(SDL_WindowID window, float& x, float& y) const;
	/** The window's pixel (render coordinates) to the session's under it, as the picture is shown
	 * now; beside the picture, in a black bar, the nearest one of the session */
	void toDesktop(SDL_WindowID window, float& x, float& y) const;

	void updateDisplayOffsets();
	void updateMonitorDataFromOffsets();

	/** /multimon on Wayland: keeps each window fullscreen on its own display (sdl_context.cpp) */
	static bool SDLCALL keepFullscreenDisplay(void* userdata, SDL_Event* event);
	bool _displayWatch = false;

	/** A phone's app goes to the background or comes back (sdl_context.cpp) */
	static bool SDLCALL appInBackground(void* userdata, SDL_Event* event);
	bool _backgroundWatch = false;

	/** The floating window's next picture: 30 a second at most */
	[[nodiscard]] bool drawFloating(bool changed);
	Uint64 _floatTick = 0;
	bool _floatDue = false;

	WINPR_ATTR_NODISCARD static UINT resetGraphics(RdpgfxClientContext* gfx,
	                                               const RDPGFX_RESET_GRAPHICS_PDU* resetGraphics);
	/* gdi's handler, called first; set on the channel's thread before the channel runs */
	pcRdpgfxResetGraphics _gdiResetGraphics = nullptr;
	sdl_server_layout::Inbox _serverLayoutInbox;
	/* SDL's thread only: the newest layout taken, none before the first or after the session */
	std::optional<sdl_server_layout::Layout> _serverLayout;
	std::vector<sdl_server_layout::Rect> _sentLayout;
	bool _followsServer = false;
	/* SDL's thread: give each window its server monitor, or none (sdl_server_layout::plan) */
	void applyServerLayout();

	rdpContext* _context = nullptr;
	const uint32_t _session;
	std::atomic<bool> _parked = false;
	std::atomic<bool> _covered = false;
	bool _windowsWanted = false; /* main thread */
	mutable std::atomic<bool> _leaving = false;
	std::string _parkedNote;     /* main thread: what it said while nobody looked */
	static void stateChanged(void* context, const StateChangedEventArgs* e);
	/** to the server: nobody looks, when it is so. false: not yet, the connection starts */
	[[nodiscard]] bool tellQuiet();
	std::atomic<bool> _tellQuiet = false;
	wLog* _log = nullptr;

	std::atomic<bool> _connected = false;
	std::atomic<bool> _everConnected = false;
	bool _cursor_visible = true;
	std::unique_ptr<rdpPointer, void (*)(rdpPointer*)> _cursor;
	CursorType _cursorType = CURSOR_NULL;
	bool _cursorTold = false; /**< by the server, in this client's life */
	std::vector<SDL_DisplayID> _monitorIds;
	bool _followAllDisplays = false;
	std::mutex _queue_mux;
	std::queue<std::vector<SDL_Rect>> _queue;
	/* SDL */
	bool _fullscreen = false;
	/* /multimon out of full screen: the window kept, the others hidden */
	bool _multimonWindowed = false;
	SDL_WindowID _multimonKept = 0;
	bool _resizeable = false;
	bool _grabMouse = false;
	bool _grabKeyboard = false;

	/* RemoteApp pointer state */
	struct
	{
		SDL_WindowID window = 0;
		SDL_FPoint local = {};
		SDL_FPoint server = {};
		uint32_t epoch = 0;
	} _lastMotion; /* last motion forwarded to the server */
	struct
	{
		SDL_WindowID window = 0;
		Uint64 time = 0;
	} _lastRelease;
	int _exitCode = -1;
	std::string _endReason;
	std::string _certRefusal;
	std::map<std::string, bool> _certAnswers;     /* server and SHA-256: the user's answer */
	bool _certDeclined = false;                   /* the user pressed Cancel: no note afterwards */
	std::atomic<bool> _loginCertDeclined = false; /* the user's last answer to a certificate */
	std::atomic<sdl::not_asked::Question> _notAsked = sdl::not_asked::Question::None;
	std::atomic<bool> _rdpThreadRunning = false;
	/* set by requestStop(), from a signal handler too: never cleared */
	mutable std::atomic<bool> _stopRequested = false;
	std::atomic<bool> _joining = false; /**< the app ends: the session's thread is waited for */
	SDL_PixelFormat _sdlPixelFormat = SDL_PIXELFORMAT_UNKNOWN;

	CriticalSection _critical;

	using SDLSurfacePtr = std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)>;

	SDLSurfacePtr _primary;
	SdlGpuVideo _gpuVideo{ WLog_Get(CLIENT_TAG("SDL")), SdlGpuVideo::modeFromEnv() };
	SDL_FPoint _localScale{ 1.0f, 1.0f };
	SDL_FPoint _localOffset{ 0.0f, 0.0f }; /* the session's top left in the window, local scale */
	std::atomic<sdl::hidpi::View> _view{ sdl::hidpi::View::Fit };
	std::atomic<int32_t> _askedWidth{ 0 };
	std::atomic<int32_t> _askedHeight{ 0 };
	/* /sdl-view:actual: the session pixel at the window's top left */
	std::atomic<int32_t> _panX{ 0 };
	std::atomic<int32_t> _panY{ 0 };
	/* the view changed: the next fit clears its bars as a new one would */
	bool _viewChanged = false;

	sdlDispContext _disp;
	sdlInput _input;
	sdl::touch::Gestures _touchGestures;
	sdl::view::Zoom _zoom;                          /* main thread only, as the drawing */
	sdl::view::ScreenPick _screenPick;              /* main thread only */
	std::map<SDL_WindowID, uint32_t> _monitorPicks; /* severalPicks(), main thread only */
	std::atomic<bool> _partShown{ false };          /* it shows one screen, for drawMode() */
	SDL_WindowID _zoomDirty = 0; /* the window whose zoomed picture waits to be drawn */
	bool _zoomLog = false;       /* the zoom changed since it was last logged */
	/* a finger as a touchpad, main thread only */
	[[nodiscard]] bool sendRow(const std::vector<sdl::keys::Event>& events);
	/** A mouse came or went, or the app came back: who draws its pointer */
	void mouseChanged();
	/** What an iPhone's mouse does, sent and shown */
	[[nodiscard]] bool runMouse(const std::vector<sdl::mouse::Action>& actions);
	[[nodiscard]] bool mouseAct(const sdl::mouse::Action& action);
	/** Whose pointer shows, and whether iOS shall take its own away */
	void showMouse();
	/** iOS's pointer is at the window's point at: the picture's end comes to it at an edge */
	void mouseEdge(SdlWindow& window, const sdl::view::Point& at, bool left);
	[[nodiscard]] bool pointerMoved(const SDL_MouseMotionEvent& ev);
	[[nodiscard]] bool pointerPressed(const SDL_MouseButtonEvent& ev);
	[[nodiscard]] bool fingerMoved(const SDL_TouchFingerEvent& ev);
	/** The pointer's place in the session, where a press goes */
	[[nodiscard]] SDL_Point pointerPlace(SDL_WindowID id);
	/** A hardware keyboard was connected: the on-screen one goes away */
	[[nodiscard]] bool keyboardAdded();
	/** The app is left: no key or button stays down */
	[[nodiscard]] bool letGo();
	[[nodiscard]] sdl::hidpi::Fit shownFit(SdlWindow& window);
	void placePointer(SdlWindow& window);
	void pointerImage();
	void drawPointer();
	void followPointer(SdlWindow& window);
	/** The picture's place above the keyboard worked out again */
	void coverView(SdlWindow& window);
	sdl::view::Finger _finger = sdl::view::Finger::Touch;
	sdl::view::DrawnPointer _pointer;
	sdl::view::PointerImage _pointerImage;
	SDL_WindowID _pointerWindow = 0; /* where it is drawn */
	SDL_WindowID _pointerDirty = 0;  /* the window that waits to be drawn for it */
	sdl::keys::Row _keyRow;
	int _keyboardPoints = 0;           /* the window's bottom under the on-screen keyboard */
	std::optional<SDL_Point> _pressed; /* in the session, main thread only */
	sdl::mouse::Phone _mouse;
	std::vector<SDL_TouchFingerEvent> _mouseFingers; /* may be the mouse's: they wait */
	bool _mousePhone = false;                        /* this device's mouse goes by _mouse */
	bool _mouseHere = false;                         /* as SDL last had it */
	bool _mouseRelative = false;                     /* SDL's relative mode is on */
	bool _mouseSystem = false;                       /* iOS's pointer is the one that shows */
	bool _mouseOwn = false;                          /* the mouse slides the client's */
	std::optional<float> _mouseLock;                 /* iOS's last word about the lock */
	std::optional<bool> _mousePair; /* how a press came, last logged: with a finger */
	sdl::mouse::Way _mouseSaid = sdl::mouse::Way::Unknown; /* the way last logged */
	std::optional<sdl::view::Point> _mouseAt;              /* iOS's pointer, window pixels */
	float _barStrip = 0.0F;  /* iOS took the pointer at its home bar: the picture is above it */
	uint64_t _fingerDue = 0; /* the gestures' timer, 0 for none */
	std::set<SDL_FingerID> _channelFingers; /* down in the touch channel */
	sdlClip _clip;
	SdlDevices _devices;
	SdlRail _rail;

	SdlConnectionDialogWrapper _dialog;
	SdlCertBox _certBox{ this };

	std::map<SDL_DisplayID, rdpMonitor> _displays;
	std::map<SDL_WindowID, SdlWindow> _windows;

	/* the mapped renderers: what they were last given, under _rendererLock */
	struct MappedRenderer
	{
		UINT64 mappingId = 0; /* MS-RDPEGT */
		std::vector<Uint8> pixels;
		int pitch = 0;
		int width = 0;
		int height = 0;
		bool dirty = false;
		IWTSBitmapRendererCallback* callback = nullptr; /* a reference */
		SDL_Rect target{};                              /* last OnTargetSizeChanged */
	};
	void renderersChanged();
	std::mutex _rendererLock;
	std::map<Uint64, MappedRenderer> _renderers;
	Uint64 _nextRenderer = 1;
	std::atomic<bool> _renderersPending = false;
	std::atomic<bool> _updatePending = false;
	/* rdpContext::windowInfoService: answered from these snapshots (channel threads), which
	 * the main thread refreshes. _windowInfoLock is a leaf lock. */
	static HRESULT windowInfoGet(void* custom, UINT64 remoteHwnd, WTS_WINDOW_INFO* info);
	static UINT32 windowInfoSessionType(void* custom);
	std::mutex _windowInfoLock;
	WTS_WINDOW_INFO _desktopWindowInfo{};
	std::map<uint64_t, WTS_WINDOW_INFO> _railWindowInfo;
	std::set<uint64_t> _railWindowInfoPending;

	std::map<SDL_DisplayID, SDL_Rect> _displayBounds;
	SDL_DisplayID _primaryDisplay = 0;

	uint32_t _windowWidth = 0;
	uint32_t _windowHeight = 0;
	WinPREvent _windowsCreatedEvent;
	std::thread _thread;
	std::vector<COMMAND_LINE_ARGUMENT_A> _args;
	std::optional<bool> _connectionDialog;
	sdl::control::Session* _control = nullptr;
	/* /sdl-astats: the server's statistics channel, on unless -sdl-astats */
	bool _astats = true;
	std::optional<bool> _allowScreenSaver;
	SdlOverlay _overlay{ this };
	/* /sdl-topbar: the bar at the top of the window under the pointer (SDL's thread only) */
	enum class TopBarMode
	{
		Off,
		On,
		Pinned
	};
#if defined(__EMSCRIPTEN__)
	TopBarMode _topBarMode = TopBarMode::Off; /* the page has its own controls */
#else
	/* a finger cannot hover to show it: on a phone or a tablet the bar stays */
	TopBarMode _topBarMode = sdl::hidpi::onMobile ? TopBarMode::Pinned : TopBarMode::On;
#endif
	std::unique_ptr<sdl::topbar::TopBar> _topBar;
	/* fingers that went down on the bar: their motion and lifting are the bar's too */
	std::set<SDL_FingerID> _topBarFingers;
	sdl::shell::Lang _barLang = sdl::shell::Lang::En; /**< the touch bar's */
	SDL_WindowID _topBarWindow = 0;
	sdl::topbar::Place _topBarPlace = sdl::topbar::Place::Centre;
	uint64_t _topBarDue = 0;
	/* the session's thread only */
	sdl::slowlink::Watch _slowLink;
	/* /server-screens:...,windows: a window for each of the server's monitors (no /multimon);
	 * the windows made for it beyond the first, SDL's thread only */
	bool _screenWindows = false;
	std::vector<SDL_WindowID> _extraWindows;
	void applyScreenWindows();
	/* the windows of applyScreenWindows: the session's own first, then the extras */
	[[nodiscard]] std::vector<SdlWindow*> screenWindows();
	/* which window shows which of the server's monitors (an index of _serverLayout), in the
	 * order of the windows plan */
	std::vector<std::pair<SDL_WindowID, size_t>> _screenMonitors;
	/* the screens whose window the user closed: no window for them, even when the server still
	 * sends them (a refused pick); the bar's Screens brings one back */
	std::vector<uint32_t> _closedScreens;
	/* the server's screen number of each of _serverLayout's monitors, by place (0: not told) */
	[[nodiscard]] std::vector<uint32_t> monitorNumbers();
	/* the screens of the open windows, in their order (0: not told) */
	[[nodiscard]] std::vector<uint32_t> shownScreens();
	/* the buttons pressed on the bar: their releases are the bar's too */
	Uint32 _topBarButtons = 0;

	/* the round button in the bar's place, in the window _topBarWindow */
	std::unique_ptr<sdl::panel::Panel> _panel;
	std::optional<sdl::topbar::Option> _topBarOption; /**< /sdl-topbar, when given */
	std::atomic<uint32_t> _sessions = 0;       /**< counts each session made or lost, any thread */
	uint32_t _panelSession = 0;                /**< the one the panel knows */
	std::atomic<bool> _devicesChanged = false; /**< the button's mark may differ */
	sdl::codec::Watch _codecWatch;             /**< the main thread's */
	std::string _codecLine;                    /**< for the user, not shown yet */
	sdl::codec::Keeper _codecKeeper;           /**< the main thread's */
	std::string _codecKeepFile;                /**< /sdl-codec-keep, empty: nobody keeps one */
	bool _panelInput = false;                  /**< the input knows the panel as open */
	bool _panelCursor = false;                 /**< this computer's arrow is shown over it */
	SDL_FPoint _panelAt = { -1.0F, -1.0F };    /**< the pointer in the button's window */
	void sessionChanged();
	void panelCreate();
	/** @return true when it says something else than before */
	bool panelState();
	void panelPhone(sdl::panel::State& state);
	[[nodiscard]] std::optional<sdl::panel::Codecs> panelCodecs(const SdlOverlay::BarInfo& info);
	void panelCodec(sdl::panel::Action row, uint32_t value);
	void panelKeep();
	void panelKept();
	/** After anything done to the panel: the input and the pointer follow, it is drawn, what the
	 * press chose runs. @return false when that failed */
	[[nodiscard]] bool panelSettle(const sdl::panel::Panel::Result& result);
	void panelPointer(bool ours);
	void panelSwitch(SdlDevices::Kind kind);
	[[nodiscard]] bool panelMotion(SDL_WindowID id, float x, float y);
	[[nodiscard]] bool panelButton(const SDL_MouseButtonEvent& ev);
	[[nodiscard]] bool panelWheel(const SDL_MouseWheelEvent& ev);
	[[nodiscard]] bool panelFinger(const SDL_TouchFingerEvent& ev, float x, float y);
	void panelLeave();
	void panelTick();
	void panelNews(const sdl::usb::News& news);

	/* the line of a lost connection, in every window */
	std::unique_ptr<sdl::lost::Line> _lost;
	std::atomic<bool> _lostUsable = false; /**< there is a window and a font for it */
	std::atomic<CLIENT_LOST_STATE> _lostState = CLIENT_LOST_FINE;
	std::atomic<sdl::lost::Action> _lostAsked = sdl::lost::Action::None;
	SDL_WindowID _lostWindow = 0; /**< the pointer's */
	bool _lostCursor = false;     /**< this computer's arrow is shown */
	std::set<SDL_FingerID> _lostFingers;
	SDL_TimerID _lostTimer = 0;          /**< only in test builds */
	std::atomic<bool> _lostFront = true; /**< a window of the session has the keyboard */
	WinPREvent _lostWake;                /**< there is news for lostWatch() */
	std::mutex _lostLoginLock;           /**< of a Stop against the login it ends */
	bool _lostLoginRuns = false;
	/** An abort is not the app's end now: it is taken back, a new connection may follow */
	std::atomic<bool> _lostReturning = false;
	std::atomic<bool> _lostRefused = false;
	WinPREvent _lostShown;                /**< the refusal's dark picture was drawn */
	std::atomic<bool> _lostNew = false;   /**< it is a new connection that is shown as back */
	std::atomic<bool> _lostFocus = false; /**< that one is to be told the keyboard's state */
	/* the session thread's */
	struct LostDeleter
	{
		void operator()(CLIENT_LOST* lost) const
		{
			client_lost_free(lost);
		}
	};
	std::unique_ptr<CLIENT_LOST, LostDeleter> _lostRules; /**< none: nothing is watched */
	struct KnockDeleter
	{
		void operator()(rdpKnock* knock) const
		{
			freerdp_knock_free(knock);
		}
	};
	std::unique_ptr<rdpKnock, KnockDeleter> _lostKnock; /**< while the connection is lost */
	CLIENT_LOST_STATE _lostSaid = CLIENT_LOST_FINE;
	Uint64 _lostAnswered = 0; /**< when the server answered a knock, 0: not yet */
	Uint64 _lostLoginAt = 0;  /**< of a login that worked and has shown no picture, 0: none */
	bool _lostWanted = false;
	bool _lostHeld = false;  /**< a line was shown since the input was let go of */
	bool _lostKnown = false; /**< the connection gives signs of life that can be read */
	Uint64 _lostSampled = 0;
	bool _lostNoAddress = false; /**< this computer lost the one the connection uses */
	Uint64 _lostAddressAt = 0;   /**< when that was looked at */
	[[nodiscard]] bool lostSample(Uint64 now);
	void lostRelease();
	std::atomic<bool> _lostPicture = false; /**< this connection has shown one */
	enum class LostLogin
	{
		There,
		Refused,
		Failed /**< or stopped */
	};
	[[nodiscard]] bool lostLeaving() const;
	[[nodiscard]] bool lostTakeBack(bool cancelled);
	[[nodiscard]] UINT32 lostStep(Uint64 now);
	[[nodiscard]] bool lostSay();
	[[nodiscard]] bool lostRefusal(Uint64 now, bool closed = false);
	[[nodiscard]] LostLogin lostLogin();
	void lostPress(sdl::lost::Action action);
	static Uint32 lostInsist(void* userdata, SDL_TimerID id, Uint32 interval);
#if defined(SDL_CONTROL_TEST_HOOKS)
	static Uint32 lostTestLogin(void* userdata, SDL_TimerID id, Uint32 interval);
#endif
	[[nodiscard]] LostNext lostReturn(UINT32 todo);
	[[nodiscard]] LostNext lostConnect(UINT32 todo);
	[[nodiscard]] LostNext lostEnd();
	void lostCreate();
	void lostWindows();
	void lostRedraw();
	[[nodiscard]] bool lostSettle(const sdl::lost::Result& result);
	[[nodiscard]] bool lostMotion(SDL_WindowID id, float x, float y);
	[[nodiscard]] bool lostButton(const SDL_MouseButtonEvent& ev);
	[[nodiscard]] bool lostFinger(const SDL_TouchFingerEvent& ev, float x, float y);
	/** The timer of the bar or the panel */
	void barTimer(std::optional<uint64_t> due);
	SdlWindow* topBarHost();
	void topBarAttach(SDL_WindowID id);
	void topBarSpread();
	void topBarState();
	void topBarRedraw();
	void topBarSchedule();
	[[nodiscard]] bool topBarMotion(SDL_WindowID id, float x, float y);
	[[nodiscard]] bool topBarButton(const SDL_MouseButtonEvent& ev);
	void topBarLeave(SDL_WindowID id);
	[[nodiscard]] bool topBarRun(const sdl::topbar::TopBar::Click& click);
	void topBarClick(const sdl::topbar::TopBar::Click& click);
	[[nodiscard]] bool viewPhone(bool fit);
	/** How the fingers left the picture on a phone */
	struct FingerView
	{
		bool fit = true;
		bool actual = false;    /**< a pixel of the session for each of the phone's */
		bool canActual = false; /**< that is larger than fit */
	};
	[[nodiscard]] FingerView fingerView();
	[[nodiscard]] bool sendCtrlAltDel();
	std::vector<rdpPointer*> _valid_pointers;
	bool _credentialsRead = false;
	SdlWheelAxis _wheelX;
	SdlWheelAxis _wheelY;
};
