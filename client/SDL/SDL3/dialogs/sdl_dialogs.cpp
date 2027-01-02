/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client helper dialogs
 *
 * Copyright 2023 Armin Novak <armin.novak@thincast.com>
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

#include <vector>
#include <string>
#include <cassert>

#include <freerdp/log.h>
#include <freerdp/utils/passphrase.h>
#include <freerdp/utils/smartcardlogon.h>

#include <SDL3/SDL.h>

#include "../sdl_context.hpp"
#include "../sdl_events_of.hpp"
#include "../sdl_cert_name.hpp"
#include "../sdl_not_asked.hpp"
#include "sdl_dialogs.hpp"
#include "sdl_input_widget_pair.hpp"
#include "sdl_input_widget_pair_list.hpp"
#include "sdl_select.hpp"
#include "sdl_select_list.hpp"
#include "sdl_connection_dialog.hpp"

enum
{
	SHOW_DIALOG_ACCEPT_REJECT = 1,
	SHOW_DIALOG_TIMED_ACCEPT = 2
};

static const char* type_str_for_flags(UINT32 flags)
{
	const char* type = "RDP-Server";

	if (flags & VERIFY_CERT_FLAG_GATEWAY)
		type = "RDP-Gateway";

	if (flags & VERIFY_CERT_FLAG_REDIRECT)
		type = "RDP-Redirect";
	return type;
}

static BOOL sdl_wait_for_result(rdpContext* context, Uint32 type, SDL_Event* result)
{
	const SDL_Event empty = {};

	WINPR_ASSERT(context);
	WINPR_ASSERT(result);

	while (!freerdp_shall_disconnect_context(context))
	{
		*result = empty;
		const int rc = SDL_PeepEvents(result, 1, SDL_GETEVENT, type, type);
		if (rc > 0)
		{
			/* several sessions at once: another one's answer is for its own thread */
			const auto from = sdl::events::ownerOf(*result);
			if ((from == sdl::events::seen) || (from == sdl::events::owner()))
				return TRUE;
			if (SDL_PeepEvents(result, 1, SDL_ADDEVENT, type, type) != 1)
				return FALSE;
		}
		Sleep(1);
	}
	return FALSE;
}

static int sdl_show_dialog(rdpContext* context, const char* title, const char* message,
                           Sint32 flags)
{
	SDL_Event event = {};

	if (!sdl_push_user_event(SDL_EVENT_USER_SHOW_DIALOG, title, message, flags))
		return 0;

	if (!sdl_wait_for_result(context, SDL_EVENT_USER_SHOW_RESULT, &event))
		return 0;

	return event.user.code;
}

BOOL sdl_authenticate_ex(freerdp* instance, char** username, char** password, char** domain,
                         rdp_auth_reason reason)
{
	SDL_Event event = {};
	BOOL res = FALSE;

	const char* target = freerdp_settings_get_server_name(instance->context->settings);
	switch (reason)
	{
		case AUTH_RDSTLS:
		case AUTH_NLA:
			break;

		case AUTH_TLS:
		case AUTH_RDP:
		case AUTH_SMARTCARD_PIN: /* in this case password is pin code */
		case AUTH_FIDO_PIN:
			if ((*username) && (*password))
				return TRUE;
			break;
		case GW_AUTH_HTTP:
		case GW_AUTH_RDG:
		case GW_AUTH_RPC:
			target =
			    freerdp_settings_get_string(instance->context->settings, FreeRDP_GatewayHostname);
			break;
		default:
			break;
	}

	char* title = nullptr;
	size_t titlesize = 0;
	winpr_asprintf(&title, &titlesize, "Credentials required for %s", target);

	CStringPtr guard(title, free);
	char* u = nullptr;
	char* d = nullptr;
	char* p = nullptr;

	assert(username);
	assert(domain);
	assert(password);

	u = *username;
	d = *domain;
	p = *password;

	auto sdl = get_context(instance);
	if (!p && !sdl->credentialsRead())
	{
		std::string line;
		line.reserve(1024);

		const BOOL fromStdin =
		    freerdp_settings_get_bool(instance->context->settings, FreeRDP_CredentialsFromStdin);
		auto env =
		    freerdp_passphrase_from_env(instance->context, title, line.data(), line.capacity());
		if (!env && fromStdin)
			env = freerdp_passphrase_read(instance->context, title, line.data(), line.capacity(),
			                              fromStdin);
		if (env)
			p = _strdup(env);

		*password = p;
		if (p)
		{
			sdl->setCredentialsRead();
			if (u)
				return TRUE;
		}
	}

	if (!sdl_push_user_event(SDL_EVENT_USER_AUTH_DIALOG, title, u, d, p, reason))
		return res;

	if (!sdl_wait_for_result(instance->context, SDL_EVENT_USER_AUTH_RESULT, &event))
		return res;

	auto arg = reinterpret_cast<SDL_UserAuthArg*>(event.padding);

	res = arg->result > 0;

	free(*username);
	free(*domain);
	free(*password);
	*username = arg->user;
	*domain = arg->domain;
	*password = arg->password;

	return res;
}

