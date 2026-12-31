/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * Client Interface
 *
 * Copyright 2013 Marc-Andre Moreau <marcandre.moreau@gmail.com>
 * Copyright 2025 Siemens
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

#ifndef FREERDP_CLIENT_H
#define FREERDP_CLIENT_H

#include <winpr/cmdline.h>
#include <freerdp/client/cmdline.h>

#include <freerdp/config.h>
#include <freerdp/api.h>
#include <freerdp/types.h>
#include <freerdp/event.h>
#include <freerdp/freerdp.h>

#if defined(CHANNEL_AINPUT_CLIENT)
#include <freerdp/client/ainput.h>
#endif

#if defined(CHANNEL_RDPEI_CLIENT)
#include <freerdp/client/rdpei.h>
#endif

#if defined(CHANNEL_ENCOMSP_CLIENT)
#include <freerdp/client/encomsp.h>
#endif

#if defined(CHANNEL_RAIL_CLIENT)
#include <freerdp/client/rail.h>
#endif

/** @brief Opaqye handle for AAD wrapper
 * @since version 3.16.0
 */
typedef struct MIBClientWrapper MIBClientWrapper;
typedef struct AadAuthHelper AadAuthHelper;

#ifdef __cplusplus
extern "C"
{
#endif

	/**
	 * Client Entry Points
	 */

	typedef BOOL (*pRdpGlobalInit)(void);
	typedef void (*pRdpGlobalUninit)(void);

	typedef BOOL (*pRdpClientNew)(freerdp* instance, rdpContext* context);
	typedef void (*pRdpClientFree)(freerdp* instance, rdpContext* context);

	typedef int (*pRdpClientStart)(rdpContext* context);
	typedef int (*pRdpClientStop)(rdpContext* context);

	struct rdp_client_entry_points_v1
	{
		DWORD Size;
		DWORD Version;

		rdpSettings* settings;

		WINPR_ATTR_NODISCARD pRdpGlobalInit GlobalInit;
		pRdpGlobalUninit GlobalUninit;

		DWORD ContextSize;
		WINPR_ATTR_NODISCARD pRdpClientNew ClientNew;
		pRdpClientFree ClientFree;

		WINPR_ATTR_NODISCARD pRdpClientStart ClientStart;
		pRdpClientStop ClientStop;
	};

#define RDP_CLIENT_INTERFACE_VERSION 1
#define RDP_CLIENT_ENTRY_POINT_NAME "RdpClientEntry"

	typedef int (*pRdpClientEntry)(RDP_CLIENT_ENTRY_POINTS* pEntryPoints);

	/* Common Client Interface */
#define FREERDP_MAX_TOUCH_CONTACTS 10

	typedef struct
	{
		ALIGN64 INT32 id;
		ALIGN64 UINT32 count;
		ALIGN64 INT32 x;
		ALIGN64 INT32 y;
		ALIGN64 UINT32 flags;
		ALIGN64 UINT32 pressure;
	} FreeRDP_TouchContact;

#define FREERDP_MAX_PEN_DEVICES 10

	typedef struct pen_device
	{
		ALIGN64 INT32 deviceid;
		ALIGN64 UINT32 flags;
		ALIGN64 double max_pressure;
		ALIGN64 BOOL hovering;
		ALIGN64 BOOL pressed;
		ALIGN64 INT32 last_x;
		ALIGN64 INT32 last_y;
	} FreeRDP_PenDevice;

	/**! @brief forward declaration of opaque handle for OAuth2 state handling
	 * @since version 3.32.0
	 */
	typedef struct rdp_client_oauth2 rdpClientOAuth2;
	typedef struct rdp_client_rail_ipc rdpClientRailIpc;
	typedef struct rdp_client_logins rdpClientLogins;
	typedef struct rdp_client_codec rdpClientCodec;

	struct rdp_client_context
	{
		rdpContext context;
		ALIGN64 HANDLE thread; /**< (offset 0) */
#if defined(CHANNEL_AINPUT_CLIENT)
		ALIGN64 AInputClientContext* ainput; /**< (offset 1) */
#else
	UINT64 reserved1;
#endif

#if defined(CHANNEL_RDPEI_CLIENT)
		ALIGN64 RdpeiClientContext* rdpei; /**< (offset 2) */
#else
	UINT64 reserved2;
#endif

		ALIGN64 INT32 lastX;        /**< (offset 3) */
		ALIGN64 INT32 lastY;        /**< (offset 4) */
		ALIGN64 BOOL mouse_grabbed; /** < (offset 5) */

#if defined(CHANNEL_ENCOMSP_CLIENT)
		ALIGN64 EncomspClientContext* encomsp; /** < (offset 6) */
		ALIGN64 BOOL controlToggle;            /**< (offset 7) */
#else
	    UINT64 reserved3[2];
#endif
		ALIGN64 FreeRDP_TouchContact contacts[FREERDP_MAX_TOUCH_CONTACTS]; /**< (offset 8) */
		ALIGN64 FreeRDP_PenDevice pens[FREERDP_MAX_PEN_DEVICES];           /**< (offset 9) */

		ALIGN64 MIBClientWrapper* mibClientWrapper; /**< (offset 10) @since version 3.16.0 */
		ALIGN64 BOOL pressed_buttons[5];            /**< (offset 11) @since version 3.17.0 */
		ALIGN64 rdpClientOAuth2* oauth2;            /**< (offset 16) @since version 3.32.0 */
		ALIGN64 AadAuthHelper* aadHelper;           /**< (offset 17) @since version 3.32.0 */
		ALIGN64 pConnectCallback PreConnect;        /**< (offset 18) @since version 3.33.0 */
		ALIGN64 pConnectCallback PostConnect;       /**< (offset 19) @since version 3.33.0 */
		ALIGN64 pPostDisconnect PostDisconnect;     /**< (offset 20) @since version 3.33.0 */
		ALIGN64 pPostDisconnect PostFinalDisconnect; /**< (offset 21) @since version 3.33.0 */
		ALIGN64 HANDLE pipethread;                   /**< (offset 22) @since version 3.33.0 */
#if defined(CHANNEL_RAIL_CLIENT)
		ALIGN64 rdpClientRailIpc* railIpc; /**< (offset 23) @since version 3.34.0 */
#else
	    UINT64 reserved4[1];
#endif
		ALIGN64 rdpClientLogins* logins; /**< (offset 24) @since version 3.36.0 */
		ALIGN64 rdpClientCodec* codec;   /**< (offset 25) @since version 3.36.0 */
		UINT64 reserved[129 - 26];       /**< (offset 26) */
	};

	typedef BOOL (*window_events_fkt_t)(freerdp* instance);

	/* Common client functions */

	FREERDP_API void freerdp_client_context_free(rdpContext* context);

	WINPR_ATTR_MALLOC(freerdp_client_context_free, 1)
	FREERDP_API rdpContext* freerdp_client_context_new(const RDP_CLIENT_ENTRY_POINTS* pEntryPoints);

	WINPR_ATTR_NODISCARD
	FREERDP_API int freerdp_client_start(rdpContext* context);

	FREERDP_API int freerdp_client_stop(rdpContext* context);

	/**
	 * Initialize the client-common and dependent FreeRDP translation domains.
	 *
	 * @param locale Locale name, or NULL/empty to use the environment locale.
	 * @param searchPath Optional gettext catalog directory for this module.
	 * @return TRUE on success, otherwise FALSE.
	 * @since version 3.33.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL freerdp_client_enable_translation(const char* locale, const char* searchPath);

	WINPR_ATTR_NODISCARD
	FREERDP_API freerdp* freerdp_client_get_instance(rdpContext* context);

	WINPR_ATTR_NODISCARD
	FREERDP_API HANDLE freerdp_client_get_thread(rdpContext* context);

	WINPR_ATTR_NODISCARD
	FREERDP_API int freerdp_client_settings_parse_command_line(rdpSettings* settings, int argc,
	                                                           char** argv, BOOL allowUnknown);

	/**
	 * @brief freerdp_client_settings_parse_command_line_ex
	 * @param settings Pointer to the settings to populate
	 * @param argc Number of command line arguments
	 * @param argv Array of command line arguments
	 * @param allowUnknown Skip unknown arguments instead of aborting parser
	 * @param args The allowed command line arguments (client specific, client-common ones are added
	 * internally)
	 * @param count Number of client specific command line arguments
	 * @param handle_userdata Custom user data pointer, will be passed to callback
	 * @return >=0 for success, <0 in case of parsing failures
	 * @since version 3.9.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API int freerdp_client_settings_parse_command_line_ex(
	    rdpSettings* settings, int argc, char** argv, BOOL allowUnknown,
	    COMMAND_LINE_ARGUMENT_A* args, size_t count,
	    freerdp_command_line_handle_option_t handle_option, void* handle_userdata);

	WINPR_ATTR_NODISCARD
	FREERDP_API int freerdp_client_settings_parse_connection_file(rdpSettings* settings,
	                                                              const char* filename);

	WINPR_ATTR_NODISCARD
	FREERDP_API int freerdp_client_settings_parse_connection_file_buffer(rdpSettings* settings,
	                                                                     const BYTE* buffer,
	                                                                     size_t size);

	WINPR_ATTR_NODISCARD
	FREERDP_API int freerdp_client_settings_write_connection_file(const rdpSettings* settings,
	                                                              const char* filename,
	                                                              BOOL unicode);

	WINPR_ATTR_NODISCARD
	FREERDP_API int freerdp_client_settings_parse_assistance_file(rdpSettings* settings, int argc,
	                                                              char* argv[]);

	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL client_cli_authenticate_ex(freerdp* instance, char** username, char** password,
	                                            char** domain, rdp_auth_reason reason);

	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL client_cli_choose_smartcard(freerdp* instance, SmartcardCertInfo** cert_list,
	                                             DWORD count, DWORD* choice, BOOL gateway);

	WINPR_ATTR_NODISCARD
	FREERDP_API int client_cli_logon_error_info(freerdp* instance, UINT32 data, UINT32 type);

	/** @brief AAD GetAccessToken implementation trying to utilize system specific OAuth2 handling
	 * with your browser and fall back to CLI should that fail.
	 *
	 *   @param instance The instance to query for
	 *   @param tokenType The type of token to request
	 *   @param token A pointer to a location that will be set to the token requested
	 *   @param count The number of arguments following
	 *
	 *   @return TRUE in case of successful token acquisition, FALSE otherwise
	 *   @since version 3.32.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL client_failsafe_get_access_token(freerdp* instance, AccessTokenType tokenType,
	                                                  char** token, size_t count, ...);

	/** @brief AAD GetAccessToken implementation trying to utilize system specific OAuth2 handling
	 * with your browser.
	 *
	 *   @param instance The instance to query for
	 *   @param tokenType The type of token to request
	 *   @param token A pointer to a location that will be set to the token requested
	 *   @param count The number of arguments following
	 *
	 *   @return TRUE in case of successful token acquisition, FALSE otherwise
	 *   @since version 3.32.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL client_helper_get_access_token(freerdp* instance, AccessTokenType tokenType,
	                                                char** token, size_t count, ...);

	/** @brief AAD GetAccessToken implementation printing the request to CLI and waiting for user
	 * pasting the response back.
	 *
	 *   @param instance The instance to query for
	 *   @param tokenType The type of token to request
	 *   @param token A pointer to a location that will be set to the token requested
	 *   @param count The number of arguments following
	 *
	 *   @return TRUE in case of successful token acquisition, FALSE otherwise
	 *   @since version 3.0.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL client_cli_get_access_token(freerdp* instance, AccessTokenType tokenType,
	                                             char** token, size_t count, ...);

	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL client_common_get_access_token(freerdp* instance, const char* request,
	                                                char** token);

	WINPR_ATTR_NODISCARD
	FREERDP_API SSIZE_T client_common_retry_dialog(freerdp* instance, const char* what,
	                                               size_t current, void* userarg);

	/** @brief Handle SaveSessionInfo data
	 *
	 *  @param context The RDP context to operate on
	 *  @param type The type of session info received, see \ref RDP_LOGON_INFO_TYPE
	 *  @param data Additional type specific data. See \ref logon_info and \ref logon_info_ex
	 *
	 *  @return TRUE for success, FALSE otherwise
	 *  @since version 3.31.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL client_common_save_session_info(rdpContext* context, UINT32 type,
	                                                 const void* data);

	/** @brief Call from your clients OnChannelConnected event handler after setting up all client
	 * specific handling. This allows client/common to inject channel specific handlers.
	 *
	 *  @param context A user provided context, may be NULL
	 *  @param e The \ref ChannelConnectedEventArgs provided
	 */
	FREERDP_API void freerdp_client_OnChannelConnectedEventHandler(
	    void* context,

	    /** @brief Call from your clients OnChannelDisconnected event handler after setting up all
	     * client specific handling. This allows client/common to inject channel specific handlers.
	     *
	     *  @param context A user provided context, may be NULL
	     *  @param e The \ref ChannelConnectedEventArgs provided
	     */
	    const ChannelConnectedEventArgs* e);
	FREERDP_API void
	freerdp_client_OnChannelDisconnectedEventHandler(void* context,
	                                                 const ChannelDisconnectedEventArgs* e);

#if defined(WITH_FREERDP_DEPRECATED)
	WINPR_DEPRECATED_VAR("Use client_cli_authenticate_ex",
	                     WINPR_ATTR_NODISCARD FREERDP_API BOOL client_cli_authenticate(
	                         freerdp* instance, char** username, char** password, char** domain));
	WINPR_DEPRECATED_VAR("Use client_cli_authenticate_ex",
	                     WINPR_ATTR_NODISCARD FREERDP_API BOOL client_cli_gw_authenticate(
	                         freerdp* instance, char** username, char** password, char** domain));

	WINPR_DEPRECATED_VAR("Use client_cli_verify_certificate_ex",
	                     WINPR_ATTR_NODISCARD FREERDP_API DWORD client_cli_verify_certificate(
	                         freerdp* instance, const char* common_name, const char* subject,
	                         const char* issuer, const char* fingerprint, BOOL host_mismatch));
#endif

	WINPR_ATTR_NODISCARD
	FREERDP_API DWORD client_cli_verify_certificate_ex(freerdp* instance, const char* host,
	                                                   UINT16 port, const char* common_name,
	                                                   const char* subject, const char* issuer,
	                                                   const char* fingerprint, DWORD flags);

#if defined(WITH_FREERDP_DEPRECATED)
	WINPR_DEPRECATED_VAR(
	    "Use client_cli_verify_changed_certificate_ex",
	    WINPR_ATTR_NODISCARD FREERDP_API DWORD client_cli_verify_changed_certificate(
	        freerdp* instance, const char* common_name, const char* subject, const char* issuer,
	        const char* fingerprint, const char* old_subject, const char* old_issuer,
	        const char* old_fingerprint));
#endif

	WINPR_ATTR_NODISCARD
	FREERDP_API DWORD client_cli_verify_changed_certificate_ex(
	    freerdp* instance, const char* host, UINT16 port, const char* common_name,
	    const char* subject, const char* issuer, const char* fingerprint, const char* old_subject,
	    const char* old_issuer, const char* old_fingerprint, DWORD flags);

	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL client_cli_present_gateway_message(freerdp* instance, UINT32 type,
	                                                    BOOL isDisplayMandatory,
	                                                    BOOL isConsentMandatory, size_t length,
	                                                    const WCHAR* message);

	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL client_auto_reconnect(freerdp* instance);

	/**
	 * @brief How long a RetryDialog lets pass before the next try
	 *
	 * A lost connection ("connection") is tried again after 1, 1, 2, 4 and 8 s, then every
	 * FreeRDP_TcpConnectTimeout (15 s): a server that restarts is back in a second or two. A
	 * FreeRDP_TcpConnectTimeout other than its default is the user's own and always taken as it
	 * is, as for everything but "connection".
	 *
	 * @param settings The settings of the connection
	 * @param what The \b what of the RetryDialog
	 * @param current The \b current of the RetryDialog, 0 for the first try
	 * @return the delay in milliseconds
	 * @since version 3.35.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API UINT32 client_common_retry_delay(const rdpSettings* settings, const char* what,
	                                             size_t current);

	/**
	 * @brief How many tries a RetryDialog allows
	 *
	 * FreeRDP_AutoReconnectMaxRetries, and as many more as keep the time before the client gives
	 * up from getting shorter by the short delays of client_common_retry_delay()
	 *
	 * @param settings The settings of the connection
	 * @param what The \b what of the RetryDialog
	 * @return the number of tries, 0 when FreeRDP_AutoReconnectMaxRetries is 0
	 * @since version 3.35.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API UINT32 client_common_retry_max(const rdpSettings* settings, const char* what);

	/** What a client says to its user about "Screens on the server" (FreeRDP_ScreensOnServer,
	 *  /screens-on-server); client_common_screens_answer(). @since version 3.35.0 */
	typedef enum
	{
		CLIENT_SCREENS_NOTHING = 0,    /**< no wish and nothing refused: nothing to say */
		CLIENT_SCREENS_WAITING,        /**< no answer yet */
		CLIENT_SCREENS_MADE,           /**< the session has this client's screens */
		CLIENT_SCREENS_KEPT,           /**< the session's screens stayed, as wished */
		CLIENT_SCREENS_OTHER_DEVICE,   /**< not changed: another device is using them */
		CLIENT_SCREENS_REAL,           /**< not changed: the server shows its real screens */
		CLIENT_SCREENS_VIEW_ONLY,      /**< not changed: this connection is view only */
		CLIENT_SCREENS_TOO_OLD,        /**< a server of ours that does not know the wish: it used
		                                *   its own rules, the screens may have changed */
		CLIENT_SCREENS_UNKNOWN_SERVER, /**< another server (Windows, xrdp): it decides itself */
		CLIENT_SCREENS_UNKNOWN_ANSWER  /**< a newer server's answer this client does not know */
	} CLIENT_SCREENS_ANSWER;

	/**
	 * @brief What the server did with the wish for its screens
	 *
	 * The metrics it reads outlive a connection: after a reconnect it still gives the last
	 * connection's answer, or CLIENT_SCREENS_TOO_OLD from the last connection's list, until the
	 * server answers again. A client that reconnects sets ServerScreensDidAnswers to 0 when the
	 * session is active again and waits for a new list before it believes CLIENT_SCREENS_TOO_OLD,
	 * as the SDL client does (sdl::screens::Teller, sdl_screens_answer.hpp).
	 *
	 * @param context The client's context
	 * @param connectedMs How long ago the connection's first picture came, in milliseconds, 0
	 * before it: a server without the statistics channel never answers, which is certain only
	 * after a while (10 s). Not since the connection is active: a FreeRDP server checks the
	 * password after that, and neither draws nor answers before it is done
	 * @since version 3.35.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API CLIENT_SCREENS_ANSWER client_common_screens_answer(const rdpContext* context,
	                                                               UINT64 connectedMs);

	/** What a login meant, see client_auto_reconnect_result() */
	typedef enum
	{
		CLIENT_LOGIN_OK,
		CLIENT_LOGIN_FAILED,  /**< the network or the server: to be tried again */
		CLIENT_LOGIN_REFUSED, /**< trying again does not help, for example a changed password */
		/** The authentication failed and nobody says why: a line that broke meanwhile, or a
		 * refusal. Tried again, but never often: CLIENT_LOGIN_AUTH_FAILED_MAX */
		CLIENT_LOGIN_AUTH_FAILED,
		/** The server took the login and closed the connection soon after, without a reason
		 * (freerdp_is_closed_by_server()). Counted together with CLIENT_LOGIN_AUTH_FAILED
		 * @since version 3.36.0 */
		CLIENT_LOGIN_CLOSED
	} CLIENT_LOGIN_RESULT;

/** So many CLIENT_LOGIN_AUTH_FAILED for one lost connection, counted together: more could lock the
 *  account */
#define CLIENT_LOGIN_AUTH_FAILED_MAX 3

	/**
	 * @brief Whether an ended connection may be followed by a new one without asking the user
	 *
	 * Not when somebody wanted the end or the server gave a reason for it, not when its settings
	 * say no (FreeRDP_AutoReconnectionEnabled), and not when the same end would come again.
	 *
	 * @param instance The client instance, right after its connection ended
	 * @return TRUE for a lost network
	 * @since version 3.35.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL client_auto_reconnect_allowed(freerdp* instance);

	/**
	 * @brief What a freerdp_reconnect() that returned FALSE means for the next try
	 *
	 * A login that the server refused, for its password or its account, must never be tried again
	 * without the user: that locks the account.
	 *
	 * @param instance The client instance, right after the attempt
	 * @return CLIENT_LOGIN_FAILED, CLIENT_LOGIN_AUTH_FAILED or CLIENT_LOGIN_REFUSED, that one also
	 * when the user ended the attempt
	 * @since version 3.35.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API CLIENT_LOGIN_RESULT client_auto_reconnect_result(freerdp* instance);

	/**
	 * @brief Tries to reconnect a session that lost network
	 *
	 * @param instance The client instance to reconnect
	 * @param window_events A function handling UI events. Will be run on a temporary thread.
	 * return TRUE if successfully reconnected, FALSE otherwise
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL client_auto_reconnect_ex(freerdp* instance, window_events_fkt_t window_events);

	typedef enum
	{
		FREERDP_TOUCH_DOWN = 0x01,
		FREERDP_TOUCH_UP = 0x02,
		FREERDP_TOUCH_MOTION = 0x04,
		FREERDP_TOUCH_CANCEL = 0x08, /** @since version 3.22.0 */
		FREERDP_TOUCH_HAS_PRESSURE = 0x100
	} FreeRDPTouchEventType;

	FREERDP_API BOOL freerdp_client_handle_touch(rdpClientContext* cctx, UINT32 flags, INT32 finger,
	                                             UINT32 pressure, INT32 x, INT32 y);

	typedef enum
	{
		FREERDP_PEN_REGISTER = 0x01,
		FREERDP_PEN_ERASER_PRESSED = 0x02,
		FREERDP_PEN_PRESS = 0x04,
		FREERDP_PEN_MOTION = 0x08,
		FREERDP_PEN_RELEASE = 0x10,
		FREERDP_PEN_BARREL_PRESSED = 0x20,
		FREERDP_PEN_HAS_PRESSURE = 0x40,
		FREERDP_PEN_HAS_ROTATION = 0x80,
		FREERDP_PEN_HAS_TILTX = 0x100,
		FREERDP_PEN_HAS_TILTY = 0x200,
		FREERDP_PEN_IS_INVERTED = 0x400
	} FreeRDPPenEventType;

	FREERDP_API BOOL freerdp_client_handle_pen(rdpClientContext* cctx, UINT32 flags, INT32 deviceid,
	                                           ...);
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL freerdp_client_is_pen(rdpClientContext* cctx, INT32 deviceid);

	FREERDP_API BOOL freerdp_client_pen_cancel_all(rdpClientContext* cctx);

	FREERDP_API BOOL freerdp_client_send_wheel_event(rdpClientContext* cctx, UINT16 mflags);

	/** @brief this function checks if relative mouse events are supported and enabled for this
	 * session.
	 *
	 *  @param cctx The \b rdpClientContext to check
	 *
	 *  @return \b TRUE if relative mouse events are to be sent, \b FALSE otherwise
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL freerdp_client_use_relative_mouse_events(rdpClientContext* cctx);

	FREERDP_API BOOL freerdp_client_send_button_event(rdpClientContext* cctx, BOOL relative,
	                                                  UINT16 mflags, INT32 x, INT32 y);

	FREERDP_API BOOL freerdp_client_send_extended_button_event(rdpClientContext* cctx,
	                                                           BOOL relative, UINT16 mflags,
	                                                           INT32 x, INT32 y);

	WINPR_ATTR_NODISCARD
	FREERDP_API int freerdp_client_common_stop(rdpContext* context);

	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL freerdp_client_load_channels(freerdp* instance);

#if defined(CHANNEL_ENCOMSP_CLIENT)
	FREERDP_API BOOL freerdp_client_encomsp_toggle_control(EncomspClientContext* encomsp);

	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL freerdp_client_encomsp_set_control(EncomspClientContext* encomsp,
	                                                    BOOL control);
#endif

	/** @brief type of AAD request
	 * @since version 3.16.0
	 */
	typedef enum
	{
		FREERDP_CLIENT_AAD_AUTH_REQUEST,
		FREERDP_CLIENT_AAD_TOKEN_REQUEST,
		FREERDP_CLIENT_AAD_AVD_AUTH_REQUEST,
		FREERDP_CLIENT_AAD_AVD_TOKEN_REQUEST,
	} freerdp_client_aad_type;

	/** @brief helper function to construct a connection URL for AAD authentication
	 *
	 *  @param cctx The client context to use
	 *  @return An allocated string that can be used to connect
	 *  @since version 3.16.0
	 */
	WINPR_ATTR_MALLOC(winpr_zfree, 1)
	FREERDP_API char* freerdp_client_get_aad_url(rdpClientContext* cctx,
	                                             freerdp_client_aad_type type, ...);

	/** Helper to retrieve the AAD access token from JSON input
	 *
	 *  @param cctx The client context holding the OAuth state
	 *  @param data The response URL
	 *  @param length The number of bytes of the JSON data
	 *
	 *  @since version 3.32.0
	 *
	 * @return The token string or \b nullptr
	 */
	WINPR_ATTR_MALLOC(winpr_zfree, 1)
	FREERDP_API char* freerdp_client_extract_aad_code(rdpClientContext* cctx, const char* data,
	                                                  size_t length);

	typedef enum WINPR_C23_ENUM_TYPE(uint32_t)
	{
		FREERDP_CLIENT_KBD_MOD_NONE = 0x00,
		FREERDP_CLIENT_KBD_MOD_LSHIFT = 0x01,
		FREERDP_CLIENT_KBD_MOD_RSHIFT = 0x02,
		FREERDP_CLIENT_KBD_MOD_LMENU = 0x04,
		FREERDP_CLIENT_KBD_MOD_RMENU = 0x08,
		FREERDP_CLIENT_KBD_MOD_LCONTROL = 0x10,
		FREERDP_CLIENT_KBD_MOD_RCONTROL = 0x20,
		FREERDP_CLIENT_KBD_MOD_LWIN = 0x40,
		FREERDP_CLIENT_KBD_MOD_RWIN = 0x80
	} FREERDP_CLIENT_KBD_MOD;

	/** @brief Helper to send unicode input.
	 *
	 *  Checks the input for certain conditions and sends the input as unicode if the conditions do
	 * not match, otherwise fall back to scancodes to send.
	 *
	 *  @param cctx The client context to use for sending
	 *  @param flags The flags (KEY_RELEASE, ..)
	 *  @param str A UTF-8 string to send as unicode
	 *  @param scancode The RDP scancode of the current key
	 *  @param modmask The keyboard modifiers currently pressed
	 *
	 *  @return TRUE if sent successfully, FALSE otherwise
	 *  @since version 3.33.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL freerdp_client_send_key_as_unicode(rdpClientContext* cctx, UINT16 flags,
	                                                    const char* str, UINT32 scancode,
	                                                    UINT32 modmask);

	/** @brief Get the number of runtime statistics of a client session.
	 *
	 *  They hold what the libraries count anyway: the network and audio figures, then the
	 *  graphics channel's (\ref rdpgfx_stats_max_index), if it is built in.
	 *
	 *  An index can differ between versions, as a list can grow in the middle. A name means the
	 *  same in all of them, so use it to find a statistic; slots for unused codec IDs share one
	 *  name and stay 0. Named NETWORK_*:
	 *  - _BYTES_RECEIVED, _BYTES_SENT: what passed the transport, without TLS and gateway overhead
	 *  - _PACKETS_RECEIVED, _PACKETS_SENT: PDUs on the slow path only, the fast path has no counter
	 *  - _BANDWIDTH_KBPS, _RTT_BASE_MS, _RTT_AVERAGE_MS: what the server measured and reported,
	 *    0 until it does
	 *
	 *  Named AUDIO_*, what the rdpsnd client channel saw during the life of the context, the
	 *  audio backends are not asked:
	 *  - _WAVES, _WAVE_BYTES: received, played or not
	 *  - _WAVES_OVERRUN, _WAVES_UNDECODABLE: dropped as too much was queued, or as they did not
	 *    decode
	 *  - _DEVICE_OPENS, _FORMAT_TAG: how often the device opened, WAVE_FORMAT_* of the last time
	 *  - _DELAY_MS: the last delay told to the server, from the arrival of a wave to the end of
	 *    the play call, plus what the backend returned, which can be nothing
	 *
	 *  What the server announced (\ref freerdp_get_remote_settings), 0 until it has:
	 *  - RDP_VERSION, SERVER_RDP_VERSION: the version both use, and the server's own (the
	 *    RDP_VERSION_* of its core data); \ref freerdp_client_stats_rdp_version_name
	 *  - SERVER_OS_MAJOR_TYPE, SERVER_OS_MINOR_TYPE: the OSMAJORTYPE_* and OSMINORTYPE_* of its
	 *    General Capability Set; \ref freerdp_client_stats_os_name
	 *  - SERVER_PORT: the port this client connected to (with the string SERVER_HOSTNAME), 0
	 *    before the server's core data too
	 *
	 *  GFX_CAPS_VERSION: the RDPGFX_CAPVERSION_* the server confirmed, 0 before the caps confirm
	 *  and without a graphics channel. It tells what the RDPGFX_CODECID_AV1 counters count: AV2
	 *  with RDPGFX_CAPVERSION_FRDP_2, AV1 with any other version. GFX_CAPS_FLAGS: the
	 *  RDPGFX_CAPS_FLAG_* of that set (\ref freerdp_client_stats_caps_flags_name).
	 *
	 *  RDPGFX_SURFACES: how many surfaces the graphics channel has. RDPGFX_SURFACE1_CODECID,
	 *  _WIDTH, _HEIGHT up to RDPGFX_SURFACE4_*: the first four by surface ID, the codec of the
	 *  surface's last command (UINT32_MAX before the first, \ref freerdp_client_stats_codec_name)
	 *  and its size; all 0 for a slot without a surface.
	 *
	 *  @return The number of statistics
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API size_t freerdp_client_stats_max_index(void);

	/** @brief Get the name of a runtime statistic.
	 *
	 *  @param index The index, less than \ref freerdp_client_stats_max_index
	 *
	 *  @return The name, valid for the lifetime of the process
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API const char* freerdp_client_stats_name_for_index(size_t index);

	/** @brief Get the value of a runtime statistic.
	 *
	 *  Reads the session's own structures, so call it where they can not go away, as on the
	 *  thread that runs the session. No lock: a value can be off for one reading.
	 *
	 *  @param context The session, may be \b nullptr
	 *  @param index The index, less than \ref freerdp_client_stats_max_index
	 *
	 *  @return The value, 0 for what the session does not have
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API uint64_t freerdp_client_stats_value_for_index(const rdpContext* context,
	                                                          size_t index);

	/** @brief Get the number of a client session's information strings.
	 *
	 *  As the statistics, by name: SERVER_HOSTNAME, the host this client connected to (on the
	 *  web, the gateway); SERVER_CERT_CN, the common name of the server's trusted TLS
	 *  certificate, nullptr until it is trusted.
	 *
	 *  @return The number of strings
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API size_t freerdp_client_stats_string_max_index(void);

	/** @brief Get the name of an information string.
	 *
	 *  @param index The index, less than \ref freerdp_client_stats_string_max_index
	 *
	 *  @return The name, valid for the lifetime of the process
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API const char* freerdp_client_stats_string_name_for_index(size_t index);

	/** @brief Get an information string of a client session.
	 *
	 *  On the thread that runs the session; copy it there, the session may replace it.
	 *
	 *  @param context The session, may be \b nullptr
	 *  @param index The index, less than \ref freerdp_client_stats_string_max_index
	 *
	 *  @return The string, or \b nullptr for what the session does not have
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API const char* freerdp_client_stats_string_value_for_index(const rdpContext* context,
	                                                                    size_t index);

	/** @brief Name an RDP_VERSION_* for people: "10.12", "5+", "unknown".
	 *  @since version 3.34.0 */
	WINPR_ATTR_NODISCARD
	FREERDP_API const char* freerdp_client_stats_rdp_version_name(uint64_t version);

	/** @brief Name an OSMAJORTYPE_* with its OSMINORTYPE_*: "Unix / native X server", or the
	 *  major type alone with OSMINORTYPE_UNSPECIFIED.
	 *  @return buffer, or \b nullptr without one
	 *  @since version 3.34.0 */
	FREERDP_API const char* freerdp_client_stats_os_name(uint64_t major, uint64_t minor,
	                                                     char* buffer, size_t size);

	/** @brief Name an RDPGFX_CAPVERSION_*: "10.7", "FRDP_2 (AV2)", "unknown".
	 *  @since version 3.34.0 */
	WINPR_ATTR_NODISCARD
	FREERDP_API const char* freerdp_client_stats_caps_version_name(uint64_t version);

	/** @brief Name RDPGFX_CAPS_FLAG_* bits: "AVC disabled, small cache", "none" for 0.
	 *  @return buffer, or \b nullptr without one
	 *  @since version 3.34.0 */
	FREERDP_API const char* freerdp_client_stats_caps_flags_name(uint64_t flags, char* buffer,
	                                                             size_t size);

	/** @brief Name an RDPGFX_CODECID_* as the statistics' readers show it: "AV1", or "AV2" for
	 *  RDPGFX_CODECID_AV1 with RDPGFX_CAPVERSION_FRDP_2, "Planar", "H.264 4:2:0 (AVC420)" ...,
	 *  "no picture yet" for UINT32_MAX.
	 *  @since version 3.34.0 */
	WINPR_ATTR_NODISCARD
	FREERDP_API const char* freerdp_client_stats_codec_name(uint64_t codecId, uint64_t capsVersion);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_CLIENT_H */
