/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Advanced Statistics Virtual Channel Extension: the PDUs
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

#ifndef FREERDP_INT_ASTATS_COMMON_H
#define FREERDP_INT_ASTATS_COMMON_H

#include <stdio.h>
#include <string.h>

#include <winpr/assert.h>
#include <winpr/stream.h>

#include <freerdp/channels/astats.h>
#include <freerdp/channels/log.h>

/** a HELLO PDU: the connection's id */
WINPR_ATTR_NODISCARD
static inline BOOL astats_write_hello(wStream* s, UINT64 connectionId)
{
	WINPR_ASSERT(s);
	if (!Stream_EnsureRemainingCapacity(s, 12))
		return FALSE;
	Stream_Write_UINT16(s, ASTATS_PDU_HELLO);
	Stream_Write_UINT16(s, ASTATS_VERSION);
	Stream_Write_UINT64(s, connectionId);
	return TRUE;
}

/** a REPORT PDU with count values (at most ASTATS_MAX_VALUES) */
WINPR_ATTR_NODISCARD
static inline BOOL astats_write_report(wStream* s, const ASTATS_VALUE* values, size_t count)
{
	WINPR_ASSERT(s);
	if ((count > ASTATS_MAX_VALUES) || (!values && (count > 0)))
		return FALSE;
	if (!Stream_EnsureRemainingCapacity(s, 6 + 10 * count))
		return FALSE;
	Stream_Write_UINT16(s, ASTATS_PDU_REPORT);
	Stream_Write_UINT16(s, ASTATS_VERSION);
	Stream_Write_UINT16(s, (UINT16)count);
	for (size_t x = 0; x < count; x++)
	{
		Stream_Write_UINT16(s, values[x].id);
		Stream_Write_UINT64(s, values[x].value);
	}
	return TRUE;
}

/* a name's length byte and its bytes, cut to ASTATS_NAME_MAX */
static inline size_t astats_name_length(const char* name)
{
	const size_t len = name ? strnlen(name, ASTATS_NAME_MAX + 1) : 0;
	return (len > ASTATS_NAME_MAX) ? ASTATS_NAME_MAX : len;
}

WINPR_ATTR_NODISCARD
static inline BOOL astats_write_encoder(wStream* s, const ASTATS_ENCODER* encoder)
{
	WINPR_ASSERT(s);
	if (!encoder)
		return FALSE;
	const size_t codec = astats_name_length(encoder->codec);
	const size_t backend = astats_name_length(encoder->backend);
	if (!Stream_EnsureRemainingCapacity(s, 10 + codec + backend))
		return FALSE;
	Stream_Write_UINT16(s, ASTATS_PDU_ENCODER);
	Stream_Write_UINT16(s, ASTATS_VERSION);
	Stream_Write_UINT16(s, encoder->chroma);
	Stream_Write_UINT8(s, encoder->bitDepth);
	Stream_Write_UINT8(s, encoder->hardware);
	Stream_Write_UINT8(s, (UINT8)codec);
	Stream_Write(s, encoder->codec, codec);
	Stream_Write_UINT8(s, (UINT8)backend);
	Stream_Write(s, encoder->backend, backend);
	return TRUE;
}

/* one ABILITIES entry's bytes after its length byte, without its detail */
static inline size_t astats_ability_base_length(const ASTATS_ABILITY* a)
{
	return 5 + 1 + astats_name_length(a->encoder.codec) + 1 +
	       astats_name_length(a->encoder.backend);
}

/* the detail's bytes: cut to ASTATS_DETAIL_MAX and so that the entry fits its length byte */
static inline size_t astats_ability_detail_length(const ASTATS_ABILITY* a)
{
	const size_t room = 255 - 1 - astats_ability_base_length(a);
	size_t len = strnlen(a->detail, ASTATS_DETAIL_MAX + 1);
	if (len > ASTATS_DETAIL_MAX)
		len = ASTATS_DETAIL_MAX;
	if (len > room)
		len = room;
	/* not inside a UTF-8 character */
	while ((len > 0) && (len < strnlen(a->detail, ASTATS_DETAIL_MAX + 1)) &&
	       ((((unsigned char)a->detail[len]) & 0xC0) == 0x80))
		len--;
	return len;
}

/* one ABILITIES entry's bytes after its length byte */
static inline size_t astats_ability_length(const ASTATS_ABILITY* a)
{
	return astats_ability_base_length(a) + 1 + astats_ability_detail_length(a);
}

