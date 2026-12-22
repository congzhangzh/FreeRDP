#include <stdio.h>

#include "../usb/shadow_usb_hold.h"

static int check(const char* what, BOOL ok)
{
	if (!ok)
		(void)fprintf(stderr, "%s: failed\n", what);
	return ok ? 1 : 0;
}

int TestShadowUsbHold(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	int ok = 1;
	int a = 0; /* the sessions */
	int b = 0;
	int c = 0;
	wArrayList* holds = ArrayList_New(FALSE);
	if (!holds)
		return -1;

	/* the app comes back as b while a still has the stick */
	ok &= check("a takes", shadow_usb_hold_take(holds, &a, 0x0781, 0x5591));
	ok &= check("b waits", !shadow_usb_hold_take(holds, &b, 0x0781, 0x5591));
	ok &= check("c waits", !shadow_usb_hold_take(holds, &c, 0x0781, 0x5591));

	/* another vendor or product never waits; a session's own second stick doesn't either */
	ok &= check("other product", shadow_usb_hold_take(holds, &b, 0x0781, 0x5592));
	ok &= check("other vendor", shadow_usb_hold_take(holds, &b, 0x0782, 0x5591));
	ok &= check("a's second", shadow_usb_hold_take(holds, &a, 0x0781, 0x5591));

	/* who waits or holds another device drops nothing of a's */
	shadow_usb_hold_drop(holds, &b, 0x0781, 0x5591);
	ok &= check("not b's to drop", !shadow_usb_hold_take(holds, &b, 0x0781, 0x5591));

	/* only once both of a's are unplugged; then one of the waiting two gets it */
	shadow_usb_hold_drop(holds, &a, 0x0781, 0x5591);
	ok &= check("a has one more", !shadow_usb_hold_take(holds, &b, 0x0781, 0x5591));
	shadow_usb_hold_drop(holds, &a, 0x0781, 0x5591);
	ok &= check("b takes", shadow_usb_hold_take(holds, &b, 0x0781, 0x5591));
	ok &= check("c waits for b", !shadow_usb_hold_take(holds, &c, 0x0781, 0x5591));

	shadow_usb_hold_drop(holds, &b, 0x0781, 0x5591);
	shadow_usb_hold_drop(holds, &b, 0x0781, 0x5592);
	shadow_usb_hold_drop(holds, &b, 0x0782, 0x5591);
	ok &= check("all dropped", ArrayList_Count(holds) == 0);
	ArrayList_Free(holds);

	/* the words: nothing for 3 s, once, the end after a minute */
	ok &= check("quiet", shadow_usb_wait(2999, FALSE) == SHADOW_USB_WAIT_ON);
	ok &= check("told", shadow_usb_wait(3000, FALSE) == SHADOW_USB_WAIT_TELL);
	ok &= check("told once", shadow_usb_wait(3250, TRUE) == SHADOW_USB_WAIT_ON);
	ok &= check("still waits", shadow_usb_wait(59999, TRUE) == SHADOW_USB_WAIT_ON);
	ok &= check("ends", shadow_usb_wait(60000, TRUE) == SHADOW_USB_WAIT_END);

	return ok ? 0 : -1;
}
