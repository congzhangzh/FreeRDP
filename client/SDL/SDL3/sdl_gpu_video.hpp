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
#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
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
 * (drain(), blit()), inside the renderer's context after SDL_FlushRenderer().
 *
 * Modes (FREERDP_GPU_PRESENT): "check" keeps the CPU path and compares what the GPU drew with
 * it; "on" shows the video from the GPU only (the texture holds the video, the GDI primary the
 * rest, the window gets both); unset or "off": today's path. */
class SdlGpuVideo
{
  public:
	enum class Mode
	{
		Off,
		Check,
		Only
	};

	[[nodiscard]] static Mode modeFromEnv();
	/** main thread, once the renderer exists: the video driver, the renderer and, for an
	 *  OpenGL one, the GL_RENDERER and GL_VERSION strings (llvmpipe or the GPU) */
	static void logRenderer(wLog* log, SDL_Renderer* renderer);

	SdlGpuVideo(wLog* log, Mode mode);
	~SdlGpuVideo();
	SdlGpuVideo(const SdlGpuVideo&) = delete;
	SdlGpuVideo& operator=(const SdlGpuVideo&) = delete;
	SdlGpuVideo(SdlGpuVideo&&) = delete;
	SdlGpuVideo& operator=(SdlGpuVideo&&) = delete;

	[[nodiscard]] Mode mode() const;

	/** before SDL_Init and the first window: the probe (can VA-API hand a surface over?), its
	 *  verdict in the log; on: SDL on EGL and its OpenGL ES 2 renderer */
	void decide();

	/** main thread, the windows made, before attach(): the GL side ready or the mode off, with
	 *  why (@p unsupported: what of the session the GPU's video cannot be shown in yet, e.g.
	 *  a RemoteApp or a scaled view; a renderer that is not OpenGL ES 2; no EGL import) */
	void prepare(SDL_Renderer* renderer, const char* unsupported);

	/** main thread: a window drew the session in a way blit() cannot follow (scaled): from the
	 *  next picture on, the video is read back to the CPU (said once).
	 *  @return true when this call turned the GPU-only video off: what the GPU showed before is
	 *  not in the GDI primary, the caller asks the server to send the whole session again */
	[[nodiscard]] bool notShown(const char* why);

	/** after each gdi_init(): the decoders of this gdi hand their pictures over */
	[[nodiscard]] bool attach(rdpGdi* gdi);

	/** main thread, renderer current: draw what was handed over, serve the read backs, release
	 *  what the GPU read */
	void drain(SDL_Renderer* renderer);

	/** main thread, inside a window's draw (1:1, the session at @p offset in the window): what
	 *  the GPU shows of @p rects (output coordinates; empty: all) drawn into the window's
	 *  target, over the GDI primary's pixels */
	void blit(SDL_Renderer* renderer, SDL_Texture* target, SDL_Point offset,
	          const std::vector<SDL_Rect>& rects);

	/** main thread, before the renderer goes: every GL object and picture */
	void shutdown(SDL_Renderer* renderer);

	struct Gl; /* the GL side, main thread only (sdl_gpu_video.cpp) */

  private:
	struct Mail
	{
		FREERDP_GPU_PICTURE* picture = nullptr;
		REGION16 region{};               /* the union of the rects since the last draw */
		std::vector<RECTANGLE_16> rects; /* the newest picture's own rects */
		std::vector<uint8_t> cpu;        /* check: the CPU's pixels of rects, BGRA, packed */
		UINT32 width = 0;                /* the GFX surface */
		UINT32 height = 0;
		uint64_t skipped = 0; /* pictures replaced before they were drawn */
	};

	/* a read back the channel's thread waits for */
	struct ReadRequest
	{
		UINT16 surfaceId = 0;
		std::vector<RECTANGLE_16> rects;
		BYTE* data = nullptr;
		UINT32 scanline = 0;
		UINT32 format = 0;
		bool done = false;
		bool ok = false;
	};

	/* what of a surface the window shows from the GPU, output coordinates */
	struct Shown
	{
		REGION16 region{};
		int dx = 0; /* output minus surface coordinates (1:1) */
		int dy = 0;
	};

	static BOOL DrawVideo(void* context, gdiGfxSurface* surface, FREERDP_GPU_PICTURE* picture,
	                      const RECTANGLE_16* rects, UINT32 numRects);
	static void SurfaceDeleted(void* context, UINT16 surfaceId);
	static BOOL ReadBack(void* context, gdiGfxSurface* surface, const RECTANGLE_16* rects,
	                     UINT32 numRects);
	static void PresentVideo(void* context, gdiGfxSurface* surface, const RECTANGLE_16* gpuSrc,
	                         const RECTANGLE_16* gpuDst, UINT32 numGpu, const RECTANGLE_16* cpuDst,
	                         UINT32 numCpu);

	BOOL post(gdiGfxSurface* surface, FREERDP_GPU_PICTURE* picture, const RECTANGLE_16* rects,
	          UINT32 numRects);
	void deleted(UINT16 surfaceId);
	BOOL readBack(gdiGfxSurface* surface, const RECTANGLE_16* rects, UINT32 numRects);
	void present(gdiGfxSurface* surface, const RECTANGLE_16* gpuSrc, const RECTANGLE_16* gpuDst,
	             UINT32 numGpu, const RECTANGLE_16* cpuDst, UINT32 numCpu);

	wLog* _log;
	std::atomic<Mode> _mode;
	std::atomic<bool> _failed{ false }; /* the GPU path gave up: the decoders read back */
	unsigned _delayMs = 0; /* FREERDP_GPU_PRESENT_DELAY_MS: a slow renderer, on purpose */

	std::mutex _lock;
	std::condition_variable _readDone;
	std::map<UINT16, Mail> _mail;
	std::vector<UINT16> _deleted;
	std::vector<ReadRequest*> _reads;
	std::map<UINT16, Shown> _shown;
	uint64_t _readTimeouts = 0;

	/* main thread: serve the read backs in _reads (under _lock), after every picture handed
	 * over before them is drawn */
	void serveReads(Gl& gl);
	void drawMail(Gl& gl, std::map<UINT16, Mail>& mail, UINT64& newestPool);

	std::unique_ptr<Gl> _gl; /* main thread only */
};