/** an ABILITIES PDU with count entries (at most ASTATS_MAX_ABILITIES; 0 says "none") */
WINPR_ATTR_NODISCARD
static inline BOOL astats_write_abilities(wStream* s, const ASTATS_ABILITY* abilities, size_t count)
{
	WINPR_ASSERT(s);
	if ((count > ASTATS_MAX_ABILITIES) || (!abilities && (count > 0)))
		return FALSE;
	size_t total = 5;
	for (size_t x = 0; x < count; x++)
		total += 1 + astats_ability_length(&abilities[x]);
	if (!Stream_EnsureRemainingCapacity(s, total))
		return FALSE;
	Stream_Write_UINT16(s, ASTATS_PDU_ABILITIES);
	Stream_Write_UINT16(s, ASTATS_VERSION);
	Stream_Write_UINT8(s, (UINT8)count);
	for (size_t x = 0; x < count; x++)
	{
		const ASTATS_ABILITY* a = &abilities[x];
		const size_t codec = astats_name_length(a->encoder.codec);
		const size_t backend = astats_name_length(a->encoder.backend);
		Stream_Write_UINT8(s, (UINT8)astats_ability_length(a));
		Stream_Write_UINT16(s, a->encoder.chroma);
		Stream_Write_UINT8(s, a->encoder.bitDepth);
		Stream_Write_UINT8(s, a->encoder.hardware);
		Stream_Write_UINT8(s, a->flags);
		Stream_Write_UINT8(s, (UINT8)codec);
		Stream_Write(s, a->encoder.codec, codec);
		Stream_Write_UINT8(s, (UINT8)backend);
		Stream_Write(s, a->encoder.backend, backend);
		const size_t detail = astats_ability_detail_length(a);
		Stream_Write_UINT8(s, (UINT8)detail);
		Stream_Write(s, a->detail, detail);
	}
	return TRUE;
}

/* one SCREENS entry's bytes after its length byte */
static inline size_t astats_screen_length(const ASTATS_SCREEN* screen)
{
	return 1 + 4 + 4 + 4 + 4 + 1 + 1 + astats_name_length(screen->name);
}

/** a SCREENS PDU, this connection's list number list, with count entries (at most
 *  ASTATS_MAX_SCREENS) */
WINPR_ATTR_NODISCARD
static inline BOOL astats_write_screens(wStream* s, UINT32 list, const ASTATS_SCREEN* screens,
                                        size_t count)
{
	WINPR_ASSERT(s);
	if ((count > ASTATS_MAX_SCREENS) || (!screens && (count > 0)))
		return FALSE;
	size_t total = 9;
	for (size_t x = 0; x < count; x++)
		total += 1 + astats_screen_length(&screens[x]);
	if (!Stream_EnsureRemainingCapacity(s, total))
		return FALSE;
	Stream_Write_UINT16(s, ASTATS_PDU_SCREENS);
	Stream_Write_UINT16(s, ASTATS_VERSION);
	Stream_Write_UINT32(s, list);
	Stream_Write_UINT8(s, (UINT8)count);
	for (size_t x = 0; x < count; x++)
	{
		const ASTATS_SCREEN* screen = &screens[x];
		const size_t name = astats_name_length(screen->name);
		Stream_Write_UINT8(s, (UINT8)astats_screen_length(screen));
		Stream_Write_UINT8(s, screen->id);
		Stream_Write_INT32(s, screen->left);
		Stream_Write_INT32(s, screen->top);
		Stream_Write_UINT32(s, screen->width);
		Stream_Write_UINT32(s, screen->height);
		Stream_Write_UINT8(s, screen->flags);
		Stream_Write_UINT8(s, (UINT8)name);
		Stream_Write(s, screen->name, name);
	}
	return TRUE;
}

/** a PICK PDU (client to server): count (1 to ASTATS_MAX_SCREENS) ids of list number list */
WINPR_ATTR_NODISCARD
static inline BOOL astats_write_pick(wStream* s, const ASTATS_PICK* pick)
{
	WINPR_ASSERT(s);
	if (!pick || (pick->count == 0) || (pick->count > ASTATS_MAX_SCREENS))
		return FALSE;
	if (!Stream_EnsureRemainingCapacity(s, 9ull + pick->count))
		return FALSE;
	Stream_Write_UINT16(s, ASTATS_PDU_PICK);
	Stream_Write_UINT16(s, ASTATS_VERSION);
	Stream_Write_UINT32(s, pick->list);
	Stream_Write_UINT8(s, pick->count);
	Stream_Write(s, pick->ids, pick->count);
	return TRUE;
}

/** a PICKED PDU (server to client): the answer to the PICK of list number list */
WINPR_ATTR_NODISCARD
static inline BOOL astats_write_picked(wStream* s, UINT32 list, BYTE result)
{
	WINPR_ASSERT(s);
	if (!Stream_EnsureRemainingCapacity(s, 9))
		return FALSE;
	Stream_Write_UINT16(s, ASTATS_PDU_PICKED);
	Stream_Write_UINT16(s, ASTATS_VERSION);
	Stream_Write_UINT32(s, list);
	Stream_Write_UINT8(s, result);
	return TRUE;
}

