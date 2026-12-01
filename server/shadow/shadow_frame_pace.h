/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * A timer-paced capture skipping the pictures no client would take
 *
 * Copyright 2026 Cong Zhang <congzhangzh@gmail.com>
 *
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

#ifndef FREERDP_SERVER_SHADOW_FRAME_PACE_H
#define FREERDP_SERVER_SHADOW_FRAME_PACE_H

#include <winpr/wtypes.h>
#include <freerdp/api.h>

#ifdef __cplusplus
extern "C"
{
#endif

	/** Whether a client takes a picture captured now (all times in ns on one clock): it is not
	 *  encoding (\b beganNs 0), its encode length is not known yet (\b lastNs 0), or the encode
	 *  it is in should end, by the length of the one before, within \b leadNs from \b nowNs
	 *  (overdue counts as ending). A picture captured earlier would be replaced before the
	 *  client took it. */
	WINPR_ATTR_NODISCARD
	FREERDP_LOCAL BOOL shadow_frame_pace_due(UINT64 beganNs, UINT64 lastNs, UINT64 nowNs,
	                                         UINT64 leadNs);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_FRAME_PACE_H */
