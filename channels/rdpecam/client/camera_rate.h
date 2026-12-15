/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * MS-RDPECAM client: the bit rate of a camera on a slow link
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

#ifndef FREERDP_CLIENT_CAMERA_RATE_H
#define FREERDP_CLIENT_CAMERA_RATE_H

#include <winpr/wtypes.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define CAM_RATE_PENDING 16

	/** The server asks for a picture when it got an earlier one, so each request tells how long a
	 * picture took to arrive. What it takes longer than on the idle link is data that waits in
	 * front of it: the camera's own, the desktop's or the sound's. Then the camera sends less:
	 * a lower bit rate, and fewer pictures where the encoder does not keep to it.
	 * Times in ms, rates in bit/s; not locked. */
	typedef struct
	{
		UINT32 begin;   /* the rate to start with: below it, pictures are skipped to keep to it */
		UINT32 cap;     /* where nothing is late, up to this */
		UINT32 bitrate; /* to encode with now */
		UINT64 sent[CAM_RATE_PENDING];
		size_t first;
		size_t count;
		size_t window;   /* so many may be on their way: one at first, more while none is late */
		UINT64 least[2]; /* the shortest way in this period and the one before */
		BOOL pause;      /* the last picture went out only because it was time */
		size_t gaps;     /* pictures in a row that went out only because it was time */
		UINT64 period;
		UINT64 late; /* a running mean of what the pictures took longer than that */
		UINT64 changed;
		UINT64 last;  /* when the last picture went out */
		UINT64 takes; /* how long bitrate carries that one */
		UINT64 paid;  /* when bitrate has carried all that went out */
	} CAM_RATE;

	/** a stream starts (again) */
	void cam_rate_start(CAM_RATE* rate, UINT32 begin, UINT64 now);
	/** FALSE: skip this picture, before it is encoded */
	WINPR_ATTR_NODISCARD BOOL cam_rate_ready(const CAM_RATE* rate, UINT64 now);
	/** a picture of that many bytes went out */
	void cam_rate_sent(CAM_RATE* rate, size_t bytes, UINT64 now);
	/** the server asked for a picture */
	void cam_rate_requested(CAM_RATE* rate, UINT64 now);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_CLIENT_CAMERA_RATE_H */