BOOL sdl_choose_smartcard(freerdp* instance, SmartcardCertInfo** cert_list, DWORD count,
                          DWORD* choice, BOOL gateway)
{
	BOOL res = FALSE;

	WINPR_ASSERT(instance);
	WINPR_ASSERT(cert_list);
	WINPR_ASSERT(choice);

	std::vector<std::string> strlist;
	std::vector<const char*> list;
	for (DWORD i = 0; i < count; i++)
	{
		const SmartcardCertInfo* cert = cert_list[i];
		char* reader = ConvertWCharToUtf8Alloc(cert->reader, nullptr);
		char* container_name = ConvertWCharToUtf8Alloc(cert->containerName, nullptr);

		char* msg = nullptr;
		size_t len = 0;

		winpr_asprintf(&msg, &len,
		               "%s\n\tReader: %s\n\tUser: %s@%s\n\tSubject: %s\n\tIssuer: %s\n\tUPN: %s",
		               container_name, reader, cert->userHint, cert->domainHint, cert->subject,
		               cert->issuer, cert->upn);

		strlist.emplace_back(msg);
		free(msg);
		free(reader);
		free(container_name);

		auto& m = strlist.back();
		list.push_back(m.c_str());
	}

	SDL_Event event = {};
	const char* title = "Select a logon smartcard certificate";
	if (gateway)
		title = "Select a gateway logon smartcard certificate";
	if (!sdl_push_user_event(SDL_EVENT_USER_SCARD_DIALOG, title, list.data(), count))
		return res;

	if (!sdl_wait_for_result(instance->context, SDL_EVENT_USER_SCARD_RESULT, &event))
		return res;

	res = (event.user.code >= 0);
	*choice = static_cast<DWORD>(event.user.code);

	return res;
}

SSIZE_T sdl_retry_dialog(freerdp* instance, const char* what, size_t current,
                         [[maybe_unused]] void* userarg)
{
	WINPR_ASSERT(instance);
	WINPR_ASSERT(instance->context);
	WINPR_ASSERT(what);

	auto sdl = get_context(instance->context);
	if (sdl->notAsked() != sdl::not_asked::Question::None)
	{
		/* the next try could not show it either */
		WLog_Print(sdl->getWLog(), WLOG_ERROR,
		           "a question for the user could not be shown: not connecting again");
		return -1;
	}
	if ((strcmp(what, "connection") == 0) && sdl->loginCertDeclined())
	{
		/* the user said no: the next try would only ask the same question again. The library
		 * reports a failed TLS connection there, which is tried again */
		WLog_Print(sdl->getWLog(), WLOG_INFO, "the certificate was declined: not connecting again");
		return -1;
	}

	auto settings = instance->context->settings;
	const BOOL enabled = freerdp_settings_get_bool(settings, FreeRDP_AutoReconnectionEnabled);
	const size_t delay = client_common_retry_delay(settings, what, current);

	sdl->getDialog().setTitle("Retry connection to %s",
	                          freerdp_settings_get_server_name(instance->context->settings));

	if ((strcmp(what, "arm-transport") != 0) && (strcmp(what, "connection") != 0))
	{
		sdl->getDialog().showError("Unknown module %s, aborting", what);
		return -1;
	}

	if (current == 0)
	{
		if (strcmp(what, "arm-transport") == 0)
			sdl->getDialog().showWarn("[%s] Starting your VM. It may take up to 5 minutes", what);
	}

	if (!enabled)
	{
		sdl->getDialog().showError(
		    "Automatic reconnection disabled, terminating. Try to connect again later");
		return -1;
	}

	const size_t max = client_common_retry_max(settings, what);
	if ((max > 0) && (current >= max)) /* 0: unlimited */
	{
		sdl->getDialog().showError(
		    "[%s] retries exceeded. Your VM failed to start. Try again later or contact your "
		    "tech support for help if this keeps happening.",
		    what);
		return -1;
	}

	if (strcmp(what, "connection") == 0)
	{
		if (max > 0)
			sdl->getDialog().showInfo("The connection was lost: connecting again (try %" PRIuz
			                          " of %" PRIuz ")",
			                          current + 1, max);
		else
			sdl->getDialog().showInfo("The connection was lost: connecting again (try %" PRIuz ")",
			                          current + 1);
	}
	else if (max == 0)
		sdl->getDialog().showInfo("[%s] retry %" PRIuz ", delaying %" PRIuz
		                          "ms before next attempt",
		                          what, current + 1, delay);
	else
		sdl->getDialog().showInfo("[%s] retry %" PRIuz "/%" PRIuz ", delaying %" PRIuz
		                          "ms before next attempt",
		                          what, current + 1, max, delay);
	return WINPR_ASSERTING_INT_CAST(ssize_t, delay);
}

