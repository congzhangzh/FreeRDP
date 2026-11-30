/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * A client's shared drives in the session: names and mounts, without I/O (tests)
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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shadow_drive_names.h"

/* The length of the well-formed UTF-8 character at s (at most n bytes), 0 if there is none */
static size_t utf8_char(const BYTE* s, size_t n)
{
	if (n == 0)
		return 0;
	const BYTE c = s[0];
	size_t len = 0;
	UINT32 cp = 0;
	if (c < 0x80)
		return 1;
	else if ((c & 0xE0) == 0xC0)
	{
		len = 2;
		cp = c & 0x1F;
	}
	else if ((c & 0xF0) == 0xE0)
	{
		len = 3;
		cp = c & 0x0F;
	}
	else if ((c & 0xF8) == 0xF0)
	{
		len = 4;
		cp = c & 0x07;
	}
	else
		return 0;
	if (len > n)
		return 0;
	for (size_t i = 1; i < len; i++)
	{
		if ((s[i] & 0xC0) != 0x80)
			return 0;
		cp = (cp << 6) | (s[i] & 0x3F);
	}
	/* no overlong forms, no surrogates, nothing past U+10FFFF */
	static const UINT32 least[5] = { 0, 0, 0x80, 0x800, 0x10000 };
	if ((cp < least[len]) || ((cp >= 0xD800) && (cp <= 0xDFFF)) || (cp > 0x10FFFF))
		return 0;
	return len;
}

/* One code point as UTF-8 into out[4]; its length */
static size_t utf8_put(UINT32 cp, BYTE* out)
{
	if (cp < 0x80)
	{
		out[0] = (BYTE)cp;
		return 1;
	}
	if (cp < 0x800)
	{
		out[0] = (BYTE)(0xC0 | (cp >> 6));
		out[1] = (BYTE)(0x80 | (cp & 0x3F));
		return 2;
	}
	if (cp < 0x10000)
	{
		out[0] = (BYTE)(0xE0 | (cp >> 12));
		out[1] = (BYTE)(0x80 | ((cp >> 6) & 0x3F));
		out[2] = (BYTE)(0x80 | (cp & 0x3F));
		return 3;
	}
	out[0] = (BYTE)(0xF0 | (cp >> 18));
	out[1] = (BYTE)(0x80 | ((cp >> 12) & 0x3F));
	out[2] = (BYTE)(0x80 | ((cp >> 6) & 0x3F));
	out[3] = (BYTE)(0x80 | (cp & 0x3F));
	return 4;
}

/* UTF-16LE up to its terminator as UTF-8 into raw (a lone surrogate becomes '_'); its length */
static size_t from_utf16(const BYTE* data, size_t length, BYTE* raw, size_t size)
{
	size_t got = 0;
	for (size_t i = 0; (i + 1 < length) && (got + 4 < size); i += 2)
	{
		UINT32 cp = (UINT32)data[i] | ((UINT32)data[i + 1] << 8);
		if (cp == 0)
			break;
		if ((cp >= 0xD800) && (cp <= 0xDBFF) && (i + 3 < length))
		{
			const UINT32 low = (UINT32)data[i + 2] | ((UINT32)data[i + 3] << 8);
			if ((low >= 0xDC00) && (low <= 0xDFFF))
			{
				cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
				i += 2;
			}
			else
				cp = '_';
		}
		else if ((cp >= 0xD800) && (cp <= 0xDFFF))
			cp = '_';
		got += utf8_put(cp, &raw[got]);
	}
	return got;
}

