#include <stdio.h>

#include <winpr/wtypes.h>
#include <winpr/cmdline.h>
#include <freerdp/config.h>
#include <freerdp/settings.h>
#include <freerdp/server/shadow.h>

/* The option as freerdp-shadow-cli has it (server/shadow/cli/shadow.c), see TestShadowGfxDefault.c
 */
static COMMAND_LINE_ARGUMENT_A options[] = {
	{ "multitransport", COMMAND_LINE_VALUE_BOOL, nullptr, BoolValueFalse, nullptr, -1, nullptr,
	  "Offer clients the UDP multitransport tunnel" },
	{ nullptr, 0, nullptr, nullptr, nullptr, -1, nullptr, nullptr }
};

/* A new server parses option (nullptr: none): these are the UDP transports it offers its clients */
WINPR_ATTR_NODISCARD
static BOOL expect(const char* what, const char* option, UINT32 flags)
{
	char* argv[] = { "freerdp-shadow-cli", (char*)option, nullptr };
	const int argc = option ? 2 : 1;

	rdpShadowServer* server = shadow_server_new();
	if (!server || !server->settings)
	{
		(void)fprintf(stderr, "%s: shadow_server_new failed\n", what);
		shadow_server_free(server);
		return FALSE;
	}
	const int status = shadow_server_parse_command_line(server, argc, argv, options);
	const UINT32 got = freerdp_settings_get_uint32(server->settings, FreeRDP_MultitransportFlags);
	shadow_server_free(server);
	if ((status < 0) || (got != flags))
	{
		(void)fprintf(stderr,
		              "%s: status %d, multitransport flags 0x%" PRIx32 ", expected 0x%" PRIx32 "\n",
		              what, status, got, flags);
		return FALSE;
	}
	return TRUE;
}

int TestShadowMultitransportDefault(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	/* off by default: a client waits for a tunnel it is offered, and nobody listens for it */
	BOOL ok = expect("default", nullptr, 0);
	ok = expect("-multitransport", "-multitransport", 0) && ok;
#if defined(WITH_RDPEUDP_SERVER)
	ok = expect("/multitransport", "/multitransport",
	            TRANSPORT_TYPE_UDP_FECR | SOFTSYNC_TCP_TO_UDP) &&
	     ok;
#endif
	return ok ? 0 : -1;
}
