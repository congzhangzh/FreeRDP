/* FreeRDP::Advanced::Stats PDUs: written and read back, an unknown id kept for the reader to
 * skip, an unknown type read as nothing, and PDUs cut short or too large refused */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <winpr/stream.h>

#include <freerdp/metrics.h>

#include "../astats_common.h"

#define CHECK(cond)                                                          \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			goto fail;                                                       \
		}                                                                    \
	} while (0)

int TestAstatsPdu(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);
	int rc = -1;
	ASTATS_PDU pdu = { 0 };
	wStream* s = Stream_New(nullptr, 64);
	CHECK(s);

	/* HELLO */
	CHECK(astats_write_hello(s, 0x00ab00cd00ef0012ull));
	CHECK(Stream_GetPosition(s) == 12);
	{
		const BYTE expected[] = { 1, 0, 1, 0, 0x12, 0, 0xef, 0, 0xcd, 0, 0xab, 0 };
		CHECK(memcmp(Stream_Buffer(s), expected, sizeof(expected)) == 0);
	}
	Stream_SealLength(s);
	Stream_ResetPosition(s);
	CHECK(astats_read(s, &pdu));
	CHECK((pdu.pduType == ASTATS_PDU_HELLO) && (pdu.connectionId == 0x00ab00cd00ef0012ull));

	/* REPORT, with an id this reader does not know */
	{
		const ASTATS_VALUE values[] = { { ASTATS_ID_SENT, 290 },
			                            { ASTATS_ID_FRAME_ID_LAST, 0xffffffffull },
			                            { 999, 7 } };
		Stream_ResetPosition(s);
		CHECK(astats_write_report(s, values, ARRAYSIZE(values)));
		CHECK(Stream_GetPosition(s) == 6 + 10 * ARRAYSIZE(values));
		Stream_SealLength(s);
		Stream_ResetPosition(s);
		CHECK(astats_read(s, &pdu));
		CHECK((pdu.pduType == ASTATS_PDU_REPORT) && (pdu.count == 3));
		CHECK((pdu.values[0].id == ASTATS_ID_SENT) && (pdu.values[0].value == 290));
		CHECK(pdu.values[1].value == 0xffffffffull);
		CHECK((pdu.values[2].id == 999) && (pdu.values[2].value == 7));

		/* cut short: one byte missing */
		Stream_ResetPosition(s);
		Stream_SetLength(s, 6 + 10 * ARRAYSIZE(values) - 1);
		CHECK(!astats_read(s, &pdu));
	}

	/* an unknown type: read, nothing in it */
	{
		const BYTE unknown[] = { 0xfe, 0, 1, 0, 1, 2, 3 };
		wStream sbuffer = { 0 };
		wStream* u = Stream_StaticConstInit(&sbuffer, unknown, sizeof(unknown));
		CHECK(astats_read(u, &pdu));
		CHECK((pdu.pduType == 0xfe) && (pdu.count == 0));
	}

	/* a header cut short, a HELLO cut short, a report claiming too many values */
	{
		const BYTE header[] = { 1, 0, 1 };
		const BYTE hello[] = { 1, 0, 1, 0, 1, 2, 3 };
		const BYTE many[] = { 2, 0, 1, 0, 0xff, 0xff };
		wStream sbuffer = { 0 };
		CHECK(!astats_read(Stream_StaticConstInit(&sbuffer, header, sizeof(header)), &pdu));
		CHECK(!astats_read(Stream_StaticConstInit(&sbuffer, hello, sizeof(hello)), &pdu));
		CHECK(!astats_read(Stream_StaticConstInit(&sbuffer, many, sizeof(many)), &pdu));
	}

	/* ENCODER: what the server encodes with, for the client's overlay */
	{
		ASTATS_ENCODER e = { 0 };
		e.chroma = 444;
		e.bitDepth = 10;
		e.hardware = 1;
		(void)snprintf(e.codec, sizeof(e.codec), "HEVC");
		(void)snprintf(e.backend, sizeof(e.backend), "Kvazaar");
		Stream_ResetPosition(s);
		CHECK(astats_write_encoder(s, &e));
		const BYTE expected[] = { 3,   0,   1,   0,   0xbc, 0x01, 10,  1,   4,   'H', 'E',
			                      'V', 'C', 7,   'K', 'v',  'a',  'z', 'a', 'a', 'r' };
		CHECK(Stream_GetPosition(s) == sizeof(expected));
		CHECK(memcmp(Stream_Buffer(s), expected, sizeof(expected)) == 0);
		Stream_SealLength(s);
		Stream_ResetPosition(s);
		CHECK(astats_read(s, &pdu));
		CHECK((pdu.pduType == ASTATS_PDU_ENCODER) && (pdu.encoder.chroma == 444) &&
		      (pdu.encoder.bitDepth == 10) && (pdu.encoder.hardware == 1));
		CHECK((strcmp(pdu.encoder.codec, "HEVC") == 0) &&
		      (strcmp(pdu.encoder.backend, "Kvazaar") == 0));

		/* cut short in the backend's name */
		Stream_ResetPosition(s);
		Stream_SetLength(s, sizeof(expected) - 1);
		CHECK(!astats_read(s, &pdu));
	}

	/* ENCODER: a name longer than the reader keeps is cut, a control character shown as '?',
	 * and what follows it is still read */
	{
		BYTE pdu100[4 + 4 + 1 + 100 + 1 + 2] = { 3, 0, 1, 0, 0xa4, 0x01, 8, 2, 100 };
		memset(&pdu100[9], 'x', 100);
		pdu100[9] = '\n';
		pdu100[109] = 2;
		pdu100[110] = 'G';
		pdu100[111] = 'P';
		wStream sbuffer = { 0 };
		CHECK(astats_read(Stream_StaticConstInit(&sbuffer, pdu100, sizeof(pdu100)), &pdu));
		CHECK(strlen(pdu.encoder.codec) == ASTATS_NAME_MAX);
		CHECK(pdu.encoder.codec[0] == '?');
		CHECK(strcmp(pdu.encoder.backend, "GP") == 0);
		CHECK((pdu.encoder.chroma == 420) && (pdu.encoder.hardware == 2));
	}

	/* ENCODER: the writer cuts a long name the same way */
	{
		ASTATS_ENCODER e = { 0 };
		memset(e.backend, 'y', ASTATS_NAME_MAX);
		Stream_ResetPosition(s);
		CHECK(astats_write_encoder(s, &e));
		CHECK(Stream_GetPosition(s) == 10 + ASTATS_NAME_MAX);
	}

	/* ABILITIES: written and read back, an empty list, an entry a newer server made longer, an
	 * old reader's view (an unknown type skipped), cut short and too many refused */
	{
		ASTATS_ABILITY a[2] = { 0 };
		a[0].encoder.chroma = 444;
		a[0].encoder.bitDepth = 10;
		a[0].encoder.hardware = 1;
		a[0].flags = ASTATS_ABILITY_ON;
		(void)strcpy(a[0].encoder.codec, "HEVC");
		(void)strcpy(a[0].encoder.backend, "Kvazaar");
		a[1].encoder.chroma = 420;
		a[1].encoder.bitDepth = 8;
		a[1].encoder.hardware = 2;
		(void)strcpy(a[1].encoder.codec, "AV1");
		(void)strcpy(a[1].encoder.backend, "VA-API");
		(void)strcpy(a[1].detail, "Intel(R) Arc");
		Stream_ResetPosition(s);
		CHECK(astats_write_abilities(s, a, ARRAYSIZE(a)));
		/* each entry: its fields, the names, the detail (3.36.0) */
		const size_t full = 5 + (1 + 5 + 1 + 4 + 1 + 7 + 1) + (1 + 5 + 1 + 3 + 1 + 6 + 1 + 12);
		CHECK(Stream_GetPosition(s) == full);
		{
			const BYTE head[] = { 4, 0, 1, 0, 2, 19, 0xbc, 1, 10, 1, 1, 4, 'H', 'E', 'V', 'C' };
			CHECK(memcmp(Stream_Buffer(s), head, sizeof(head)) == 0);
		}
		Stream_SealLength(s);
		Stream_ResetPosition(s);
		CHECK(astats_read(s, &pdu));
		CHECK((pdu.pduType == ASTATS_PDU_ABILITIES) && (pdu.abilityCount == 2));
		CHECK((pdu.abilities[0].encoder.chroma == 444) &&
		      (pdu.abilities[0].encoder.bitDepth == 10));
		CHECK((pdu.abilities[0].encoder.hardware == 1) && (pdu.abilities[0].flags == 1));
		CHECK(strcmp(pdu.abilities[0].encoder.codec, "HEVC") == 0);
		CHECK(strcmp(pdu.abilities[0].encoder.backend, "Kvazaar") == 0);
		CHECK((pdu.abilities[1].encoder.hardware == 2) && (pdu.abilities[1].flags == 0));
		CHECK(strcmp(pdu.abilities[1].encoder.backend, "VA-API") == 0);
		CHECK(pdu.abilities[0].detail[0] == '\0');
		CHECK(strcmp(pdu.abilities[1].detail, "Intel(R) Arc") == 0);
		CHECK(Stream_GetRemainingLength(s) == 0);

		/* cut short anywhere: refused */
		for (size_t cut = 1; cut < full; cut++)
		{
			Stream_ResetPosition(s);
			Stream_SetLength(s, full - cut);
			CHECK(!astats_read(s, &pdu));
		}

		/* an empty list is a list */
		Stream_ResetPosition(s);
		CHECK(astats_write_abilities(s, nullptr, 0));
		CHECK(Stream_GetPosition(s) == 5);
		Stream_SealLength(s);
		Stream_ResetPosition(s);
		CHECK(astats_read(s, &pdu));
		CHECK((pdu.pduType == ASTATS_PDU_ABILITIES) && (pdu.abilityCount == 0));

		/* more entries than allowed: refused, by the writer and the reader */
		ASTATS_ABILITY many[ASTATS_MAX_ABILITIES + 1] = { 0 };
		Stream_ResetPosition(s);
		CHECK(!astats_write_abilities(s, many, ARRAYSIZE(many)));
		{
			const BYTE tooMany[] = { 4, 0, 1, 0, ASTATS_MAX_ABILITIES + 1 };
			wStream sbuffer = { 0 };
			CHECK(!astats_read(Stream_StaticConstInit(&sbuffer, tooMany, sizeof(tooMany)), &pdu));
		}
	}

	/* ABILITIES from a newer server: an entry with its detail and 2 more bytes after it, then
	 * an older server's entry (no detail); the reader keeps what it knows and finds the second
	 * entry */
	{
		const BYTE newer[] = { 4, 0, 1, 0, 2,
			                   /* entry 1: 5 + 2 + 2 + 2 detail + 2 extra = 13 */
			                   13, 0xa4, 1, 8, 1, 1, 1, 'X', 1, 'y', 1, 'g', 0xee, 0xee,
			                   /* entry 2: 5 + 2 + 2 = 9 */
			                   9, 0xbc, 1, 8, 2, 0, 1, 'Z', 1, 'w' };
		wStream sbuffer = { 0 };
		CHECK(astats_read(Stream_StaticConstInit(&sbuffer, newer, sizeof(newer)), &pdu));
		CHECK(pdu.abilityCount == 2);
		CHECK((pdu.abilities[0].encoder.chroma == 420) &&
		      (strcmp(pdu.abilities[0].encoder.codec, "X") == 0));
		CHECK(strcmp(pdu.abilities[0].encoder.backend, "y") == 0);
		CHECK(strcmp(pdu.abilities[0].detail, "g") == 0);
		CHECK((pdu.abilities[1].encoder.chroma == 444) && (pdu.abilities[1].encoder.hardware == 2));
		CHECK(strcmp(pdu.abilities[1].encoder.codec, "Z") == 0);
		CHECK(pdu.abilities[1].detail[0] == '\0');

		/* a detail that claims more than its entry holds: refused */
		const BYTE badDetail[] = { 4, 0, 1, 0, 1, 10, 0xa4, 1, 8, 1, 1, 1, 'X', 1, 'y', 5, 'g' };
		CHECK(!astats_read(Stream_StaticConstInit(&sbuffer, badDetail, sizeof(badDetail)), &pdu));

		/* a name that claims more than its entry holds: refused, not read from the next entry */
		const BYTE bad[] = { 4,   0, 1,    0, 2, 7, 0xa4, 1, 8,   1, 1,  9,
			                 'X', 9, 0xbc, 1, 8, 2, 0,    1, 'Z', 1, 'w' };
		CHECK(!astats_read(Stream_StaticConstInit(&sbuffer, bad, sizeof(bad)), &pdu));
	}

	/* an old reader: type 4 is a type it does not know, read as nothing, and the next PDU
	 * still reads (each PDU is its own channel message) */
	{
		const BYTE unknown[] = { 0xfe, 0, 1, 0, 2, 12, 0xa4, 1, 8, 1, 1, 1, 'X', 1, 'y' };
		wStream sbuffer = { 0 };
		CHECK(astats_read(Stream_StaticConstInit(&sbuffer, unknown, sizeof(unknown)), &pdu));
		CHECK((pdu.pduType == 0xfe) && (pdu.abilityCount == 0) && (pdu.count == 0));
	}

	/* the abilities line: chroma and depth spelled, ", off" for what the settings do not
	 * offer, names cleaned of the split characters, a line too small cut at an entry */
	{
		ASTATS_ABILITY a[3] = { 0 };
		a[0].encoder.chroma = 444;
		a[0].encoder.bitDepth = 10;
		a[0].encoder.hardware = 1;
		a[0].flags = ASTATS_ABILITY_ON;
		(void)strcpy(a[0].encoder.codec, "HEVC");
		(void)strcpy(a[0].encoder.backend, "Kvazaar");
		a[1].encoder.chroma = 420;
		a[1].encoder.bitDepth = 8;
		a[1].encoder.hardware = 2;
		(void)strcpy(a[1].encoder.codec, "AV1");
		(void)strcpy(a[1].encoder.backend, "VA-API (i;x)");
		a[2].encoder.bitDepth = 8;
		(void)strcpy(a[2].encoder.codec, "X");
		char line[256] = { 0 };
		CHECK(astats_abilities_text(a, 3, line, sizeof(line)) == 3);
		CHECK(strcmp(line, "HEVC 4:4:4 10-bit: Kvazaar (software); AV1 4:2:0 8-bit: VA-API "
		                   "_i_x_ (hardware, off); X ? 8-bit:  (unknown, off)") == 0);
		/* the rounds (3.36.0): a GPU named, a round without a backend says why (and is never
		 * "off": it offers nothing), a software backend's detail not shown */
		ASTATS_ABILITY r[4] = { 0 };
		for (size_t x = 0; x < ARRAYSIZE(r); x++)
		{
			r[x].encoder.chroma = 420;
			r[x].encoder.bitDepth = 8;
			r[x].encoder.hardware = ((x % 2) == 0) ? 2 : 1;
			(void)strcpy(r[x].encoder.codec, (x < 2) ? "HEVC" : "AV2");
		}
		r[0].flags = r[1].flags = ASTATS_ABILITY_ON;
		(void)strcpy(r[0].encoder.backend, "VA-API");
		(void)strcpy(r[0].detail, "Intel(R) UHD Graphics 770");
		(void)strcpy(r[1].encoder.backend, "Kvazaar");
		(void)strcpy(r[1].detail, "ignored");
		(void)strcpy(r[2].detail, "no hardware encoder for AV2 on this system; really");
		(void)strcpy(r[3].detail, "");
		char rounds[512] = { 0 };
		CHECK(astats_abilities_text(r, 4, rounds, sizeof(rounds)) == 4);
		CHECK(strcmp(rounds,
		             "HEVC 4:2:0 8-bit: VA-API (hardware, Intel(R) UHD Graphics 770); "
		             "HEVC 4:2:0 8-bit: Kvazaar (software); "
		             "AV2 4:2:0 8-bit: hardware: no \xE2\x80\x94 no hardware encoder for AV2 on "
		             "this system, really; AV2 4:2:0 8-bit: software: no") == 0);

		/* a detail is cut to fit its entry's length byte, never inside a UTF-8 character */
		ASTATS_ABILITY longest = { 0 };
		longest.encoder.hardware = 2;
		memset(longest.encoder.codec, 'C', ASTATS_NAME_MAX);
		memset(longest.encoder.backend, 'B', ASTATS_NAME_MAX);
		for (size_t x = 0; x + 2 <= ASTATS_DETAIL_MAX; x += 2)
		{
			longest.detail[x] = (char)0xC3; /* U+00E9 */
			longest.detail[x + 1] = (char)0xA9;
		}
		const size_t entry = astats_ability_length(&longest);
		CHECK(entry <= 255);
		CHECK(entry == 255 - 1 || entry == 255);
		CHECK((astats_ability_detail_length(&longest) % 2) == 0);

		char small[48] = { 0 };
		CHECK(astats_abilities_text(a, 3, small, sizeof(small)) == 1);
		CHECK(strcmp(small, "HEVC 4:4:4 10-bit: Kvazaar (software)") == 0);
		CHECK(astats_abilities_text(nullptr, 0, small, sizeof(small)) == 0);
		CHECK(small[0] == '\0');
	}

	/* the longest lists a server may send fit the client's strings whole (rdpMetrics): every
	 * ability with names of ASTATS_NAME_MAX, every screen at the extreme places and sizes */
	{
		ASTATS_ABILITY* a = calloc(ASTATS_MAX_ABILITIES, sizeof(ASTATS_ABILITY));
		CHECK(a != nullptr);
		for (size_t x = 0; x < ASTATS_MAX_ABILITIES; x++)
		{
			a[x].encoder.chroma = 444;
			a[x].encoder.bitDepth = 255;
			a[x].encoder.hardware = 1;
			a[x].flags = 0; /* ", off": the longest */
			memset(a[x].encoder.codec, 'C', ASTATS_NAME_MAX);
			memset(a[x].encoder.backend, 'B', ASTATS_NAME_MAX);
			a[x].encoder.codec[0] = (char)('A' + (x % 26)); /* each entry its own */
		}
		wStream* big = Stream_New(nullptr, 64);
		CHECK(big != nullptr);
		CHECK(astats_write_abilities(big, a, ASTATS_MAX_ABILITIES));
		Stream_SealLength(big);
		Stream_ResetPosition(big);
		CHECK(astats_read(big, &pdu));
		CHECK(pdu.abilityCount == ASTATS_MAX_ABILITIES);
		Stream_Free(big, TRUE);

		char line[sizeof(((rdpMetrics*)nullptr)->ServerAbilities)] = { 0 };
		CHECK(astats_abilities_text(pdu.abilities, pdu.abilityCount, line, sizeof(line)) ==
		      ASTATS_MAX_ABILITIES);
		/* 158 characters each, "; " between: within the 5121 rdpMetrics documents */
		CHECK(strlen(line) == 158 * ASTATS_MAX_ABILITIES + 2 * (ASTATS_MAX_ABILITIES - 1));
		CHECK(strlen(line) + 1 <= 5121);
		const char* last = strrchr(line, ';');
		CHECK(last && (last[2] == (char)('A' + ((ASTATS_MAX_ABILITIES - 1) % 26))));
		CHECK(strstr(last, " 4:4:4 255-bit: ") != nullptr);
		CHECK(strcmp(&line[strlen(line) - 16], " (software, off)") == 0);
		free(a);

		ASTATS_SCREEN sc[ASTATS_MAX_SCREENS] = { 0 };
		for (size_t x = 0; x < ASTATS_MAX_SCREENS; x++)
		{
			sc[x].id = (BYTE)x;
			sc[x].left = INT32_MIN;
			sc[x].top = INT32_MIN;
			sc[x].width = UINT32_MAX;
			sc[x].height = UINT32_MAX;
			sc[x].flags = ASTATS_SCREEN_PRIMARY | ASTATS_SCREEN_SHARED;
		}
		char screens[sizeof(((rdpMetrics*)nullptr)->ServerScreens)] = { 0 };
		CHECK(astats_screens_text(sc, ASTATS_MAX_SCREENS, screens, sizeof(screens)) ==
		      ASTATS_MAX_SCREENS);
		/* 70 characters each ("1: " to "9: " one less), "; " between: within the 1153
		 * rdpMetrics documents */
		CHECK(strlen(screens) == 70 * ASTATS_MAX_SCREENS - 9 + 2 * (ASTATS_MAX_SCREENS - 1));
		CHECK(strlen(screens) + 1 <= 1153);
		CHECK(strcmp(&screens[strlen(screens) - 70],
		             "16: 4294967295x4294967295 at -2147483648,-2147483648 (primary, shared)") ==
		      0);
	}

	/* SCREENS: written and read back byte for byte, a negative place, the line, an entry from a
	 * newer server, cut short and too many refused */
	{
		ASTATS_SCREEN sc[2] = { 0 };
		sc[0].id = 0;
		sc[0].width = 2560;
		sc[0].height = 1440;
		sc[0].flags = ASTATS_SCREEN_PRIMARY | ASTATS_SCREEN_SHARED;
		(void)strcpy(sc[0].name, "DP-1");
		sc[1].id = 1;
		sc[1].left = -1920;
		sc[1].top = 180;
		sc[1].width = 1920;
		sc[1].height = 1080;
		Stream_ResetPosition(s);
		CHECK(astats_write_screens(s, 7, sc, ARRAYSIZE(sc)));
		const size_t full = 9 + (1 + 19 + 4) + (1 + 19);
		CHECK(Stream_GetPosition(s) == full);
		{
			/* type, version, list 7, count 2, entry 0: length 23, id 0, left 0, top 0 */
			const BYTE head[] = { 5, 0, 1, 0, 7, 0, 0, 0, 2, 23, 0, 0, 0, 0, 0, 0, 0, 0, 0,
				                  /* width 2560, height 1440, primary and shared, "DP-1" */
				                  0x00, 0x0a, 0, 0, 0xa0, 0x05, 0, 0, 3, 4, 'D', 'P', '-', '1' };
			CHECK(memcmp(Stream_Buffer(s), head, sizeof(head)) == 0);
		}
		Stream_SealLength(s);
		Stream_ResetPosition(s);
		CHECK(astats_read(s, &pdu));
		CHECK((pdu.pduType == ASTATS_PDU_SCREENS) && (pdu.screenCount == 2));
		CHECK(pdu.screenList == 7);
		CHECK((pdu.screens[0].width == 2560) && (pdu.screens[0].height == 1440));
		CHECK((pdu.screens[0].flags == 3) && (strcmp(pdu.screens[0].name, "DP-1") == 0));
		CHECK((pdu.screens[1].id == 1) && (pdu.screens[1].left == -1920));
		CHECK((pdu.screens[1].top == 180) && (pdu.screens[1].name[0] == '\0'));
		CHECK(Stream_GetRemainingLength(s) == 0);

		char line[256] = { 0 };
		CHECK(astats_screens_text(pdu.screens, pdu.screenCount, line, sizeof(line)) == 2);
		CHECK(strcmp(line, "1: 2560x1440 at 0,0 (primary, shared); 2: 1920x1080 at -1920,180") ==
		      0);
		pdu.screens[1].flags = ASTATS_SCREEN_SHARED;
		CHECK(astats_screens_text(pdu.screens, pdu.screenCount, line, sizeof(line)) == 2);
		CHECK(strstr(line, "; 2: 1920x1080 at -1920,180 (shared)") != nullptr);
		char small[40] = { 0 };
		CHECK(astats_screens_text(pdu.screens, pdu.screenCount, small, sizeof(small)) == 1);

		for (size_t cut = 1; cut < full; cut++)
		{
			Stream_ResetPosition(s);
			Stream_SetLength(s, full - cut);
			CHECK(!astats_read(s, &pdu));
		}

		ASTATS_SCREEN many[ASTATS_MAX_SCREENS + 1] = { 0 };
		Stream_ResetPosition(s);
		CHECK(!astats_write_screens(s, 1, many, ARRAYSIZE(many)));
		CHECK(astats_write_screens(s, 1, many, ASTATS_MAX_SCREENS));

		/* a newer server's entry: 2 more bytes after the name, then the next entry */
		const BYTE newer[] = { 5, 0, 1, 0, 2, 0, 0, 0, 2, 21, 0, 0, 0,    0,    0,  0, 0,
			                   0, 0, 1, 0, 0, 0, 1, 0, 0, 0,  1, 0, 0xee, 0xee, 19, 1, 0,
			                   0, 0, 0, 0, 0, 0, 0, 2, 0, 0,  0, 2, 0,    0,    0,  0, 0 };
		wStream sbuffer = { 0 };
		CHECK(astats_read(Stream_StaticConstInit(&sbuffer, newer, sizeof(newer)), &pdu));
		CHECK((pdu.screenList == 2) && (pdu.screenCount == 2));
		CHECK((pdu.screens[0].width == 1) && (pdu.screens[1].id == 1));
		CHECK((pdu.screens[1].width == 2) && (pdu.screens[1].height == 2));

		/* an entry shorter than the fields every reader knows: refused */
		const BYTE shortEntry[] = { 5, 0, 1, 0, 1, 0, 0, 0, 1, 18, 0, 0, 0, 0,
			                        0, 0, 0, 0, 0, 1, 0, 0, 0, 1,  0, 0, 0, 1 };
		CHECK(!astats_read(Stream_StaticConstInit(&sbuffer, shortEntry, sizeof(shortEntry)), &pdu));
	}

	/* SCREENS_DID */
	{
		const ASTATS_SCREENS_DID did = { ASTATS_SCREENS_MAKE, ASTATS_DID_OTHER_DEVICE, 2, 2 };
		Stream_ResetPosition(s);
		CHECK(astats_write_screens_did(s, &did));
		{
			const BYTE bytes[] = { 10, 0, 1, 0, 2, 2, 2, 2 };
			CHECK(Stream_GetPosition(s) == sizeof(bytes));
			CHECK(memcmp(Stream_Buffer(s), bytes, sizeof(bytes)) == 0);
		}
		Stream_SealLength(s);
		Stream_ResetPosition(s);
		CHECK(astats_read(s, &pdu));
		CHECK(pdu.pduType == ASTATS_PDU_SCREENS_DID);
		CHECK((pdu.did.wish == ASTATS_SCREENS_MAKE) &&
		      (pdu.did.result == ASTATS_DID_OTHER_DEVICE) && (pdu.did.before == 2) &&
		      (pdu.did.now == 2));
		/* cut */
		Stream_ResetPosition(s);
		Stream_SetLength(s, 7);
		CHECK(!astats_read(s, &pdu));
		CHECK(!astats_write_screens_did(s, nullptr));
		CHECK(strstr(astats_did_result_text(99), "does not know") != nullptr);
	}

	/* PICK (client to server) and PICKED (server to client) */
	{
		ASTATS_PICK pick = { 0 };
		pick.list = 3;
		pick.count = 2;
		pick.ids[0] = 1;
		pick.ids[1] = 0;
		Stream_ResetPosition(s);
		CHECK(astats_write_pick(s, &pick));
		{
			const BYTE bytes[] = { 6, 0, 1, 0, 3, 0, 0, 0, 2, 1, 0 };
			CHECK(Stream_GetPosition(s) == sizeof(bytes));
			CHECK(memcmp(Stream_Buffer(s), bytes, sizeof(bytes)) == 0);
		}
		Stream_SealLength(s);
		Stream_ResetPosition(s);
		CHECK(astats_read(s, &pdu));
		CHECK((pdu.pduType == ASTATS_PDU_PICK) && (pdu.pick.list == 3));
		CHECK((pdu.pick.count == 2) && (pdu.pick.ids[0] == 1) && (pdu.pick.ids[1] == 0));
		for (size_t cut = 1; cut <= 11; cut++)
		{
			Stream_ResetPosition(s);
			Stream_SetLength(s, 11 - cut);
			CHECK(!astats_read(s, &pdu));
		}

		/* none, or more than a list may hold: not written, not read */
		pick.count = 0;
		Stream_ResetPosition(s);
		CHECK(!astats_write_pick(s, &pick));
		pick.count = ASTATS_MAX_SCREENS + 1;
		CHECK(!astats_write_pick(s, &pick));
		wStream sbuffer = { 0 };
		const BYTE none[] = { 6, 0, 1, 0, 3, 0, 0, 0, 0 };
		CHECK(!astats_read(Stream_StaticConstInit(&sbuffer, none, sizeof(none)), &pdu));
		BYTE many[9 + ASTATS_MAX_SCREENS + 1] = { 6, 0, 1, 0, 3, 0, 0, 0, ASTATS_MAX_SCREENS + 1 };
		CHECK(!astats_read(Stream_StaticConstInit(&sbuffer, many, sizeof(many)), &pdu));

		Stream_ResetPosition(s);
		CHECK(astats_write_picked(s, 3, ASTATS_PICK_OTHER_CLIENT));
		{
			const BYTE bytes[] = { 7, 0, 1, 0, 3, 0, 0, 0, 5 };
			CHECK(Stream_GetPosition(s) == sizeof(bytes));
			CHECK(memcmp(Stream_Buffer(s), bytes, sizeof(bytes)) == 0);
		}
		Stream_SealLength(s);
		Stream_ResetPosition(s);
		CHECK(astats_read(s, &pdu));
		CHECK((pdu.pduType == ASTATS_PDU_PICKED) && (pdu.pickedList == 3));
		CHECK(pdu.pickedResult == ASTATS_PICK_OTHER_CLIENT);
		Stream_ResetPosition(s);
		Stream_SetLength(s, 8);
		CHECK(!astats_read(s, &pdu));

		/* every result has its words; one from a newer server too */
		CHECK(strcmp(astats_pick_result_text(ASTATS_PICK_DONE), "done") == 0);
		CHECK(strcmp(astats_pick_result_text(ASTATS_PICK_NOT_LIVE),
		             "this server can't change its screens live") == 0);
		CHECK(strcmp(astats_pick_result_text(ASTATS_PICK_OTHER_CLIENT),
		             "another session shares this picture") == 0);
		CHECK(strstr(astats_pick_result_text(9), "does not know") != nullptr);
	}

	/* NOTICE: written and read back, control characters shown as '?', a long text cut on a
	 * character's start, a PDU cut short refused */
	{
		Stream_ResetPosition(s);
		CHECK(astats_write_notice(s, ASTATS_NOTICE_USB, "USB: ok\n"));
		{
			const BYTE bytes[] = { 8, 0, 1, 0, 1, 8, 'U', 'S', 'B', ':', ' ', 'o', 'k', '\n' };
			CHECK(Stream_GetPosition(s) == sizeof(bytes));
			CHECK(memcmp(Stream_Buffer(s), bytes, sizeof(bytes)) == 0);
		}
		Stream_SealLength(s);
		Stream_ResetPosition(s);
		CHECK(astats_read(s, &pdu));
		CHECK((pdu.pduType == ASTATS_PDU_NOTICE) && (pdu.noticeArea == ASTATS_NOTICE_USB));
		CHECK(strcmp(pdu.notice, "USB: ok?") == 0);
		Stream_ResetPosition(s);
		Stream_SetLength(s, 10);
		CHECK(!astats_read(s, &pdu));

		/* 254 ASCII bytes then a 2-byte character: cut before it, at 254 */
		char longText[300] = { 0 };
		memset(longText, 'a', 254);
		longText[254] = (char)0xC3;
		longText[255] = (char)0xA9;
		Stream_ResetPosition(s);
		CHECK(astats_write_notice(s, ASTATS_NOTICE_SERVER, longText));
		CHECK(Stream_GetPosition(s) == 6 + 254);
		Stream_SealLength(s);
		Stream_ResetPosition(s);
		CHECK(astats_read(s, &pdu));
		CHECK(strlen(pdu.notice) == 254);
	}

	/* the writer refuses more than a report may carry */
	{
		ASTATS_VALUE values[ASTATS_MAX_VALUES + 1] = { 0 };
		Stream_ResetPosition(s);
		CHECK(!astats_write_report(s, values, ARRAYSIZE(values)));
		CHECK(astats_write_report(s, values, ASTATS_MAX_VALUES));
	}

	/* WEBTRANSPORT: the port, the hashes, the host; cut short refused; a page's line */
	{
		ASTATS_WEBTRANSPORT* wt = calloc(1, sizeof(*wt));
		char* line = calloc(1, 3072);
		CHECK(wt && line);
		wt->port = 3388;
		wt->count = 2;
		memset(wt->hashes[0], 0xab, 32);
		memset(wt->hashes[1], 0x01, 32);
		Stream_ResetPosition(s);
		CHECK(astats_write_webtransport(s, wt));
		const size_t full = 4 + 2 + 1 + 64 + 1;
		CHECK(Stream_GetPosition(s) == full);
		{
			const BYTE head[] = { 9, 0, 1, 0, 0x3c, 0x0d, 2, 0xab };
			CHECK(memcmp(Stream_Buffer(s), head, sizeof(head)) == 0);
		}
		Stream_SealLength(s);
		Stream_ResetPosition(s);
		CHECK(astats_read(s, &pdu));
		CHECK((pdu.pduType == ASTATS_PDU_WEBTRANSPORT) && (pdu.webTransport.port == 3388));
		CHECK((pdu.webTransport.count == 2) && (pdu.webTransport.hashes[1][31] == 0x01));
		CHECK(pdu.webTransport.host[0] == '\0');
		CHECK(astats_webtransport_text(&pdu.webTransport, line, 3072));
		CHECK(strncmp(line, "port=3388 host=- sha256=abab", 28) == 0);
		CHECK(strlen(line) == 24 + 64 + 1 + 64);
		CHECK(line[24 + 64] == ',');
		for (size_t cut = 1; cut < full; cut++)
		{
			Stream_ResetPosition(s);
			Stream_SetLength(s, full - cut);
			CHECK(!astats_read(s, &pdu));
		}

		/* a host, and the whole list of a year */
		(void)strcpy(wt->host, "rdp.example.org");
		wt->count = ASTATS_MAX_WT_HASHES;
		Stream_ResetPosition(s);
		CHECK(astats_write_webtransport(s, wt));
		Stream_SealLength(s);
		Stream_ResetPosition(s);
		CHECK(astats_read(s, &pdu) && (pdu.webTransport.count == ASTATS_MAX_WT_HASHES));
		CHECK(strcmp(pdu.webTransport.host, "rdp.example.org") == 0);
		CHECK(astats_webtransport_text(&pdu.webTransport, line, 3072));
		CHECK(strstr(line, " host=rdp.example.org sha256=") != nullptr);
		CHECK(!astats_webtransport_text(&pdu.webTransport, line, 200)); /* too small: refused */

		/* no port, no hash, too many: refused, by the writer and the reader */
		wt->count = 0;
		CHECK(!astats_write_webtransport(s, wt));
		wt->count = ASTATS_MAX_WT_HASHES + 1;
		CHECK(!astats_write_webtransport(s, wt));
		wt->count = 1;
		wt->port = 0;
		CHECK(!astats_write_webtransport(s, wt));
		{
			const BYTE tooMany[] = { 9, 0, 1, 0, 0x3c, 0x0d, ASTATS_MAX_WT_HASHES + 1 };
			const BYTE noPort[] = { 9, 0, 1, 0, 0, 0, 1 };
			wStream sbuffer = { 0 };
			CHECK(!astats_read(Stream_StaticConstInit(&sbuffer, tooMany, sizeof(tooMany)), &pdu));
			CHECK(!astats_read(Stream_StaticConstInit(&sbuffer, noPort, sizeof(noPort)), &pdu));
		}
		free(wt);
		free(line);
	}
	{
		/* CODEC_WISH: the form and the capability sets, whole or refused */
		ASTATS_CODEC_WISH wish = { 0 };
		wish.number = 7;
		wish.codec = ASTATS_CODEC_HEVC;
		wish.chroma = 444;
		wish.bitDepth = 10;
		wish.count = 2;
		wish.sets[0].version = 0x000B0500;
		wish.sets[0].flags = 0x2420;
		wish.sets[1].version = 0x00030000;
		wish.sets[1].flags = 0x42000000;
		Stream_ResetPosition(s);
		CHECK(astats_write_codec_wish(s, &wish));
		Stream_SealLength(s);
		const size_t full = Stream_Length(s);
		CHECK(full == 13 + 2 * 9);
		CHECK((Stream_Buffer(s)[0] == 11) && (Stream_Buffer(s)[1] == 0));
		Stream_ResetPosition(s);
		CHECK(astats_read(s, &pdu));
		CHECK((pdu.pduType == ASTATS_PDU_CODEC_WISH) && (pdu.wish.number == 7));
		CHECK((pdu.wish.codec == ASTATS_CODEC_HEVC) && (pdu.wish.chroma == 444));
		CHECK((pdu.wish.bitDepth == 10) && (pdu.wish.count == 2));
		CHECK((pdu.wish.sets[0].version == 0x000B0500) && (pdu.wish.sets[0].flags == 0x2420));
		CHECK(pdu.wish.sets[1].flags == 0x42000000);
		for (size_t cut = 1; cut < full - 4; cut++)
		{
			Stream_ResetPosition(s);
			Stream_SetLength(s, full - cut);
			CHECK(!astats_read(s, &pdu));
		}

		/* no number, no set, too many: refused, by the writer and the reader */
		wish.count = 0;
		CHECK(!astats_write_codec_wish(s, &wish));
		wish.count = ASTATS_MAX_CAPSETS + 1;
		CHECK(!astats_write_codec_wish(s, &wish));
		wish.count = 1;
		wish.number = 0;
		CHECK(!astats_write_codec_wish(s, &wish));
		{
			const BYTE none[] = { 11, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0 };
			const BYTE tooMany[] = { 11, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0, 0, ASTATS_MAX_CAPSETS + 1 };
			const BYTE tooShort[] = { 11, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 4, 1, 2, 3, 4 };
			/* a newer client's set, two bytes longer */
			const BYTE newer[] = { 11, 0,  1, 0, 1, 0, 0, 0, 0, 0, 0,    0,
				                   1,  10, 1, 0, 1, 0, 2, 0, 0, 0, 0xAA, 0xBB };
			wStream sbuffer = { 0 };
			CHECK(!astats_read(Stream_StaticConstInit(&sbuffer, none, sizeof(none)), &pdu));
			CHECK(!astats_read(Stream_StaticConstInit(&sbuffer, tooMany, sizeof(tooMany)), &pdu));
			CHECK(!astats_read(Stream_StaticConstInit(&sbuffer, tooShort, sizeof(tooShort)), &pdu));
			CHECK(astats_read(Stream_StaticConstInit(&sbuffer, newer, sizeof(newer)), &pdu));
			CHECK((pdu.wish.sets[0].version == 0x00010001) && (pdu.wish.sets[0].flags == 2));
		}

		/* CODEC_ANSWER, with a reason, a control character in it, and without one */
		Stream_ResetPosition(s);
		CHECK(astats_write_codec_answer(s, 7, ASTATS_CODEC_FAILED, 2, "no\nencoder"));
		Stream_SealLength(s);
		const size_t length = Stream_Length(s);
		Stream_ResetPosition(s);
		CHECK(astats_read(s, &pdu));
		CHECK((pdu.pduType == ASTATS_PDU_CODEC_ANSWER) && (pdu.answerNumber == 7));
		CHECK((pdu.answerResult == ASTATS_CODEC_FAILED) && (pdu.answerConfirms == 2));
		CHECK(strcmp(pdu.answerText, "no?encoder") == 0);
		for (size_t cut = 1; cut < length - 4; cut++)
		{
			Stream_ResetPosition(s);
			Stream_SetLength(s, length - cut);
			CHECK(!astats_read(s, &pdu));
		}
		Stream_ResetPosition(s);
		CHECK(astats_write_codec_answer(s, 0, ASTATS_CODEC_READY, 0, nullptr));
		Stream_SealLength(s);
		Stream_ResetPosition(s);
		CHECK(astats_read(s, &pdu) && (pdu.answerResult == ASTATS_CODEC_READY));
		CHECK((pdu.answerNumber == 0) && (pdu.answerText[0] == '\0'));
		CHECK(strcmp(astats_codec_result_text(ASTATS_CODEC_DONE), "done") == 0);
	}
	rc = 0;
fail:
	Stream_Free(s, TRUE);
	return rc;
}