BOOL sdl_present_gateway_message(freerdp* instance, [[maybe_unused]] UINT32 type,
                                 BOOL isDisplayMandatory, BOOL isConsentMandatory, size_t length,
                                 const WCHAR* wmessage)
{
	if (!isDisplayMandatory)
		return TRUE;

	char* title = nullptr;
	size_t len = 0;
	winpr_asprintf(&title, &len, "[gateway]");

	Sint32 flags = 0;
	if (isConsentMandatory)
		flags = SHOW_DIALOG_ACCEPT_REJECT;
	else if (isDisplayMandatory)
		flags = SHOW_DIALOG_TIMED_ACCEPT;
	char* message = ConvertWCharNToUtf8Alloc(wmessage, length / sizeof(WCHAR), nullptr);

	const int rc = sdl_show_dialog(instance->context, title, message, flags);
	free(title);
	free(message);
	get_context(instance->context)
	    ->setNotAsked((rc == sdl::not_asked::NOT_ASKED) ? sdl::not_asked::Question::Gateway
	                                                    : sdl::not_asked::Question::None);
	return rc > 0;
}

int sdl_logon_error_info(freerdp* instance, UINT32 data, UINT32 type)
{
	if (!instance || !instance->context)
		return -1;

	/* ignore LOGON_MSG_SESSION_CONTINUE message */
	switch (type)
	{
		case LOGON_MSG_SESSION_CONTINUE:
			return 0;
		default:
			break;
	}

	const char* str_data = freerdp_get_logon_error_info_data(data);
	const char* str_type = freerdp_get_logon_error_info_type(type);
	/* The server shows its own logon UI: show the desktop, a local dialog would block it. */
	auto sdl = get_context(instance);
	sdl->getRailChannelContext().noteLogonPrompt();
	WLog_Print(sdl->getWLog(), WLOG_INFO, "Logon Error Info %s [%s]", str_data, str_type);
	return 1;
}

#if defined(SDL_PLATFORM_LINUX) || defined(SDL_PLATFORM_FREEBSD) || \
    defined(SDL_PLATFORM_OPENBSD) || defined(SDL_PLATFORM_NETBSD)
/* SDL's message box would need another program here (sdl_not_asked.hpp) */
#define OWN_CERT_BOX
#endif

static DWORD sdl_show_ceritifcate_dialog(rdpContext* context, const char* title,
                                         const char* message, sdl::not_asked::Question question)
{
#if defined(OWN_CERT_BOX)
	auto own = get_context(context);
	const auto result = own->certBox().ask(
	    title, message, question == sdl::not_asked::Question::ChangedCertificate,
	    [context]() { return freerdp_shall_disconnect_context(context) != FALSE; });
	own->setNotAsked((result == sdl::Questions::Result::NotAsked) ? question
	                                                              : sdl::not_asked::Question::None);
	own->setLoginCertDeclined(result == sdl::Questions::Result::Declined);
	return sdl::Questions::accepts(result);
#else
	if (!sdl_push_user_event(SDL_EVENT_USER_CERT_DIALOG, title, message))
		return 0;

	SDL_Event event = {};
	if (!sdl_wait_for_result(context, SDL_EVENT_USER_CERT_RESULT, &event))
		return 0;
	auto sdl = get_context(context);
	const bool notAsked = event.user.code == sdl::not_asked::NOT_ASKED;
	sdl->setNotAsked(notAsked ? question : sdl::not_asked::Question::None);
	sdl->setLoginCertDeclined(event.user.code == 0);
	/* anything but an answer that accepts is 0: no connection */
	return (event.user.code > 0) ? static_cast<DWORD>(event.user.code) : 0;
#endif
}

