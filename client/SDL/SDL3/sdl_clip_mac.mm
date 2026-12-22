/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the Mac's pasteboard, what SDL has no function for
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

#import <AppKit/AppKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include "sdl_clip_mac.hpp"

int64_t sdl::mac::pasteboardChange()
{
	return [NSPasteboard generalPasteboard].changeCount;
}

bool sdl::mac::pasteboardAdd(int64_t change, const std::string &mime, const void *data, size_t size)
{
	@autoreleasepool
	{
		NSPasteboard *board = [NSPasteboard generalPasteboard];
		if (board.changeCount != change)
			return false;

		bool added = false;
		NSData *bytes = [NSData dataWithBytes:data length:size];
		for (NSPasteboardType type in board.types)
		{
			/* the same way round as SDL, which asked for the MIME type of the type to paste */
			NSString *name = [UTType typeWithIdentifier:type].preferredMIMEType;
			if (!name || (mime != name.UTF8String))
				continue;
			if ([board setData:bytes forType:type])
				added = true;
		}
		return added;
	}
}