/** a SCREENS_DID PDU */
WINPR_ATTR_NODISCARD
static inline BOOL astats_write_screens_did(wStream* s, const ASTATS_SCREENS_DID* did)
{
	WINPR_ASSERT(s);
	if (!did || !Stream_EnsureRemainingCapacity(s, 8))
		return FALSE;
	Stream_Write_UINT16(s, ASTATS_PDU_SCREENS_DID);
	Stream_Write_UINT16(s, ASTATS_VERSION);
	Stream_Write_UINT8(s, did->wish);
	Stream_Write_UINT8(s, did->result);
	Stream_Write_UINT8(s, did->before);
	Stream_Write_UINT8(s, did->now);
	return TRUE;
}

/* the bytes of text that fit in max, cut on a character's start, not inside a UTF-8 sequence */
WINPR_ATTR_NODISCARD
static inline size_t astats_text_length(const char* text, size_t max)
{
	WINPR_ASSERT(text);
	size_t len = strnlen(text, max + 1);
	if (len > max)
	{
		len = max;
		while ((len > 0) && ((((unsigned char)text[len]) & 0xC0) == 0x80))
			len--;
	}
	return len;
}

/* control characters as '?': the text is shown to the user and logged */
static inline void astats_text_clean(char* text, size_t len)
{
	for (size_t x = 0; x < len; x++)
	{
		const unsigned char c = (unsigned char)text[x];
		if ((c < 0x20) || (c == 0x7f))
			text[x] = '?';
	}
}

/** a CODEC_WISH PDU (client to server) */
WINPR_ATTR_NODISCARD
static inline BOOL astats_write_codec_wish(wStream* s, const ASTATS_CODEC_WISH* wish)
{
	WINPR_ASSERT(s);
	if (!wish || (wish->number == 0) || (wish->count == 0) || (wish->count > ASTATS_MAX_CAPSETS))
		return FALSE;
	if (!Stream_EnsureRemainingCapacity(s, 13ull + 9ull * wish->count))
		return FALSE;
	Stream_Write_UINT16(s, ASTATS_PDU_CODEC_WISH);
	Stream_Write_UINT16(s, ASTATS_VERSION);
	Stream_Write_UINT32(s, wish->number);
	Stream_Write_UINT8(s, wish->codec);
	Stream_Write_UINT16(s, wish->chroma);
	Stream_Write_UINT8(s, wish->bitDepth);
	Stream_Write_UINT8(s, wish->count);
	for (size_t x = 0; x < wish->count; x++)
	{
		Stream_Write_UINT8(s, 8);
		Stream_Write_UINT32(s, wish->sets[x].version);
		Stream_Write_UINT32(s, wish->sets[x].flags);
	}
	return TRUE;
}

/** a CODEC_ANSWER PDU (server to client) to the wish of that number; number 0:
 *  ASTATS_CODEC_READY */
WINPR_ATTR_NODISCARD
static inline BOOL astats_write_codec_answer(wStream* s, UINT32 number, BYTE result, BYTE confirms,
                                             const char* text)
{
	WINPR_ASSERT(s);
	const size_t len = text ? astats_text_length(text, ASTATS_CODEC_TEXT_MAX) : 0;
	if (!Stream_EnsureRemainingCapacity(s, 11 + len))
		return FALSE;
	Stream_Write_UINT16(s, ASTATS_PDU_CODEC_ANSWER);
	Stream_Write_UINT16(s, ASTATS_VERSION);
	Stream_Write_UINT32(s, number);
	Stream_Write_UINT8(s, result);
	Stream_Write_UINT8(s, confirms);
	Stream_Write_UINT8(s, (UINT8)len);
	if (len > 0)
		Stream_Write(s, text, len);
	return TRUE;
}

static inline BOOL astats_write_notice(wStream* s, BYTE area, const char* text)
{
	WINPR_ASSERT(s);
	WINPR_ASSERT(text);
	const size_t len = astats_text_length(text, ASTATS_NOTICE_MAX);
	if (!Stream_EnsureRemainingCapacity(s, 6 + len))
		return FALSE;
	Stream_Write_UINT16(s, ASTATS_PDU_NOTICE);
	Stream_Write_UINT16(s, ASTATS_VERSION);
	Stream_Write_UINT8(s, area);
	Stream_Write_UINT8(s, (UINT8)len);
	Stream_Write(s, text, len);
	return TRUE;
}

/* a name for the client's overlay: up to ASTATS_NAME_MAX bytes kept, the rest skipped, control
 * characters shown as '?' */
