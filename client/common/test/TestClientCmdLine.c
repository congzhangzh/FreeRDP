#include <freerdp/config.h>

#include <freerdp/client.h>
#include <freerdp/client/cmdline.h>
#include <freerdp/settings.h>
#include <freerdp/channels/rdpgfx.h>
#include <freerdp/channels/audin.h>
#include <freerdp/channels/rdpsnd.h>
#include <freerdp/channels/astats.h>
#if defined(WITH_GFX_AV1)
#include <freerdp/codec/av1.h>
#endif
#include <winpr/cmdline.h>
#include <winpr/wlog.h>
#include <winpr/spec.h>
#include <winpr/strlst.h>
#include <winpr/collections.h>

typedef BOOL (*validate_settings_pr)(rdpSettings* settings);
typedef void (*setup_settings_pr)(rdpSettings* settings);

#define printref() printf("%s:%d: in function %-40s:", __FILE__, __LINE__, __func__)

#define TEST_ERROR(format, ...)                       \
	do                                                \
	{                                                 \
		(void)fprintf(stderr, format, ##__VA_ARGS__); \
		printref();                                   \
		(void)printf(format, ##__VA_ARGS__);          \
		(void)fflush(stdout);                         \
	} while (0)

#define TEST_FAILURE(format, ...)            \
	do                                       \
	{                                        \
		printref();                          \
		(void)printf(" FAILURE ");           \
		(void)printf(format, ##__VA_ARGS__); \
		(void)fflush(stdout);                \
	} while (0)

static void print_test_title(int argc, char** argv)
{
	printf("Running test:");

	for (int i = 0; i < argc; i++)
	{
		printf(" %s", argv[i]);
	}

	printf("\n");
}

static inline BOOL testcase(const char* name, char** argv, size_t argc, int expected_return,
                            validate_settings_pr validate_settings,
                            setup_settings_pr setup_settings)
{
	int status = 0;
	BOOL valid_settings = TRUE;
	rdpSettings* settings = freerdp_settings_new(0);

	WINPR_ASSERT(argc <= INT_MAX);

	print_test_title((int)argc, argv);

	if (!settings)
	{
		TEST_ERROR("Test %s could not allocate settings!\n", name);
		return FALSE;
	}

	if (setup_settings)
		setup_settings(settings);

	status = freerdp_client_settings_parse_command_line(settings, (int)argc, argv, FALSE);

	if (validate_settings)
	{
		valid_settings = validate_settings(settings);
	}

	freerdp_settings_free(settings);

	if (status == expected_return)
	{
		if (!valid_settings)
		{
			return FALSE;
		}
	}
	else
	{
		TEST_FAILURE("Expected status %d,  got status %d\n", expected_return, status);
		return FALSE;
	}

	return TRUE;
}

#if defined(_WIN32)
#define DRIVE_REDIRECT_PATH "c:\\Windows"
#else
#define DRIVE_REDIRECT_PATH "/tmp"
#endif

static BOOL check_settings_gateway_response_timeout(rdpSettings* settings, UINT32 expected)
{
	const UINT32 val = freerdp_settings_get_uint32(settings, FreeRDP_GatewayResponseTimeout);

	if (val != expected)
	{
		TEST_FAILURE("Expected GatewayResponseTimeout = %" PRIu32 ", but got %" PRIu32 "!\n",
		             expected, val);
		return FALSE;
	}

	return TRUE;
}

static BOOL check_settings_gateway_response_timeout_default(rdpSettings* settings)
{
	return check_settings_gateway_response_timeout(settings, 15000);
}

static BOOL check_settings_gateway_response_timeout_custom(rdpSettings* settings)
{
	return check_settings_gateway_response_timeout(settings, 120000);
}

static BOOL check_settings_gateway_same_credentials(rdpSettings* settings)
{
	if (!freerdp_settings_get_bool(settings, FreeRDP_GatewayUseSameCredentials))
	{
		TEST_FAILURE("Expected GatewayUseSameCredentials = TRUE, but got FALSE!\n");
		return FALSE;
	}

	return TRUE;
}

static BOOL check_settings_gateway_separate_credentials(rdpSettings* settings)
{
	if (freerdp_settings_get_bool(settings, FreeRDP_GatewayUseSameCredentials))
	{
		TEST_FAILURE("Expected GatewayUseSameCredentials = FALSE, but got TRUE!\n");
		return FALSE;
	}

	return TRUE;
}

static const char test_aad_user_agent[] = "TestAgent/1.0 (KHTML, like Gecko)";

static BOOL check_settings_aad_user_agent(rdpSettings* settings)
{
	const char* ua = freerdp_settings_get_string(settings, FreeRDP_AadAuthUserAgent);
	if (!ua || (strcmp(ua, test_aad_user_agent) != 0))
	{
		TEST_FAILURE("Expected AadAuthUserAgent = \"%s\", but got %s!\n", test_aad_user_agent,
		             ua ? ua : "(null)");
		return FALSE;
	}
	return TRUE;
}

static BOOL check_settings_smartcard_no_redirection(rdpSettings* settings)
{
	BOOL result = TRUE;

	if (freerdp_settings_get_bool(settings, FreeRDP_RedirectSmartCards))
	{
		TEST_FAILURE("Expected RedirectSmartCards = FALSE,  but RedirectSmartCards = TRUE!\n");
		result = FALSE;
	}

	if (freerdp_device_collection_find_type(settings, RDPDR_DTYP_SMARTCARD))
	{
		TEST_FAILURE("Expected no SMARTCARD device, but found at least one!\n");
		result = FALSE;
	}

	return result;
}

#ifndef TEST_SOURCE_DIR
#error "TEST_SOURCE_DIR must be defined to the test source directory"
#endif
#define DISABLED_DISPLAY_OPTIONS_RDP TEST_SOURCE_DIR "/rdp-cmdline/disabled-display-options.rdp"

static BOOL check_settings_multimon_disabled(rdpSettings* settings)
{
	BOOL result = TRUE;

	if (freerdp_settings_get_bool(settings, FreeRDP_UseMultimon))
	{
		TEST_FAILURE("Expected UseMultimon = FALSE, but UseMultimon = TRUE!\n");
		result = FALSE;
	}

	if (freerdp_settings_get_bool(settings, FreeRDP_ForceMultimon))
	{
		TEST_FAILURE("Expected ForceMultimon = FALSE, but ForceMultimon = TRUE!\n");
		result = FALSE;
	}

	if (!freerdp_settings_get_bool(settings, FreeRDP_SmartSizing))
	{
		TEST_FAILURE("Expected SmartSizing = TRUE, but SmartSizing = FALSE!\n");
		result = FALSE;
	}

	return result;
}

static BOOL check_settings_smart_sizing_disabled(rdpSettings* settings)
{
	BOOL result = TRUE;

	if (freerdp_settings_get_bool(settings, FreeRDP_SmartSizing))
	{
		TEST_FAILURE("Expected SmartSizing = FALSE, but SmartSizing = TRUE!\n");
		result = FALSE;
	}

	if (!freerdp_settings_get_bool(settings, FreeRDP_DynamicResolutionUpdate))
	{
		TEST_FAILURE(
		    "Expected DynamicResolutionUpdate = TRUE, but DynamicResolutionUpdate = FALSE!\n");
		result = FALSE;
	}

	if (!freerdp_settings_get_bool(settings, FreeRDP_UseMultimon))
	{
		TEST_FAILURE("Expected UseMultimon = TRUE, but UseMultimon = FALSE!\n");
		result = FALSE;
	}

	return result;
}

static BOOL check_settings_multimon_enabled(rdpSettings* settings)
{
	BOOL result = TRUE;

	if (!freerdp_settings_get_bool(settings, FreeRDP_UseMultimon))
	{
		TEST_FAILURE("Expected UseMultimon = TRUE, but UseMultimon = FALSE!\n");
		result = FALSE;
	}

	return result;
}

static void setup_settings_multimon_force(rdpSettings* settings)
{
	(void)freerdp_settings_set_bool(settings, FreeRDP_ForceMultimon, TRUE);
}

static BOOL check_settings_multimon_force(rdpSettings* settings)
{
	BOOL result = TRUE;

	if (!freerdp_settings_get_bool(settings, FreeRDP_UseMultimon))
	{
		TEST_FAILURE("Expected UseMultimon = TRUE, but UseMultimon = FALSE!\n");
		result = FALSE;
	}

	if (!freerdp_settings_get_bool(settings, FreeRDP_ForceMultimon))
	{
		TEST_FAILURE("Expected ForceMultimon = TRUE, but ForceMultimon = FALSE!\n");
		result = FALSE;
	}

	return result;
}

static BOOL check_settings_smart_sizing_size(rdpSettings* settings)
{
	BOOL result = TRUE;

	if (!freerdp_settings_get_bool(settings, FreeRDP_SmartSizing))
	{
		TEST_FAILURE("Expected SmartSizing = TRUE, but SmartSizing = FALSE!\n");
		result = FALSE;
	}

	if (freerdp_settings_get_uint32(settings, FreeRDP_SmartSizingWidth) != 1024)
	{
		TEST_FAILURE("Expected SmartSizingWidth = 1024, but SmartSizingWidth = %u!\n",
		             (unsigned)freerdp_settings_get_uint32(settings, FreeRDP_SmartSizingWidth));
		result = FALSE;
	}

	if (freerdp_settings_get_uint32(settings, FreeRDP_SmartSizingHeight) != 768)
	{
		TEST_FAILURE("Expected SmartSizingHeight = 768, but SmartSizingHeight = %u!\n",
		             (unsigned)freerdp_settings_get_uint32(settings, FreeRDP_SmartSizingHeight));
		result = FALSE;
	}

	return result;
}

#if defined(WITH_GFX_AV1) || defined(WITH_GFX_AV2)
/* a pick: the AV codecs as given, and the codecs not picked are off */
static BOOL check_gfx_codecs(const rdpSettings* settings, BOOL av1, BOOL av2)
{
	BOOL result = TRUE;
	const FreeRDP_Settings_Keys_Bool off[] = { FreeRDP_GfxH264, FreeRDP_GfxAVC444,
		                                       FreeRDP_GfxAVC444v2, FreeRDP_RemoteFxCodec,
		                                       FreeRDP_GfxProgressive };

	for (size_t x = 0; x < ARRAYSIZE(off); x++)
	{
		if (freerdp_settings_get_bool(settings, off[x]))
		{
			TEST_FAILURE("Expected %s = FALSE, the codec was not picked!\n",
			             freerdp_settings_get_name_for_key(off[x]));
			result = FALSE;
		}
	}
#if defined(WITH_GFX_AV1)
	if (freerdp_settings_get_bool(settings, FreeRDP_GfxCodecAV1) != av1)
	{
		TEST_FAILURE("Expected GfxCodecAV1 = %d!\n", av1);
		result = FALSE;
	}
#else
	WINPR_UNUSED(av1);
#endif
#if defined(WITH_GFX_AV2)
	if (freerdp_settings_get_bool(settings, FreeRDP_GfxCodecAV2) != av2)
	{
		TEST_FAILURE("Expected GfxCodecAV2 = %d!\n", av2);
		result = FALSE;
	}
#else
	WINPR_UNUSED(av2);
#endif
	/* a codec picked: the clients' default order and its HEVC are not used */
	const UINT32 picked = (av1 && !av2) ? RDPGFX_CODEC_ORDER_AV1
	                      : (av2 && !av1)
	                          ? RDPGFX_CODEC_ORDER_AV2
	                          : freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecOrder);
	if (freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecOrder) != picked)
	{
		TEST_FAILURE("Expected GfxCodecOrder 0x%08" PRIx32 " (the codec picked), got 0x%08" PRIx32
		             "!\n",
		             picked, freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecOrder));
		result = FALSE;
	}
#if defined(WITH_GFX_AZURE)
	if (freerdp_settings_get_bool(settings, FreeRDP_GfxCodecHEVC))
	{
		TEST_FAILURE("Expected GfxCodecHEVC = FALSE with another codec picked!\n");
		result = FALSE;
	}
#endif
	return result;
}