static char* sdl_pem_cert(const char* pem)
{
	rdpCertificate* cert = freerdp_certificate_new_from_pem(pem);
	if (!cert)
		return nullptr;

	char* fp = freerdp_certificate_get_fingerprint(cert);
	char* start = freerdp_certificate_get_validity(cert, TRUE);
	char* end = freerdp_certificate_get_validity(cert, FALSE);
	freerdp_certificate_free(cert);

	char* str = nullptr;
	size_t slen = 0;
	winpr_asprintf(&str, &slen,
	               "Valid from:  %s\n"
	               "Valid to:    %s\n"
	               "Thumbprint:  %s\n",
	               start, end, fp);
	free(fp);
	free(start);
	free(end);
	return str;
}

static std::string asked_about(const freerdp* instance, const char* host, UINT16 port)
{
	const char* title =
	    freerdp_settings_get_string(instance->context->settings, FreeRDP_WindowTitle);
	return sdl::cert_name::server(title, host, port);
}

DWORD sdl_verify_changed_certificate_ex(freerdp* instance, const char* host, UINT16 port,
                                        const char* common_name, const char* subject,
                                        const char* issuer, const char* new_fingerprint,
                                        const char* old_subject, const char* old_issuer,
                                        const char* old_fingerprint, DWORD flags)
{
	using sdl::cert_name::line;
	const char* type = type_str_for_flags(flags);

	WINPR_ASSERT(instance);
	WINPR_ASSERT(instance->context);
	WINPR_ASSERT(instance->context->settings);

	/* Newer versions of FreeRDP allow exposing the whole PEM by setting
	 * FreeRDP_CertificateCallbackPreferPEM to TRUE
	 */
	char* new_fp_str = nullptr;
	size_t len = 0;
	if (flags & VERIFY_CERT_FLAG_FP_IS_PEM)
		new_fp_str = sdl_pem_cert(new_fingerprint);
	else
		winpr_asprintf(&new_fp_str, &len, "Thumbprint:  %s\n", new_fingerprint);

	/* Newer versions of FreeRDP allow exposing the whole PEM by setting
	 * FreeRDP_CertificateCallbackPreferPEM to TRUE
	 */
	char* old_fp_str = nullptr;
	size_t olen = 0;
	if (flags & VERIFY_CERT_FLAG_FP_IS_PEM)
		old_fp_str = sdl_pem_cert(old_fingerprint);
	else
		winpr_asprintf(&old_fp_str, &olen, "Thumbprint:  %s\n", old_fingerprint);

	const char* collission_str = "";
	if (flags & VERIFY_CERT_FLAG_MATCH_LEGACY_SHA1)
	{
		collission_str =
		    "A matching entry with legacy SHA1 was found in local known_hosts2 store.\n"
		    "If you just upgraded from a FreeRDP version before 2.0 this is expected.\n"
		    "The hashing algorithm has been upgraded from SHA1 to SHA256.\n"
		    "All manually accepted certificates must be reconfirmed!\n"
		    "\n";
	}

	/* the own box says it in its first lines, and stays low: Stop is above it */
#if defined(OWN_CERT_BOX)
	const char* what_it_means = "";
#else
	const char* what_it_means =
	    "The above X.509 certificate does not match the certificate used for previous "
	    "connections.\n"
	    "This may indicate that the certificate has been tampered with.\n"
	    "Please contact the administrator of the RDP server and clarify.\n";
#endif

	char* title = nullptr;
	size_t tlen = 0;
	winpr_asprintf(&title, &tlen, "Certificate for %s:%" PRIu16 " (%s) has changed", host, port,
	               type);

	char* message = nullptr;
	size_t mlen = 0;
	winpr_asprintf(&message, &mlen,
	               "Server:      %s\n\n"
	               "New Certificate details:\n"
	               "Common Name: %s\n"
	               "Subject:     %s\n"
	               "Issuer:      %s\n"
	               "%s\n"
	               "Old Certificate details:\n"
	               "Subject:     %s\n"
	               "Issuer:      %s\n"
	               "%s\n"
	               "%s\n"
	               "%s",
	               asked_about(instance, host, port).c_str(), line(common_name).c_str(),
	               line(subject).c_str(), line(issuer).c_str(), new_fp_str,
	               line(old_subject).c_str(), line(old_issuer).c_str(), old_fp_str, collission_str,
	               what_it_means);

	const DWORD rc = sdl_show_ceritifcate_dialog(instance->context, title, message,
	                                             sdl::not_asked::Question::ChangedCertificate);
	free(title);
	free(message);
	free(new_fp_str);
	free(old_fp_str);

	return rc;
}