/** a WEBTRANSPORT PDU: the UDP port, the certificate hashes, the host name ("" : none) */
WINPR_ATTR_NODISCARD
static inline BOOL astats_write_webtransport(wStream* s, const ASTATS_WEBTRANSPORT* wt)
{
	WINPR_ASSERT(s);
	WINPR_ASSERT(wt);
	if ((wt->port == 0) || (wt->count == 0) || (wt->count > ASTATS_MAX_WT_HASHES))
		return FALSE;
	const size_t host = astats_name_length(wt->host);
	if (!Stream_EnsureRemainingCapacity(s, 4 + 2 + 1 + 32ull * wt->count + 1 + host))
		return FALSE;
	Stream_Write_UINT16(s, ASTATS_PDU_WEBTRANSPORT);
	Stream_Write_UINT16(s, ASTATS_VERSION);
	Stream_Write_UINT16(s, wt->port);
	Stream_Write_UINT8(s, wt->count);
	for (size_t x = 0; x < wt->count; x++)
		Stream_Write(s, wt->hashes[x], 32);
	Stream_Write_UINT8(s, (UINT8)host);
	Stream_Write(s, wt->host, host);
	return TRUE;
}

WINPR_ATTR_NODISCARD
static inline BOOL astats_read_text(wStream* s, char* name, size_t size)
{
	WINPR_ASSERT(s);
	WINPR_ASSERT(name);
	WINPR_ASSERT(size > 0);
	if (!Stream_CheckAndLogRequiredLength(CHANNELS_TAG("astats"), s, 1))
		return FALSE;
	UINT8 len = 0;
	Stream_Read_UINT8(s, len);
	if (!Stream_CheckAndLogRequiredLength(CHANNELS_TAG("astats"), s, len))
		return FALSE;
	const size_t keep = (len < size) ? len : size - 1;
	Stream_Read(s, name, keep);
	Stream_Seek(s, len - keep);
	name[keep] = '\0';
	for (size_t x = 0; x < keep; x++)
	{
		const unsigned char c = (unsigned char)name[x];
		if ((c < 0x20) || (c == 0x7f))
			name[x] = '?';
	}
	return TRUE;
}

/* a length byte and a name, cut to ASTATS_NAME_MAX, control characters as '?' */
WINPR_ATTR_NODISCARD
static inline BOOL astats_read_name(wStream* s, char* name, size_t size)
{
	WINPR_ASSERT(size == ASTATS_NAME_MAX + 1);
	return astats_read_text(s, name, size);
}

typedef struct
{
	UINT16 pduType; /* ASTATS_PDU_*, or a type this reader does not know */
	UINT64 connectionId;
	ASTATS_ENCODER encoder;
	ASTATS_VALUE values[ASTATS_MAX_VALUES];
	size_t count;
	ASTATS_ABILITY abilities[ASTATS_MAX_ABILITIES];
	size_t abilityCount;
	ASTATS_SCREEN screens[ASTATS_MAX_SCREENS];
	size_t screenCount;
	UINT32 screenList; /* the SCREENS list's number */
	ASTATS_PICK pick;
	UINT32 pickedList; /* PICKED: the PICK's list, and its result */
	BYTE pickedResult;
	BYTE noticeArea; /* NOTICE: ASTATS_NOTICE_*, and its text (control characters as '?') */
	char notice[ASTATS_NOTICE_MAX + 1];
	ASTATS_WEBTRANSPORT webTransport;
	ASTATS_SCREENS_DID did; /* SCREENS_DID */
	ASTATS_CODEC_WISH wish;
	UINT32 answerNumber; /* CODEC_ANSWER: the wish's number, ASTATS_CODEC_*, ... */
	BYTE answerResult;
	BYTE answerConfirms;
	char answerText[ASTATS_CODEC_TEXT_MAX + 1];
} ASTATS_PDU;

/* one SCREENS entry: its length byte, the fields this reader knows, the rest skipped */
WINPR_ATTR_NODISCARD
static inline BOOL astats_read_screen(wStream* s, ASTATS_SCREEN* screen)
{
	WINPR_ASSERT(s);
	WINPR_ASSERT(screen);
	if (!Stream_CheckAndLogRequiredLength(CHANNELS_TAG("astats"), s, 1))
		return FALSE;
	UINT8 len = 0;
	Stream_Read_UINT8(s, len);
	if ((len < 19) || !Stream_CheckAndLogRequiredLength(CHANNELS_TAG("astats"), s, len))
		return FALSE;
	wStream sbuffer = WINPR_C_ARRAY_INIT;
	wStream* e = Stream_StaticConstInit(&sbuffer, Stream_ConstPointer(s), len);
	if (!e)
		return FALSE;
	Stream_Seek(s, len);
	Stream_Read_UINT8(e, screen->id);
	Stream_Read_INT32(e, screen->left);
	Stream_Read_INT32(e, screen->top);
	Stream_Read_UINT32(e, screen->width);
	Stream_Read_UINT32(e, screen->height);
	Stream_Read_UINT8(e, screen->flags);
	return astats_read_name(e, screen->name, sizeof(screen->name));
}

