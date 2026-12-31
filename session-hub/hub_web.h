/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Session hub: the door for browsers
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

#ifndef FREERDP_SESSION_HUB_WEB_H
#define FREERDP_SESSION_HUB_WEB_H

#include <time.h>

#include "wtcerts.h"

/* In the hub's folder, `web` holds what browsers need: certificates for a year (wtcerts.h) and
 * `pages`, the origins of the pages that were invited, one a line. */

#define HUB_PAGES 8
#define HUB_PAGES_MAX 1024

/** The certificates, made and renewed. @return 0, or -1: none for now */
int hub_web_certs(const char* folder, time_t now, wtCertChain* chain);
/** https://example.org of https://example.org/a/page. @return 0, or -1: this is no page's address
 */
int hub_web_origin(const char* page, char* origin, size_t size);
/** This page's browsers may ask from now on. @return 0, or -1: not written, or HUB_PAGES are there
 */
int hub_web_page_add(const char* folder, const char* page);
/** The origins with a comma between them; empty: none */
void hub_web_pages(const char* folder, char pages[HUB_PAGES_MAX]);

#endif /* FREERDP_SESSION_HUB_WEB_H */
