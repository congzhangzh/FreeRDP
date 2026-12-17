/* A stream keeps its size while the camera behind it changes: which of the new camera's modes it
 * captures with (camera_mode.c) */

#include <stdio.h>
#include <winpr/crt.h>

#include "../camera_mode.h"

#define MODE(w, h, fps) { CAM_MEDIA_FORMAT_NV12, (w), (h), (fps), 1, 1, 1, 0 }

static const CAM_MEDIA_TYPE_DESCRIPTION camera[] = { MODE(640, 480, 30), MODE(1280, 720, 15),
	                                                 MODE(1280, 720, 30), MODE(1440, 1080, 30),
	                                                 MODE(1920, 1080, 30) };

static BOOL picks(const char* what, size_t count, CAM_MEDIA_TYPE_DESCRIPTION wanted,
                  size_t expected)
{
	const size_t got = cam_mode_nearest(camera, count, &wanted);
	if (got == expected)
		return TRUE;
	(void)fprintf(stderr, "%s: mode %" PRIuz " instead of %" PRIuz "\n", what, got, expected);
	return FALSE;
}

int TestRdpecamMode(WINPR_ATTR_UNUSED int argc, WINPR_ATTR_UNUSED char* argv[])
{
	const size_t all = ARRAYSIZE(camera);
	const CAM_MEDIA_TYPE_DESCRIPTION same = MODE(1280, 720, 30);
	const CAM_MEDIA_TYPE_DESCRIPTION slow = MODE(1280, 720, 15);
	const CAM_MEDIA_TYPE_DESCRIPTION fast = MODE(1280, 720, 60);
	const CAM_MEDIA_TYPE_DESCRIPTION small = MODE(320, 240, 30);
	const CAM_MEDIA_TYPE_DESCRIPTION between = MODE(1600, 900, 30);
	const CAM_MEDIA_TYPE_DESCRIPTION large = MODE(3840, 2160, 30);
	const CAM_MEDIA_TYPE_DESCRIPTION odd = MODE(1000, 700, 30);
	const CAM_MEDIA_TYPE_DESCRIPTION zero = { CAM_MEDIA_FORMAT_NV12, 640, 480, 0, 0, 1, 1, 0 };

	if (!picks("the same mode", all, same, 2))
		return -1;
	if (!picks("the same size, its rate", all, slow, 1))
		return -1;
	if (!picks("the same size, the closest rate", all, fast, 2))
		return -1;
	if (!picks("the shape before the size", all, small, 0))
		return -1;
	if (!picks("a larger one of that shape", all, between, 4))
		return -1;
	if (!picks("none is large enough", all, large, 4))
		return -1;
	if (!picks("no such shape: the closest that covers it", all, odd, 1 + 1))
		return -1;
	if (!picks("a wanted rate of 0/0", all, zero, 0))
		return -1;
	if (!picks("one mode", 1, large, 0))
		return -1;
	if (!picks("no mode", 0, same, 0))
		return -1;
	return 0;
}