/* one ABILITIES entry: its length byte, the fields this reader knows, the rest skipped */
WINPR_ATTR_NODISCARD
static inline BOOL astats_read_ability(wStream* s, ASTATS_ABILITY* a)
{
	WINPR_ASSERT(s);
	WINPR_ASSERT(a);
	if (!Stream_CheckAndLogRequiredLength(CHANNELS_TAG("astats"), s, 1))
		return FALSE;
	UINT8 len = 0;
	Stream_Read_UINT8(s, len);
	if ((len < 7) || !Stream_CheckAndLogRequiredLength(CHANNELS_TAG("astats"), s, len))
		return FALSE;
	/* the entry alone, so a name cannot run into the next entry */
	wStream sbuffer = WINPR_C_ARRAY_INIT;
	wStream* e = Stream_StaticConstInit(&sbuffer, Stream_ConstPointer(s), len);
	if (!e)
		return FALSE;
	Stream_Seek(s, len);
	Stream_Read_UINT16(e, a->encoder.chroma);
	Stream_Read_UINT8(e, a->encoder.bitDepth);
	Stream_Read_UINT8(e, a->encoder.hardware);
	Stream_Read_UINT8(e, a->flags);
	if (!astats_read_name(e, a->encoder.codec, sizeof(a->encoder.codec)) ||
	    !astats_read_name(e, a->encoder.backend, sizeof(a->encoder.backend)))
		return FALSE;
	/* since 3.36.0: the detail; an older server's entry ends here */
	if (Stream_GetRemainingLength(e) == 0)
		return TRUE;
	return astats_read_text(e, a->detail, sizeof(a->detail));
}

/** Reads one PDU. A type it does not know is read as that type with nothing in it; the ids
 *  are read as they come, known or not (the reader keeps the ones it knows).
 *  @return FALSE when the PDU is cut short or has more values than ASTATS_MAX_VALUES */
