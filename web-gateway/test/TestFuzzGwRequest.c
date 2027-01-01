/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * web gateway: fuzzer of the request a page opens its WebSocket with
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

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../gw_request.h"

/* The first byte says where to cut the rest in two; the answer must be the same as byte by byte. */
int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
	static const char origins[] = "https://page.example,http://localhost:8080";
	static gwRequest two;
	static gwRequest many;
	char out[512];
	if (size < 1)
		return 0;
	const char* text = (const char*)&data[1];
	const size_t len = size - 1;
	const size_t cut = len * data[0] / 255;

	memset(&two, 0, sizeof(two));
	int status = gw_request_add(&two, text, cut, origins);
	if (status == 0)
		status = gw_request_add(&two, text + cut, len - cut, origins);

	memset(&many, 0, sizeof(many));
	int same = 0;
	size_t at = 0;
	while ((same == 0) && (at < len))
		same = gw_request_add(&many, &text[at++], 1, origins);
	/* bytes behind a whole request: seen only when they come with it */
	if ((status != same) && !((status == 400) && (at < len)))
		abort();

	if (status == 0)
		return 0;
	const size_t size2 = gw_request_answer(&two, status, out, sizeof(out));
	if ((size2 == 0) || (memcmp(&out[size2 - 4], "\r\n\r\n", 4) != 0) ||
	    (strlen(two.origin) >= sizeof(two.origin)))
		abort();
	for (const char* c = two.origin; *c; c++)
	{
		if ((*c <= ' ') || (*c > '~') || (*c == '"'))
			abort();
	}
	/* in: then our page's name stands in it, after the word itself */
	if ((status == 101) && strcmp(two.origin, "https://page.example") &&
	    strcmp(two.origin, "http://localhost:8080"))
		abort();

	/* the list of origins is the same kind of text */
	char* list = calloc(1, size);
	if (!list)
		return 0;
	memcpy(list, text, len);
	(void)gw_origins_wrong(list);
	free(list);
	return 0;
}