/* the clients' own order when no codec is named (WITH_GFX_CLIENT_ORDER_DEFAULT): HEVC, AV1, AV2,
 * AVC444, AVC420, RFX, progressive, of the codecs of the build; HEVC asked for, 4:2:0 */
static BOOL check_default_order(const rdpSettings* settings)
{
	BOOL result = TRUE;
	UINT32 expected = 0;
#if defined(WITH_GFX_CLIENT_ORDER_DEFAULT)
	const UINT32 codes[] = {
#if defined(WITH_GFX_AZURE)
		3,
#endif
#if defined(WITH_GFX_AV1)
		2,
#endif
#if defined(WITH_GFX_AV2)
		1,
#endif
		4, 5, 6, 7
	};
	for (size_t x = 0; x < ARRAYSIZE(codes); x++)
		expected |= codes[x] << (4 * x);
#endif
	const UINT32 order = freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecOrder);
	if (order != expected)
	{
		TEST_FAILURE("Expected the default GfxCodecOrder 0x%08" PRIx32 ", got 0x%08" PRIx32 "!\n",
		             expected, order);
		result = FALSE;
	}
#if defined(WITH_GFX_AZURE) && defined(WITH_GFX_CLIENT_ORDER_DEFAULT)
	if (!freerdp_settings_get_bool(settings, FreeRDP_GfxCodecHEVC) ||
	    freerdp_settings_get_bool(settings, FreeRDP_GfxCodecHEVC444))
	{
		TEST_FAILURE("Expected HEVC 4:2:0 asked for by default (HEVC on, HEVC444 off)!\n");
		result = FALSE;
	}
#endif
	return result;
}

static BOOL check_settings_gfx_default_order(rdpSettings* settings)
{
	return check_default_order(settings);
}

/* what an .rdp file's autodetect leaves before the command line: the default order, HEVC on */
static void setup_settings_default_order(rdpSettings* settings)
{
	(void)freerdp_settings_set_uint32(settings, FreeRDP_GfxCodecOrder, 0x7654123);
	(void)freerdp_settings_set_bool(settings, FreeRDP_GfxCodecHEVC, TRUE);
}

#if defined(WITH_GFX_AZURE)
/* /gfx:HEVC... is a pick like the others: only the codecs named, in their order */
static BOOL check_gfx_hevc(const rdpSettings* settings, BOOL hevc444, UINT32 order, BOOL av1,
                           BOOL h264)
{
	BOOL result = TRUE;
	if (freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecOrder) != order)
	{
		TEST_FAILURE("Expected GfxCodecOrder 0x%08" PRIx32 ", got 0x%08" PRIx32 "!\n", order,
		             freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecOrder));
		result = FALSE;
	}
	if (!freerdp_settings_get_bool(settings, FreeRDP_GfxCodecHEVC) ||
	    (freerdp_settings_get_bool(settings, FreeRDP_GfxCodecHEVC444) != hevc444))
	{
		TEST_FAILURE("Expected HEVC on, HEVC444 %d!\n", hevc444);
		result = FALSE;
	}
#if defined(WITH_GFX_AV1)
	if (freerdp_settings_get_bool(settings, FreeRDP_GfxCodecAV1) != av1)
	{
		TEST_FAILURE("Expected GfxCodecAV1 = %d!\n", av1);
		result = FALSE;
	}
#else
	WINPR_UNUSED(av1);
#endif
#if defined(WITH_GFX_AV2)
	if (freerdp_settings_get_bool(settings, FreeRDP_GfxCodecAV2))
	{
		TEST_FAILURE("Expected GfxCodecAV2 = FALSE, not named!\n");
		result = FALSE;
	}
#endif
	if (freerdp_settings_get_bool(settings, FreeRDP_GfxH264) != h264)
	{
		TEST_FAILURE("Expected GfxH264 = %d!\n", h264);
		result = FALSE;
	}
	return result;
}

static BOOL check_settings_gfx_hevc_i444(rdpSettings* settings)
{
	return check_gfx_hevc(settings, TRUE, RDPGFX_CODEC_ORDER_HEVC, FALSE, FALSE) &&
	       (freerdp_settings_get_uint32(settings, FreeRDP_GfxHEVCBitDepth) == 0);
}

/* HEVC:i444:8: 8-bit asked for (the client says nothing of 10-bit) */
static BOOL check_settings_gfx_hevc_i444_8(rdpSettings* settings)
{
	return check_gfx_hevc(settings, TRUE, RDPGFX_CODEC_ORDER_HEVC, FALSE, FALSE) &&
	       (freerdp_settings_get_uint32(settings, FreeRDP_GfxHEVCBitDepth) == 8);
}

/* HEVC alone: the others not offered (like /gfx:AV1) */
static BOOL check_settings_gfx_hevc_i420(rdpSettings* settings)
{
	return check_gfx_hevc(settings, FALSE, RDPGFX_CODEC_ORDER_HEVC, FALSE, FALSE);
}

#if defined(WITH_GFX_AV1) && defined(WITH_GFX_H264)
/* freerdp-tk's HEVC entry: HEVC, then AV1, then H.264 4:2:0 */
static BOOL check_settings_gfx_hevc_av1_avc420(rdpSettings* settings)
{
	return check_gfx_hevc(settings, FALSE,
	                      RDPGFX_CODEC_ORDER_HEVC | (RDPGFX_CODEC_ORDER_AV1 << 4) |
	                          (RDPGFX_CODEC_ORDER_AVC420 << 8),
	                      TRUE, TRUE);
}
#endif
#endif
#endif /* WITH_GFX_AV1 || WITH_GFX_AV2: the strict checks are in every build */

/* What /gfx names is kept (Boss Cong, 2026-12-02: "once specified, no fallback"): the strict
 * check is on whenever a codec is named and off with none named, whatever -gfx-codec-strict
 * says; and the codecs whose chroma was named are known (a bare HEVC names none) */
static BOOL check_strict(const rdpSettings* settings, BOOL strict, UINT32 chromaNamed)
{
	BOOL result = TRUE;
	if (freerdp_settings_get_bool(settings, FreeRDP_GfxCodecStrict) != strict)
	{
		TEST_FAILURE("Expected GfxCodecStrict = %d!\n", strict);
		result = FALSE;
	}
	if (freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecChromaNamed) != chromaNamed)
	{
		TEST_FAILURE("Expected GfxCodecChromaNamed = 0x%08" PRIx32 ", got 0x%08" PRIx32 "!\n",
		             chromaNamed,
		             freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecChromaNamed));
		result = FALSE;
	}
	return result;
}

static BOOL check_strict_none(rdpSettings* settings)
{
	return check_strict(settings, FALSE, 0);
}

#if defined(WITH_GFX_AZURE) && defined(WITH_GFX_CLIENT_ORDER_DEFAULT)
/* +gfx-hevc444: the default order with HEVC 4:4:4 beside it, nothing named, not strict */
static BOOL check_offers_hevc444(rdpSettings* settings)
{
	return check_strict(settings, FALSE, 0) &&
	       ((freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecOrder) & 0x0F) ==
	        RDPGFX_CODEC_ORDER_HEVC) &&
	       freerdp_settings_get_bool(settings, FreeRDP_GfxCodecHEVC) &&
	       freerdp_settings_get_bool(settings, FreeRDP_GfxCodecHEVC444);
}

static BOOL check_offers_no_hevc444(rdpSettings* settings)
{
	return check_strict(settings, FALSE, 0) &&
	       !freerdp_settings_get_bool(settings, FreeRDP_GfxCodecHEVC444);
}

/* a codec the user named stays as named */
static BOOL check_named_i420_keeps(rdpSettings* settings)
{
	return check_strict(settings, TRUE, 1u << RDPGFX_CODEC_ORDER_HEVC) &&
	       !freerdp_settings_get_bool(settings, FreeRDP_GfxCodecHEVC444);
}
#endif

#if defined(WITH_GFX_H264)
static BOOL check_strict_avc420(rdpSettings* settings)
{
	return check_strict(settings, TRUE, 0);
}
#endif

#if defined(WITH_GFX_AV1) || defined(WITH_GFX_AV2)
#if defined(WITH_GFX_AZURE)
static BOOL check_strict_hevc_i444(rdpSettings* settings)
{
	return check_strict(settings, TRUE, 1u << RDPGFX_CODEC_ORDER_HEVC);
}

static BOOL check_strict_hevc_bare(rdpSettings* settings)
{
	return check_strict(settings, TRUE, 0) &&
	       freerdp_settings_get_bool(settings, FreeRDP_GfxCodecHEVC444);
}

#endif

#if defined(WITH_GFX_AV1)
static BOOL check_strict_av1_i420(rdpSettings* settings)
{
	return check_strict(settings, TRUE, 1u << RDPGFX_CODEC_ORDER_AV1);
}
#endif

/* the default: no codec picked, both AV codecs offered, in the clients' own order */
static BOOL check_settings_gfx_av_default(rdpSettings* settings)
{
	BOOL result = check_default_order(settings);
#if defined(WITH_GFX_AV1)
	if (!freerdp_settings_get_bool(settings, FreeRDP_GfxCodecAV1))
	{
		TEST_FAILURE("Expected GfxCodecAV1 = TRUE without a pick, but it is FALSE!\n");
		result = FALSE;
	}
#endif
#if defined(WITH_GFX_AV2)
	if (!freerdp_settings_get_bool(settings, FreeRDP_GfxCodecAV2))
	{
		TEST_FAILURE("Expected GfxCodecAV2 = TRUE without a pick, but it is FALSE!\n");
		result = FALSE;
	}
#endif
	return result;
}