WINPR_ATTR_NODISCARD
static inline BOOL astats_read(wStream* s, ASTATS_PDU* pdu)
{
	WINPR_ASSERT(s);
	WINPR_ASSERT(pdu);
	memset(pdu, 0, sizeof(*pdu));
	if (!Stream_CheckAndLogRequiredLength(CHANNELS_TAG("astats"), s, 4))
		return FALSE;
	Stream_Read_UINT16(s, pdu->pduType);
	UINT16 version = 0;
	Stream_Read_UINT16(s, version);
	WINPR_UNUSED(version); /* a newer one only appends */

	switch (pdu->pduType)
	{
		case ASTATS_PDU_HELLO:
			if (!Stream_CheckAndLogRequiredLength(CHANNELS_TAG("astats"), s, 8))
				return FALSE;
			Stream_Read_UINT64(s, pdu->connectionId);
			return TRUE;
		case ASTATS_PDU_REPORT:
		{
			if (!Stream_CheckAndLogRequiredLength(CHANNELS_TAG("astats"), s, 2))
				return FALSE;
			UINT16 count = 0;
			Stream_Read_UINT16(s, count);
			if (count > ASTATS_MAX_VALUES)
				return FALSE;
			if (!Stream_CheckAndLogRequiredLengthOfSize(CHANNELS_TAG("astats"), s, count, 10ull))
				return FALSE;
			for (size_t x = 0; x < count; x++)
			{
				Stream_Read_UINT16(s, pdu->values[x].id);
				Stream_Read_UINT64(s, pdu->values[x].value);
			}
			pdu->count = count;
			return TRUE;
		}
		case ASTATS_PDU_ENCODER:
			if (!Stream_CheckAndLogRequiredLength(CHANNELS_TAG("astats"), s, 4))
				return FALSE;
			Stream_Read_UINT16(s, pdu->encoder.chroma);
			Stream_Read_UINT8(s, pdu->encoder.bitDepth);
			Stream_Read_UINT8(s, pdu->encoder.hardware);
			return astats_read_name(s, pdu->encoder.codec, sizeof(pdu->encoder.codec)) &&
			       astats_read_name(s, pdu->encoder.backend, sizeof(pdu->encoder.backend));
		case ASTATS_PDU_ABILITIES:
		{
			if (!Stream_CheckAndLogRequiredLength(CHANNELS_TAG("astats"), s, 1))
				return FALSE;
			UINT8 count = 0;
			Stream_Read_UINT8(s, count);
			if (count > ASTATS_MAX_ABILITIES)
				return FALSE;
			for (size_t x = 0; x < count; x++)
			{
				if (!astats_read_ability(s, &pdu->abilities[x]))
					return FALSE;
			}
			pdu->abilityCount = count;
			return TRUE;
		}
		case ASTATS_PDU_SCREENS:
		{
			if (!Stream_CheckAndLogRequiredLength(CHANNELS_TAG("astats"), s, 5))
				return FALSE;
			Stream_Read_UINT32(s, pdu->screenList);
			UINT8 count = 0;
			Stream_Read_UINT8(s, count);
			if (count > ASTATS_MAX_SCREENS)
				return FALSE;
			for (size_t x = 0; x < count; x++)
			{
				if (!astats_read_screen(s, &pdu->screens[x]))
					return FALSE;
			}
			pdu->screenCount = count;
			return TRUE;
		}
		case ASTATS_PDU_PICK:
			if (!Stream_CheckAndLogRequiredLength(CHANNELS_TAG("astats"), s, 5))
				return FALSE;
			Stream_Read_UINT32(s, pdu->pick.list);
			Stream_Read_UINT8(s, pdu->pick.count);
			if ((pdu->pick.count == 0) || (pdu->pick.count > ASTATS_MAX_SCREENS) ||
			    !Stream_CheckAndLogRequiredLength(CHANNELS_TAG("astats"), s, pdu->pick.count))
				return FALSE;
			Stream_Read(s, pdu->pick.ids, pdu->pick.count);
			return TRUE;
		case ASTATS_PDU_PICKED:
			if (!Stream_CheckAndLogRequiredLength(CHANNELS_TAG("astats"), s, 5))
				return FALSE;
			Stream_Read_UINT32(s, pdu->pickedList);
			Stream_Read_UINT8(s, pdu->pickedResult);
			return TRUE;
		case ASTATS_PDU_SCREENS_DID:
			if (!Stream_CheckAndLogRequiredLength(CHANNELS_TAG("astats"), s, 4))
				return FALSE;
			Stream_Read_UINT8(s, pdu->did.wish);
			Stream_Read_UINT8(s, pdu->did.result);
			Stream_Read_UINT8(s, pdu->did.before);
			Stream_Read_UINT8(s, pdu->did.now);
			return TRUE;
		case ASTATS_PDU_NOTICE:
		{
			if (!Stream_CheckAndLogRequiredLength(CHANNELS_TAG("astats"), s, 2))
				return FALSE;
			Stream_Read_UINT8(s, pdu->noticeArea);
			UINT8 len = 0;
			Stream_Read_UINT8(s, len);
			if (!Stream_CheckAndLogRequiredLength(CHANNELS_TAG("astats"), s, len))
				return FALSE;
			Stream_Read(s, pdu->notice, len);
			pdu->notice[len] = '\0';
			astats_text_clean(pdu->notice, len);
			return TRUE;
		}
		case ASTATS_PDU_CODEC_WISH:
		{
			ASTATS_CODEC_WISH* wish = &pdu->wish;
			if (!Stream_CheckAndLogRequiredLength(CHANNELS_TAG("astats"), s, 9))
				return FALSE;
			Stream_Read_UINT32(s, wish->number);
			Stream_Read_UINT8(s, wish->codec);
			Stream_Read_UINT16(s, wish->chroma);
			Stream_Read_UINT8(s, wish->bitDepth);
			Stream_Read_UINT8(s, wish->count);
			if ((wish->number == 0) || (wish->count == 0) || (wish->count > ASTATS_MAX_CAPSETS))
				return FALSE;
			for (size_t x = 0; x < wish->count; x++)
			{
				if (!Stream_CheckAndLogRequiredLength(CHANNELS_TAG("astats"), s, 1))
					return FALSE;
				UINT8 length = 0;
				Stream_Read_UINT8(s, length);
				if ((length < 8) ||
				    !Stream_CheckAndLogRequiredLength(CHANNELS_TAG("astats"), s, length))
					return FALSE;
				Stream_Read_UINT32(s, wish->sets[x].version);
				Stream_Read_UINT32(s, wish->sets[x].flags);
				Stream_Seek(s, length - 8ull); /* a newer client's fields */
			}
			return TRUE;
		}
		case ASTATS_PDU_CODEC_ANSWER:
		{
			if (!Stream_CheckAndLogRequiredLength(CHANNELS_TAG("astats"), s, 7))
				return FALSE;
			Stream_Read_UINT32(s, pdu->answerNumber);
			Stream_Read_UINT8(s, pdu->answerResult);
			Stream_Read_UINT8(s, pdu->answerConfirms);
			UINT8 len = 0;
			Stream_Read_UINT8(s, len);
			if (!Stream_CheckAndLogRequiredLength(CHANNELS_TAG("astats"), s, len))
				return FALSE;
			Stream_Read(s, pdu->answerText, len);
			pdu->answerText[len] = '\0';
			astats_text_clean(pdu->answerText, len);
			return TRUE;
		}
		case ASTATS_PDU_WEBTRANSPORT:
		{
			ASTATS_WEBTRANSPORT* wt = &pdu->webTransport;
			if (!Stream_CheckAndLogRequiredLength(CHANNELS_TAG("astats"), s, 3))
				return FALSE;
			Stream_Read_UINT16(s, wt->port);
			Stream_Read_UINT8(s, wt->count);
			if ((wt->port == 0) || (wt->count == 0) || (wt->count > ASTATS_MAX_WT_HASHES) ||
			    !Stream_CheckAndLogRequiredLengthOfSize(CHANNELS_TAG("astats"), s, wt->count,
			                                            32ull))
				return FALSE;
			for (size_t x = 0; x < wt->count; x++)
				Stream_Read(s, wt->hashes[x], 32);
			return astats_read_name(s, wt->host, sizeof(wt->host));
		}
		default:
			return TRUE;
	}
}

