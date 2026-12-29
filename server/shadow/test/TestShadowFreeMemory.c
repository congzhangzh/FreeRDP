#include <stdio.h>

#include <winpr/wtypes.h>
#include <winpr/string.h>
#include <winpr/cmdline.h>
#include <freerdp/server/shadow.h>

/* /free-memory-after as freerdp-shadow-cli has it (server/shadow/cli/shadow.c): minutes, seconds
 * with an s, 0 for never */
static COMMAND_LINE_ARGUMENT_A options[] = {
	{ "free-memory-after", COMMAND_LINE_VALUE_REQUIRED, "<minutes>", nullptr, nullptr, -1, nullptr,
	  "Free memory" },
	{ nullptr, 0, nullptr, nullptr, nullptr, -1, nullptr, nullptr }
};

/* A new server takes the option and has so many seconds then, or refuses it and stays at never */
WINPR_ATTR_NODISCARD
static BOOL expect(const char* option, BOOL accepted, UINT32 seconds)
{
	char* argv[] = { "freerdp-shadow-cli", (char*)option, nullptr };
	rdpShadowServer* server = shadow_server_new();
	if (!server)
		return FALSE;
	const int status = shadow_server_parse_command_line(server, option ? 2 : 1, argv, options);
	const UINT32 got = server->freeMemoryAfter;
	shadow_server_free(server);

	if (((status >= 0) == accepted) && (got == seconds))
		return TRUE;
	(void)fprintf(stderr, "%s: status %d, %" PRIu32 " s; expected it %s with %" PRIu32 " s\n",
	              option ? option : "no option", status, got, accepted ? "accepted" : "refused",
	              seconds);
	return FALSE;
}

int TestShadowFreeMemory(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	BOOL ok = expect(nullptr, TRUE, 0);
	ok = expect("/free-memory-after:0", TRUE, 0) && ok;
	ok = expect("/free-memory-after:10", TRUE, 600) && ok;
	ok = expect("/free-memory-after:10080", TRUE, 604800) && ok;
	ok = expect("/free-memory-after:5s", TRUE, 5) && ok;
	ok = expect("/free-memory-after:604800s", TRUE, 604800) && ok;

	const char* wrong[] = {
		"/free-memory-after",         "/free-memory-after:",
		"/free-memory-after:-1",      "/free-memory-after:+5",
		"/free-memory-after: 5",      "/free-memory-after:10081",
		"/free-memory-after:604801s", "/free-memory-after:s",
		"/free-memory-after:5m",      "/free-memory-after:1.5",
		"/free-memory-after:abc",     "/free-memory-after:99999999999999999999s"
	};
	for (size_t x = 0; x < ARRAYSIZE(wrong); x++)
		ok = expect(wrong[x], FALSE, 0) && ok;
	return ok ? 0 : -1;
}
