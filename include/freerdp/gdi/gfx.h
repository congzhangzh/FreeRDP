/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * GDI Graphics Pipeline
 *
 * Copyright 2014 Marc-Andre Moreau <marcandre.moreau@gmail.com>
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

#ifndef FREERDP_GDI_GFX_H
#define FREERDP_GDI_GFX_H

#include <freerdp/api.h>
#include <freerdp/gdi/gdi.h>

#ifdef __cplusplus
extern "C"
{
#endif

	struct gdi_gfx_surface
	{
		UINT16 surfaceId;
		rdpCodecs* codecs;
		H264_CONTEXT* h264;
		UINT32 width;
		UINT32 height;
		UINT32 mappedWidth;
		UINT32 mappedHeight;
		BYTE* data;
		UINT32 scanline;
		UINT32 format;
		BOOL outputMapped;
		UINT32 outputOriginX;
		UINT32 outputOriginY;
		REGION16 invalidRegion;
		UINT64 windowId;
		UINT32 outputTargetWidth;
		UINT32 outputTargetHeight;
		BOOL windowMapped;
		BOOL handleInUpdateSurfaceArea;
#if defined(WITH_GFX_AV1)
		FREERDP_AV1_CONTEXT* av1; /** @since version 3.25.0 */
#else
	    void* reservedAV1;
#endif
#if defined(WITH_GFX_AV2)
		FREERDP_AV2_CONTEXT* av2; /** @since version 3.34.0 */
#else
	    void* reservedAV2;
#endif
#if defined(WITH_GFX_AZURE)
		FREERDP_HEVC_CONTEXT* hevc; /** @since version 3.34.0 */
#else
	    void* reservedHEVC;
#endif
		/** The RDPGFX_CODECID_* of the last surface command for this surface, UINT32_MAX
		 * before the first. AV1 and AV2 share RDPGFX_CODECID_AV1: read it with
		 * RdpgfxClientContext::ConfirmedCaps.version. @since version 3.34.0 */
		UINT32 codecId;
		void* gpu; /**< private to libfreerdp: what of the surface is on the GPU only
		              @since version 3.35.0 */
	};
	typedef struct gdi_gfx_surface gdiGfxSurface;

	struct gdi_gfx_cache_entry
	{
		UINT64 cacheKey;
		UINT32 width;
		UINT32 height;
		BYTE* data;
		UINT32 scanline;
		UINT32 format;
	};
	typedef struct gdi_gfx_cache_entry gdiGfxCacheEntry;

	FREERDP_API BOOL gdi_graphics_pipeline_init(rdpGdi* gdi, RdpgfxClientContext* gfx);

	FREERDP_API BOOL gdi_graphics_pipeline_init_ex(rdpGdi* gdi, RdpgfxClientContext* gfx,
	                                               pcRdpgfxMapWindowForSurface map,
	                                               pcRdpgfxUnmapWindowForSurface unmap,
	                                               pcRdpgfxUpdateSurfaceArea update);
	FREERDP_API void gdi_graphics_pipeline_uninit(rdpGdi* gdi, RdpgfxClientContext* gfx);

	/** A client that draws the video of the graphics pipeline from the GPU: the decoders keep
	 *  their pictures there (H264_CONTEXT_OPTION_GPU_PICTURE) and hand them over, instead of
	 *  reading them back into the surface's data.
	 *  @since version 3.35.0 */
	typedef struct
	{
		void* context;
		/** H264_GPU_PICTURE_ONLY or H264_GPU_PICTURE_CHECK (surface->data has the picture too) */
		UINT32 mode;
		/** On the channel's thread, after a picture of @p surface was decoded: the picture and
		 *  the rectangles of the surface it updates.
		 *  @return TRUE: the picture is the callee's (to free). FALSE: it cannot be drawn on
		 *  the GPU, the picture stays the caller's (converted on the CPU, so nothing is lost)
		 *  and the decoders read the pictures back from the next one on */
		BOOL (*DrawVideo)(void* context, gdiGfxSurface* surface, FREERDP_GPU_PICTURE* picture,
		                  const RECTANGLE_16* rects, UINT32 numRects);
		/** On the channel's thread: the surface is gone, with whatever was drawn of it */
		void (*SurfaceDeleted)(void* context, UINT16 surfaceId);
		/** H264_GPU_PICTURE_ONLY, on the channel's thread, which waits: the rectangles of
		 *  @p surface as the GPU has them, written into surface->data (a CPU reader needs them)
		 *  @return FALSE when they could not be read */
		BOOL (*ReadBack)(void* context, gdiGfxSurface* surface, const RECTANGLE_16* rects,
		                 UINT32 numRects);
		/** H264_GPU_PICTURE_ONLY, on the channel's thread, for each output update of a
		 *  surface, in order: @p gpuSrc (surface) shown at @p gpuDst (output) come from the
		 *  GPU's picture of the surface; @p cpuDst came from surface->data into the GDI
		 *  primary (whatever the GPU was to show there is older) */
		void (*PresentVideo)(void* context, gdiGfxSurface* surface, const RECTANGLE_16* gpuSrc,
		                     const RECTANGLE_16* gpuDst, UINT32 numGpu,
		                     const RECTANGLE_16* cpuDst, UINT32 numCpu);
	} gdiGfxGpuVideo;

	/** @brief Draw the video of the pipeline on the GPU from now on (new surfaces), @p video
	 *  copied; nullptr: no longer
	 *  @since version 3.35.0 */
	FREERDP_API BOOL gdi_graphics_pipeline_set_gpu_video(rdpGdi* gdi, const gdiGfxGpuVideo* video);

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_GDI_GFX_H */