/** WEBTRANSPORT as a line for a web client: "port=3389 host=- sha256=<hex>,<hex>"
 *  (host "-": none; a host name has no space); line holds at least 7 + 6 + 63 + 8 + 40 * 65 */
static inline BOOL astats_webtransport_text(const ASTATS_WEBTRANSPORT* wt, char* line, size_t size)
{
	WINPR_ASSERT(wt);
	WINPR_ASSERT(line);
	char host[ASTATS_NAME_MAX + 1] = WINPR_C_ARRAY_INIT;
	for (size_t x = 0; (x < sizeof(host) - 1) && wt->host[x]; x++)
		host[x] = (wt->host[x] == ' ') ? '_' : wt->host[x];
	const int head =
	    _snprintf(line, size, "port=%" PRIu16 " host=%s sha256=", wt->port, host[0] ? host : "-");
	if ((head <= 0) || ((size_t)head >= size))
		return FALSE;
	size_t at = (size_t)head;
	for (size_t x = 0; (x < wt->count) && (x < ASTATS_MAX_WT_HASHES); x++)
	{
		/* a comma before all but the first, 64 hex digits, the NUL */
		if (at + (x ? 1 : 0) + 64 + 1 > size)
			return FALSE;
		if (x > 0)
			line[at++] = ',';
		for (size_t y = 0; y < 32; y++)
		{
			static const char hex[] = "0123456789abcdef";
			line[at++] = hex[wt->hashes[x][y] >> 4];
			line[at++] = hex[wt->hashes[x][y] & 0x0f];
		}
		line[at] = '\0';
	}
	return TRUE;
}

/* a name in an abilities line: ';', '(' and ')' would break its split, shown as '_' */
static inline void astats_abilities_name(char* dst, size_t size, const char* name)
{
	(void)_snprintf(dst, size, "%s", name ? name : "");
	for (char* c = dst; *c; c++)
	{
		if ((*c == ';') || (*c == '(') || (*c == ')'))
			*c = '_';
	}
}

/* a detail in an abilities line: ';' would split its entry, shown as ',' */
static inline void astats_abilities_detail(char* dst, size_t size, const char* detail)
{
	(void)_snprintf(dst, size, "%s", detail ? detail : "");
	for (char* c = dst; *c; c++)
	{
		if (*c == ';')
			*c = ',';
	}
}

/** the abilities as one line for the client's statistics and log, entries joined by "; ":
 *  "HEVC 4:4:4 10-bit: Kvazaar (software); AV1 4:2:0 8-bit: libaom (software, off)". A
 *  round's entry (3.36.0) names the GPU of a hardware backend, "HEVC 4:2:0 8-bit: VA-API
 *  (hardware, Intel UHD Graphics 770)", and a round without a backend says why, "AV2 4:2:0
 *  8-bit: hardware: no — no hardware encoder for AV2 on this system". A line that does not fit
 *  is cut at an entry. @return the entries written */
