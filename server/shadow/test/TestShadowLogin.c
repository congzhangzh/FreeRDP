/* Who may log in (shadow_login_check): nobody but the account the server runs as. Whether that
 * account's password is right is PAM's to say, and is not asked here. */

#include <stdio.h>
#include <string.h>

#include <freerdp/server/shadow.h>

#define TEST(cond)                                                           \
	do                                                                       \
	{                                                                        \
		if (!(cond))                                                         \
		{                                                                    \
			(void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return -1;                                                       \
		}                                                                    \
	} while (0)

int TestShadowLogin(int argc, char* argv[])
{
	(void)argc;
	(void)argv;
	TEST(shadow_login_check(nullptr, "x") == -1);
	TEST(shadow_login_check("x", nullptr) == -1);
	TEST(shadow_login_check("", "") == -1);
	TEST(shadow_login_check("no-such-account-here", "x") == -1);
	return 0;
}
