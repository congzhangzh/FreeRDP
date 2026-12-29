/* The system takes the hardware decoder away (iOS, from an app in the background): the stream stays
 * with that decoder and goes on from the next key picture, h264.c */
#include <stdio.h>

#include <winpr/wtypes.h>
#include <winpr/crt.h>
#include <winpr/wlog.h>

#include <freerdp/codec/color.h>
#include <freerdp/codec/h264.h>
#include "../h264.h"

/* what the decoder answers to the next calls */
static const int* s_answers = nullptr;
static size_t s_calls = 0;

#define TAKEN (-2)

WINPR_ATTR_NODISCARD
static int fake_decompress(H264_CONTEXT* h264, WINPR_ATTR_UNUSED const BYTE* data,
                           WINPR_ATTR_UNUSED UINT32 size)
{
	const int answer = s_answers[s_calls++];
	h264->decoderTaken = (answer == TAKEN);
	return (answer < 0) ? -1 : 0;
}

static const H264_CONTEXT_SUBSYSTEM s_fake = { .name = "fake", .Decompress = fake_decompress };

/* One picture: so many decodes, does it ask the server for a key picture, and the stream is still
 * with the same decoder */
WINPR_ATTR_NODISCARD
static BOOL picture(H264_CONTEXT* h264, const char* what, BOOL key, const int* answers,
                    size_t calls, BOOL asks)
{
	static const BYTE keyPicture[] = { 0, 0, 0, 1, 0x65, 0x88, 0x84, 0 };
	static const BYTE otherPicture[] = { 0, 0, 0, 1, 0x41, 0x9a, 0x02, 0 };
	const RECTANGLE_16 rect = { 0, 0, 64, 64 };
	static BYTE dst[64 * 64 * 4] = { 0 };

	s_answers = answers;
	s_calls = 0;
	const INT32 rc = avc420_decompress(h264, key ? keyPicture : otherPicture,
	                                   key ? sizeof(keyPicture) : sizeof(otherPicture), dst,
	                                   PIXEL_FORMAT_BGRX32, 64 * 4, 64, 64, &rect, 1);
	const BOOL asked = h264->lastDecode.fellBack && !h264->lastDecode.keyFrame;
	if ((rc >= 0) && (s_calls == calls) && (asked == asks) && (h264->subsystem == &s_fake))
		return TRUE;
	(void)fprintf(stderr,
	              "%s: rc %" PRId32 ", %" PRIuz " decodes (expected %" PRIuz
	              "), asks %d (expected %d), the same decoder %d\n",
	              what, rc, s_calls, calls, asked, asks, h264->subsystem == &s_fake);
	return FALSE;
}

int TestFreeRDPCodecDecoderTaken(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	/* a bare context: no decoder of this build is needed */
	H264_CONTEXT context = { .log = WLog_Get("test"), .subsystem = &s_fake };
	H264_CONTEXT* h264 = &context;
	BOOL ok = TRUE;

	const int good[] = { 0 };
	const int taken[] = { TAKEN, TAKEN };
	const int again[] = { TAKEN, 0 };

	/* back from the background: the key picture opens a new decoder, nothing is lost */
	ok = picture(h264, "a key picture, good", TRUE, good, 1, FALSE) && ok;
	ok = picture(h264, "taken, a key picture", TRUE, again, 2, FALSE) && ok;
	ok = picture(h264, "the picture after it", FALSE, good, 1, FALSE) && ok;

	/* taken between two pictures: more than the failures in a row that end a decoder's life */
	ok = picture(h264, "taken, another picture", FALSE, taken, 1, TRUE) && ok;
	for (size_t x = 0; x < 5; x++)
		ok = picture(h264, "waits for the key picture", FALSE, good, 0, FALSE) && ok;
	ok = picture(h264, "the key picture", TRUE, good, 1, FALSE) && ok;

	/* still in the background: the key picture fails twice, the next picture asks for another */
	ok = picture(h264, "a key picture in the background", TRUE, taken, 2, FALSE) && ok;
	ok = picture(h264, "the picture after it asks", FALSE, good, 0, TRUE) && ok;
	ok = picture(h264, "asked once", FALSE, good, 0, FALSE) && ok;
	ok = picture(h264, "the answer", TRUE, good, 1, FALSE) && ok;
	ok = picture(h264, "goes on", FALSE, good, 1, FALSE) && ok;

	return ok ? 0 : -1;
}