#if defined(WITH_GFX_H264)
/* AVC420 picked: the AV codecs are not picked, so they are not offered */
static BOOL check_settings_gfx_avc420_only(rdpSettings* settings)
{
	BOOL result = TRUE;
	const FreeRDP_Settings_Keys_Bool off[] = {
#if defined(WITH_GFX_AV1)
		FreeRDP_GfxCodecAV1,
#endif
#if defined(WITH_GFX_AV2)
		FreeRDP_GfxCodecAV2,
#endif
		FreeRDP_GfxAVC444, FreeRDP_RemoteFxCodec, FreeRDP_GfxProgressive
	};
	for (size_t x = 0; x < ARRAYSIZE(off); x++)
	{
		if (freerdp_settings_get_bool(settings, off[x]))
		{
			TEST_FAILURE("Expected %s = FALSE with /gfx:AVC420, but it is TRUE!\n",
			             freerdp_settings_get_name_for_key(off[x]));
			result = FALSE;
		}
	}
	if (!freerdp_settings_get_bool(settings, FreeRDP_GfxH264))
	{
		TEST_FAILURE("Expected GfxH264 = TRUE, but GfxH264 = FALSE!\n");
		result = FALSE;
	}
	return result;
}
#endif
#endif

#if defined(WITH_GFX_AV1)
/* AV1 picked: AV1 alone is offered, AV2 and the other codecs are not */
static BOOL check_settings_gfx_av1(rdpSettings* settings)
{
	return check_gfx_codecs(settings, TRUE, FALSE);
}

static BOOL check_settings_gfx_av1_i420(rdpSettings* settings)
{
	BOOL result = check_gfx_codecs(settings, TRUE, FALSE);
	if (freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecAV1Profile) != 0)
	{
		TEST_FAILURE("Expected GfxCodecAV1Profile = 0 for AV1:i420!\n");
		result = FALSE;
	}
	return result;
}

/* AV1:i420:8: 4:2:0, 8-bit named (the client does not offer 10-bit) */
static BOOL check_settings_gfx_av1_i420_8(rdpSettings* settings)
{
	BOOL result = check_settings_gfx_av1_i420(settings);
	if (freerdp_settings_get_uint32(settings, FreeRDP_GfxAV1BitDepth) != 8)
	{
		TEST_FAILURE("Expected GfxAV1BitDepth = 8 for AV1:i420:8!\n");
		result = FALSE;
	}
	return result;
}

/* AV1:i444:10: 4:4:4, 10-bit named (the server must send it, or the session ends) */
static BOOL check_settings_gfx_av1_i444_10(rdpSettings* settings)
{
	BOOL result = check_gfx_codecs(settings, TRUE, FALSE);
	if (freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecAV1Profile) != 1)
	{
		TEST_FAILURE("Expected GfxCodecAV1Profile = 1 for AV1:i444:10!\n");
		result = FALSE;
	}
	if (freerdp_settings_get_uint32(settings, FreeRDP_GfxAV1BitDepth) != 10)
	{
		TEST_FAILURE("Expected GfxAV1BitDepth = 10 for AV1:i444:10!\n");
		result = FALSE;
	}
	if ((freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecChromaNamed) &
	     (1u << RDPGFX_CODEC_ORDER_AV1)) == 0)
	{
		TEST_FAILURE("Expected the AV1 chroma named for AV1:i444:10!\n");
		result = FALSE;
	}
	return result;
}

/* a bare AV1: no depth named, 8-bit unless the server is set up for 10 */
static BOOL check_settings_gfx_av1_no_depth(rdpSettings* settings)
{
	BOOL result = check_gfx_codecs(settings, TRUE, FALSE);
	if (freerdp_settings_get_uint32(settings, FreeRDP_GfxAV1BitDepth) != 0)
	{
		TEST_FAILURE("Expected GfxAV1BitDepth = 0 for a bare AV1!\n");
		result = FALSE;
	}
	return result;
}
#endif

#if defined(WITH_GFX_AV2)
/* AV2 picked: AV2 alone is offered */
static BOOL check_settings_gfx_av2(rdpSettings* settings)
{
	BOOL result = check_gfx_codecs(settings, FALSE, TRUE);
	if (freerdp_settings_get_uint32(settings, FreeRDP_GfxAV2BitDepth) != 0)
	{
		TEST_FAILURE("Expected GfxAV2BitDepth = 0 when no depth is named!\n");
		result = FALSE;
	}
	return result;
}

/* AV2:i444:10: 4:4:4, 10-bit named (the server must send it, or the session ends) */
static BOOL check_settings_gfx_av2_i444_10(rdpSettings* settings)
{
	BOOL result = check_gfx_codecs(settings, FALSE, TRUE);
	if (freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecAV2Profile) != 1)
	{
		TEST_FAILURE("Expected GfxCodecAV2Profile = 1 for AV2:i444:10!\n");
		result = FALSE;
	}
	if (freerdp_settings_get_uint32(settings, FreeRDP_GfxAV2BitDepth) != 10)
	{
		TEST_FAILURE("Expected GfxAV2BitDepth = 10 for AV2:i444:10!\n");
		result = FALSE;
	}
	if ((freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecChromaNamed) &
	     (1u << RDPGFX_CODEC_ORDER_AV2)) == 0)
	{
		TEST_FAILURE("Expected the AV2 chroma named for AV2:i444:10!\n");
		result = FALSE;
	}
	return result;
}

/* AV2:i420:8: 4:2:0, 8-bit named (the client does not offer 10-bit) */
static BOOL check_settings_gfx_av2_i420_8(rdpSettings* settings)
{
	BOOL result = check_gfx_codecs(settings, FALSE, TRUE);
	if (freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecAV2Profile) != 0)
	{
		TEST_FAILURE("Expected GfxCodecAV2Profile = 0 for AV2:i420:8!\n");
		result = FALSE;
	}
	if (freerdp_settings_get_uint32(settings, FreeRDP_GfxAV2BitDepth) != 8)
	{
		TEST_FAILURE("Expected GfxAV2BitDepth = 8 for AV2:i420:8!\n");
		result = FALSE;
	}
	return result;
}

/* AV2:off picks nothing: only AV2 goes, AV1 stays as it was */
static BOOL check_settings_gfx_av2_off(rdpSettings* settings)
{
	/* AV2:off names no codec on: the clients' default order still holds */
	BOOL result = check_default_order(settings);
#if defined(WITH_GFX_AV1)
	if (!freerdp_settings_get_bool(settings, FreeRDP_GfxCodecAV1))
	{
		TEST_FAILURE("Expected GfxCodecAV1 = TRUE after AV2:off, but it is FALSE!\n");
		result = FALSE;
	}
#endif
	if (freerdp_settings_get_bool(settings, FreeRDP_GfxCodecAV2))
	{
		TEST_FAILURE("Expected GfxCodecAV2 = FALSE after AV2:off, but it is TRUE!\n");
		result = FALSE;
	}
	return result;
}
#endif

#if defined(WITH_GFX_AV1) && defined(WITH_GFX_AV2)
static BOOL check_settings_gfx_av1_av2(rdpSettings* settings)
{
	return check_gfx_codecs(settings, TRUE, TRUE);
}
#endif

static BOOL check_settings_gfx_without_h264(rdpSettings* settings)
{
	BOOL result = TRUE;

	if (freerdp_settings_get_uint32(settings, FreeRDP_ConnectionType) != CONNECTION_TYPE_AUTODETECT)
	{
		TEST_FAILURE("Expected ConnectionType = AUTODETECT, but ConnectionType = %u!\n",
		             (unsigned)freerdp_settings_get_uint32(settings, FreeRDP_ConnectionType));
		result = FALSE;
	}

	if (freerdp_settings_get_bool(settings, FreeRDP_GfxH264) ||
	    freerdp_settings_get_bool(settings, FreeRDP_GfxAVC444) ||
	    freerdp_settings_get_bool(settings, FreeRDP_GfxAVC444v2))
	{
		TEST_FAILURE(
		    "Expected the H.264 codecs off as /gfx asked, but /network:auto turned them on!\n");
		result = FALSE;
	}

	if (!freerdp_settings_get_bool(settings, FreeRDP_GfxProgressive))
	{
		TEST_FAILURE("Expected GfxProgressive = TRUE, but GfxProgressive = FALSE!\n");
		result = FALSE;
	}

	return result;
}

static BOOL check_settings_network_auto_h264(rdpSettings* settings)
{
	BOOL result = TRUE;

	if (!freerdp_settings_get_bool(settings, FreeRDP_GfxH264) ||
	    !freerdp_settings_get_bool(settings, FreeRDP_GfxAVC444))
	{
		TEST_FAILURE("Expected /network:auto alone to turn the H.264 codecs on!\n");
		result = FALSE;
	}

	return result;
}

/* WITH_GFX_H264_DEFAULT=OFF: no codec asked for, H.264 stays off */
static BOOL check_settings_h264_off_by_default(rdpSettings* settings)
{
	BOOL result = TRUE;
	const FreeRDP_Settings_Keys_Bool off[] = { FreeRDP_GfxH264, FreeRDP_GfxAVC444,
		                                       FreeRDP_GfxAVC444v2 };
	for (size_t x = 0; x < ARRAYSIZE(off); x++)
	{
		if (freerdp_settings_get_bool(settings, off[x]))
		{
			TEST_FAILURE("Expected %s = FALSE without WITH_GFX_H264_DEFAULT, but it is TRUE!\n",
			             freerdp_settings_get_name_for_key(off[x]));
			result = FALSE;
		}
	}
	if (!freerdp_settings_get_bool(settings, FreeRDP_SupportGraphicsPipeline))
	{
		TEST_FAILURE("Expected the graphics pipeline on by default, but it is off!\n");
		result = FALSE;
	}
	return result;
}

/* /gfx:AVC444 turns AVC444 on, with or without WITH_GFX_H264_DEFAULT */
static BOOL check_settings_gfx_avc444_asked(rdpSettings* settings)
{
	BOOL result = TRUE;
	if (!freerdp_settings_get_bool(settings, FreeRDP_GfxAVC444) ||
	    !freerdp_settings_get_bool(settings, FreeRDP_GfxAVC444v2))
	{
		TEST_FAILURE("Expected /gfx:AVC444 to turn AVC444 on!\n");
		result = FALSE;
	}
	return result;
}

#if defined(WITH_RDPEUDP)
static BOOL check_multitransport_udp(rdpSettings* settings, BOOL expected)
{
	BOOL result = TRUE;
	if (!freerdp_settings_get_bool(settings, FreeRDP_SupportMultitransport))
	{
		TEST_FAILURE("Expected SupportMultitransport = TRUE, but it is FALSE!\n");
		result = FALSE;
	}
	if (freerdp_settings_get_bool(settings, FreeRDP_SupportMultitransportUdp) != expected)
	{
		TEST_FAILURE("Expected SupportMultitransportUdp = %s, but it is %s!\n",
		             expected ? "TRUE" : "FALSE", expected ? "FALSE" : "TRUE");
		result = FALSE;
	}
	return result;
}

