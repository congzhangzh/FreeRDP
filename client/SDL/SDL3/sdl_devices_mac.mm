/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: what the Mac says about this computer's cameras and microphone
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

#import <AVFoundation/AVFoundation.h>

#include "sdl_devices_watch.hpp"
#include "sdl_utils.hpp"

using sdl::watch::Access;

/* macOS tells when a device comes or goes: each time is another number */
uint64_t sdl::watch::cameras()
{
	static std::atomic<uint64_t> changes = 1;
	static dispatch_once_t once;
	dispatch_once(&once, ^{
		@autoreleasepool
		{
			auto *center = [NSNotificationCenter defaultCenter];
			for (NSNotificationName name in @[
				     AVCaptureDeviceWasConnectedNotification,
				     AVCaptureDeviceWasDisconnectedNotification
			     ])
				(void)[center addObserverForName:name
				                          object:nil
				                           queue:nil
				                      usingBlock:^(NSNotification *) {
					                      changes++;
				                      }];
			/* AVFoundation tells of them once it has looked */
			(void)[AVCaptureDevice defaultDeviceWithMediaType:AVMediaTypeVideo];
		}
	});
	return changes;
}

Access sdl::watch::microphone()
{
	if (@available(macOS 10.14, *))
	{
		switch ([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio])
		{
			case AVAuthorizationStatusAuthorized:
				return Access::Allowed;
			case AVAuthorizationStatusNotDetermined:
				return Access::Unasked;
			default:
				return Access::Denied;
		}
	}
	return Access::Allowed;
}

void sdl::watch::askMicrophone(const std::shared_ptr<std::atomic<Access>> &answer)
{
	*answer = Access::Asking;
	if (@available(macOS 10.14, *))
	{
		const auto kept = answer;
		[AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio
		                         completionHandler:^(BOOL granted) {
			                         *kept = granted ? Access::Allowed : Access::Denied;
			                         (void)sdl_push_user_event(SDL_EVENT_USER_TOPBAR);
		                         }];
	}
}
