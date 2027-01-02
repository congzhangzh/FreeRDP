/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the iPhone and iPad keyboard
 *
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

#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <SDL3/SDL.h>

#include <freerdp/client.h>

namespace sdl::ios
{
	/** The on-screen keyboard SDL just showed for \p window, made a raw one: ASCII only (no
	 * pinyin or kana composed on the phone, no emoji), no smart quotes, dashes or inserts, no
	 * predictions. Every character it types is a key; the remote computer's own input method
	 * composes Chinese or Japanese.
	 * @return the keyboard's language (e.g. "en-US"), empty if SDL's text field was not found */
	[[nodiscard]] std::string rawKeyboard(SDL_Window* window);

	/** From now on the on-screen keyboard's place comes as SDL_EVENT_USER_KEYBOARD, with our row of
	 * keys as a part of it. Before SDL_StartTextInputWithProperties, which shows it. */
	void watchKeyboard(SDL_Window* window);

	/** The phone's clipboard. From now on SDL_EVENT_CLIPBOARD_UPDATE comes when the app is back in
	 * front as well: something may have been copied in another one, which iOS does not tell. These
	 * four on the main thread. */
	void watchClipboard();
	/** iOS's number of the clipboard's content, another one after each change */
	[[nodiscard]] int64_t clipboardChange();
	/** There is text or a link on it. Reads nothing, so iOS does not ask the user. */
	[[nodiscard]] bool clipboardHasText();
	/** The text, or the link, as UTF-8; empty without one or when the user says no: for what
	 * another app copied iOS may ask first, and this waits for the answer */
	[[nodiscard]] std::string clipboardText();

	/** The held keys of the row above the keyboard (sdl::keys::Row::lit) are shown lit. The row is
	 * the keyboard's: rawKeyboard puts it there, its keys come as SDL_EVENT_USER_KEYROW. */
	void keyRowLit(uint32_t lit);

	/** A line of text in the system's font, which has every language's letters: white on clear.
	 * @param pixels the font's size
	 * @return nullptr when there is nothing to draw */
	[[nodiscard]] SDL_Surface* textPicture(const std::string& text, float pixels);
	/** The width that line takes */
	[[nodiscard]] float textWidth(const std::string& text, float pixels);
	/** One of the system's symbols (SF Symbols), white on clear, as high as text of that size */
	[[nodiscard]] SDL_Surface* symbolPicture(const std::string& name, float pixels);

	/** The connection list (UIKit, before any session window): saved connections, a ready
	 * link from the clipboard, the four transport modes. Returns once the user pressed Connect.
	 * @param note a line shown above the list (how the last session ended), may be empty
	 * @return false when no screen can show the list; else listTake() has what was picked, and
	 *         listClose() hides it */
	[[nodiscard]] bool shell(const std::string& note);

	/** Several sessions: the list again, over the one the user sees, while they run. All of these
	 * on the main thread. A picked thing comes with SDL_EVENT_USER_LIST, from listChoice(). */
	struct ListChoice
	{
		enum class What
		{
			None,
			Open,    /**< the list itself: the panel's line, or the swipe */
			Back,    /**< to the session that was seen last */
			Go,      /**< to the running session title */
			End,     /**< end the running session title */
			Connect, /**< a new one: listTake() */
		};
		What what = What::None;
		std::string title;
	};
	/** @param note as shell()'s
	 * @param running the titles of the sessions that run
	 * @param back the one behind the list, empty for none */
	void listOpen(const std::string& note, const std::vector<std::string>& running,
	              const std::string& back);
	void listClose();
	/** @return true when the app has a list: it was not started with a command line */
	[[nodiscard]] bool listThere();
	/** The user wants the list */
	void listAsked();
	/** One of them after the other, What::None when there is no more */
	[[nodiscard]] ListChoice listChoice();
	/** The new session's command line, without the program name (it holds the password: wipe it
	 * after use), and its connection's name */
	void listTake(std::vector<std::string>& args, std::string& title);
	/** A session starts, with what the user picked last */
	void sessionStarts(uint32_t session);
	/** The user sees this one: what is remembered is kept in its saved connection */
	void sessionSeen(uint32_t session);
	void sessionEnded(uint32_t session);
	/** A swipe to the right that starts at the window's top brings the list */
	void watchSwipe(SDL_Window* window);

