/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The X button a client's mouse wheel turn becomes on the X11 shadow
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

#ifndef FREERDP_SERVER_SHADOW_X11_WHEEL_H
#define FREERDP_SERVER_SHADOW_X11_WHEEL_H

#include <winpr/wtypes.h>
#include <freerdp/input.h>

/* The X core button for a wheel event, 0 for any other pointer event.
 * RDP (MS-RDPBCGR 2.2.8.1.1.3.1.1.3): a positive rotation turns the wheel away from the user, or to
 * the right for PTR_FLAGS_HWHEEL; PTR_FLAGS_WHEEL_NEGATIVE marks a negative one.
 * X: 4 up, 5 down, 6 left, 7 right (the X11 client sends 6 as negative, 7 as positive). */
static inline unsigned int x11_shadow_wheel_button(UINT16 flags)
{
	const BOOL negative = (flags & PTR_FLAGS_WHEEL_NEGATIVE) != 0;

	if (flags & PTR_FLAGS_WHEEL)
		return negative ? 5 : 4;
	if (flags & PTR_FLAGS_HWHEEL)
		return negative ? 6 : 7;
	return 0;
}

#endif /* FREERDP_SERVER_SHADOW_X11_WHEEL_H */
