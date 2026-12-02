/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * MS-RDPECAM client: which cameras are announced (device:<id> arguments)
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

#ifndef FREERDP_CLIENT_CAMERA_DEVICE_FILTER_H
#define FREERDP_CLIENT_CAMERA_DEVICE_FILTER_H

#include <winpr/wtypes.h>

#include <freerdp/addin.h>
#include <freerdp/api.h>
#include <freerdp/channels/rdpecam.h>

/** the cameras a client announces, from its device: arguments (RDPECAM_DEVICE_ARG) */
typedef struct s_ECAM_DEVICE_FILTER ECAM_DEVICE_FILTER;

/** @brief reads the device: arguments of args (argv[0] is the channel's name).
 *  @param malformed set TRUE when an argument is not well formed (logged): the channel then
 *  refuses to load rather than announce cameras nobody chose.
 *  @return the filter (one without device: arguments announces every camera), nullptr on
 *  a malformed argument or no memory */
WINPR_ATTR_NODISCARD FREERDP_LOCAL ECAM_DEVICE_FILTER*
ecam_device_filter_new(const ADDIN_ARGV* args, BOOL* malformed);
FREERDP_LOCAL void ecam_device_filter_free(ECAM_DEVICE_FILTER* filter);

/** @return TRUE when device: arguments were given */
WINPR_ATTR_NODISCARD FREERDP_LOCAL BOOL ecam_device_filter_active(const ECAM_DEVICE_FILTER* filter);

/** @brief whether the camera with this id is announced, and why (a static string for the
 *  log); marks a listed id as found */
WINPR_ATTR_NODISCARD FREERDP_LOCAL BOOL ecam_device_filter_wants(ECAM_DEVICE_FILTER* filter,
                                                                 const char* deviceId,
                                                                 const char** reason);

/** @brief before an enumeration: no listed id found yet */
FREERDP_LOCAL void ecam_device_filter_begin(ECAM_DEVICE_FILTER* filter);

/** @brief after an enumeration: warns once per listed id no camera had
 *  @return how many listed ids were not found */
FREERDP_LOCAL size_t ecam_device_filter_end(const ECAM_DEVICE_FILTER* filter);

#endif /* FREERDP_CLIENT_CAMERA_DEVICE_FILTER_H */
