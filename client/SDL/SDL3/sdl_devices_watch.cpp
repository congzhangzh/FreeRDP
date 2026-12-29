/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: what Linux and Windows say about this computer's cameras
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

#include "sdl_devices_watch.hpp"

#include <cstdlib>
#include <string>
#include <tuple>
#include <vector>

#include <SDL3/SDL_timer.h>

#include "sdl_utils.hpp"

#if defined(__linux__)
#include <sys/stat.h>
#elif defined(_WIN32)
#include <windows.h>
#include <cfgmgr32.h>
#endif

namespace
{
	[[maybe_unused]] void mix(uint64_t& all, uint64_t value)
	{
		all = (all ^ value) * 1099511628211ULL;
	}

#if defined(_WIN32)
	/* the links of all devices of this class that are there now */
	void mixClass(uint64_t& all, const GUID& which)
	{
		auto guid = which;
		for (int tries = 0; tries < 3; tries++)
		{
			ULONG size = 0;
			if (CM_Get_Device_Interface_List_SizeW(
			        &size, &guid, nullptr, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS)
				return;
			std::vector<WCHAR> list(size + 1ULL, L'\0');
			const auto rc = CM_Get_Device_Interface_ListW(&guid, nullptr, list.data(), size,
			                                              CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
			if (rc == CR_BUFFER_SMALL) /* one more came in between */
				continue;
			if (rc != CR_SUCCESS)
				return;
			for (const auto c : list)
				mix(all, c);
			return;
		}
	}
#endif
} // namespace

uint64_t sdl::watch::cameras()
{
	uint64_t all = 0;
#if defined(__linux__)
	/* told apart by when each was made or given to this user (udev does that a moment after it is
	 * made) */
	for (uint64_t n = 0; n < 64; n++)
	{
		struct stat st = {};
		const auto path = "/dev/video" + std::to_string(n);
		if (stat(path.c_str(), &st) != 0)
			continue;
		for (const uint64_t value :
		     { n, static_cast<uint64_t>(st.st_ino), static_cast<uint64_t>(st.st_ctim.tv_sec),
		       static_cast<uint64_t>(st.st_ctim.tv_nsec) })
			mix(all, value);
		all++;
	}
#elif defined(_WIN32)
	/* KSCATEGORY_VIDEO_CAMERA, and KSCATEGORY_CAPTURE, what older drivers register */
	const GUID camera = {
		0xe5323777, 0xf976, 0x4f5b, { 0x9b, 0x55, 0xb9, 0x46, 0x99, 0xc4, 0x6e, 0x44 }
	};
	const GUID capture = {
		0x65e8773d, 0x8f56, 0x11d0, { 0xa3, 0xb9, 0x00, 0xa0, 0xc9, 0x22, 0x31, 0x96 }
	};
	mixClass(all, camera);
	mixClass(all, capture);
#endif
	return all;
}

#if defined(SDL_CONTROL_TEST_HOOKS)
/* FREERDP_SDL_MICROPHONE_TEST=allow|deny: a system that asks first, as the Mac does, and its answer
 * a second later. Test builds only. */
namespace
{
	std::atomic<sdl::watch::Access> pretended = sdl::watch::Access::Unasked;

	const char* pretend()
	{
		return std::getenv("FREERDP_SDL_MICROPHONE_TEST");
	}

	Uint32 SDLCALL pretendAnswer(void* data, SDL_TimerID /* id */, Uint32 /* interval */)
	{
		const std::unique_ptr<std::shared_ptr<std::atomic<sdl::watch::Access>>> answer(
		    static_cast<std::shared_ptr<std::atomic<sdl::watch::Access>>*>(data));
		pretended = (std::string(pretend()) == "allow") ? sdl::watch::Access::Allowed
		                                                : sdl::watch::Access::Denied;
		**answer = pretended.load();
		std::ignore = sdl_push_user_event(SDL_EVENT_USER_TOPBAR);
		return 0;
	}
} // namespace
#endif

sdl::watch::Access sdl::watch::microphone()
{
#if defined(SDL_CONTROL_TEST_HOOKS)
	if (pretend())
		return pretended;
#endif
	return Access::Allowed;
}

void sdl::watch::askMicrophone([[maybe_unused]] const std::shared_ptr<std::atomic<Access>>& answer)
{
#if defined(SDL_CONTROL_TEST_HOOKS)
	if (!pretend())
		return;
	*answer = Access::Asking;
	auto kept = std::make_unique<std::shared_ptr<std::atomic<Access>>>(answer);
	if (SDL_AddTimer(1000, pretendAnswer, kept.get()) != 0)
		std::ignore = kept.release();
#endif
}