/* no /multitransport: UDP only when built with WITH_RDPEUDP_DEFAULT */
static BOOL check_settings_multitransport_default(rdpSettings* settings)
{
#if defined(WITH_RDPEUDP_DEFAULT)
	return check_multitransport_udp(settings, TRUE);
#else
	return check_multitransport_udp(settings, FALSE);
#endif
}

/* /multitransport:udp and :udp-preferred allow the switch, with or without WITH_RDPEUDP_DEFAULT */
static BOOL check_settings_multitransport_udp(rdpSettings* settings)
{
	return check_multitransport_udp(settings, TRUE);
}

/* /multitransport:tcp-only declines the switch, with or without WITH_RDPEUDP_DEFAULT */
static BOOL check_settings_multitransport_tcp_only(rdpSettings* settings)
{
	return check_multitransport_udp(settings, FALSE);
}
#endif

#if defined(WITH_QUIC) && defined(WITH_RDPEUDP)
/* /transport: the mode, and what it means for QUIC and the server's UDP */
static BOOL check_transport(const rdpSettings* settings, UINT32 mode, BOOL quic, BOOL udp,
                            UINT32 flags)
{
	const UINT32 gotMode = freerdp_settings_get_uint32(settings, FreeRDP_TransportMode);
	const BOOL gotQuic = freerdp_settings_get_bool(settings, FreeRDP_QuicTransport);
	const BOOL gotUdp = freerdp_settings_get_bool(settings, FreeRDP_SupportMultitransport) &&
	                    freerdp_settings_get_bool(settings, FreeRDP_SupportMultitransportUdp);
	const UINT32 gotFlags = freerdp_settings_get_uint32(settings, FreeRDP_MultitransportFlags);
	if ((gotMode != mode) || (gotQuic != quic) || (gotUdp != udp) ||
	    ((flags != 0) && (gotFlags != flags)))
	{
		TEST_FAILURE("transport: mode %" PRIu32 " quic %d udp %d flags 0x%08" PRIx32
		             ", want mode %" PRIu32 " quic %d udp %d flags 0x%08" PRIx32 "\n",
		             gotMode, gotQuic, gotUdp, gotFlags, mode, quic, udp, flags);
		return FALSE;
	}
	return TRUE;
}

#define SOFTSYNC_FLAGS (TRANSPORT_TYPE_UDP_FECR | SOFTSYNC_TCP_TO_UDP)

static BOOL check_transport_auto(rdpSettings* settings)
{
	return check_transport(settings, FREERDP_TRANSPORT_MODE_AUTO, TRUE, TRUE, SOFTSYNC_FLAGS);
}

static BOOL check_transport_quic(rdpSettings* settings)
{
	return check_transport(settings, FREERDP_TRANSPORT_MODE_QUIC, TRUE, FALSE, 0);
}

static BOOL check_transport_quic_port(rdpSettings* settings)
{
	return check_transport(settings, FREERDP_TRANSPORT_MODE_QUIC, TRUE, FALSE, 0) &&
	       (freerdp_settings_get_uint32(settings, FreeRDP_QuicPort) == 4000);
}

static BOOL check_transport_tcp_udp(rdpSettings* settings)
{
	return check_transport(settings, FREERDP_TRANSPORT_MODE_TCP_UDP, FALSE, TRUE, SOFTSYNC_FLAGS);
}

static BOOL check_transport_tcp_udp_preferred(rdpSettings* settings)
{
	return check_transport(settings, FREERDP_TRANSPORT_MODE_TCP_UDP, FALSE, TRUE,
	                       SOFTSYNC_FLAGS | TRANSPORT_TYPE_UDP_PREFERRED);
}

static BOOL check_transport_tcp(rdpSettings* settings)
{
	return check_transport(settings, FREERDP_TRANSPORT_MODE_TCP, FALSE, FALSE, 0);
}

/* /quic alone: auto, as /quic always behaved; UDP as /multitransport says */
static BOOL check_transport_quic_alone(rdpSettings* settings)
{
	return (freerdp_settings_get_uint32(settings, FreeRDP_TransportMode) ==
	        FREERDP_TRANSPORT_MODE_AUTO) &&
	       freerdp_settings_get_bool(settings, FreeRDP_QuicTransport) &&
	       check_settings_multitransport_default(settings);
}

/* neither: no mode, nothing changes */
static BOOL check_transport_unset(rdpSettings* settings)
{
	return (freerdp_settings_get_uint32(settings, FreeRDP_TransportMode) ==
	        FREERDP_TRANSPORT_MODE_UNSET) &&
	       !freerdp_settings_get_bool(settings, FreeRDP_QuicTransport) &&
	       check_settings_multitransport_default(settings);
}
#endif

/* /screens-on-server: the wish, and the statistics channel the answer comes on */
static BOOL check_screens(const rdpSettings* settings, UINT32 wish, BOOL astats)
{
	const UINT32 got = freerdp_settings_get_uint32(settings, FreeRDP_ScreensOnServer);
#if defined(CHANNEL_ASTATS_CLIENT)
	const BOOL gotAstats =
	    freerdp_dynamic_channel_collection_find(settings, ASTATS_CHANNEL_NAME) != nullptr;
#else
	const BOOL gotAstats = astats;
#endif
	if ((got != wish) || (gotAstats != astats))
	{
		TEST_FAILURE("screens on the server: %" PRIu32 " astats %d, want %" PRIu32 " %d\n", got,
		             gotAstats, wish, astats);
		return FALSE;
	}
	return TRUE;
}

static BOOL check_screens_auto(rdpSettings* settings)
{
	return check_screens(settings, ASTATS_SCREENS_AUTO, TRUE);
}

static BOOL check_screens_make(rdpSettings* settings)
{
	return check_screens(settings, ASTATS_SCREENS_MAKE, TRUE);
}

static BOOL check_screens_keep(rdpSettings* settings)
{
	return check_screens(settings, ASTATS_SCREENS_KEEP, TRUE);
}

static BOOL check_screens_unset(rdpSettings* settings)
{
	return check_screens(settings, ASTATS_SCREENS_UNSET, FALSE);
}

static BOOL check_settings_modem_with_fonts(rdpSettings* settings)
{
	BOOL result = TRUE;

	if (freerdp_settings_get_uint32(settings, FreeRDP_ConnectionType) != CONNECTION_TYPE_MODEM)
	{
		TEST_FAILURE("Expected ConnectionType = MODEM, but ConnectionType = %u!\n",
		             (unsigned)freerdp_settings_get_uint32(settings, FreeRDP_ConnectionType));
		result = FALSE;
	}

	if (!freerdp_settings_get_bool(settings, FreeRDP_AllowFontSmoothing))
	{
		TEST_FAILURE("Expected AllowFontSmoothing = TRUE as +fonts asked, but /network:modem "
		             "turned it off!\n");
		result = FALSE;
	}

	if (!freerdp_settings_get_bool(settings, FreeRDP_DisableWallpaper))
	{
		TEST_FAILURE("Expected DisableWallpaper = TRUE, the default of /network:modem!\n");
		result = FALSE;
	}

	return result;
}

/* Mirrors the position bits private to parse_floatbar_options() in cmdline.c. */
#define FLOATBAR_FLAG_POSITION_MASK 0xC0u
#define FLOATBAR_FLAG_POSITION_LEFT 0x40u
#define FLOATBAR_FLAG_POSITION_RIGHT 0x80u

WINPR_ATTR_NODISCARD
static BOOL check_floatbar_position(rdpSettings* settings, UINT32 expected_position_bits)
{
	const UINT32 floatbar = freerdp_settings_get_uint32(settings, FreeRDP_Floatbar);
	const UINT32 actual_position_bits = floatbar & FLOATBAR_FLAG_POSITION_MASK;

	if (actual_position_bits != expected_position_bits)
	{
		TEST_FAILURE("Expected Floatbar position bits 0x%02" PRIx32 ", got 0x%02" PRIx32
		             " (Floatbar=0x%08" PRIx32 ")\n",
		             expected_position_bits, actual_position_bits, floatbar);
		return FALSE;
	}

	return TRUE;
}

WINPR_ATTR_NODISCARD
static BOOL check_settings_floatbar_position_default(rdpSettings* settings)
{
	return check_floatbar_position(settings, 0);
}

WINPR_ATTR_NODISCARD
static BOOL check_settings_floatbar_position_left(rdpSettings* settings)
{
	return check_floatbar_position(settings, FLOATBAR_FLAG_POSITION_LEFT);
}

WINPR_ATTR_NODISCARD
static BOOL check_settings_floatbar_position_right(rdpSettings* settings)
{
	return check_floatbar_position(settings, FLOATBAR_FLAG_POSITION_RIGHT);
}

typedef struct
{
	int expected_status;
	validate_settings_pr validate_settings;
	const char* command_line[128];
	struct
	{
		int index;
		const char* expected_value;
	} modified_arguments[8];
	setup_settings_pr setup_settings;
} test;

/* the microphone: on = audin listed (AudioCapture follows it when the channels load); off = no
 * audin and AudioCapture off, which would load audin by itself (an .rdp file sets it) */
static BOOL check_mic(const rdpSettings* settings, BOOL on, const char* arg)
{
	const ADDIN_ARGV* audin = freerdp_dynamic_channel_collection_find(settings, AUDIN_CHANNEL_NAME);
	const BOOL capture = freerdp_settings_get_bool(settings, FreeRDP_AudioCapture);
	if (on ? (audin == nullptr) : ((audin != nullptr) || capture))
	{
		TEST_FAILURE("microphone: audin %s, AudioCapture %d, expected %s\n",
		             audin ? "loaded" : "not loaded", capture, on ? "on" : "off");
		return FALSE;
	}
	if (arg && ((audin->argc != 2) || (strcmp(audin->argv[1], arg) != 0)))
	{
		TEST_FAILURE("microphone: audin argument %s, expected %s\n",
		             (audin->argc > 1) ? audin->argv[1] : "(none)", arg);
		return FALSE;
	}
	if (on && !arg && (audin->argc != 1))
	{
		TEST_FAILURE("microphone: %d audin arguments, expected none\n", audin->argc);
		return FALSE;
	}
	return TRUE;
}

static BOOL check_mic_on(rdpSettings* settings)
{
	return check_mic(settings, TRUE, nullptr);
}

static BOOL check_mic_on_alsa(rdpSettings* settings)
{
	return check_mic(settings, TRUE, "sys:alsa");
}

static BOOL check_mic_off(rdpSettings* settings)
{
	return check_mic(settings, FALSE, nullptr);
}

