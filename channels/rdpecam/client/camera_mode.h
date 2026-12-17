/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * MS-RDPECAM Implementation, a camera's mode closest to the one a stream has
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

#ifndef FREERDP_CLIENT_CAMERA_MODE_H
#define FREERDP_CLIENT_CAMERA_MODE_H

#include <freerdp/channels/rdpecam.h>

#ifdef __cplusplus
extern "C"
{
#endif

	/** The mode to capture with when the stream's camera is another one than the stream was
	 * started for: the pictures are then scaled to the stream's size. The same size first, then
	 * the same shape, then a larger one before a smaller one, then the closest size, then the
	 * closest rate. Of two equal ones the first.
	 * @return the index of the mode, or count when there is none */
	WINPR_ATTR_NODISCARD size_t cam_mode_nearest(const CAM_MEDIA_TYPE_DESCRIPTION* modes,
	                                             size_t count,
	                                             const CAM_MEDIA_TYPE_DESCRIPTION* wanted);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_CLIENT_CAMERA_MODE_H */