DWORD sdl_verify_certificate_ex(freerdp* instance, const char* host, UINT16 port,
                                const char* common_name, const char* subject, const char* issuer,
                                const char* fingerprint, DWORD flags)
{
	using sdl::cert_name::line;
	const char* type = type_str_for_flags(flags);

	/* Newer versions of FreeRDP allow exposing the whole PEM by setting
	 * FreeRDP_CertificateCallbackPreferPEM to TRUE
	 */
	char* fp_str = nullptr;
	size_t len = 0;
	if (flags & VERIFY_CERT_FLAG_FP_IS_PEM)
		fp_str = sdl_pem_cert(fingerprint);
	else
		winpr_asprintf(&fp_str, &len, "Thumbprint:  %s\n", fingerprint);

	char* title = nullptr;
	size_t tlen = 0;
	winpr_asprintf(&title, &tlen, "New certificate for %s:%" PRIu16 " (%s)", host, port, type);

	char* message = nullptr;
	size_t mlen = 0;
	winpr_asprintf(
	    &message, &mlen,
	    "Server:      %s\n\n"
	    "Common Name: %s\n"
	    "Subject:     %s\n"
	    "Issuer:      %s\n"
	    "%s\n"
	    "The above X.509 certificate could not be verified, possibly because you do not have\n"
	    "the CA certificate in your certificate store, or the certificate has expired.\n"
	    "Please look at the OpenSSL documentation on how to add a private CA to the store.\n",
	    asked_about(instance, host, port).c_str(), line(common_name).c_str(), line(subject).c_str(),
	    line(issuer).c_str(), fp_str);

	const DWORD rc = sdl_show_ceritifcate_dialog(instance->context, title, message,
	                                             sdl::not_asked::Question::NewCertificate);
	free(fp_str);
	free(title);
	free(message);
	return rc;
}

BOOL sdl_cert_dialog_show(const char* title, const char* message)
{
	enum
	{
		BUTTONID_CERT_ACCEPT_PERMANENT = 23,
		BUTTONID_CERT_ACCEPT_TEMPORARY = 24,
		BUTTONID_CERT_DENY = 25
	};
	/* Enter never trusts a certificate nobody looked at: it cancels, as Escape does */
#if defined(SDL_PLATFORM_MACOS)
	/* SDL gives a button one key there: Escape stays, Enter presses nothing */
	constexpr SDL_MessageBoxButtonFlags cancel = SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT;
#else
	constexpr SDL_MessageBoxButtonFlags cancel =
	    SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT | SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT;
#endif
	const SDL_MessageBoxButtonData buttons[] = { { 0, BUTTONID_CERT_ACCEPT_PERMANENT, "permanent" },
		                                         { 0, BUTTONID_CERT_ACCEPT_TEMPORARY, "temporary" },
		                                         { cancel, BUTTONID_CERT_DENY, "cancel" } };

	const SDL_MessageBoxData data = { SDL_MESSAGEBOX_WARNING, nullptr, title,  message,
		                              ARRAYSIZE(buttons),     buttons, nullptr };
	const Sint32 value = sdl::not_asked::ask(data,
	                                         [](int button)
	                                         {
		                                         switch (button)
		                                         {
			                                         case BUTTONID_CERT_ACCEPT_PERMANENT:
				                                         return 1;
			                                         case BUTTONID_CERT_ACCEPT_TEMPORARY:
				                                         return 2;
			                                         default:
				                                         return 0;
		                                         }
	                                         });

	return sdl_push_user_event(SDL_EVENT_USER_CERT_RESULT, value);
}