static BOOL check_bool(const rdpSettings* settings, FreeRDP_Settings_Keys_Bool key, BOOL expected)
{
	if (freerdp_settings_get_bool(settings, key) != expected)
	{
		TEST_FAILURE("%s is %d, expected %d\n", freerdp_settings_get_name_for_key(key), !expected,
		             expected);
		return FALSE;
	}
	return TRUE;
}

static BOOL check_sound_off(rdpSettings* settings)
{
	if (freerdp_static_channel_collection_find(settings, RDPSND_CHANNEL_NAME) ||
	    freerdp_dynamic_channel_collection_find(settings, RDPSND_CHANNEL_NAME))
	{
		TEST_FAILURE("rdpsnd still listed after -sound\n");
		return FALSE;
	}
	return check_bool(settings, FreeRDP_AudioPlayback, FALSE);
}

static BOOL check_sound_on(rdpSettings* settings)
{
	if (!freerdp_static_channel_collection_find(settings, RDPSND_CHANNEL_NAME))
	{
		TEST_FAILURE("rdpsnd not listed after /sound\n");
		return FALSE;
	}
	return TRUE;
}

static BOOL check_device(rdpSettings* settings, UINT32 type, FreeRDP_Settings_Keys_Bool key,
                         BOOL on)
{
	const BOOL listed = freerdp_device_collection_find_type(settings, type) != nullptr;
	if (listed != on)
	{
		TEST_FAILURE("%s device %s, expected %s\n", freerdp_rdpdr_dtyp_string(type),
		             listed ? "listed" : "not listed", on ? "listed" : "none");
		return FALSE;
	}
	return on || check_bool(settings, key, FALSE);
}

static BOOL check_devices_off(rdpSettings* settings)
{
	return check_device(settings, RDPDR_DTYP_SMARTCARD, FreeRDP_RedirectSmartCards, FALSE) &&
	       check_device(settings, RDPDR_DTYP_PRINT, FreeRDP_RedirectPrinters, FALSE) &&
	       check_device(settings, RDPDR_DTYP_SERIAL, FreeRDP_RedirectSerialPorts, FALSE);
}

static BOOL check_smartcard_on(rdpSettings* settings)
{
	return check_device(settings, RDPDR_DTYP_SMARTCARD, FreeRDP_RedirectSmartCards, TRUE);
}

static BOOL check_channels_flags_off(rdpSettings* settings)
{
	return check_bool(settings, FreeRDP_SupportSSHAgentChannel, FALSE) &&
	       check_bool(settings, FreeRDP_SupportEchoChannel, FALSE) &&
	       check_bool(settings, FreeRDP_SupportVideoOptimized, FALSE) &&
	       check_bool(settings, FreeRDP_SupportGeometryTracking, FALSE);
}

static BOOL check_ssh_agent_on(rdpSettings* settings)
{
	return check_bool(settings, FreeRDP_SupportSSHAgentChannel, TRUE);
}

/* an .rdp file (redirectsmartcards, redirectprinters, redirectcomports) sets these first */
static void setup_devices_from_rdp_file(rdpSettings* settings)
{
	(void)freerdp_settings_set_bool(settings, FreeRDP_RedirectSmartCards, TRUE);
	(void)freerdp_settings_set_bool(settings, FreeRDP_RedirectPrinters, TRUE);
	(void)freerdp_settings_set_bool(settings, FreeRDP_RedirectSerialPorts, TRUE);
}

static BOOL check_gfx_off(rdpSettings* settings)
{
	return check_bool(settings, FreeRDP_SupportGraphicsPipeline, FALSE);
}

static BOOL check_gfx_on(rdpSettings* settings)
{
	return check_bool(settings, FreeRDP_SupportGraphicsPipeline, TRUE);
}

/* an .rdp file's audiocapturemode:i:1 sets this before the command line */
static void setup_mic_from_rdp_file(rdpSettings* settings)
{
	(void)freerdp_settings_set_bool(settings, FreeRDP_AudioCapture, TRUE);
}

// NOLINTBEGIN(bugprone-suspicious-missing-comma)
/* /gfx:progressive,RFX: in that order, those two offered, nothing else */
static BOOL check_settings_gfx_codec_order(rdpSettings* settings)
{
	BOOL result = TRUE;
	const UINT32 order = RDPGFX_CODEC_ORDER_PROGRESSIVE | (RDPGFX_CODEC_ORDER_RFX << 4);
	if (freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecOrder) != order)
	{
		TEST_FAILURE("Expected GfxCodecOrder = 0x%08" PRIx32 ", got 0x%08" PRIx32 "!\n", order,
		             freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecOrder));
		result = FALSE;
	}
	if (!freerdp_settings_get_bool(settings, FreeRDP_SupportGraphicsPipeline) ||
	    !freerdp_settings_get_bool(settings, FreeRDP_GfxProgressive) ||
	    !freerdp_settings_get_bool(settings, FreeRDP_RemoteFxCodec))
	{
		TEST_FAILURE("Expected the graphics pipeline, progressive and RFX on!\n");
		result = FALSE;
	}
	const FreeRDP_Settings_Keys_Bool off[] = {
#if defined(WITH_GFX_AV1)
		FreeRDP_GfxCodecAV1,
#endif
#if defined(WITH_GFX_AV2)
		FreeRDP_GfxCodecAV2,
#endif
		FreeRDP_GfxH264, FreeRDP_GfxAVC444, FreeRDP_GfxAVC444v2
	};
	for (size_t x = 0; x < ARRAYSIZE(off); x++)
	{
		if (freerdp_settings_get_bool(settings, off[x]))
		{
			TEST_FAILURE("Expected %s = FALSE, /gfx: does not name it!\n",
			             freerdp_settings_get_name_for_key(off[x]));
			result = FALSE;
		}
	}
	return result;
}

#if defined(WITH_GFX_AV1) && defined(WITH_GFX_AV2)
/* /gfx:AV1,AV2: AV1 first, both offered */
static BOOL check_settings_gfx_codec_order_av(rdpSettings* settings)
{
	BOOL result = TRUE;
	const UINT32 order = RDPGFX_CODEC_ORDER_AV1 | (RDPGFX_CODEC_ORDER_AV2 << 4);
	if ((freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecOrder) != order) ||
	    !freerdp_settings_get_bool(settings, FreeRDP_GfxCodecAV1) ||
	    !freerdp_settings_get_bool(settings, FreeRDP_GfxCodecAV2) ||
	    freerdp_settings_get_bool(settings, FreeRDP_GfxProgressive))
	{
		TEST_FAILURE("Expected AV1 then AV2, both on and nothing else!\n");
		result = FALSE;
	}
	return result;
}
#endif

#if defined(WITH_GFX_AV1) && defined(WITH_GFX_AV2) && defined(WITH_GFX_AZURE) && \
    defined(WITH_GFX_H264)
/* A /gfx: list is exactly the codecs it names, in that order (Boss Cong, 2026-12-12: "just pass
 * what we choose for encoding, never pass something as off"): every codec not named is off, AV1
 * and AV2 too, and the strict check is on. An old caller's AV1:off or AV2:off in such a list
 * changes nothing. */
static BOOL check_gfx_exact(const rdpSettings* settings, const RDPGFX_CODEC_ORDER* named,
                            size_t count)
{
	WINPR_ASSERT(named);
	BOOL result = TRUE;
	UINT32 order = 0;
	UINT32 on = 0;
	for (size_t x = 0; x < count; x++)
	{
		order |= ((UINT32)named[x]) << (4 * x);
		on |= 1u << named[x];
	}
	if (freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecOrder) != order)
	{
		TEST_FAILURE("Expected GfxCodecOrder 0x%08" PRIx32 " (the codecs named), got 0x%08" PRIx32
		             "!\n",
		             order, freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecOrder));
		result = FALSE;
	}

	const struct
	{
		RDPGFX_CODEC_ORDER code;
		FreeRDP_Settings_Keys_Bool key;
	} codecs[] = { { RDPGFX_CODEC_ORDER_HEVC, FreeRDP_GfxCodecHEVC },
		           { RDPGFX_CODEC_ORDER_AV1, FreeRDP_GfxCodecAV1 },
		           { RDPGFX_CODEC_ORDER_AV2, FreeRDP_GfxCodecAV2 },
		           { RDPGFX_CODEC_ORDER_AVC444, FreeRDP_GfxAVC444 },
		           { RDPGFX_CODEC_ORDER_AVC444, FreeRDP_GfxAVC444v2 },
		           { RDPGFX_CODEC_ORDER_AVC420, FreeRDP_GfxH264 },
		           { RDPGFX_CODEC_ORDER_RFX, FreeRDP_RemoteFxCodec },
		           { RDPGFX_CODEC_ORDER_PROGRESSIVE, FreeRDP_GfxProgressive } };
	for (size_t x = 0; x < ARRAYSIZE(codecs); x++)
	{
		const BOOL expected = (on & (1u << codecs[x].code)) != 0;
		if (freerdp_settings_get_bool(settings, codecs[x].key) != expected)
		{
			TEST_FAILURE("Expected %s = %s: the list %s it!\n",
			             freerdp_settings_get_name_for_key(codecs[x].key),
			             expected ? "TRUE" : "FALSE", expected ? "names" : "does not name");
			result = FALSE;
		}
	}
	if (!freerdp_settings_get_bool(settings, FreeRDP_GfxCodecStrict))
	{
		TEST_FAILURE("Expected the strict check on: the list names codecs!\n");
		result = FALSE;
	}
	return result;
}

/* rdp-kit-client 20261207.3 (AV1:off, AV2:off after the ticked rows) and the same list without
 * them: HEVC 4:2:0, then H.264 4:4:4 and its 4:2:0 */
static BOOL check_settings_gfx_exact_hevc_avc(rdpSettings* settings)
{
	const RDPGFX_CODEC_ORDER named[] = { RDPGFX_CODEC_ORDER_HEVC, RDPGFX_CODEC_ORDER_AVC444,
		                                 RDPGFX_CODEC_ORDER_AVC420 };
	return check_gfx_exact(settings, named, ARRAYSIZE(named)) &&
	       !freerdp_settings_get_bool(settings, FreeRDP_GfxCodecHEVC444);
}

/* FreeRDP Web (AV2:off, AV1:off before the ticked rows) and the same list without them */
static BOOL check_settings_gfx_exact_web(rdpSettings* settings)
{
	const RDPGFX_CODEC_ORDER named[] = { RDPGFX_CODEC_ORDER_HEVC, RDPGFX_CODEC_ORDER_AVC444,
		                                 RDPGFX_CODEC_ORDER_AVC420, RDPGFX_CODEC_ORDER_PROGRESSIVE,
		                                 RDPGFX_CODEC_ORDER_RFX };
	return check_gfx_exact(settings, named, ARRAYSIZE(named)) &&
	       freerdp_settings_get_bool(settings, FreeRDP_GfxCodecHEVC444);
}