size_t shadow_drive_name(const BYTE* data, size_t length, const char dosName[8], char* out,
                         size_t size)
{
	if (!out || (size < SHADOW_DRIVE_NAME_MAX + 1))
		return 0;

	/* the name as UTF-8, not made safe yet */
	BYTE raw[4 * SHADOW_DRIVE_NAME_MAX + 8] = WINPR_C_ARRAY_INIT;
	size_t rawLength = 0;
	if (data && (length >= 2) && (data[0] != 0) && (data[1] == 0))
		rawLength = from_utf16(data, length, raw, sizeof(raw));
	else if (data)
	{
		while ((rawLength < length) && (rawLength < sizeof(raw) - 1) && (data[rawLength] != 0))
		{
			raw[rawLength] = data[rawLength];
			rawLength++;
		}
	}
	if ((rawLength == 0) && dosName)
	{
		while ((rawLength < 8) && (dosName[rawLength] != 0))
		{
			raw[rawLength] = (BYTE)dosName[rawLength];
			rawLength++;
		}
	}

	/* safe as one folder: whole characters only, nothing that is a path or a control */
	size_t n = 0;
	size_t at = 0;
	while (at < rawLength)
	{
		const size_t len = utf8_char(&raw[at], rawLength - at);
		if (n + ((len > 0) ? len : 1) > SHADOW_DRIVE_NAME_MAX)
			break;
		const BYTE c = raw[at];
		if ((len == 0) || ((len == 1) && ((c < 0x20) || (c == 0x7F) || (c == '/') || (c == '\\'))))
		{
			out[n++] = '_';
			at += (len > 0) ? len : 1;
			continue;
		}
		/* no leading dots ("." and ".." are no names, and no hidden folder) or spaces */
		if ((n == 0) && (len == 1) && ((c == '.') || (c == ' ')))
		{
			at++;
			continue;
		}
		memcpy(&out[n], &raw[at], len);
		n += len;
		at += len;
	}
	while ((n > 0) && (out[n - 1] == ' '))
		n--;
	if (n == 0)
	{
		(void)strcpy(out, "drive");
		return strlen(out);
	}
	out[n] = '\0';
	return n;
}

BOOL shadow_drive_unique(const char* base, ShadowDriveTaken taken, void* arg, char* out,
                         size_t size)
{
	if (!base || !taken || !out)
		return FALSE;
	for (int n = 1; n <= 99; n++)
	{
		const int rc =
		    (n == 1) ? snprintf(out, size, "%s", base) : snprintf(out, size, "%s-%d", base, n);
		if ((rc < 0) || ((size_t)rc >= size))
			return FALSE;
		if (!taken(out, arg))
			return TRUE;
	}
	return FALSE;
}

/* the field of a mountinfo line at *p (spaces between), its escapes undone; FALSE if none */
static BOOL mountinfo_field(const char** p, char* out, size_t size)
{
	const char* s = *p;
	while (*s == ' ')
		s++;
	if ((*s == '\0') || (*s == '\n'))
		return FALSE;
	size_t n = 0;
	while ((*s != '\0') && (*s != ' ') && (*s != '\n'))
	{
		char c = *s++;
		/* the kernel writes space, tab, newline and backslash as \ooo */
		if ((c == '\\') && (s[0] >= '0') && (s[0] <= '3') && (s[1] >= '0') && (s[1] <= '7') &&
		    (s[2] >= '0') && (s[2] <= '7'))
		{
			c = (char)(((s[0] - '0') << 6) | ((s[1] - '0') << 3) | (s[2] - '0'));
			s += 3;
		}
		if (out)
		{
			if (n + 1 >= size)
				return FALSE;
			out[n++] = c;
		}
	}
	if (out)
		out[n] = '\0';
	*p = s;
	return TRUE;
}

BOOL shadow_drive_mountinfo(const char* line, char* mountPoint, size_t mountPointSize, char* fsType,
                            size_t fsTypeSize, char* source, size_t sourceSize)
{
	/* id parent major:minor root mount-point options [optional...] - type source super-options */
	if (!line || !mountPoint || !fsType || !source)
		return FALSE;
	const char* p = line;
	for (int i = 0; i < 4; i++)
	{
		if (!mountinfo_field(&p, nullptr, 0))
			return FALSE;
	}
	if (!mountinfo_field(&p, mountPoint, mountPointSize))
		return FALSE;
	char word[256] = WINPR_C_ARRAY_INIT;
	for (;;)
	{
		if (!mountinfo_field(&p, word, sizeof(word)))
			return FALSE;
		if (strcmp(word, "-") == 0)
			break;
	}
	return mountinfo_field(&p, fsType, fsTypeSize) && mountinfo_field(&p, source, sourceSize);
}

BOOL shadow_drive_mount_is_ours(const char* fsType, const char* source, UINT32* pid)
{
	if (!fsType || !source)
		return FALSE;
	if ((strcmp(fsType, "fuse") != 0) && (strncmp(fsType, "fuse.", 5) != 0))
		return FALSE;
	const size_t prefix = strlen(SHADOW_DRIVE_SOURCE_PREFIX);
	if (strncmp(source, SHADOW_DRIVE_SOURCE_PREFIX, prefix) != 0)
		return FALSE;
	const char* digits = &source[prefix];
	if ((*digits < '1') || (*digits > '9'))
		return FALSE;
	char* end = nullptr;
	const unsigned long value = strtoul(digits, &end, 10);
	if (!end || (*end != '\0') || (value > UINT32_MAX))
		return FALSE;
	if (pid)
		*pid = (UINT32)value;
	return TRUE;
}
