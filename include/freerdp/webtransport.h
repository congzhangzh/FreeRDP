/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * WebTransport: what a server tells web clients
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

#ifndef FREERDP_WEBTRANSPORT_H
#define FREERDP_WEBTRANSPORT_H

#include <winpr/wtypes.h>
#include <freerdp/api.h>

#ifdef __cplusplus
extern "C"
{
#endif

	/** The SHA-256 hashes of the browsers' WebTransport certificates kept in dir
	 *  (FreeRDP_QuicWebTransportCertDir), oldest first, as a page pins them. The certificates
	 *  are made or renewed first, as the QUIC listener does, so the list reaches a year ahead.
	 *  Built with QUIC only.
	 *  @return how many were written to hashes (at most max), 0 when dir cannot be used
	 *  @since version 3.35.0 */
	WINPR_ATTR_NODISCARD
	FREERDP_API size_t freerdp_webtransport_hashes(const char* dir, BYTE (*hashes)[32], size_t max);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_WEBTRANSPORT_H */