	/** An iPhone, not an iPad: whether iOS shows a pointer for a mouse is the user's setting there
	 * (AssistiveTouch), and nothing tells the app. Main thread, as the three below. */
	[[nodiscard]] bool phone();
	/** From now on iOS's words about the mouse come as SDL_EVENT_USER_MOUSE: where its pointer is
	 * over the window, that it left, that it is locked, how far the mouse moved. Again and again:
	 * a new mouse is taken in, the lock is asked for again when it was not given. */
	void watchMouse(SDL_Window* window);
	/** SDL's cursor was shown or hidden: iOS asks for its pointer's look only now and then */
	void pointerStyleChanged(SDL_Window* window);

	/** The user picked another of the server's screens (0: all): kept in the running session's
	 * saved connection, for its next start. Nothing is kept for a connection not in the list.
	 * Main thread. */
	void rememberScreen(uint32_t screen);
	/** The same for what one finger is: it slides the pointer, or it is a touch. Main thread. */
	void rememberFinger(bool pointer);

	/** What the server did about its screens and the size, once the session's picture is there: a
	 * line over it for a few seconds when that is not what the connection asked for, the same one
	 * once per session. It takes no touch. Any thread.
	 * @param width the session's size
	 * @param screens how many screens the server told, 0 for none
	 * @param session whose: another one than the user sees says nothing */
	void screensTold(uint32_t session, CLIENT_SCREENS_ANSWER answer, uint32_t width,
	                 uint32_t height, size_t screens);

	/** The device's language for the list and the words around a session (BCP 47, e.g.
	 * "zh-Hans-CN"): the first of the user's preferred languages */
	[[nodiscard]] std::string language();

	/** Files between the device and the remote desktop, sdl_ios_files.mm. All on the main thread.
	 */
	enum class FilesState
	{
		Hidden,  /* no session, or its "Clipboard" switch is off */
		Refused, /* the server takes no files: filesMenu() says so */
		Ready
	};
	[[nodiscard]] FilesState filesState();
	/** Files are being copied, either way: ask before the session ends */
	[[nodiscard]] bool filesBusy();
	/** The "Files" button: choose files or photos to send, or save what was copied remotely */
	void filesMenu();
	/** A session's clipboard starts or ends (sdlClip): the bar, and the app's own copies go */
	void filesSession(bool started);
	/** The copy a session's end stopped ("" when none), for the connection list; said once */
	void filesLost(const std::string& line);
	[[nodiscard]] std::string filesLost();

	/** A connection with the "Camera" switch on starts: tell the user, once, when a program in the
	 * session wants the camera and iOS does not allow it. sdl_ios_camera.mm, main thread. */
	void watchCamera();

	/** One of the phone's cameras: iOS's uniqueID and its name in the device's language */
	struct CameraLens
	{
		std::string id;
		std::string name;
	};
	/** The cameras there are now, the one used without a choice (the back one) first. All of these
	 * on the main thread. */
	[[nodiscard]] const std::vector<CameraLens>& cameraLenses();
	/** The camera the running session sends (its uniqueID), empty without one */
	[[nodiscard]] std::string cameraLens();
	/** A session starts that sends this one */
	void startLens(const std::string& id);
	/** The user picked another one in the session: the picture changes, the server's camera stays.
	 * Kept in the session's saved connection. */
	void pickLens(const std::string& id);
	/** That choice in the running session's saved connection, as rememberScreen */
	void rememberLens(const std::string& id);

	/** The session's picture in a small window over other apps (Picture in Picture), which iOS
	 * opens when the user leaves the app and \p window shows a session. sdl_ios_float.mm; all of
	 * these on the main thread. SDL_EVENT_USER_FLOATING comes when it starts or ended. */
	void floatReady(SDL_Window* window);
	[[nodiscard]] bool floating();
	/** The session's size: the floating window opens in its shape */
	void floatShape(int width, int height);
	/** The whole picture, a BGRX one */
	[[nodiscard]] bool floatPicture(const SDL_Surface* picture);
	/** The app is in front again */
	void floatStop();
	/** The session is over */
	void floatEnd();

	enum class Answer
	{
		None, /* not yet */
		Trust,
		Cancel
	};

	/** A server's certificate seen for the first time: a page with the server's name and the
	 * SHA-256, "Trust and remember" or Cancel, over whatever the app shows. Any thread; it returns
	 * at once, the answer comes into the value returned (Cancel at once when no page can show). */
	[[nodiscard]] std::shared_ptr<std::atomic<Answer>> askCertificate(const std::string& server,
	                                                                  const std::string& sha256);
	/** The connection ended before an answer: the page goes away. Any thread. */
	void dropCertificateQuestion();

	/** The note for a session that failed: "{name}: it did not connect: {why}", in the
	 * device's language */
	[[nodiscard]] std::string endedNote(uint32_t session, const std::string& title,
	                                    const std::string& why);
} // namespace sdl::ios
