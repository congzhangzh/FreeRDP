/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * USB Devices Virtual Channel Extension [MS-RDPEUSB], server side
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
#ifndef FREERDP_URBDRC_SERVER_DEVICE_H
#define FREERDP_URBDRC_SERVER_DEVICE_H

#include <winpr/wtypes.h>

#define INTERFACE_ID_MASK 0x3FFFFFFFu

/* MS-RDPEUSB 2.2.4.2: one interface for requests on this device channel. */
static inline BOOL urbdrc_device_reference_valid(UINT32 count, UINT32 id)
{
	return (count == 1) && ((id & ~INTERFACE_ID_MASK) == 0);
}

#endif
