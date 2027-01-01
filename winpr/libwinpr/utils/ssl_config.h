/**
 * WinPR: Windows Portable Runtime
 * The system's OpenSSL settings, written for another OpenSSL than ours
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

#ifndef WINPR_UTILS_SSL_CONFIG_H
#define WINPR_UTILS_SSL_CONFIG_H

#include <stddef.h>

#ifdef __cplusplus
extern "C"
{
#endif

	/** A distribution's OpenSSL knows settings that OpenSSL itself does not (Red Hat's and SUSE's
	 *  rh-allow-sha1-signatures). Where its openssl.cnf says config_diagnostics = 1, as on
	 *  openSUSE, such a line stops an OpenSSL of our own: SSL_CTX_new() fails in every thread but
	 *  the one that used OpenSSL first.
	 *
	 *  Only then this loads the file in place of OpenSSL, without those lines of its alg_section.
	 *  All the rest counts as it stands there: providers, protocol versions, ciphers, groups, and
	 *  that any other error in it is fatal. In every other case nothing happens here and OpenSSL
	 *  loads the file by itself. To be called once, before anything else of OpenSSL.
	 *
	 *  @param leftOut the lines left out, "name = value, ..."; empty when there are none
	 *  @return 0 the file has to be loaded from here, but OpenSSL was started already or stops at
	 *  something else in it (its error queue says what); else 1 */
	int winpr_ssl_config_load(char* leftOut, size_t size);

	/** WinPR's own call of it, once and with a line in the log: before the first use of OpenSSL,
	 *  which is winpr_RAND() in a server or a client, or winpr_InitializeSSL() */
	void winpr_ssl_config_once(void);

#ifdef __cplusplus
}
#endif

#endif /* WINPR_UTILS_SSL_CONFIG_H */
