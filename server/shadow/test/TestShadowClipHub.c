#include <stdio.h>

#include <winpr/wtypes.h>

#include "../Win/win_shadow_cliprdr_hub.h"

static BOOL expect(const char* source, BOOL expected)
{
	if (win_shadow_clip_from_hub(source) == expected)
		return TRUE;
	(void)fprintf(stderr, "%s: expected %s\n", source ? source : "(none)",
	              expected ? "a hub's caller" : "no hub's caller");
	return FALSE;
}

int TestShadowClipHub(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	BOOL ok = TRUE;

	/* the helper of a session hub: the clipboard is another computer's */
	ok &= expect("127.77.0.1", TRUE);
	ok &= expect("127.77.255.254", TRUE);

	/* an app on this computer, and everybody else: as without a hub */
	ok &= expect("127.0.0.1", FALSE);
	ok &= expect("127.7.7.1", FALSE);
	ok &= expect("127.0.77.1", FALSE);
	ok &= expect("127.770.0.1", FALSE);
	ok &= expect("::1", FALSE);
	ok &= expect("::ffff:127.77.0.1", FALSE);
	ok &= expect("192.0.2.77", FALSE);
	ok &= expect("", FALSE);
	ok &= expect(nullptr, FALSE);

	return ok ? 0 : -1;
}
