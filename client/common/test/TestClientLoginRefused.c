/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Which failed logins are tried again, and which ended connections are followed by a new one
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

#include <winpr/crt.h>

#include <freerdp/freerdp.h>
#include <freerdp/client.h>
#include <freerdp/transport_io.h>

#define TRIES 5

/* what each login ends with: a last error, and what the server said before it */
static UINT32 s_error = 0;
static UINT32 s_info = 0;
static size_t s_logins = 0;

static int login_fails(rdpContext* context, WINPR_ATTR_UNUSED rdpSettings* settings,
                       WINPR_ATTR_UNUSED const char* hostname, WINPR_ATTR_UNUSED int port,
                       WINPR_ATTR_UNUSED DWORD timeout)
{
	s_logins++;
	if (s_info != 0)
		freerdp_set_error_info(context->rdp, s_info);
	freerdp_set_last_error_log(context, s_error);
	return -1;
}

static SSIZE_T at_once(WINPR_ATTR_UNUSED freerdp* instance, WINPR_ATTR_UNUSED const char* what,
                       WINPR_ATTR_UNUSED size_t current, WINPR_ATTR_UNUSED void* userarg)
{
	return (s_logins < TRIES) ? 0 : -1;
}

static rdpContext* client_new(BOOL enabled)
{
	RDP_CLIENT_ENTRY_POINTS entry = WINPR_C_ARRAY_INIT;
	entry.Size = sizeof(RDP_CLIENT_ENTRY_POINTS);
	entry.Version = RDP_CLIENT_INTERFACE_VERSION;
	entry.ContextSize = sizeof(rdpClientContext);
	rdpContext* context = freerdp_client_context_new(&entry);
	if (!context)
		return nullptr;
	context->instance->RetryDialog = at_once;

	const rdpTransportIo* io = freerdp_get_io_callbacks(context);
	rdpTransportIo mine = WINPR_C_ARRAY_INIT;
	if (io)
		mine = *io;
	mine.TCPConnect = login_fails;
	if (!io || !freerdp_set_io_callbacks(context, &mine) ||
	    !freerdp_settings_set_string(context->settings, FreeRDP_ServerHostname, "127.0.0.1") ||
	    !freerdp_settings_set_bool(context->settings, FreeRDP_AutoReconnectionEnabled, enabled))
	{
		freerdp_client_context_free(context);
		return nullptr;
	}
	s_logins = 0;
	return context;
}

/* The line broke, and each login after it ends like this. Refused: one, not one more. */
static BOOL test_login(UINT32 error, UINT32 info, size_t logins, CLIENT_LOGIN_RESULT expected)
{
	BOOL rc = FALSE;
	rdpContext* context = client_new(TRUE);
	if (!context)
		return FALSE;
	s_error = error;
	s_info = info;
	freerdp_set_last_error_log(context, FREERDP_ERROR_CONNECT_TRANSPORT_FAILED);

	if (!client_auto_reconnect_allowed(context->instance) ||
	    client_auto_reconnect(context->instance))
		goto fail;
	const CLIENT_LOGIN_RESULT result = client_auto_reconnect_result(context->instance);
	rc = (s_logins == logins) && (result == expected);
	if (!rc)
		(void)fprintf(stderr, "%s, the server said %s: %" PRIuz " logins, result %d\n",
		              freerdp_get_last_error_name(error), freerdp_get_error_info_name(info),
		              s_logins, (int)result);
fail:
	freerdp_client_context_free(context);
	return rc;
}

/* A connection ended: what the server said, the last error, what the settings say */
static BOOL test_end(UINT32 info, UINT32 error, BOOL enabled, BOOL allowed)
{
	rdpContext* context = client_new(enabled);
	if (!context)
		return FALSE;
	if (info != 0)
		freerdp_set_error_info(context->rdp, info);
	freerdp_set_last_error_log(context, error);
	const BOOL rc = (client_auto_reconnect_allowed(context->instance) == allowed);
	if (!rc)
		(void)fprintf(stderr, "ended with %s, %s: want a new one: %d\n",
		              freerdp_get_error_info_name(info), freerdp_get_last_error_name(error),
		              allowed);
	freerdp_client_context_free(context);
	return rc && (s_logins == 0);
}

