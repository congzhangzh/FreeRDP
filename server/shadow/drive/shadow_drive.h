/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * A client's shared drives in the session (Linux: ~/RemoteDrives/<name>, FUSE 3)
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

#ifndef FREERDP_SERVER_SHADOW_DRIVE_H
#define FREERDP_SERVER_SHADOW_DRIVE_H

#include <freerdp/server/shadow.h>

#ifdef __cplusplus
extern "C"
{
#endif

	/*
	 * A client shares a drive (MS-RDPEFS: mstsc's Local Resources -> Drives, FreeRDP's
	 * /drive:<name>,<folder>); the session's user sees it at ~/RemoteDrives/<name> until the
	 * client goes. The server opens the client's rdpdr channel for file systems alone and uses
	 * the drive calls with 64-bit offsets only.
	 *
	 *   FREERDP_SHADOW_DRIVE  on | off (default on once built: the client chooses what it
	 *                         shares, and it lands in the user's own session)
	 *
	 * No drives for a view-only client (mayInteract FALSE), nor for a server that runs as root
	 * (its home is not the session user's). The folder is the user's alone (0700), its name
	 * made safe, "-2" ... "-99" when it is taken. A mount of this server carries the source
	 * "freerdp-shadow:<pid>": at its first client a server unmounts the ones whose server is
	 * gone.
	 *
	 * This step is the wiring: the channel, the drives' names and their lifetime. Serving the
	 * files (the FUSE operations) comes next; until then a drive is named and logged only, and
	 * nothing appears in the home.
	 */

	/** The client's drives, from its channels' post connect */
	WINPR_ATTR_NODISCARD BOOL shadow_drive_client_init(rdpShadowClient* client);

	/** The client goes: its drives are unmounted and their folders removed */
	void shadow_drive_client_uninit(rdpShadowClient* client);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_SERVER_SHADOW_DRIVE_H */