static inline size_t astats_abilities_text(const ASTATS_ABILITY* abilities, size_t count,
                                           char* line, size_t size)
{
	WINPR_ASSERT(line);
	WINPR_ASSERT(size > 0);
	line[0] = '\0';
	size_t used = 0;
	size_t written = 0;
	for (size_t x = 0; abilities && (x < count); x++)
	{
		const ASTATS_ABILITY* a = &abilities[x];
		char codec[ASTATS_NAME_MAX + 1] = WINPR_C_ARRAY_INIT;
		char backend[ASTATS_NAME_MAX + 1] = WINPR_C_ARRAY_INIT;
		astats_abilities_name(codec, sizeof(codec), a->encoder.codec);
		astats_abilities_name(backend, sizeof(backend), a->encoder.backend);
		const char* chroma = "?";
		if (a->encoder.chroma == 420)
			chroma = "4:2:0";
		else if (a->encoder.chroma == 444)
			chroma = "4:4:4";
		const char* hardware = "unknown";
		if (a->encoder.hardware == 1)
			hardware = "software";
		else if (a->encoder.hardware == 2)
			hardware = "hardware";
		char detail[ASTATS_DETAIL_MAX + 1] = WINPR_C_ARRAY_INIT;
		astats_abilities_detail(detail, sizeof(detail), a->detail);
		const char* off = ((a->flags & ASTATS_ABILITY_ON) != 0) ? "" : ", off";
		int n = 0;
		if (!backend[0] && (a->encoder.hardware != 0))
			/* a round without a backend, and why (U+2014, as UTF-8) */
			n = _snprintf(&line[used], size - used, "%s%s %s %" PRIu8 "-bit: %s: no%s%s",
			              (written > 0) ? "; " : "", codec, chroma, a->encoder.bitDepth, hardware,
			              detail[0] ? " \xE2\x80\x94 " : "", detail);
		else
			n = _snprintf(&line[used], size - used, "%s%s %s %" PRIu8 "-bit: %s (%s%s%s%s)",
			              (written > 0) ? "; " : "", codec, chroma, a->encoder.bitDepth, backend,
			              hardware, ((a->encoder.hardware == 2) && detail[0]) ? ", " : "",
			              (a->encoder.hardware == 2) ? detail : "", off);
		if ((n < 0) || ((size_t)n >= size - used))
		{
			line[used] = '\0';
			break;
		}
		used += (size_t)n;
		written++;
	}
	return written;
}

/** the screens as one line for the client's statistics and log, entries joined by "; ", each
 *  numbered from 1 (as /server-screens counts them): "1: 2560x1440 at 0,0 (primary, shared);
 *  2: 1920x1080 at 2560,0". A line that does not fit is cut at an entry.
 *  @return the entries written */
static inline size_t astats_screens_text(const ASTATS_SCREEN* screens, size_t count, char* line,
                                         size_t size)
{
	WINPR_ASSERT(line);
	WINPR_ASSERT(size > 0);
	line[0] = '\0';
	size_t used = 0;
	size_t written = 0;
	for (size_t x = 0; screens && (x < count); x++)
	{
		const ASTATS_SCREEN* screen = &screens[x];
		const BOOL primary = (screen->flags & ASTATS_SCREEN_PRIMARY) != 0;
		const BOOL shared = (screen->flags & ASTATS_SCREEN_SHARED) != 0;
		char flags[32] = WINPR_C_ARRAY_INIT;
		if (primary || shared)
			(void)_snprintf(flags, sizeof(flags), " (%s%s%s)", primary ? "primary" : "",
			                (primary && shared) ? ", " : "", shared ? "shared" : "");
		const int n = _snprintf(&line[used], size - used,
		                        "%s%u: %" PRIu32 "x%" PRIu32 " at %" PRId32 ",%" PRId32 "%s",
		                        (written > 0) ? "; " : "", screen->id + 1u, screen->width,
		                        screen->height, screen->left, screen->top, flags);
		if ((n < 0) || ((size_t)n >= size - used))
		{
			line[used] = '\0';
			break;
		}
		used += (size_t)n;
		written++;
	}
	return written;
}

/** the word a client shows for a PICKED result */
static inline const char* astats_pick_result_text(BYTE result)
{
	switch (result)
	{
		case ASTATS_PICK_DONE:
			return "done";
		case ASTATS_PICK_STALE:
			return "the list changed, asking again";
		case ASTATS_PICK_UNKNOWN_ID:
			return "no such screen";
		case ASTATS_PICK_OVER_LIMIT:
			return "over the server's /monitors limit";
		case ASTATS_PICK_NOT_LIVE:
			return "this server can't change its screens live";
		case ASTATS_PICK_OTHER_CLIENT:
			return "another session shares this picture";
		default:
			return "refused (a reason this client does not know)";
	}
}

/** ASTATS_PDU_CODEC_ANSWER's result for the log */
WINPR_ATTR_NODISCARD
static inline const char* astats_codec_result_text(BYTE result)
{
	switch (result)
	{
		case ASTATS_CODEC_DONE:
			return "done";
		case ASTATS_CODEC_CANT:
			return "not possible, nothing changed";
		case ASTATS_CODEC_FAILED:
			return "failed, back in the old form";
		default:
			return "an answer this client does not know";
	}
}

/** ASTATS_PDU_SCREENS_DID's result for the log */
WINPR_ATTR_NODISCARD
static inline const char* astats_did_result_text(BYTE result)
{
	switch (result)
	{
		case ASTATS_DID_MADE:
			return "made as this device asked";
		case ASTATS_DID_KEPT:
			return "kept as they were";
		case ASTATS_DID_OTHER_DEVICE:
			return "not changed, another device is using them";
		case ASTATS_DID_REAL:
			return "not changed, the server shows its real screens";
		case ASTATS_DID_VIEW_ONLY:
			return "not changed, this connection is view only";
		default:
			return "an answer this client does not know";
	}
}

#endif /* FREERDP_INT_ASTATS_COMMON_H */