BOOL sdl_message_dialog_show(const char* title, const char* message, Sint32 flags)
{
	enum
	{
		BUTTONID_SHOW_ACCEPT = 24,
		BUTTONID_SHOW_DENY = 25
	};
	const SDL_MessageBoxButtonData buttons[] = {
		{ SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, BUTTONID_SHOW_ACCEPT, "accept" },
		{ SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, BUTTONID_SHOW_DENY, "cancel" }
	};

	const int button_cnt = (flags & SHOW_DIALOG_ACCEPT_REJECT) ? 2 : 1;
	const SDL_MessageBoxData data = {
		SDL_MESSAGEBOX_WARNING, nullptr, title, message, button_cnt, buttons, nullptr
	};
	const Sint32 value = sdl::not_asked::ask(data, [](int button)
	                                         { return (button == BUTTONID_SHOW_ACCEPT) ? 1 : 0; });

	return sdl_push_user_event(SDL_EVENT_USER_SHOW_RESULT, value);
}

BOOL sdl_auth_dialog_show(const SDL_UserAuthArg* args)
{
	const std::vector<std::string> auth = { "Username:        ", "Domain:          ",
		                                    "Password:        " };
	const std::vector<std::string> authPin = { "Device:       ", "PIN:        " };
	const std::vector<std::string> fidoPin = { "FIDO2 PIN:    " };
	const std::vector<std::string> gw = { "GatewayUsername: ", "GatewayDomain:   ",
		                                  "GatewayPassword: " };
	std::vector<std::string> prompt;
	Sint32 rc = -1;

	switch (args->result)
	{
		case AUTH_SMARTCARD_PIN:
			prompt = authPin;
			break;
		case AUTH_FIDO_PIN:
			prompt = fidoPin;
			break;
		case AUTH_RDSTLS:
		case AUTH_TLS:
		case AUTH_RDP:
		case AUTH_NLA:
			prompt = auth;
			break;
		case GW_AUTH_HTTP:
		case GW_AUTH_RDG:
		case GW_AUTH_RPC:
			prompt = gw;
			break;
		default:
			break;
	}

	std::vector<std::string> result;

	auto parent = SDL_GetMouseFocus();
	if (!parent)
		parent = SDL_GetKeyboardFocus();

	if (!prompt.empty())
	{
		std::vector<std::string> initial{ args->user ? args->user : "Smartcard", "" };
		std::vector<Uint32> flags = { SdlInputWidgetPair::SDL_INPUT_READONLY,
			                          SdlInputWidgetPair::SDL_INPUT_MASK };
		if (args->result == AUTH_FIDO_PIN)
		{
			initial = { "" };
			flags = { SdlInputWidgetPair::SDL_INPUT_MASK };
		}
		else if (args->result != AUTH_SMARTCARD_PIN)
		{
			initial = { args->user ? args->user : "", args->domain ? args->domain : "",
				        args->password ? args->password : "" };
			flags = { 0, 0, SdlInputWidgetPair::SDL_INPUT_MASK };
		}

		ssize_t selected = -1;
		switch (args->result)
		{
			case AUTH_SMARTCARD_PIN:
			case AUTH_RDSTLS:
			case AUTH_FIDO_PIN:
				break;
			default:
				if (args->user)
				{
					selected++;
					if (args->domain)
						selected++;
				}
				break;
		}
		SdlInputWidgetPairList ilist(args->title, prompt, initial, flags, selected);
		ilist.parent(parent);
		rc = ilist.run(result);
	}

	if ((result.size() < prompt.size()))
		rc = -1;

	char* user = nullptr;
	char* domain = nullptr;
	char* pwd = nullptr;
	if (rc > 0)
	{
		if (args->result == AUTH_FIDO_PIN)
		{
			pwd = _strdup(result.at(0).c_str());
		}
		else
		{
			user = _strdup(result.at(0).c_str());
			if (args->result == AUTH_SMARTCARD_PIN)
				pwd = _strdup(result.at(1).c_str());
			else
			{
				domain = _strdup(result.at(1).c_str());
				pwd = _strdup(result.at(2).c_str());
			}
		}
	}

	return sdl_push_user_event(SDL_EVENT_USER_AUTH_RESULT, user, domain, pwd, rc);
}

BOOL sdl_scard_dialog_show(const char* title, Sint32 count, const char** list)
{
	std::vector<std::string> vlist;
	vlist.reserve(WINPR_ASSERTING_INT_CAST(size_t, count));
	for (Sint32 x = 0; x < count; x++)
		vlist.emplace_back(list[x]);
	SdlSelectList slist(title, vlist);
	Sint32 value = slist.run();
	return sdl_push_user_event(SDL_EVENT_USER_SCARD_RESULT, value);
}

void sdl_dialogs_uninit()
{
	TTF_Quit();
}

void sdl_dialogs_init()
{
	TTF_Init();
}
