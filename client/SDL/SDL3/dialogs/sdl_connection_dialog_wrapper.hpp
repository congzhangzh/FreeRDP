/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client helper dialogs
 *
 * Copyright 2025 Armin Novak <armin.novak@thincast.com>
 * Copyright 2025 Thincast Technologies GmbH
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

#include <functional>
#include <mutex>
#include <memory>
#include <string>
#include <queue>

#include <winpr/wlog.h>
#include <winpr/platform.h>
#include <freerdp/types.h>

#include <SDL3/SDL.h>

class SDLConnectionDialog;

class SdlConnectionDialogWrapper
{
  public:
	enum MsgType
	{
		MSG_NONE,
		MSG_INFO,
		MSG_WARN,
		MSG_ERROR,
		MSG_DISCARD,
		MSG_NOTICE, /**< during the session: "OK" only closes it, never modal, hides by itself */
		MSG_ERROR_STAYS /**< MSG_ERROR, but never hides by itself */
	};

	explicit SdlConnectionDialogWrapper(wLog* log);
	~SdlConnectionDialogWrapper();

	SdlConnectionDialogWrapper(const SdlConnectionDialogWrapper& other) = delete;
	SdlConnectionDialogWrapper(SdlConnectionDialogWrapper&& other) = delete;

	SdlConnectionDialogWrapper& operator=(const SdlConnectionDialogWrapper& other) = delete;
	SdlConnectionDialogWrapper& operator=(SdlConnectionDialogWrapper&& other) = delete;

	/** Where the messages go when there is no dialog window (an iPhone or iPad: SDL has one
	 * window per display), besides the log; called on the thread that runs handleShow() */
	using Sink = std::function<void(MsgType type, const std::string& msg)>;
	void setSink(Sink sink);
	/** A dialog window shows the messages; false: the log and the sink do */
	[[nodiscard]] bool windowed() const;

	void create(rdpContext* context);
	void destroy();

	[[nodiscard]] bool isRunning() const;
	[[nodiscard]] bool isVisible() const;

	[[nodiscard]] bool handleEvent(const SDL_Event& event);

	WINPR_ATTR_FORMAT_ARG(2, 3)
	void setTitle(WINPR_FORMAT_ARG const char* fmt, ...);
	void setTitle(const std::string& title);

	WINPR_ATTR_FORMAT_ARG(2, 3)
	void showInfo(WINPR_FORMAT_ARG const char* fmt, ...);
	void showInfo(const std::string& info);

	WINPR_ATTR_FORMAT_ARG(2, 3)
	void showWarn(WINPR_FORMAT_ARG const char* fmt, ...);
	void showWarn(const std::string& info);

	WINPR_ATTR_FORMAT_ARG(2, 3)
	void showError(WINPR_FORMAT_ARG const char* fmt, ...);
	void showError(const std::string& error);
	/** as showError(), until the user closes it */
	void showErrorStays(const std::string& error);

	/** A notice during the session (the server's ASTATS_PDU_NOTICE): its button only closes
	 *  it, it does not hold the session's window, and it hides after a while */
	void showNotice(const std::string& notice);

	void show(SdlConnectionDialogWrapper::MsgType type, const std::string& msg);

	void show(bool visible = true);

	void handleShow();

  private:
	Sink _sink;
	class EventArg
	{
	  public:
		explicit EventArg(bool visible);
		explicit EventArg(const std::string& title);
		EventArg(SdlConnectionDialogWrapper::MsgType type, const std::string& msg, bool visible);

		[[nodiscard]] bool hasTitle() const;
		[[nodiscard]] const std::string& title() const;

		[[nodiscard]] bool hasMessage() const;
		[[nodiscard]] const std::string& message() const;

		[[nodiscard]] bool hasType() const;
		[[nodiscard]] SdlConnectionDialogWrapper::MsgType type() const;

		[[nodiscard]] bool hasVisibility() const;
		[[nodiscard]] bool visible() const;

		[[nodiscard]] std::string str() const;

	  private:
		std::string _title;
		std::string _message;
		SdlConnectionDialogWrapper::MsgType _type = MSG_NONE;
		bool _visible = false;
		uint32_t _mask = 0;
	};
	void push(EventArg&& arg);

	mutable std::mutex _mux;
	std::unique_ptr<SDLConnectionDialog> _connection_dialog;
	std::queue<EventArg> _queue;
	wLog* _log = nullptr;
};