int TestClientLoginRefused(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	/* the password or the account */
	static const UINT32 refused[] = { FREERDP_ERROR_CONNECT_LOGON_FAILURE,
		                              FREERDP_ERROR_CONNECT_WRONG_PASSWORD,
		                              FREERDP_ERROR_CONNECT_ACCESS_DENIED,
		                              FREERDP_ERROR_CONNECT_CLIENT_REVOKED,
		                              FREERDP_ERROR_CONNECT_ACCOUNT_RESTRICTION,
		                              FREERDP_ERROR_CONNECT_ACCOUNT_LOCKED_OUT,
		                              FREERDP_ERROR_CONNECT_ACCOUNT_EXPIRED,
		                              FREERDP_ERROR_CONNECT_ACCOUNT_DISABLED,
		                              FREERDP_ERROR_CONNECT_LOGON_TYPE_NOT_GRANTED,
		                              FREERDP_ERROR_CONNECT_NO_OR_MISSING_CREDENTIALS,
		                              FREERDP_ERROR_CONNECT_PASSWORD_EXPIRED,
		                              FREERDP_ERROR_CONNECT_PASSWORD_CERTAINLY_EXPIRED,
		                              FREERDP_ERROR_CONNECT_PASSWORD_MUST_CHANGE,
		                              FREERDP_ERROR_INSUFFICIENT_PRIVILEGES };
	for (size_t x = 0; x < ARRAYSIZE(refused); x++)
	{
		if (!test_login(refused[x], 0, 1, CLIENT_LOGIN_REFUSED) ||
		    !test_end(0, refused[x], TRUE, FALSE))
			return -1;
	}

	/* said by the server in the session, as FreeRDP's own does; the connection then ends with an
	 * error of its own, or with none */
	static const UINT32 said[] = { ERRINFO_SERVER_INSUFFICIENT_PRIVILEGES,
		                           ERRINFO_SERVER_FRESH_CREDENTIALS_REQUIRED };
	for (size_t x = 0; x < ARRAYSIZE(said); x++)
	{
		if (!test_login(MAKE_FREERDP_ERROR(ERRINFO, said[x]), said[x], 1, CLIENT_LOGIN_REFUSED) ||
		    !test_login(FREERDP_ERROR_CONNECT_TRANSPORT_FAILED, said[x], 1, CLIENT_LOGIN_REFUSED) ||
		    !test_end(said[x], MAKE_FREERDP_ERROR(ERRINFO, said[x]), TRUE, FALSE))
			return -1;
	}

	/* the network, or a server that is not ready: tried again */
	static const UINT32 failed[] = { FREERDP_ERROR_CONNECT_FAILED,
		                             FREERDP_ERROR_CONNECT_TRANSPORT_FAILED,
		                             FREERDP_ERROR_TLS_CONNECT_FAILED,
		                             FREERDP_ERROR_DNS_NAME_NOT_FOUND,
		                             FREERDP_ERROR_CONNECT_ACTIVATION_TIMEOUT,
		                             FREERDP_ERROR_CONNECT_TARGET_BOOTING };
	for (size_t x = 0; x < ARRAYSIZE(failed); x++)
	{
		if (!test_login(failed[x], 0, TRIES, CLIENT_LOGIN_FAILED) ||
		    !test_end(0, failed[x], TRUE, TRUE))
			return -1;
	}

	/* a line that broke during the login, or a refusal without a name: a few times */
	if (!test_login(FREERDP_ERROR_AUTHENTICATION_FAILED, 0, 3, CLIENT_LOGIN_AUTH_FAILED) ||
	    !test_end(0, FREERDP_ERROR_AUTHENTICATION_FAILED, TRUE, TRUE))
		return -1;

	/* the user, and what would only come again */
	static const UINT32 useless[] = { FREERDP_ERROR_CONNECT_CANCELLED,
		                              FREERDP_ERROR_CONNECT_GFX_CODEC_STRICT,
		                              FREERDP_ERROR_CONNECT_NO_SAFE_ENCRYPTION };
	for (size_t x = 0; x < ARRAYSIZE(useless); x++)
	{
		if (!test_login(useless[x], 0, 1, CLIENT_LOGIN_REFUSED) ||
		    !test_end(0, useless[x], TRUE, FALSE))
			return -1;
	}

	/* somebody wanted the end: another login took over, logged off, ended by an administrator */
	static const UINT32 wanted[] = { ERRINFO_DISCONNECTED_BY_OTHER_CONNECTION,
		                             ERRINFO_LOGOFF_BY_USER, ERRINFO_RPC_INITIATED_DISCONNECT,
		                             ERRINFO_RPC_INITIATED_LOGOFF, ERRINFO_IDLE_TIMEOUT };
	for (size_t x = 0; x < ARRAYSIZE(wanted); x++)
	{
		if (!test_end(wanted[x], MAKE_FREERDP_ERROR(ERRINFO, wanted[x]), TRUE, FALSE))
			return -1;
	}
	/* nobody did, and nobody asked for a new one */
	if (!test_end(ERRINFO_GRAPHICS_SUBSYSTEM_FAILED, 0, TRUE, TRUE) ||
	    !test_end(0, 0, TRUE, TRUE) || !test_end(0, 0, FALSE, FALSE))
		return -1;
	return 0;
}