/* AV2 named first comes first: the order is the list's, not the build's default */
static BOOL check_settings_gfx_exact_av2_first(rdpSettings* settings)
{
	const RDPGFX_CODEC_ORDER named[] = { RDPGFX_CODEC_ORDER_AV2, RDPGFX_CODEC_ORDER_HEVC,
		                                 RDPGFX_CODEC_ORDER_AV1, RDPGFX_CODEC_ORDER_AVC420 };
	return check_gfx_exact(settings, named, ARRAYSIZE(named));
}

/* AV1 named, AV2 and HEVC not: both off */
static BOOL check_settings_gfx_exact_av1_rfx(rdpSettings* settings)
{
	const RDPGFX_CODEC_ORDER named[] = { RDPGFX_CODEC_ORDER_AV1, RDPGFX_CODEC_ORDER_RFX };
	return check_gfx_exact(settings, named, ARRAYSIZE(named));
}

/* H.264 4:4:4 alone: no AVC420, no AV codec */
static BOOL check_settings_gfx_exact_avc444(rdpSettings* settings)
{
	const RDPGFX_CODEC_ORDER named[] = { RDPGFX_CODEC_ORDER_AVC444 };
	return check_gfx_exact(settings, named, ARRAYSIZE(named));
}

/* a list of ":off" only names no codec: the old meaning stays, the build's default order less
 * that codec, and the server chooses (no strict check) */
static BOOL check_settings_gfx_only_av1_off(rdpSettings* settings)
{
	BOOL result = TRUE;
	if (freerdp_settings_get_bool(settings, FreeRDP_GfxCodecAV1) ||
	    !freerdp_settings_get_bool(settings, FreeRDP_GfxCodecAV2) ||
	    !freerdp_settings_get_bool(settings, FreeRDP_GfxCodecHEVC))
	{
		TEST_FAILURE("Expected /gfx:AV1:off to turn AV1 off and leave AV2 and HEVC on!\n");
		result = FALSE;
	}
	if (freerdp_settings_get_bool(settings, FreeRDP_GfxCodecStrict))
	{
		TEST_FAILURE("Expected no strict check: /gfx:AV1:off names no codec!\n");
		result = FALSE;
	}
	return result;
}
#endif

#if defined(WITH_GFX_AV1)
static BOOL check_codec_first(rdpSettings* settings, const char* expected)
{
	const char* value = freerdp_settings_get_string(settings, FreeRDP_GfxCodecFirst);
	if ((!expected && value) || (expected && (!value || (strcmp(value, expected) != 0))))
	{
		TEST_FAILURE("Expected /codec-first %s, got %s!\n", expected ? expected : "(none)",
		             value ? value : "(none)");
		return FALSE;
	}
	return TRUE;
}

/* /codec-first:software */
static BOOL check_settings_codec_first_software(rdpSettings* settings)
{
	return check_codec_first(settings, "software");
}

/* /codec-first:hardware:1,0: device 1 of /codec-list, then device 0 */
static BOOL check_settings_codec_first_devices(rdpSettings* settings)
{
	return check_codec_first(settings, "hardware:1,0");
}

/* the default, and what a refused /codec-first leaves: none (hardware first, any device) */
static BOOL check_settings_codec_first_hardware(rdpSettings* settings)
{
	return check_codec_first(settings, nullptr);
}
#endif

/* a refused /gfx: list: no order */
static BOOL check_settings_no_codec_order(rdpSettings* settings)
{
	if (freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecOrder) != 0)
	{
		TEST_FAILURE("Expected no GfxCodecOrder after a refused /gfx: list!\n");
		return FALSE;
	}
	return TRUE;
}

#if defined(CHANNEL_RDPECAM_CLIENT)
/* /dvc:rdpecam,device:<id>,device:<id>: the channel gets both ids, as given */
static BOOL check_settings_rdpecam_devices(rdpSettings* settings)
{
	const ADDIN_ARGV* args = freerdp_dynamic_channel_collection_find(settings, "rdpecam");
	if (!args || (args->argc != 3))
		return FALSE;
	return (strcmp(args->argv[1], "device:usb-0000:00:14.0-1") == 0) &&
	       (strcmp(args->argv[2], "device:avf-1A2B3C4D") == 0);
}
#endif

