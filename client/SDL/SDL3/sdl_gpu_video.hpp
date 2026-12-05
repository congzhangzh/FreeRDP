/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL Client: the video of the graphics pipeline drawn from the GPU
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

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

#include <freerdp/gdi/gfx.h>
#include <freerdp/codec/region.h>
#include <winpr/wlog.h>

#include <SDL3/SDL.h>

/** A picture the decoder kept on the GPU (VA-API) is drawn from there: its surface imported into
 * EGL once per (pool, surface), converted to RGB by a shader into a texture per GFX surface, and
 * handed back to the decoder when a fence says the GPU has read it.
 *
 * Threads: the decoders hand pictures over on the GFX channel's thread (a mailbox per surface:
 * the newest picture and the UNION of the rectangles of the pictures it replaced, so a renderer
 * that falls behind skips pictures, never updates); all GL work is on the SDL main thread
 * (drain()), inside the renderer's context after SDL_FlushRenderer().
 *
 * Modes (FREERDP_GPU_PRESENT): "check" keeps the CPU path as it is and compares what the GPU
 * drew with it, rectangle by rectangle; "off" (default) is today's path. */
class SdlGpuVideo
{
  public:
	enum class Mode
	{
		Off,
		Check
	};

	[[nodiscard]] static Mode modeFromEnv();
	/** before SDL_Init and the first window: SDL on EGL and its OpenGL ES 2 renderer */
	static void setHints(Mode mode);

	SdlGpuVideo(wLog* log, Mode mode);
	~SdlGpuVideo();
	SdlGpuVideo(const SdlGpuVideo&) = delete;
	SdlGpuVideo& operator=(const SdlGpuVideo&) = delete;
	SdlGpuVideo(SdlGpuVideo&&) = delete;
	SdlGpuVideo& operator=(SdlGpuVideo&&) = delete;

	[[nodiscard]] Mode mode() const;

	/** after each gdi_init(): the decoders of this gdi hand their pictures over */
	[[nodiscard]] bool attach(rdpGdi* gdi);

	/** main thread, renderer current: draw what was handed over, release what the GPU read */
	void drain(SDL_Renderer* renderer);

	/** main thread, before the renderer goes: every GL object and picture */
	void shutdown(SDL_Renderer* renderer);

	struct Gl; /* the GL side, main thread only (sdl_gpu_video.cpp) */

  private:
	struct Mail
	{
		FREERDP_GPU_PICTURE* picture = nullptr;
		REGION16 region{};               /* the union of the rects since the last draw */
		std::vector<RECTANGLE_16> rects; /* the newest picture's own rects (check) */
		std::vector<uint8_t> cpu;        /* check: the CPU's pixels of rects, BGRA, packed */
		UINT32 width = 0;                /* the GFX surface */
		UINT32 height = 0;
		uint64_t skipped = 0; /* pictures replaced before they were drawn */
	};

	static BOOL DrawVideo(void* context, gdiGfxSurface* surface, FREERDP_GPU_PICTURE* picture,
	                      const RECTANGLE_16* rects, UINT32 numRects);
	static void SurfaceDeleted(void* context, UINT16 surfaceId);

	BOOL post(gdiGfxSurface* surface, FREERDP_GPU_PICTURE* picture, const RECTANGLE_16* rects,
	          UINT32 numRects);
	void deleted(UINT16 surfaceId);

	wLog* _log;
	Mode _mode;
	std::atomic<bool> _failed{ false }; /* the GPU path gave up: the decoders read back */

	std::mutex _lock;
	std::map<UINT16, Mail> _mail;
	std::vector<UINT16> _deleted;

	std::unique_ptr<Gl> _gl; /* main thread only */
};
