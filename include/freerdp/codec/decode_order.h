/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The order video decoders are tried in, one table for every codec and platform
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

#pragma once

#include <winpr/wtypes.h>
#include <winpr/wlog.h>
#include <freerdp/api.h>
#include <freerdp/codec/decode_result.h>

#ifdef __cplusplus
extern "C"
{
#endif

	/** @brief The video codecs of the graphics pipeline
	 *  @since version 3.34.0
	 */
	typedef enum
	{
		FREERDP_VIDEO_CODEC_NONE = 0,
		FREERDP_VIDEO_CODEC_H264, /**< AVC420, and AVC444 as two 4:2:0 streams */
		FREERDP_VIDEO_CODEC_HEVC,
		FREERDP_VIDEO_CODEC_AV1,
		FREERDP_VIDEO_CODEC_AV2
	} FREERDP_VIDEO_CODEC;

	/** @brief A stream's profile: what a decoder must take
	 *  @since version 3.34.0
	 */
	typedef struct
	{
		FREERDP_VIDEO_CODEC codec;
		UINT32 chroma;   /**< 420 or 444 (AVC444 is 420: two 4:2:0 streams) */
		UINT32 bitDepth; /**< 8 or 10 */
		UINT32 width;    /**< 0 when not known yet */
		UINT32 height;   /**< 0 when not known yet */
	} FREERDP_VIDEO_PROFILE;

	/** @brief The platforms the order is decided for (a parameter, so every order can be
	 *  checked on any machine)
	 *  @since version 3.34.0
	 */
	typedef enum
	{
		FREERDP_DECODE_PLATFORM_NONE = 0,
		FREERDP_DECODE_PLATFORM_WINDOWS,
		FREERDP_DECODE_PLATFORM_MACOS,
		FREERDP_DECODE_PLATFORM_LINUX, /**< and the other Unix desktops */
		FREERDP_DECODE_PLATFORM_ANDROID,
		FREERDP_DECODE_PLATFORM_BROWSER /**< WebAssembly in a browser */
	} FREERDP_DECODE_PLATFORM;

	/** @brief The video decoders FreeRDP knows, hardware and software
	 *  @since version 3.34.0
	 */
	typedef enum
	{
		FREERDP_DECODER_NONE = 0,
		/* hardware */
		FREERDP_DECODER_NVDEC,        /**< NVIDIA's own API (through FFmpeg) */
		FREERDP_DECODER_D3D11VA,      /**< Windows, through FFmpeg or our own (AV1) */
		FREERDP_DECODER_D3D12VA,      /**< Windows, through FFmpeg */
		FREERDP_DECODER_MF_VENDOR,    /**< a GPU vendor's hardware Media Foundation decoder */
		FREERDP_DECODER_MF_MICROSOFT, /**< Microsoft's Media Foundation decoder given a D3D11
		                                   device: hardware only with proof (GPU textures out) */
		FREERDP_DECODER_VAAPI,        /**< Linux: Intel, AMD (NVIDIA through a driver shim) */
		FREERDP_DECODER_VIDEOTOOLBOX, /**< Apple, hardware required */
		FREERDP_DECODER_MEDIACODEC,   /**< Android */
		FREERDP_DECODER_WEBCODECS,    /**< the browser's decoder: it does not say where it runs */
		/* software */
		FREERDP_DECODER_FFMPEG,      /**< libavcodec: H.264, HEVC */
		FREERDP_DECODER_OPENH264,    /**< H.264 4:2:0 */
		FREERDP_DECODER_DAV1D,       /**< AV1 */
		FREERDP_DECODER_LIBAOM,      /**< AV1, where dav1d is not built in */
		FREERDP_DECODER_LIBAVM,      /**< AV2 */
		FREERDP_DECODER_DAV2D,       /**< AV2, where libavm is not built in */
		FREERDP_DECODER_MF_SOFTWARE, /**< Microsoft's Media Foundation decoder on the CPU: last */
		FREERDP_DECODER_VIDEOTOOLBOX_SOFTWARE /**< Apple's software decoder: last */
	} FREERDP_DECODER_ID;

	/** @brief One decoder in an order
	 *  @since version 3.34.0
	 */
	typedef struct
	{
		FREERDP_DECODER_ID id;
		const char* name; /**< "D3D11VA", "dav1d", ...: for the logs, the overlay and /codec-list */
		BOOL hardware;    /**< rule 1 (hardware first) or rule 2 (then software) */
		BOOL needsProof;  /**< counts as hardware only when the running decoder proves it (it
		                       may run on the CPU without saying so): every hardware decoder today */
	} FREERDP_DECODER_ENTRY;

	/** @brief The order decoders are tried in for a stream, by two rules:
	 *  1. every hardware path first, each probed for the exact profile (the first that opens and
	 *     decodes the first picture wins); 2. only then software, the third-party decoders first,
	 *     the operating system's software decoder last.
	 *
	 *  The table names every decoder that implements the codec on the platform, whether or not
	 *  this build has it and whether or not the machine's GPU takes the profile: those are decided
	 *  by freerdp_decode_order_built() (the build) and by probing (the machine).
	 *
	 *  @param platform the platform, freerdp_decode_platform_native() for this one
	 *  @param profile the stream's profile
	 *  @param entries receives the order, may be \b nullptr to count
	 *  @param max the size of entries
	 *  @return the number of decoders in the order (more than max: entries holds the first max),
	 *          0 for an unknown platform, codec, chroma or bit depth
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API size_t freerdp_decode_order(FREERDP_DECODE_PLATFORM platform,
	                                        const FREERDP_VIDEO_PROFILE* profile,
	                                        FREERDP_DECODER_ENTRY* entries, size_t max);

	/** @brief A decoder by its name in the order ("D3D11VA", "dav1d", any case)
	 *  @param hardware receives whether it is a hardware decoder, may be \b nullptr
	 *  @return FREERDP_DECODER_NONE for a name FreeRDP does not know
	 *  @since version 3.36.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API FREERDP_DECODER_ID freerdp_decoder_from_name(const char* name, BOOL* hardware);

	/** @brief Whether this build has a decoder for a codec (the build decides what can be tried)
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL freerdp_decode_order_built(FREERDP_DECODER_ID id, FREERDP_VIDEO_CODEC codec);

	/** @brief freerdp_decode_order() for this platform, without what this build lacks, in the
	 *  same order
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API size_t freerdp_decode_order_native(const FREERDP_VIDEO_PROFILE* profile,
	                                               FREERDP_DECODER_ENTRY* entries, size_t max);

	/** @brief /codec-first:software: the software decoders first, then the hardware ones, each
	 *  group in its own order (the user named it: honoured, never silently swapped)
	 *  @param entries an order, rearranged in place
	 *  @param count its size
	 *  @since version 3.34.0
	 */
	FREERDP_API void freerdp_decode_order_software_first(FREERDP_DECODER_ENTRY* entries,
	                                                     size_t count);

	/** @brief This machine's platform
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API FREERDP_DECODE_PLATFORM freerdp_decode_platform_native(void);

	/** @brief A decoder's name, "unknown" for none
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API const char* freerdp_decoder_name(FREERDP_DECODER_ID id);

	/** @brief A codec's name, "H.264", "HEVC", "AV1", "AV2"
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API const char* freerdp_video_codec_name(FREERDP_VIDEO_CODEC codec);

	/** @brief A profile as text, "HEVC 4:4:4 10-bit", for the logs
	 *  @since version 3.34.0
	 */
	FREERDP_API const char* freerdp_video_profile_text(const FREERDP_VIDEO_PROFILE* profile,
	                                                   char* buffer, size_t size);

	/** @brief A backend's probe: open the decoder for the profile and decode the first picture
	 *  where it can (the driver listing the profile is no proof).
	 *  One backend may stand for several entries (a libavcodec context with NVDEC, VA-API or no
	 *  hardware device): it switches on entry->id.
	 *  @param context the backend's
	 *  @param entry the decoder to try
	 *  @param profile the stream's
	 *  @param text receives why it declined, or on success what it runs on ("NVIDIA GeForce
	 *         RTX 5070 Laptop GPU"); may stay empty
	 *  @param size the size of text
	 *  @return TRUE when it takes the stream
	 *  @since version 3.34.0
	 */
	typedef BOOL (*freerdp_decode_probe_fn)(void* context, const FREERDP_DECODER_ENTRY* entry,
	                                        const FREERDP_VIDEO_PROFILE* profile, char* text,
	                                        size_t size);

	/** @brief The decoder choice of one stream: the order, which decoder took it, why each
	 *  earlier one declined, whether it proved to run in hardware
	 *  @since version 3.34.0
	 */
	typedef struct s_FREERDP_DECODE_CHOICE FREERDP_DECODE_CHOICE;

	/** @brief A choice in this platform's order, without what this build lacks
	 *  @param log where the choice is told (the chosen decoder at INFO once, each decline at
	 *         DEBUG, a failure at WARN), \b nullptr for the codec log
	 *  @param profile the stream's
	 *  @param softwareFirst /codec-first:software
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API FREERDP_DECODE_CHOICE*
	freerdp_decode_choice_new(wLog* log, const FREERDP_VIDEO_PROFILE* profile, BOOL softwareFirst);

	/** @brief freerdp_decode_choice_new() for any platform, built or not (tests, /codec-list of
	 *  the table)
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API FREERDP_DECODE_CHOICE*
	freerdp_decode_choice_new_ex(wLog* log, FREERDP_DECODE_PLATFORM platform,
	                             const FREERDP_VIDEO_PROFILE* profile, BOOL softwareFirst,
	                             BOOL builtOnly);

	FREERDP_API void freerdp_decode_choice_free(FREERDP_DECODE_CHOICE* choice);

	/** @brief Probe the decoders from the current one on, in order; the first that takes the
	 *  stream is chosen (at DEBUG, each decline too); freerdp_decode_choice_proven() tells it at
	 *  INFO with the reasons the earlier ones declined, at its first picture.
	 *  After freerdp_decode_choice_failed(), it goes on with the next decoder.
	 *  @return the chosen decoder, \b nullptr when none takes the stream (told at DEBUG with every
	 *          reason: a codec check asks for every codec, the caller warns in a session)
	 *  @since version 3.34.0
	 */
	FREERDP_API const FREERDP_DECODER_ENTRY*
	freerdp_decode_choice_select(FREERDP_DECODE_CHOICE* choice, freerdp_decode_probe_fn probe,
	                             void* context);

	/** @brief The chosen decoder's first picture tells where it ran (a GPU frame, a GPU
	 *  texture, VideoToolbox's answer; FALSE for a software decoder). Until then a decoder that
	 *  needs proof is not called hardware. The choice is told at INFO here, once per selection,
	 *  and again after a restart only when the line changed; later calls are ignored.
	 *  @since version 3.34.0
	 */
	FREERDP_API void freerdp_decode_choice_proven(FREERDP_DECODE_CHOICE* choice, BOOL hardware);

	/** @brief As freerdp_decode_choice_proven(), the line naming the bits per sample of the
	 *  picture that proved it: a decoder opened for up to 10 bits (the profile's bit depth)
	 *  decodes 8-bit streams too, and the line tells what was decoded, not what it was opened
	 *  for. 0 keeps the profile's.
	 *  @since version 3.35.0
	 */
	FREERDP_API void freerdp_decode_choice_proven_depth(FREERDP_DECODE_CHOICE* choice,
	                                                    BOOL hardware, UINT32 bitDepth);

	/** @brief The chosen decoder failed mid-stream: told at WARN, it is not tried again for this
	 *  stream. The caller selects the next one, decodes from the next key picture and asks the
	 *  server for one (a refresh).
	 *  @since version 3.34.0
	 */
	FREERDP_API void freerdp_decode_choice_failed(FREERDP_DECODE_CHOICE* choice, const char* why);

	/** @brief Start the choice over for the same stream after a reset: every decoder is asked
	 *  again, except the ones that failed mid-stream
	 *  @since version 3.34.0
	 */
	FREERDP_API void freerdp_decode_choice_restart(FREERDP_DECODE_CHOICE* choice);

	/** @brief The profile the choice was made for
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API const FREERDP_VIDEO_PROFILE*
	freerdp_decode_choice_profile(const FREERDP_DECODE_CHOICE* choice);

	/** @brief The chosen decoder, \b nullptr before a select or after a failure */
	FREERDP_API const FREERDP_DECODER_ENTRY*
	freerdp_decode_choice_current(const FREERDP_DECODE_CHOICE* choice);

	/** @brief Whether the chosen decoder runs in hardware: YES for a hardware decoder that needs
	 *  no proof or proved it, NO for software or a failed proof, UNKNOWN while unproven
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API FREERDP_DECODE_HARDWARE
	freerdp_decode_choice_hardware(const FREERDP_DECODE_CHOICE* choice);

	/** @brief Why the stream is not decoded on the GPU, in a few words that never change, for an
	 *  overlay ("no GPU decoder takes this profile", "the GPU decoder failed",
	 *  "/codec-first:software", "no GPU decoder in this build", "its pictures are not on the
	 *  GPU"); the line of freerdp_decode_choice_text() says the details
	 *  @return a string valid for the lifetime of the process, \b nullptr when the chosen decoder
	 *  runs on the GPU, is not proven yet, or none is chosen
	 *  @since version 3.34.0
	 */
	WINPR_ATTR_NODISCARD
	FREERDP_API const char* freerdp_decode_choice_note(const FREERDP_DECODE_CHOICE* choice);

	/** @brief The choice as one line, for the log and /codec-list:
	 *  "D3D11VA NVIDIA GeForce RTX 5070 Laptop GPU (hardware)" or
	 *  "dav1d (software), D3D11VA: <why>; D3D12VA: <why>"
	 *  @return buffer
	 *  @since version 3.34.0
	 */
	FREERDP_API const char* freerdp_decode_choice_text(const FREERDP_DECODE_CHOICE* choice,
	                                                   char* buffer, size_t size);

	/** @brief One decoder's answer for a profile, for /codec-list
	 *  @since version 3.34.0
	 */
	typedef struct
	{
		FREERDP_DECODER_ENTRY entry;
		BOOL takes;     /**< the probe took the profile */
		char text[192]; /**< the probe's text: what it runs on, or why it declined */
	} FREERDP_DECODE_PROBE_RESULT;

	/** @brief Ask every decoder of this platform's built order about a profile (the same probe
	 *  as the choice, so /codec-list says what a session would use)
	 *  @return the number of decoders asked (more than max: results holds the first max)
	 *  @since version 3.34.0
	 */
	FREERDP_API size_t freerdp_decode_order_probe_all(const FREERDP_VIDEO_PROFILE* profile,
	                                                  freerdp_decode_probe_fn probe, void* context,
	                                                  FREERDP_DECODE_PROBE_RESULT* results,
	                                                  size_t max);

#ifdef __cplusplus
}
#endif