static const test tests[] = {
	{ 0,
	  check_screens_auto,
	  { "testfreerdp", "/screens-on-server:auto", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_screens_make,
	  { "testfreerdp", "/screens-on-server:MAKE", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_screens_keep,
	  { "testfreerdp", "/astats", "/screens-on-server:keep", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_screens_unset,
	  { "testfreerdp", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR,
	  nullptr,
	  { "testfreerdp", "/screens-on-server:own", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_STATUS_PRINT_HELP,
	  check_settings_smartcard_no_redirection,
	  { "testfreerdp", "--help", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_STATUS_PRINT_HELP,
	  check_settings_smartcard_no_redirection,
	  { "testfreerdp", "/help", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_STATUS_PRINT_HELP,
	  check_settings_smartcard_no_redirection,
	  { "testfreerdp", "-help", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_STATUS_PRINT_VERSION,
	  check_settings_smartcard_no_redirection,
	  { "testfreerdp", "--version", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_STATUS_PRINT_VERSION,
	  check_settings_smartcard_no_redirection,
	  { "testfreerdp", "/version", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_STATUS_PRINT_VERSION,
	  check_settings_smartcard_no_redirection,
	  { "testfreerdp", "-version", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_smartcard_no_redirection,
	  { "testfreerdp", "-v", "test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_smartcard_no_redirection,
	  { "testfreerdp", "--v", "test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_smartcard_no_redirection,
	  { "testfreerdp", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_smartcard_no_redirection,
	  { "testfreerdp", "/sound", "/drive:media," DRIVE_REDIRECT_PATH, "/v:test.freerdp.com",
	    nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_smartcard_no_redirection,
	  { "testfreerdp", "-u", "test", "-p", "test", "-v", "test.freerdp.com", nullptr },
	  { { 4, "****" }, WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_smartcard_no_redirection,
	  { "testfreerdp", "/u:test", "/p:test", "/v:test.freerdp.com", nullptr },
	  { { 2, "/p:****" }, WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR_NO_KEYWORD,
	  check_settings_smartcard_no_redirection,
	  { "testfreerdp", "-invalid", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR_NO_KEYWORD,
	  check_settings_smartcard_no_redirection,
	  { "testfreerdp", "--invalid", nullptr },
	  { WINPR_C_ARRAY_INIT } },
#if defined(WITH_FREERDP_DEPRECATED_CMDLINE)
	{ COMMAND_LINE_STATUS_PRINT,
	  check_settings_smartcard_no_redirection,
	  { "testfreerdp", "/kbd-list", 0 },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_STATUS_PRINT,
	  check_settings_smartcard_no_redirection,
	  { "testfreerdp", "/monitor-list", 0 },
	  { WINPR_C_ARRAY_INIT } },
#endif
	{ COMMAND_LINE_STATUS_PRINT,
	  check_settings_smartcard_no_redirection,
	  { "testfreerdp", "/list:kbd", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_STATUS_PRINT,
	  check_settings_smartcard_no_redirection,
	  { "testfreerdp", "/list:monitor", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	/* the microphone: every form of the switch; a minus never switches it on */
	{ 0, check_mic_off, { "testfreerdp", "/v:test.freerdp.com", nullptr }, { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_mic_on,
	  { "testfreerdp", "/microphone", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_mic_on,
	  { "testfreerdp", "+microphone", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_mic_on,
	  { "testfreerdp", "/mic", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_mic_on,
	  { "testfreerdp", "/microphone:on", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_mic_on_alsa,
	  { "testfreerdp", "/microphone:sys:alsa", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_mic_on_alsa,
	  { "testfreerdp", "+mic:sys:alsa", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_mic_off,
	  { "testfreerdp", "-microphone", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_mic_off,
	  { "testfreerdp", "-mic", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_mic_off,
	  { "testfreerdp", "/microphone:off", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_mic_off,
	  { "testfreerdp", "/mic:OFF", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_mic_off,
	  { "testfreerdp", "/microphone:sys:alsa", "-microphone", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_mic_on,
	  { "testfreerdp", "-microphone", "/microphone", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_mic_off,
	  { "testfreerdp", "-microphone", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT },
	  setup_mic_from_rdp_file },
	{ COMMAND_LINE_ERROR_UNEXPECTED_VALUE,
	  nullptr,
	  { "testfreerdp", "-microphone:sys:alsa", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR_UNEXPECTED_VALUE,
	  nullptr,
	  { "testfreerdp", "-mic:off", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	/* GFX: -gfx is off like every other switch (freerdp-tk's "GFX off" sends it) */
	{ 0,
	  check_gfx_off,
	  { "testfreerdp", "-gfx", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_gfx_off,
	  { "testfreerdp", "/gfx:off", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_gfx_on,
	  { "testfreerdp", "/gfx", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_gfx_on,
	  { "testfreerdp", "+gfx", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_gfx_on,
	  { "testfreerdp", "/gfx:on", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0, check_gfx_on, { "testfreerdp", "/v:test.freerdp.com", nullptr }, { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR_UNEXPECTED_VALUE,
	  nullptr,
	  { "testfreerdp", "-gfx:AVC420", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
/* /gfx-h264 is one of the deprecated options (cmdline.h): unknown without them */
#if defined(WITH_GFX_H264) && defined(WITH_FREERDP_DEPRECATED_COMMANDLINE)
	{ 0,
	  check_gfx_off,
	  { "testfreerdp", "-gfx-h264", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
#endif
	/* every device switch: a minus is off, never on; a minus with a value is refused */
	{ 0,
	  check_sound_off,
	  { "testfreerdp", "-sound", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_sound_off,
	  { "testfreerdp", "/sound:sys:alsa", "/audio:off", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_sound_on,
	  { "testfreerdp", "-sound", "+sound", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_devices_off,
	  { "testfreerdp", "-smartcard", "-printer", "-serial", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT },
	  setup_devices_from_rdp_file },
	{ 0,
	  check_devices_off,
	  { "testfreerdp", "/smartcard", "/printer", "/tty:COM1,/dev/null", "-smartcard", "-printer",
	    "-tty", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_smartcard_on,
	  { "testfreerdp", "/smartcard", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_channels_flags_off,
	  { "testfreerdp", "-ssh-agent", "-echo", "-video", "-geometry", "/v:test.freerdp.com",
	    nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_ssh_agent_on,
	  { "testfreerdp", "/ssh-agent", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR_UNEXPECTED_VALUE,
	  nullptr,
	  { "testfreerdp", "-usb:id:0781:5591", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR_UNEXPECTED_VALUE,
	  nullptr,
	  { "testfreerdp", "-drive:home," DRIVE_REDIRECT_PATH, "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR_UNEXPECTED_VALUE,
	  nullptr,
	  { "testfreerdp", "-sound:sys:alsa", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR_UNEXPECTED_VALUE,
	  nullptr,
	  { "testfreerdp", "-clipboard:direction-to:all", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR_UNEXPECTED_VALUE,
	  nullptr,
	  { "testfreerdp", "-dvc:rdpecam", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_smartcard_no_redirection,
	  { "testfreerdp", "/sound", "/drive:media:" DRIVE_REDIRECT_PATH, "/v:test.freerdp.com",
	    nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_smartcard_no_redirection,
	  { "testfreerdp", "/sound", "/drive:media,/foo/bar/blabla", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_gateway_response_timeout_default,
	  { "testfreerdp", "/gateway:type:arm,g:gw.contoso.com", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_gateway_response_timeout_custom,
	  { "testfreerdp", "/gateway:type:arm,g:gw.contoso.com,timeout:120000", "/v:test.freerdp.com",
	    nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_gateway_response_timeout_custom,
	  { "testfreerdp", "/gateway:type:http,g:gw.contoso.com,timeout:120000", "/v:test.freerdp.com",
	    nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR,
	  check_settings_gateway_response_timeout_default,
	  { "testfreerdp", "/gateway:type:arm,g:gw.contoso.com,timeout:0", "/v:test.freerdp.com",
	    nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR,
	  check_settings_gateway_response_timeout_default,
	  { "testfreerdp", "/gateway:type:arm,g:gw.contoso.com,timeout:abc", "/v:test.freerdp.com",
	    nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_gateway_same_credentials,
	  { "testfreerdp", "/gateway:g:gw.contoso.com", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_gateway_separate_credentials,
	  { "testfreerdp", "/gateway:u:test,g:gw.contoso.com", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_aad_user_agent,
	  { "testfreerdp", "/azure:tenantid:common,\"user-agent:TestAgent/1.0 (KHTML, like Gecko)\"",
	    "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_multimon_disabled,
	  { "testfreerdp", DISABLED_DISPLAY_OPTIONS_RDP, "/multimon:off", nullptr },
	  { WINPR_C_ARRAY_INIT },
	  setup_settings_multimon_force },
	{ 0,
	  check_settings_multimon_disabled,
	  { "testfreerdp", DISABLED_DISPLAY_OPTIONS_RDP, "-multimon", nullptr },
	  { WINPR_C_ARRAY_INIT },
	  setup_settings_multimon_force },
	{ 0,
	  check_settings_smart_sizing_disabled,
	  { "testfreerdp", DISABLED_DISPLAY_OPTIONS_RDP, "-smart-sizing", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_smart_sizing_disabled,
	  { "testfreerdp", DISABLED_DISPLAY_OPTIONS_RDP, "/smart-sizing:off", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_multimon_force,
	  { "testfreerdp", "--multimon", "force", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_smart_sizing_size,
	  { "testfreerdp", "--smart-sizing", "1024x768", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR_UNEXPECTED_VALUE,
	  check_settings_smartcard_no_redirection,
	  { "testfreerdp", "/multimon:garbage", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR_UNEXPECTED_VALUE,
	  check_settings_smartcard_no_redirection,
	  { "testfreerdp", "/smart-sizing:garbage", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR_UNEXPECTED_VALUE,
	  check_settings_smartcard_no_redirection,
	  { "testfreerdp", "/multimon:", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR_UNEXPECTED_VALUE,
	  check_settings_smartcard_no_redirection,
	  { "testfreerdp", "/smart-sizing:", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_multimon_enabled,
	  { "testfreerdp", "+multimon", nullptr },
	  { WINPR_C_ARRAY_INIT } },
#if defined(WITH_RDPEUDP)
	{ 0,
	  check_settings_multitransport_default,
	  { "testfreerdp", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_multitransport_udp,
	  { "testfreerdp", "/multitransport:udp", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_multitransport_udp,
	  { "testfreerdp", "/multitransport:udp-preferred", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_multitransport_tcp_only,
	  { "testfreerdp", "/multitransport:tcp-only", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
#endif
#if defined(WITH_QUIC) && defined(WITH_RDPEUDP)
	{ 0,
	  check_transport_auto,
	  { "testfreerdp", "/transport:auto", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_transport_quic,
	  { "testfreerdp", "/transport:quic", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_transport_quic_port,
	  { "testfreerdp", "/quic:4000", "/transport:quic", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_transport_quic,
	  { "testfreerdp", "/transport:quic", "/multitransport:tcp-only", "/v:test.freerdp.com",
	    nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_transport_tcp_udp,
	  { "testfreerdp", "/transport:tcp+udp", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_transport_tcp_udp,
	  { "testfreerdp", "/transport:TCP+UDP", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_transport_tcp_udp_preferred,
	  { "testfreerdp", "/multitransport:udp-preferred", "/transport:tcp+udp", "/v:test.freerdp.com",
	    nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_transport_tcp,
	  { "testfreerdp", "/transport:tcp", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_transport_tcp,
	  { "testfreerdp", "/transport:tcp", "-multitransport", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_transport_auto,
	  { "testfreerdp", "/quic", "/transport:auto", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_transport_quic_alone,
	  { "testfreerdp", "/quic", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_transport_unset,
	  { "testfreerdp", "/network:auto", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	/* an unknown mode fails in the post filter, as every value read there */
	{ COMMAND_LINE_ERROR,
	  nullptr,
	  { "testfreerdp", "/transport:udp", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR_UNEXPECTED_VALUE,
	  nullptr,
	  { "testfreerdp", "/transport:tcp", "/quic", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR_UNEXPECTED_VALUE,
	  nullptr,
	  { "testfreerdp", "/quic", "/transport:tcp+udp", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR_UNEXPECTED_VALUE,
	  nullptr,
	  { "testfreerdp", "/transport:tcp", "/multitransport:udp", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR_UNEXPECTED_VALUE,
	  nullptr,
	  { "testfreerdp", "/transport:quic", "/multitransport:udp", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR_UNEXPECTED_VALUE,
	  nullptr,
	  { "testfreerdp", "/multitransport:tcp-only", "/transport:tcp+udp", "/v:test.freerdp.com",
	    nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR_UNEXPECTED_VALUE,
	  nullptr,
	  { "testfreerdp", "/transport:auto", "/multitransport:tcp-only", "/v:test.freerdp.com",
	    nullptr },
	  { WINPR_C_ARRAY_INIT } },
#endif
#if defined(WITH_GFX_H264)
	{ 0,
	  check_settings_gfx_without_h264,
	  { "testfreerdp", "/gfx:progressive,AVC420:off,AVC444:off", "/network:auto",
	    "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_gfx_without_h264,
	  { "testfreerdp", "/network:auto", "/gfx:progressive,AVC420:off,AVC444:off",
	    "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
#if defined(WITH_GFX_H264_DEFAULT)
	{ 0,
	  check_settings_network_auto_h264,
	  { "testfreerdp", "/network:auto", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_network_auto_h264,
	  { "testfreerdp", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
#else
	{ 0,
	  check_settings_h264_off_by_default,
	  { "testfreerdp", "/network:auto", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_h264_off_by_default,
	  { "testfreerdp", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
#endif
	{ 0,
	  check_settings_gfx_avc444_asked,
	  { "testfreerdp", "/gfx:AVC444", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
#endif
	{ 0,
	  check_settings_gfx_codec_order,
	  { "testfreerdp", "/gfx:progressive,RFX", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_gfx_codec_order,
	  { "testfreerdp", "/network:auto", "/gfx:PROGRESSIVE,rfx", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR_UNEXPECTED_VALUE,
	  check_settings_no_codec_order,
	  { "testfreerdp", "/gfx:RFX,RFX", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR,
	  check_settings_no_codec_order,
	  { "testfreerdp", "/gfx:nocodec", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
#if defined(WITH_GFX_AV1) || defined(WITH_GFX_AV2)
	/* check_default_order knows the AV codecs' bits: built with one of them only */
	{ 0,
	  check_settings_gfx_default_order,
	  { "testfreerdp", "/gfx", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
#endif
#if defined(WITH_GFX_AV1)
	{ 0,
	  check_settings_codec_first_hardware,
	  { "testfreerdp", "/gfx:AV1", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_codec_first_software,
	  { "testfreerdp", "/codec-first:software", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_codec_first_devices,
	  { "testfreerdp", "/codec-first:hardware:1,0", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR_UNEXPECTED_VALUE,
	  check_settings_codec_first_hardware,
	  { "testfreerdp", "/codec-first:hardware:1,", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR_UNEXPECTED_VALUE,
	  check_settings_codec_first_hardware,
	  { "testfreerdp", "/codec-first:gpu", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR_UNEXPECTED_VALUE,
	  check_settings_codec_first_hardware,
	  { "testfreerdp", "/codec-first:hardware:x", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_STATUS_PRINT,
	  check_settings_codec_first_hardware,
	  { "testfreerdp", "/codec-list", nullptr },
	  { WINPR_C_ARRAY_INIT } },
#endif
#if defined(CHANNEL_RDPECAM_CLIENT)
	{ 0,
	  check_settings_rdpecam_devices,
	  { "testfreerdp", "/dvc:rdpecam,device:usb-0000:00:14.0-1,device:avf-1A2B3C4D",
	    "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	/* a malformed device: or the list argument: refused here (the /dvc post filter), not
	 * once connected */
	{ COMMAND_LINE_ERROR,
	  nullptr,
	  { "testfreerdp", "/dvc:rdpecam,device:", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR,
	  nullptr,
	  { "testfreerdp", "/dvc:rdpecam,device:-", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR,
	  nullptr,
	  { "testfreerdp", "/dvc:rdpecam,device:-*", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR,
	  nullptr,
	  { "testfreerdp", "/dvc:rdpecam,list", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
#endif
#if defined(WITH_GFX_AV1) && defined(WITH_GFX_AV2)
	{ 0,
	  check_settings_gfx_codec_order_av,
	  { "testfreerdp", "/gfx:AV1,AV2", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
#endif
#if defined(WITH_GFX_AV1) || defined(WITH_GFX_AV2)
	{ 0,
	  check_settings_gfx_av_default,
	  { "testfreerdp", "/gfx", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_gfx_default_order,
	  { "testfreerdp", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_gfx_default_order,
	  { "testfreerdp", "/network:auto", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
#if defined(WITH_GFX_H264)
	{ 0,
	  check_settings_gfx_avc420_only,
	  { "testfreerdp", "/gfx:AVC420", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
#endif
#endif
#if defined(WITH_GFX_AV1)
	{ 0,
	  check_settings_gfx_av1,
	  { "testfreerdp", "/gfx:AV1", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_gfx_av1,
	  { "testfreerdp", "/gfx:AV1:on", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_gfx_av1,
	  { "testfreerdp", "/gfx:AV1:i444", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_gfx_av1_i420,
	  { "testfreerdp", "/gfx:AV1:i420", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_gfx_av1_i420_8,
	  { "testfreerdp", "/gfx:AV1:i420:8", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_gfx_av1_i444_10,
	  { "testfreerdp", "/gfx:AV1:i444:10", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_gfx_av1_no_depth,
	  { "testfreerdp", "/gfx:AV1", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR_UNEXPECTED_VALUE,
	  nullptr,
	  { "testfreerdp", "/gfx:AV1:i444:9", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	/* a default set before (an .rdp file) goes when the command line picks a codec */
	{ 0,
	  check_settings_gfx_av1,
	  { "testfreerdp", "/gfx:AV1:i444", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT },
	  setup_settings_default_order },
#endif
#if defined(WITH_GFX_AV2)
	{ 0,
	  check_settings_gfx_av2,
	  { "testfreerdp", "/gfx:AV2", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_gfx_av2,
	  { "testfreerdp", "/gfx:AV2:i420", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_gfx_av2_off,
	  { "testfreerdp", "/gfx:AV2:off", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_gfx_av2_i444_10,
	  { "testfreerdp", "/gfx:AV2:i444:10", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_gfx_av2_i420_8,
	  { "testfreerdp", "/gfx:AV2:i420:8", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
#endif
/* the HEVC checks are defined with the strict ones, in a build with AV1 or AV2 */
#if defined(WITH_GFX_AZURE) && (defined(WITH_GFX_AV1) || defined(WITH_GFX_AV2))
	{ 0,
	  check_settings_gfx_hevc_i444,
	  { "testfreerdp", "/gfx:HEVC:i444", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_gfx_hevc_i420,
	  { "testfreerdp", "/gfx:HEVC:i420", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_gfx_hevc_i444_8,
	  { "testfreerdp", "/gfx:HEVC:i444:8", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR_UNEXPECTED_VALUE,
	  nullptr,
	  { "testfreerdp", "/gfx:HEVC:i444:9", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_strict_hevc_i444,
	  { "testfreerdp", "/gfx:HEVC:i444:10", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_strict_hevc_bare,
	  { "testfreerdp", "/gfx:HEVC", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_strict_hevc_i444,
	  { "testfreerdp", "/gfx:HEVC:i444", "+gfx-codec-strict", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_strict_hevc_i444,
	  { "testfreerdp", "/gfx:HEVC:i444", "-gfx-codec-strict", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
#if defined(WITH_GFX_AV1) && defined(WITH_GFX_H264)
	{ 0,
	  check_settings_gfx_hevc_av1_avc420,
	  { "testfreerdp", "/gfx:HEVC:i420,AV1,AVC420", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
#endif
#endif
#if defined(WITH_GFX_AZURE) && defined(WITH_GFX_CLIENT_ORDER_DEFAULT)
	{ 0,
	  check_offers_hevc444,
	  { "testfreerdp", "+gfx-hevc444", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_offers_hevc444,
	  { "testfreerdp", "/gfx", "+gfx-hevc444", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_offers_no_hevc444,
	  { "testfreerdp", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_offers_no_hevc444,
	  { "testfreerdp", "-gfx-hevc444", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_named_i420_keeps,
	  { "testfreerdp", "/gfx:HEVC:i420", "+gfx-hevc444", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
#endif
	{ 0,
	  check_strict_none,
	  { "testfreerdp", "/gfx", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_strict_none,
	  { "testfreerdp", "/gfx", "+gfx-codec-strict", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
#if defined(WITH_GFX_AV2)
	{ 0,
	  check_strict_none,
	  { "testfreerdp", "/gfx:AV2:off", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
#endif
#if defined(WITH_GFX_AV1)
	{ 0,
	  check_strict_av1_i420,
	  { "testfreerdp", "/gfx:AV1:i420", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
#endif
#if defined(WITH_GFX_H264)
	{ 0,
	  check_strict_avc420,
	  { "testfreerdp", "/gfx:AVC420", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
#endif
#if defined(WITH_GFX_AV1) && defined(WITH_GFX_AV2)
	{ 0,
	  check_settings_gfx_av1_av2,
	  { "testfreerdp", "/gfx:AV1,AV2", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
#endif
#if defined(WITH_GFX_AV1) && defined(WITH_GFX_AV2) && defined(WITH_GFX_AZURE) && \
    defined(WITH_GFX_H264)
	/* a /gfx: list is exactly the codecs named, with or without an old caller's ":off" */
	{ 0,
	  check_settings_gfx_exact_hevc_avc,
	  { "testfreerdp", "/gfx:HEVC:i420,AVC444,AVC420,AV1:off,AV2:off", "/v:test.freerdp.com",
	    nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_gfx_exact_hevc_avc,
	  { "testfreerdp", "/gfx:HEVC:i420,AVC444,AVC420", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_gfx_exact_web,
	  { "testfreerdp", "/gfx:AV2:off,AV1:off,HEVC:i444,AVC444,AVC420,progressive,RFX",
	    "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_gfx_exact_web,
	  { "testfreerdp", "/gfx:HEVC:i444,AVC444,AVC420,progressive,RFX", "/v:test.freerdp.com",
	    nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_gfx_exact_av2_first,
	  { "testfreerdp", "/gfx:AV2,HEVC:i420,AV1:i444,AVC420", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_gfx_exact_av1_rfx,
	  { "testfreerdp", "/gfx:AV1,RFX", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_gfx_exact_avc444,
	  { "testfreerdp", "/gfx:AVC444", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_gfx_only_av1_off,
	  { "testfreerdp", "/gfx:AV1:off", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
#endif
	{ 0,
	  check_settings_modem_with_fonts,
	  { "testfreerdp", "+fonts", "/network:modem", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_floatbar_position_default,
	  { "testfreerdp", "/floatbar", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_floatbar_position_left,
	  { "testfreerdp", "/floatbar:position:left", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_floatbar_position_right,
	  { "testfreerdp", "/floatbar:position:right", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_floatbar_position_default,
	  { "testfreerdp", "/floatbar:position:center", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ 0,
	  check_settings_floatbar_position_left,
	  { "testfreerdp", "/floatbar:sticky:on,default:visible,show:always,position:left",
	    "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
	{ COMMAND_LINE_ERROR_UNEXPECTED_VALUE,
	  nullptr,
	  { "testfreerdp", "/floatbar:position:bogus", "/v:test.freerdp.com", nullptr },
	  { WINPR_C_ARRAY_INIT } },
};
// NOLINTEND(bugprone-suspicious-missing-comma)

static void check_modified_arguments(const test* test, char** command_line, int* rc)
{
	const char* expected_argument = nullptr;

	for (int k = 0; (expected_argument = test->modified_arguments[k].expected_value); k++)
	{
		int index = test->modified_arguments[k].index;
		char* actual_argument = command_line[index];

		if (0 != strcmp(actual_argument, expected_argument))
		{
			printref();
			printf("Failure: overridden argument %d is %s but it should be %s\n", index,
			       actual_argument, expected_argument);
			(void)fflush(stdout);
			*rc = -1;
		}
	}
}

static char logged[4096];

static BOOL keep_log(const wLogMessage* msg)
{
	if (msg && msg->TextString)
	{
		const size_t used = strnlen(logged, sizeof(logged));
		(void)_snprintf(&logged[used], sizeof(logged) - used, "%s\n", msg->TextString);
	}
	return TRUE;
}

/* /gfx naming a codec this build lacks: refused, and the log says which and why in plain words */
static BOOL check_gfx_codec_not_built(void)
{
	static const struct
	{
		const char* arg;
		const char* reason;
		BOOL built;
	} cases[] = {
#if defined(WITH_GFX_AZURE)
		{ "/gfx:HEVC", "this client was built without HEVC", TRUE },
		{ "/gfx:HEVC:i444:10", "this client was built without HEVC", TRUE },
#else
		{ "/gfx:HEVC", "this client was built without HEVC", FALSE },
		{ "/gfx:HEVC:i444:10", "this client was built without HEVC", FALSE },
#endif
#if defined(WITH_GFX_AV1)
		{ "/gfx:AV1", "this client was built without AV1", TRUE },
#else
		{ "/gfx:AV1", "this client was built without AV1", FALSE },
#endif
#if defined(WITH_GFX_AV2)
		{ "/gfx:AV2:i420", "this client was built without AV2", TRUE },
#else
		{ "/gfx:AV2:i420", "this client was built without AV2", FALSE },
#endif
#if defined(WITH_GFX_H264)
		{ "/gfx:AVC444", "this client was built without H.264", TRUE },
#else
		{ "/gfx:AVC444", "this client was built without H.264", FALSE },
#endif
		/* no codec at all: refused as before, with no word about the build */
		{ "/gfx:NOSUCHCODEC", "this client was built without", TRUE }
	};
	static wLogCallbacks callbacks = { .message = keep_log };
	wLog* root = WLog_GetRoot();
	BOOL rc = TRUE;

	if (!WLog_SetLogAppenderType(root, WLOG_APPENDER_CALLBACK) ||
	    !WLog_ConfigureAppender(WLog_GetLogAppender(root), "callbacks", (void*)&callbacks))
	{
		TEST_FAILURE("no log to read\n");
		return FALSE;
	}

	for (size_t x = 0; x < ARRAYSIZE(cases); x++)
	{
		char name[] = "testfreerdp";
		char server[] = "/v:test.freerdp.com";
		char gfx[64] = WINPR_C_ARRAY_INIT;
		char* args[] = { name, gfx, server, nullptr };
		(void)_snprintf(gfx, sizeof(gfx), "%s", cases[x].arg);
		logged[0] = '\0';

		rdpSettings* settings = freerdp_settings_new(0);
		if (!settings)
			return FALSE;
		const int status = freerdp_client_settings_parse_command_line(settings, 3, args, FALSE);
		freerdp_settings_free(settings);

		const BOOL said = strstr(logged, cases[x].reason) != nullptr;
		if ((said == cases[x].built) || (!cases[x].built && (status == 0)))
		{
			TEST_FAILURE("%s: status %d, built %d, the log says: %s\n", cases[x].arg, status,
			             cases[x].built, logged);
			rc = FALSE;
		}
	}

	(void)WLog_SetLogAppenderType(root, WLOG_APPENDER_CONSOLE);
	return rc;
}

int TestClientCmdLine(int argc, char* argv[])
{
	int rc = 0;

	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);
	for (size_t i = 0; i < ARRAYSIZE(tests); i++)
	{
		const test* current = &tests[i];
		int failure = 0;
		char** command_line = string_list_copy(current->command_line);

		const int len = string_list_length((const char* const*)command_line);
		if (!testcase(__func__, command_line, WINPR_ASSERTING_INT_CAST(size_t, len),
		              current->expected_status, current->validate_settings,
		              current->setup_settings))
		{
			TEST_FAILURE("parsing arguments.\n");
			failure = 1;
		}

		check_modified_arguments(current, command_line, &failure);

		if (failure)
		{
			string_list_print(stdout, (const char* const*)command_line);
			rc = -1;
		}

		string_list_free(command_line);
	}

	if (!check_gfx_codec_not_built())
		rc = -1;

	return rc;
}
