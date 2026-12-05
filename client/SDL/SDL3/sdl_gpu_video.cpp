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

#include "sdl_gpu_video.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <string>

#include <thread>

#include <winpr/environment.h>
#include <freerdp/codec/color.h>
#include <freerdp/codec/h264.h>

#include "sdl_utils.hpp"

/* VA-API (the decoders' only GPU pictures) and EGL dma-buf import: Linux */
#if defined(__linux__) && !defined(__ANDROID__) && !defined(__EMSCRIPTEN__)
#define SDL_GPU_VIDEO_EGL
#include <unistd.h>
#include <SDL3/SDL_egl.h>
#include <SDL3/SDL_opengles2.h>
#endif

SdlGpuVideo::Mode SdlGpuVideo::modeFromEnv()
{
	const char* env = std::getenv("FREERDP_GPU_PRESENT");
	if (env && (strcmp(env, "check") == 0))
		return Mode::Check;
	if (env && (strcmp(env, "on") == 0))
		return Mode::Only;
	return Mode::Off;
}

void SdlGpuVideo::decide()
{
	if (_mode == Mode::Off)
		return;
	char why[256] = {};
	if (!freerdp_gpu_picture_probe(why, sizeof(why)))
	{
		WLog_Print(_log, WLOG_WARN, "GPU video: off, probe: %s: the pictures are read back", why);
		_mode = Mode::Off;
		return;
	}
	WLog_Print(_log, WLOG_INFO, "GPU video: probe: %s", why);
	const char* delay = std::getenv("FREERDP_GPU_PRESENT_DELAY_MS");
	if (delay)
	{
		_delayMs = static_cast<unsigned>(std::strtoul(delay, nullptr, 10));
		WLog_Print(_log, WLOG_WARN, "GPU video: the renderer waits %u ms per pass, on purpose",
		           _delayMs);
	}
	/* the dma-buf import is EGL's, in the renderer's own context */
	std::ignore = SDL_SetHint(SDL_HINT_VIDEO_FORCE_EGL, "1");
	std::ignore = SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengles2");
}

void SdlGpuVideo::logRenderer(wLog* log, SDL_Renderer* renderer)
{
	const char* driver = SDL_GetCurrentVideoDriver();
	const char* name = renderer ? SDL_GetRendererName(renderer) : nullptr;
	const char* glRenderer = nullptr;
	const char* glVersion = nullptr;
	if (name && ((strcmp(name, "opengl") == 0) || (strcmp(name, "opengles2") == 0)))
	{
		/* SDL's GL renderers keep their context current on this thread */
		using GetString = const unsigned char*(SDLCALL*)(unsigned int);
		auto getString = reinterpret_cast<GetString>(SDL_GL_GetProcAddress("glGetString"));
		if (getString && SDL_GL_GetCurrentContext())
		{
			constexpr unsigned int kRenderer = 0x1F01;
			constexpr unsigned int kVersion = 0x1F02;
			glRenderer = reinterpret_cast<const char*>(getString(kRenderer));
			glVersion = reinterpret_cast<const char*>(getString(kVersion));
		}
	}
	WLog_Print(log, WLOG_INFO, "RENDERER video driver %s, SDL renderer %s, GL %s, %s",
	           driver ? driver : "?", name ? name : "?", glRenderer ? glRenderer : "-",
	           glVersion ? glVersion : "-");
}

#if defined(SDL_GPU_VIDEO_EGL)
namespace
{
	/* EGL_EXT_image_dma_buf_import(_modifiers), EGL_KHR_fence_sync: not every eglext.h has them */
	constexpr EGLenum kLinuxDmaBuf = 0x3270;
	constexpr EGLint kFourcc = 0x3271;
	constexpr EGLint kPlane0Fd = 0x3272;
	constexpr EGLint kPlane0Offset = 0x3273;
	constexpr EGLint kPlane0Pitch = 0x3274;
	constexpr EGLint kPlane0ModLo = 0x3443;
	constexpr EGLint kPlane0ModHi = 0x3444;
	constexpr EGLenum kSyncFence = 0x30F9;
	constexpr EGLint kSyncFlushCommands = 0x0001;
	constexpr EGLint kConditionSatisfied = 0x30F6;
	constexpr GLenum kTimeElapsed = 0x88BF;
	constexpr GLenum kQueryResult = 0x8866;
	constexpr GLenum kQueryResultAvailable = 0x8867;

	using EGLSyncKHR = void*;
	using PfnCreateImage = EGLImage(EGLAPIENTRY*)(EGLDisplay, EGLContext, EGLenum, EGLClientBuffer,
	                                               const EGLint*);
	using PfnDestroyImage = EGLBoolean(EGLAPIENTRY*)(EGLDisplay, EGLImage);
	using PfnCreateSync = EGLSyncKHR(EGLAPIENTRY*)(EGLDisplay, EGLenum, const EGLint*);
	using PfnDestroySync = EGLBoolean(EGLAPIENTRY*)(EGLDisplay, EGLSyncKHR);
	using PfnClientWaitSync = EGLint(EGLAPIENTRY*)(EGLDisplay, EGLSyncKHR, EGLint, uint64_t);
	using PfnQueryString = const char*(EGLAPIENTRY*)(EGLDisplay, EGLint);
	using PfnGetError = EGLint(EGLAPIENTRY*)();

	const char* kVertex = "attribute vec2 pos;\n"
	                      "void main() { gl_Position = vec4(pos, 0.0, 1.0); }\n";
	/* FreeRDP's own conversion (prim_internal.h YUV2R/G/B, the CPU path), exact in highp floats:
	 * r = (256 Y + 403 (V - 128) + 128) >> 8, ...; chroma of the 2x2 block (nearest). The target's
	 * row y is the surface's row y (row 0 first in memory, as SDL's textures) */
	const char* kFragment =
	    "precision highp float;\n"
	    "uniform sampler2D ty;\n"
	    "uniform sampler2D tc;\n"
	    "uniform vec2 ysize;\n"
	    "uniform vec2 csize;\n"
	    "void main() {\n"
	    "  vec2 p = floor(gl_FragCoord.xy);\n"
	    "  float Y = floor(texture2D(ty, (p + 0.5) / ysize).r * 255.0 + 0.5);\n"
	    "  vec2 c = floor(texture2D(tc, (floor(p * 0.5) + 0.5) / csize).rg * 255.0 + 0.5);\n"
	    "  float D = c.x - 128.0;\n"
	    "  float E = c.y - 128.0;\n"
	    "  float r = floor((256.0 * Y + 403.0 * E + 128.0) / 256.0);\n"
	    "  float g = floor((256.0 * Y - 48.0 * D - 120.0 * E + 128.0) / 256.0);\n"
	    "  float b = floor((256.0 * Y + 475.0 * D + 128.0) / 256.0);\n"
	    "  gl_FragColor = vec4(clamp(vec3(r, g, b), 0.0, 255.0) / 255.0, 1.0);\n"
	    "}\n";

	/* 10 bits (P010: the value in the high bits of 16): FreeRDP's general_YUV16ToRGB_8u, BT.709,
	 * its fixed point coefficients (2^24) passed in; the products pass 2^24, so in floats a value
	 * right at a rounding edge may land one off (the check counts them) */
	const char* kFragment10 =
	    "precision highp float;\n"
	    "uniform sampler2D ty;\n"
	    "uniform sampler2D tc;\n"
	    "uniform vec2 ysize;\n"
	    "uniform vec2 csize;\n"
	    "uniform vec4 k;\n"   /* y, rv, gu, gv: coefficient / 2^24 */
	    "uniform vec2 k2;\n"  /* bu / 2^24, half */
	    "void main() {\n"
	    "  vec2 p = floor(gl_FragCoord.xy);\n"
	    "  float Y = floor(texture2D(ty, (p + 0.5) / ysize).r * 65535.0 / 64.0 + 0.5);\n"
	    "  vec2 c = floor(texture2D(tc, (floor(p * 0.5) + 0.5) / csize).rg * 65535.0 / 64.0 + "
	    "0.5);\n"
	    "  float u = c.x - k2.y;\n"
	    "  float v = c.y - k2.y;\n"
	    "  float y = k.x * Y;\n"
	    "  vec3 rgb = floor(vec3(y + k.y * v, y - k.z * u - k.w * v, y + k2.x * u) + 0.5);\n"
	    "  gl_FragColor = vec4(clamp(rgb, 0.0, 255.0) / 255.0, 1.0);\n"
	    "}\n";

	/* yuv16_coeffs_init (prim_YUV.c), the same doubles and roundings */
	void coeffs16(UINT32 bitDepth, float k[6])
	{
		const double kr = 0.2126;
		const double kb = 0.0722;
		const double kg = 1.0 - kr - kb;
		const double one = static_cast<double>(1LL << 24);
		const double scale = 255.0 / static_cast<double>((1u << bitDepth) - 1u) * one;
		const auto fixed = [one](double x) {
			return static_cast<float>(static_cast<double>(static_cast<int64_t>(x + 0.5)) / one);
		};
		k[0] = fixed(scale);
		k[1] = fixed(2.0 * (1.0 - kr) * scale);
		k[2] = fixed(2.0 * kb * (1.0 - kb) / kg * scale);
		k[3] = fixed(2.0 * kr * (1.0 - kr) / kg * scale);
		k[4] = fixed(2.0 * (1.0 - kb) * scale);
		k[5] = static_cast<float>(1u << (bitDepth - 1u));
	}

	double msSince(std::chrono::steady_clock::time_point t0)
	{
		return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
		    .count();
	}
} // namespace

struct SdlGpuVideo::Gl
{
	bool ready = false;
	bool failed = false;
	EGLDisplay dpy = EGL_NO_DISPLAY;

	PfnCreateImage createImage = nullptr;
	PfnDestroyImage destroyImage = nullptr;
	PfnCreateSync createSync = nullptr;
	PfnDestroySync destroySync = nullptr;
	PfnClientWaitSync clientWaitSync = nullptr;
	PfnGetError eglError = nullptr;

#define GLFN(ret, name, ...) ret(GL_APIENTRY* name)(__VA_ARGS__) = nullptr;
	GLFN(void, glEGLImageTargetTexture2DOES, GLenum, void*)
	GLFN(void, glGenTextures, GLsizei, GLuint*)
	GLFN(void, glDeleteTextures, GLsizei, const GLuint*)
	GLFN(void, glBindTexture, GLenum, GLuint)
	GLFN(void, glActiveTexture, GLenum)
	GLFN(void, glTexParameteri, GLenum, GLenum, GLint)
	GLFN(void, glTexImage2D, GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum,
	     const void*)
	GLFN(void, glTexSubImage2D, GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum,
	     const void*)
	GLFN(void, glGenFramebuffers, GLsizei, GLuint*)
	GLFN(void, glDeleteFramebuffers, GLsizei, const GLuint*)
	GLFN(void, glBindFramebuffer, GLenum, GLuint)
	GLFN(void, glFramebufferTexture2D, GLenum, GLenum, GLenum, GLuint, GLint)
	GLFN(GLenum, glCheckFramebufferStatus, GLenum)
	GLFN(GLuint, glCreateShader, GLenum)
	GLFN(void, glShaderSource, GLuint, GLsizei, const GLchar* const*, const GLint*)
	GLFN(void, glCompileShader, GLuint)
	GLFN(void, glGetShaderiv, GLuint, GLenum, GLint*)
	GLFN(void, glGetShaderInfoLog, GLuint, GLsizei, GLsizei*, GLchar*)
	GLFN(void, glDeleteShader, GLuint)
	GLFN(GLuint, glCreateProgram)
	GLFN(void, glAttachShader, GLuint, GLuint)
	GLFN(void, glBindAttribLocation, GLuint, GLuint, const GLchar*)
	GLFN(void, glLinkProgram, GLuint)
	GLFN(void, glGetProgramiv, GLuint, GLenum, GLint*)
	GLFN(void, glDeleteProgram, GLuint)
	GLFN(void, glUseProgram, GLuint)
	GLFN(GLint, glGetUniformLocation, GLuint, const GLchar*)
	GLFN(void, glUniform1i, GLint, GLint)
	GLFN(void, glUniform2f, GLint, GLfloat, GLfloat)
	GLFN(void, glUniform4f, GLint, GLfloat, GLfloat, GLfloat, GLfloat)
	GLFN(void, glGetIntegerv, GLenum, GLint*)
	GLFN(void, glBindBuffer, GLenum, GLuint)
	GLFN(void, glEnableVertexAttribArray, GLuint)
	GLFN(void, glDisableVertexAttribArray, GLuint)
	GLFN(void, glVertexAttribPointer, GLuint, GLint, GLenum, GLboolean, GLsizei, const void*)
	GLFN(void, glViewport, GLint, GLint, GLsizei, GLsizei)
	GLFN(void, glEnable, GLenum)
	GLFN(void, glDisable, GLenum)
	GLFN(void, glScissor, GLint, GLint, GLsizei, GLsizei)
	GLFN(void, glDrawArrays, GLenum, GLint, GLsizei)
	GLFN(void, glReadPixels, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*)
	GLFN(void, glPixelStorei, GLenum, GLint)
	GLFN(void, glFlush)
	GLFN(GLenum, glGetError)
	GLFN(const GLubyte*, glGetString, GLenum)
	/* EXT_disjoint_timer_query: optional */
	GLFN(void, glGenQueriesEXT, GLsizei, GLuint*)
	GLFN(void, glDeleteQueriesEXT, GLsizei, const GLuint*)
	GLFN(void, glBeginQueryEXT, GLenum, GLuint)
	GLFN(void, glEndQueryEXT, GLenum)
	GLFN(void, glGetQueryObjectuivEXT, GLuint, GLenum, GLuint*)
	GLFN(void, glGetQueryObjectui64vEXT, GLuint, GLenum, uint64_t*)
#undef GLFN

	/* [0] 8 bits, [1] 10 bits */
	struct Program
	{
		GLuint id = 0;
		GLint uTy = -1;
		GLint uTc = -1;
		GLint uYsize = -1;
		GLint uCsize = -1;
		GLint uK = -1;
		GLint uK2 = -1;
	};
	Program programs[2];

	/* the imported surfaces: (pool, VASurfaceID) */
	struct Import
	{
		EGLImage image[2] = { EGL_NO_IMAGE, EGL_NO_IMAGE };
		GLuint tex[2] = {};
	};
	std::map<std::pair<UINT64, UINT32>, Import> imports;

	/* a texture per GFX surface, drawn into */
	struct Target
	{
		GLuint tex = 0;
		GLuint fbo = 0;
		UINT32 width = 0;
		UINT32 height = 0;
		SDL_Texture* sdl = nullptr; /* on: tex wrapped for SDL's renderer (blit()) */
	};
	std::map<UINT16, Target> targets;

	/* pictures the GPU may still read: freed when their fence signals */
	struct Pending
	{
		EGLSyncKHR sync = nullptr;
		FREERDP_GPU_PICTURE* picture = nullptr;
		UINT64 pool = 0;
		GLuint query = 0;
	};
	std::vector<Pending> pending;

	/* the numbers, logged every few seconds */
	struct Stats
	{
		uint64_t pictures = 0;
		uint64_t skipped = 0;
		uint64_t rects = 0;
		uint64_t imports = 0;
		double importMs = 0;
		double drawMs = 0; /* CPU: import + draw calls + fence, no wait */
		uint64_t gpuSamples = 0;
		double gpuMs = 0;
		uint64_t checkPx = 0;
		uint64_t diffPx = 0;
		int maxDiff = 0;
		uint64_t checkSkipped = 0; /* pictures not compared: they carried skipped rects */
		uint64_t poolsDropped = 0;
		size_t maxPending = 0;
		/* on */
		uint64_t blits = 0;
		uint64_t blitPx = 0;
		uint64_t reads = 0;
		uint64_t readPx = 0;
		double readMs = 0;
		uint64_t cpuPictures = 0; /* not importable: converted on the CPU, uploaded */
		uint64_t lost = 0;        /* not drawn at all (no target): said in the log */
	} stats;
	std::chrono::steady_clock::time_point lastLog = std::chrono::steady_clock::now();
	std::vector<uint8_t> readback;
};

namespace
{
	template <typename T> bool loadGl(T& fn, const char* name)
	{
		fn = reinterpret_cast<T>(SDL_GL_GetProcAddress(name));
		return fn != nullptr;
	}

	template <typename T> bool loadEgl(T& fn, const char* name)
	{
		fn = reinterpret_cast<T>(SDL_EGL_GetProcAddress(name));
		return fn != nullptr;
	}

	bool hasExtension(const char* list, const char* name)
	{
		if (!list)
			return false;
		const size_t n = strlen(name);
		for (const char* p = strstr(list, name); p; p = strstr(p + 1, name))
		{
			if (((p == list) || (p[-1] == ' ')) && ((p[n] == ' ') || (p[n] == '\0')))
				return true;
		}
		return false;
	}
} // namespace
#else
struct SdlGpuVideo::Gl
{
};
#endif

SdlGpuVideo::SdlGpuVideo(wLog* log, Mode mode) : _log(log), _mode(mode)
{
}

SdlGpuVideo::~SdlGpuVideo()
{
	/* the GL objects went with shutdown(), or with the context */
	std::scoped_lock lock(_lock);
	for (auto& kv : _mail)
	{
		freerdp_gpu_picture_free(kv.second.picture);
		region16_uninit(&kv.second.region);
	}
	_mail.clear();
	for (auto& kv : _shown)
		region16_uninit(&kv.second.region);
	_shown.clear();
}

SdlGpuVideo::Mode SdlGpuVideo::mode() const
{
	return _mode;
}

bool SdlGpuVideo::attach(rdpGdi* gdi)
{
	if (_mode == Mode::Off)
		return true;
#if defined(SDL_GPU_VIDEO_EGL)
	gdiGfxGpuVideo video = {};
	video.context = this;
	video.DrawVideo = DrawVideo;
	video.SurfaceDeleted = SurfaceDeleted;
	if (_mode == Mode::Only)
	{
		video.mode = H264_GPU_PICTURE_ONLY;
		video.ReadBack = ReadBack;
		video.PresentVideo = PresentVideo;
	}
	else
		video.mode = H264_GPU_PICTURE_CHECK;
	if (!gdi_graphics_pipeline_set_gpu_video(gdi, &video))
		return false;
	if (_mode == Mode::Only)
		WLog_Print(_log, WLOG_INFO,
		           "GPU video: on, the video is drawn and shown from the GPU, read back only for "
		           "a CPU reader");
	else
		WLog_Print(_log, WLOG_INFO,
		           "GPU video: check mode, the CPU path draws, the GPU's pictures are compared");
	return true;
#else
	WINPR_UNUSED(gdi);
	WLog_Print(_log, WLOG_WARN, "GPU video: not in this build (VA-API and EGL: Linux only)");
	return true;
#endif
}

bool SdlGpuVideo::notShown(const char* why)
{
	if ((_mode != Mode::Only) || _failed.exchange(true))
		return false;
	WLog_Print(_log, WLOG_WARN,
	           "GPU video: %s: the video is read back from the next picture on, the whole session "
	           "asked for again",
	           why);
	return true;
}

BOOL SdlGpuVideo::DrawVideo(void* context, gdiGfxSurface* surface, FREERDP_GPU_PICTURE* picture,
                            const RECTANGLE_16* rects, UINT32 numRects)
{
	auto self = static_cast<SdlGpuVideo*>(context);
	if (!self)
		return FALSE; /* the picture stays the caller's */
	return self->post(surface, picture, rects, numRects);
}

void SdlGpuVideo::SurfaceDeleted(void* context, UINT16 surfaceId)
{
	auto self = static_cast<SdlGpuVideo*>(context);
	if (self)
		self->deleted(surfaceId);
}

BOOL SdlGpuVideo::ReadBack(void* context, gdiGfxSurface* surface, const RECTANGLE_16* rects,
                           UINT32 numRects)
{
	auto self = static_cast<SdlGpuVideo*>(context);
	return self && self->readBack(surface, rects, numRects);
}

void SdlGpuVideo::PresentVideo(void* context, gdiGfxSurface* surface, const RECTANGLE_16* gpuSrc,
                               const RECTANGLE_16* gpuDst, UINT32 numGpu,
                               const RECTANGLE_16* cpuDst, UINT32 numCpu)
{
	auto self = static_cast<SdlGpuVideo*>(context);
	if (self)
		self->present(surface, gpuSrc, gpuDst, numGpu, cpuDst, numCpu);
}

/* FALSE: the picture stays the caller's */
BOOL SdlGpuVideo::post(gdiGfxSurface* surface, FREERDP_GPU_PICTURE* picture,
                       const RECTANGLE_16* rects, UINT32 numRects)
{
	if (_failed || !surface || !picture)
		return FALSE;

	const RECTANGLE_16 all = { 0, 0, static_cast<UINT16>(surface->width),
		                       static_cast<UINT16>(surface->height) };
	if (!rects || (numRects == 0))
	{
		rects = &all;
		numRects = 1;
	}

	std::scoped_lock lock(_lock);
	auto it = _mail.find(surface->surfaceId);
	if (it == _mail.end())
	{
		it = _mail.emplace(surface->surfaceId, Mail{}).first;
		region16_init(&it->second.region);
	}
	auto& mail = it->second;
	for (UINT32 i = 0; i < numRects; i++)
	{
		if (!region16_union_rect(&mail.region, &mail.region, &rects[i]))
			return FALSE;
	}
	if (mail.picture)
	{
		/* not drawn yet: the newest picture draws its rects too */
		freerdp_gpu_picture_free(mail.picture);
		mail.skipped++;
	}
	mail.picture = picture;
	mail.width = surface->width;
	mail.height = surface->height;
	mail.rects.assign(rects, rects + numRects);

	/* check: what the CPU drew of the newest picture's rects (surface->data, BGRA32) */
	mail.cpu.clear();
	if ((_mode == Mode::Check) && surface->data)
	{
		for (const auto& r : mail.rects)
		{
			const size_t w = r.right - r.left;
			for (UINT32 y = r.top; y < r.bottom; y++)
			{
				const BYTE* src = surface->data + 1ull * y * surface->scanline + 4ull * r.left;
				mail.cpu.insert(mail.cpu.end(), src, src + 4 * w);
			}
		}
	}
	return TRUE;
}

void SdlGpuVideo::deleted(UINT16 surfaceId)
{
	std::scoped_lock lock(_lock);
	auto it = _mail.find(surfaceId);
	if (it != _mail.end())
	{
		freerdp_gpu_picture_free(it->second.picture);
		region16_uninit(&it->second.region);
		_mail.erase(it);
	}
	auto sh = _shown.find(surfaceId);
	if (sh != _shown.end())
	{
		region16_uninit(&sh->second.region);
		_shown.erase(sh);
	}
	_deleted.push_back(surfaceId);
}

/* region minus rect (REGION16 has no subtraction) */
static bool regionSubtract(REGION16* region, const RECTANGLE_16& cut)
{
	if (!region16_intersects_rect(region, &cut))
		return true;
	REGION16 out;
	region16_init(&out);
	UINT32 n = 0;
	const RECTANGLE_16* rects = region16_rects(region, &n);
	bool ok = true;
	for (UINT32 i = 0; ok && (i < n); i++)
	{
		const RECTANGLE_16 r = rects[i];
		RECTANGLE_16 hit = {};
		if (!rectangles_intersection(&r, &cut, &hit))
		{
			ok = region16_union_rect(&out, &out, &r);
			continue;
		}
		const RECTANGLE_16 parts[4] = { { r.left, r.top, r.right, hit.top },
			                            { r.left, hit.bottom, r.right, r.bottom },
			                            { r.left, hit.top, hit.left, hit.bottom },
			                            { hit.right, hit.top, r.right, hit.bottom } };
		for (const auto& part : parts)
		{
			if (ok && (part.left < part.right) && (part.top < part.bottom))
				ok = region16_union_rect(&out, &out, &part);
		}
	}
	if (ok)
		ok = region16_copy(region, &out);
	region16_uninit(&out);
	return ok;
}

/* channel thread: what the window shows from the GPU; a newer update of the output, the GPU's
 * of another surface or the CPU's, covers what was shown there */
void SdlGpuVideo::present(gdiGfxSurface* surface, const RECTANGLE_16* gpuSrc,
                          const RECTANGLE_16* gpuDst, UINT32 numGpu, const RECTANGLE_16* cpuDst,
                          UINT32 numCpu)
{
	if (!surface)
		return;
	std::scoped_lock lock(_lock);
	for (auto& kv : _shown)
	{
		for (UINT32 i = 0; i < numCpu; i++)
			std::ignore = regionSubtract(&kv.second.region, cpuDst[i]);
		if (kv.first == surface->surfaceId)
			continue;
		for (UINT32 i = 0; i < numGpu; i++)
			std::ignore = regionSubtract(&kv.second.region, gpuDst[i]);
	}
	if (numGpu == 0)
		return;
	auto it = _shown.find(surface->surfaceId);
	if (it == _shown.end())
	{
		it = _shown.emplace(surface->surfaceId, Shown{}).first;
		region16_init(&it->second.region);
	}
	auto& shown = it->second;
	/* 1:1 (gdi_OutputUpdate reads back a scaled surface): one offset for all */
	shown.dx = gpuDst[0].left - gpuSrc[0].left;
	shown.dy = gpuDst[0].top - gpuSrc[0].top;
	for (UINT32 i = 0; i < numGpu; i++)
		std::ignore = region16_union_rect(&shown.region, &shown.region, &gpuDst[i]);
}

/* channel thread, which waits: the main thread draws what was handed over before this, then
 * reads the rects into surface->data */
BOOL SdlGpuVideo::readBack(gdiGfxSurface* surface, const RECTANGLE_16* rects, UINT32 numRects)
{
	if (!surface || !surface->data || !rects || (numRects == 0))
		return FALSE;
	ReadRequest req;
	req.surfaceId = surface->surfaceId;
	req.rects.assign(rects, rects + numRects);
	req.data = surface->data;
	req.scanline = surface->scanline;
	req.format = surface->format;

	std::unique_lock lock(_lock);
	_reads.push_back(&req);
	lock.unlock();
	if (!sdl_push_user_event(SDL_EVENT_USER_UPDATE))
		WLog_Print(_log, WLOG_WARN, "GPU video: the main thread could not be woken for a read");
	lock.lock();
	/* the main thread serves the reads under _lock: after the wait the request is either served
	 * or untouched */
	if (!_readDone.wait_for(lock, std::chrono::seconds(2), [&req] { return req.done; }))
	{
		_reads.erase(std::remove(_reads.begin(), _reads.end(), &req), _reads.end());
		_readTimeouts++;
		WLog_Print(_log, WLOG_ERROR,
		           "GPU video: surface %" PRIu16 ": no read back in 2 s (%" PRIu64 " so far)",
		           req.surfaceId, _readTimeouts);
		return FALSE;
	}
	return req.ok;
}

#if defined(SDL_GPU_VIDEO_EGL)
static GLuint compileShader(SdlGpuVideo::Gl& gl, wLog* log, GLenum type, const char* src)
{
	const GLuint s = gl.glCreateShader(type);
	gl.glShaderSource(s, 1, &src, nullptr);
	gl.glCompileShader(s);
	GLint ok = 0;
	gl.glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
	if (!ok)
	{
		char text[512] = {};
		gl.glGetShaderInfoLog(s, sizeof(text), nullptr, text);
		WLog_Print(log, WLOG_ERROR, "GPU video: shader: %s", text);
		gl.glDeleteShader(s);
		return 0;
	}
	return s;
}

/* the functions, the extensions and the program, once: why not, in the log */
static bool glInit(SdlGpuVideo::Gl& gl, wLog* log)
{
	const char* why = nullptr;
	gl.dpy = SDL_EGL_GetCurrentDisplay();
	PfnQueryString queryString = nullptr;
	if (gl.dpy == EGL_NO_DISPLAY)
		why = "the renderer is not on EGL";
	else if (!loadEgl(queryString, "eglQueryString"))
		why = "no eglQueryString";
	else
	{
		const char* ext = queryString(gl.dpy, EGL_EXTENSIONS);
		if (!hasExtension(ext, "EGL_EXT_image_dma_buf_import"))
			why = "EGL has no EGL_EXT_image_dma_buf_import";
		else if (!hasExtension(ext, "EGL_EXT_image_dma_buf_import_modifiers"))
			why = "EGL has no EGL_EXT_image_dma_buf_import_modifiers";
		else if (!hasExtension(ext, "EGL_KHR_fence_sync"))
			why = "EGL has no EGL_KHR_fence_sync";
	}
	bool ok = !why;
	if (ok)
	{
		ok = loadEgl(gl.createImage, "eglCreateImageKHR") &&
		     loadEgl(gl.destroyImage, "eglDestroyImageKHR") &&
		     loadEgl(gl.createSync, "eglCreateSyncKHR") &&
		     loadEgl(gl.destroySync, "eglDestroySyncKHR") &&
		     loadEgl(gl.clientWaitSync, "eglClientWaitSyncKHR") &&
		     loadEgl(gl.eglError, "eglGetError");
#define L(name) ok = ok && loadGl(gl.name, #name)
		L(glEGLImageTargetTexture2DOES);
		L(glGenTextures);
		L(glDeleteTextures);
		L(glBindTexture);
		L(glActiveTexture);
		L(glTexParameteri);
		L(glTexImage2D);
		L(glTexSubImage2D);
		L(glGenFramebuffers);
		L(glDeleteFramebuffers);
		L(glBindFramebuffer);
		L(glFramebufferTexture2D);
		L(glCheckFramebufferStatus);
		L(glCreateShader);
		L(glShaderSource);
		L(glCompileShader);
		L(glGetShaderiv);
		L(glGetShaderInfoLog);
		L(glDeleteShader);
		L(glCreateProgram);
		L(glAttachShader);
		L(glBindAttribLocation);
		L(glLinkProgram);
		L(glGetProgramiv);
		L(glDeleteProgram);
		L(glUseProgram);
		L(glGetUniformLocation);
		L(glUniform1i);
		L(glUniform2f);
		L(glUniform4f);
		L(glGetIntegerv);
		L(glBindBuffer);
		L(glEnableVertexAttribArray);
		L(glDisableVertexAttribArray);
		L(glVertexAttribPointer);
		L(glViewport);
		L(glEnable);
		L(glDisable);
		L(glScissor);
		L(glDrawArrays);
		L(glReadPixels);
		L(glPixelStorei);
		L(glFlush);
		L(glGetError);
		L(glGetString);
#undef L
		if (!ok)
			why = "a GL or EGL function is missing (GL_OES_EGL_image?)";
	}
	if (ok)
	{
		/* optional: the GPU's time per draw */
		if (!loadGl(gl.glGenQueriesEXT, "glGenQueriesEXT") ||
		    !loadGl(gl.glDeleteQueriesEXT, "glDeleteQueriesEXT") ||
		    !loadGl(gl.glBeginQueryEXT, "glBeginQueryEXT") ||
		    !loadGl(gl.glEndQueryEXT, "glEndQueryEXT") ||
		    !loadGl(gl.glGetQueryObjectuivEXT, "glGetQueryObjectuivEXT") ||
		    !loadGl(gl.glGetQueryObjectui64vEXT, "glGetQueryObjectui64vEXT"))
			gl.glGenQueriesEXT = nullptr;

		const char* fragments[2] = { kFragment, kFragment10 };
		for (int i = 0; i < 2; i++)
		{
			auto& prog = gl.programs[i];
			const GLuint vs = compileShader(gl, log, GL_VERTEX_SHADER, kVertex);
			const GLuint fs = compileShader(gl, log, GL_FRAGMENT_SHADER, fragments[i]);
			if (vs && fs)
			{
				prog.id = gl.glCreateProgram();
				gl.glAttachShader(prog.id, vs);
				gl.glAttachShader(prog.id, fs);
				gl.glBindAttribLocation(prog.id, 0, "pos");
				gl.glLinkProgram(prog.id);
				GLint linked = 0;
				gl.glGetProgramiv(prog.id, GL_LINK_STATUS, &linked);
				if (!linked)
				{
					gl.glDeleteProgram(prog.id);
					prog.id = 0;
				}
			}
			if (vs)
				gl.glDeleteShader(vs);
			if (fs)
				gl.glDeleteShader(fs);
			if (!prog.id)
			{
				why = "the conversion program does not build";
				break;
			}
			prog.uTy = gl.glGetUniformLocation(prog.id, "ty");
			prog.uTc = gl.glGetUniformLocation(prog.id, "tc");
			prog.uYsize = gl.glGetUniformLocation(prog.id, "ysize");
			prog.uCsize = gl.glGetUniformLocation(prog.id, "csize");
			prog.uK = gl.glGetUniformLocation(prog.id, "k");
			prog.uK2 = gl.glGetUniformLocation(prog.id, "k2");
		}
	}
	if (why)
	{
		WLog_Print(log, WLOG_WARN, "GPU video: off, %s: the pictures are read back", why);
		gl.failed = true;
		return false;
	}
	const auto* renderer = reinterpret_cast<const char*>(gl.glGetString(GL_RENDERER));
	const auto* version = reinterpret_cast<const char*>(gl.glGetString(GL_VERSION));
	WLog_Print(log, WLOG_INFO, "GPU video: %s, %s: EGL dma-buf import, fences%s",
	           renderer ? renderer : "?", version ? version : "?",
	           gl.glGenQueriesEXT ? ", GPU timer queries" : "");
	gl.ready = true;
	return true;
}

static void dropImport(SdlGpuVideo::Gl& gl, SdlGpuVideo::Gl::Import& im)
{
	for (int l = 0; l < 2; l++)
	{
		if (im.tex[l])
			gl.glDeleteTextures(1, &im.tex[l]);
		if (im.image[l] != EGL_NO_IMAGE)
			gl.destroyImage(gl.dpy, im.image[l]);
	}
}

static const SdlGpuVideo::Gl::Import* importPicture(SdlGpuVideo::Gl& gl, wLog* log,
                                                    FREERDP_GPU_PICTURE* picture,
                                                    const FREERDP_GPU_PICTURE_INFO& info)
{
	const auto key = std::make_pair(info.pool, info.surface);
	auto it = gl.imports.find(key);
	if (it != gl.imports.end())
		return &it->second;

	const auto t0 = std::chrono::steady_clock::now();
	FREERDP_GPU_PLANE planes[2] = {};
	if (!freerdp_gpu_picture_export(picture, planes))
	{
		WLog_Print(log, WLOG_WARN, "GPU video: surface %" PRIu32 " cannot be exported",
		           info.surface);
		return nullptr;
	}
	SdlGpuVideo::Gl::Import im;
	bool ok = true;
	for (int l = 0; ok && (l < 2); l++)
	{
		const auto& p = planes[l];
		const EGLint attrs[] = { EGL_WIDTH,
			                     static_cast<EGLint>(p.width),
			                     EGL_HEIGHT,
			                     static_cast<EGLint>(p.height),
			                     kFourcc,
			                     static_cast<EGLint>(p.drmFormat),
			                     kPlane0Fd,
			                     p.fd,
			                     kPlane0Offset,
			                     static_cast<EGLint>(p.offset),
			                     kPlane0Pitch,
			                     static_cast<EGLint>(p.pitch),
			                     kPlane0ModLo,
			                     static_cast<EGLint>(p.modifier & 0xffffffffu),
			                     kPlane0ModHi,
			                     static_cast<EGLint>(p.modifier >> 32),
			                     EGL_NONE };
		im.image[l] = gl.createImage(gl.dpy, EGL_NO_CONTEXT, kLinuxDmaBuf, nullptr, attrs);
		if (im.image[l] == EGL_NO_IMAGE)
		{
			WLog_Print(log, WLOG_WARN,
			           "GPU video: plane %d (%.4s %" PRIu32 "x%" PRIu32 ", modifier 0x%016" PRIx64
			           ") does not import: EGL 0x%x",
			           l, reinterpret_cast<const char*>(&p.drmFormat), p.width, p.height,
			           p.modifier, gl.eglError());
			ok = false;
			break;
		}
		gl.glGenTextures(1, &im.tex[l]);
		gl.glBindTexture(GL_TEXTURE_2D, im.tex[l]);
		gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		gl.glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, im.image[l]);
	}
	/* the images hold the memory: the fds are not needed any more */
	for (auto& p : planes)
		close(p.fd);
	if (!ok)
	{
		dropImport(gl, im);
		return nullptr;
	}
	if (gl.stats.imports == 0)
		WLog_Print(log, WLOG_INFO,
		           "GPU video: first import, %" PRIu32 "x%" PRIu32 " %" PRIu32
		           "-bit, planes %.4s + %.4s, modifier 0x%016" PRIx64,
		           info.width, info.height, info.bitDepth,
		           reinterpret_cast<const char*>(&planes[0].drmFormat),
		           reinterpret_cast<const char*>(&planes[1].drmFormat), planes[0].modifier);
	gl.stats.imports++;
	gl.stats.importMs += msSince(t0);
	return &gl.imports.emplace(key, im).first->second;
}

static SdlGpuVideo::Gl::Target* ensureTarget(SdlGpuVideo::Gl& gl, UINT16 id, UINT32 w, UINT32 h)
{
	auto& t = gl.targets[id];
	if (t.tex && (t.width == w) && (t.height == h))
		return &t;
	if (t.sdl)
	{
		SDL_DestroyTexture(t.sdl);
		t.sdl = nullptr;
	}
	if (!t.tex)
	{
		gl.glGenTextures(1, &t.tex);
		gl.glGenFramebuffers(1, &t.fbo);
	}
	gl.glBindTexture(GL_TEXTURE_2D, t.tex);
	gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	gl.glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, static_cast<GLsizei>(w), static_cast<GLsizei>(h),
	                0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
	gl.glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
	gl.glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.tex, 0);
	if (gl.glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
		return nullptr;
	t.width = w;
	t.height = h;
	return &t;
}

static void dropTarget(SdlGpuVideo::Gl& gl, SdlGpuVideo::Gl::Target& t)
{
	/* SDL's wrapper first: the texture is ours, SDL leaves it */
	if (t.sdl)
		SDL_DestroyTexture(t.sdl);
	if (t.fbo)
		gl.glDeleteFramebuffers(1, &t.fbo);
	if (t.tex)
		gl.glDeleteTextures(1, &t.tex);
	t = {};
}

/* the pictures whose fences signalled go back to the decoder (wait: until all have); an
 * imported pool no picture of which is out any more, other than the newest, is dropped */
static void releaseFinished(SdlGpuVideo::Gl& gl, bool wait, UINT64 newestPool)
{
	auto it = gl.pending.begin();
	while (it != gl.pending.end())
	{
		const EGLint rc = gl.clientWaitSync(gl.dpy, it->sync, kSyncFlushCommands,
		                                    wait ? UINT64_MAX : 0);
		if (rc != kConditionSatisfied)
		{
			++it;
			continue;
		}
		if (it->query)
		{
			uint64_t ns = 0;
			gl.glGetQueryObjectui64vEXT(it->query, kQueryResult, &ns);
			gl.glDeleteQueriesEXT(1, &it->query);
			gl.stats.gpuSamples++;
			gl.stats.gpuMs += static_cast<double>(ns) / 1e6;
		}
		gl.destroySync(gl.dpy, it->sync);
		freerdp_gpu_picture_free(it->picture);
		it = gl.pending.erase(it);
	}

	/* a decoder reset made a new pool: the old one's images go once nothing reads them */
	auto im = gl.imports.begin();
	while (im != gl.imports.end())
	{
		const UINT64 pool = im->first.first;
		const bool used = (pool == newestPool) ||
		                  std::any_of(gl.pending.begin(), gl.pending.end(),
		                              [pool](const auto& p) { return p.pool == pool; });
		if (used || (newestPool == 0))
		{
			++im;
			continue;
		}
		dropImport(gl, im->second);
		im = gl.imports.erase(im);
		gl.stats.poolsDropped++;
	}
}
#endif

#if defined(SDL_GPU_VIDEO_EGL)
/* a picture EGL cannot import (on): converted on the CPU into the target, so nothing is lost */
static bool uploadOnCpu(SdlGpuVideo::Gl& gl, SdlGpuVideo::Gl::Target& t,
                        FREERDP_GPU_PICTURE* picture, REGION16* region)
{
	UINT32 n = 0;
	const RECTANGLE_16* rects = region16_rects(region, &n);
	std::vector<uint8_t> rgba(4ull * t.width * t.height);
	if (!freerdp_gpu_picture_to_rgb(picture, rects, n, rgba.data(), PIXEL_FORMAT_RGBA32,
	                                4 * t.width))
		return false;
	gl.glBindTexture(GL_TEXTURE_2D, t.tex);
	gl.glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	for (UINT32 i = 0; i < n; i++)
	{
		const auto& r = rects[i];
		/* row by row: ES 2 has no GL_UNPACK_ROW_LENGTH */
		for (UINT32 y = r.top; y < r.bottom; y++)
			gl.glTexSubImage2D(GL_TEXTURE_2D, 0, r.left, static_cast<GLint>(y), r.right - r.left, 1,
			                   GL_RGBA, GL_UNSIGNED_BYTE, &rgba[4ull * (1ull * y * t.width + r.left)]);
	}
	return true;
}
#endif

void SdlGpuVideo::drawMail(Gl& gl, std::map<UINT16, Mail>& mail, UINT64& newestPool)
{
#if defined(SDL_GPU_VIDEO_EGL)
	if (!mail.empty() && (_delayMs > 0))
		std::this_thread::sleep_for(std::chrono::milliseconds(_delayMs));

	for (auto& kv : mail)
	{
		const UINT16 id = kv.first;
		auto& m = kv.second;
		FREERDP_GPU_PICTURE_INFO info = {};
		const auto t0 = std::chrono::steady_clock::now();
		const bool known = freerdp_gpu_picture_get_info(m.picture, &info);
		auto* target = known ? ensureTarget(gl, id, m.width, m.height) : nullptr;
		const auto* im = target ? importPicture(gl, _log, m.picture, info) : nullptr;
		UINT32 n = 0;
		const RECTANGLE_16* rects = region16_rects(&m.region, &n);
		if (!im)
		{
			const bool first = !_failed.exchange(true);
			if (_mode == Mode::Only)
			{
				/* GPU only: the surface's data misses these rects, the target must have them */
				const bool saved = target && uploadOnCpu(gl, *target, m.picture, &m.region);
				if (saved)
					gl.stats.cpuPictures++;
				else
					gl.stats.lost++;
				WLog_Print(_log, saved ? WLOG_WARN : WLOG_ERROR,
				           "GPU video: surface %" PRIu16 ": a picture %s; the video is read back "
				           "from the next picture on",
				           id,
				           saved ? "EGL cannot import, converted on the CPU"
				                 : "LOST: no target for it");
			}
			else if (first)
				WLog_Print(_log, WLOG_WARN,
				           "GPU video: off from now on, surface %" PRIu16
				           " cannot be drawn from the GPU",
				           id);
			freerdp_gpu_picture_free(m.picture);
			region16_uninit(&m.region);
			continue;
		}
		newestPool = info.pool;

		const auto& prog = gl.programs[(info.bitDepth > 8) ? 1 : 0];
		GLuint query = 0;
		if (gl.glGenQueriesEXT)
		{
			gl.glGenQueriesEXT(1, &query);
			gl.glBeginQueryEXT(kTimeElapsed, query);
		}
		gl.glBindFramebuffer(GL_FRAMEBUFFER, target->fbo);
		gl.glViewport(0, 0, static_cast<GLsizei>(m.width), static_cast<GLsizei>(m.height));
		gl.glUseProgram(prog.id);
		gl.glActiveTexture(GL_TEXTURE1);
		gl.glBindTexture(GL_TEXTURE_2D, im->tex[1]);
		gl.glActiveTexture(GL_TEXTURE0);
		gl.glBindTexture(GL_TEXTURE_2D, im->tex[0]);
		gl.glUniform1i(prog.uTy, 0);
		gl.glUniform1i(prog.uTc, 1);
		gl.glUniform2f(prog.uYsize, static_cast<GLfloat>(info.width),
		               static_cast<GLfloat>(info.height));
		gl.glUniform2f(prog.uCsize, static_cast<GLfloat>((info.width + 1) / 2),
		               static_cast<GLfloat>((info.height + 1) / 2));
		if (info.bitDepth > 8)
		{
			float k[6] = {};
			coeffs16(info.bitDepth, k);
			gl.glUniform4f(prog.uK, k[0], k[1], k[2], k[3]);
			gl.glUniform2f(prog.uK2, k[4], k[5]);
		}
		/* SDL's arrays 1 (color) and 2 (texcoord) point into its buffer: off while we draw */
		static const GLfloat tri[] = { -1.f, -1.f, 3.f, -1.f, -1.f, 3.f };
		gl.glBindBuffer(GL_ARRAY_BUFFER, 0);
		gl.glDisableVertexAttribArray(1);
		gl.glDisableVertexAttribArray(2);
		gl.glEnableVertexAttribArray(0);
		gl.glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, tri);
		gl.glEnable(GL_SCISSOR_TEST);
		for (UINT32 i = 0; i < n; i++)
		{
			const auto& r = rects[i];
			gl.glScissor(r.left, r.top, r.right - r.left, r.bottom - r.top);
			gl.glDrawArrays(GL_TRIANGLES, 0, 3);
		}
		gl.glDisable(GL_SCISSOR_TEST);
		gl.glEnableVertexAttribArray(1);
		if (query)
			gl.glEndQueryEXT(kTimeElapsed);

		Gl::Pending p;
		p.sync = gl.createSync(gl.dpy, kSyncFence, nullptr);
		p.picture = m.picture;
		p.pool = info.pool;
		p.query = query;
		gl.glFlush();
		gl.pending.push_back(p);
		gl.stats.pictures++;
		gl.stats.skipped += m.skipped;
		gl.stats.rects += n;
		gl.stats.drawMs += msSince(t0);
		gl.stats.maxPending = std::max(gl.stats.maxPending, gl.pending.size());

		/* check: the newest picture's own rects against the CPU's (a skip draws older rects
		 * from a newer picture, which the CPU never drew: not compared) */
		if ((_mode == Mode::Check) && (m.skipped == 0) && !m.cpu.empty())
		{
			size_t off = 0;
			gl.glPixelStorei(GL_PACK_ALIGNMENT, 1);
			for (const auto& r : m.rects)
			{
				const size_t w = r.right - r.left;
				const size_t h = r.bottom - r.top;
				gl.readback.resize(w * h * 4);
				gl.glReadPixels(r.left, r.top, static_cast<GLsizei>(w), static_cast<GLsizei>(h),
				                GL_RGBA, GL_UNSIGNED_BYTE, gl.readback.data());
				for (size_t i = 0; (i < w * h) && (off + 4 * i + 2 < m.cpu.size()); i++)
				{
					const uint8_t* g = &gl.readback[4 * i];
					const uint8_t* c = &m.cpu[off + 4 * i]; /* B, G, R, A */
					const int d = std::max({ std::abs(g[0] - c[2]), std::abs(g[1] - c[1]),
					                         std::abs(g[2] - c[0]) });
					if (d)
						gl.stats.diffPx++;
					gl.stats.maxDiff = std::max(gl.stats.maxDiff, d);
				}
				gl.stats.checkPx += w * h;
				off += w * h * 4;
			}
		}
		else if (_mode == Mode::Check)
			gl.stats.checkSkipped++;
		region16_uninit(&m.region);
	}
#else
	WINPR_UNUSED(gl);
	WINPR_UNUSED(mail);
	WINPR_UNUSED(newestPool);
#endif
}

void SdlGpuVideo::serveReads(Gl& gl)
{
#if defined(SDL_GPU_VIDEO_EGL)
	for (auto* req : _reads)
	{
		const auto t0 = std::chrono::steady_clock::now();
		auto it = gl.targets.find(req->surfaceId);
		req->ok = (it != gl.targets.end()) && it->second.fbo;
		if (req->ok)
		{
			gl.glBindFramebuffer(GL_FRAMEBUFFER, it->second.fbo);
			gl.glPixelStorei(GL_PACK_ALIGNMENT, 4);
			for (const auto& r : req->rects)
			{
				const UINT32 w = r.right - r.left;
				const UINT32 h = r.bottom - r.top;
				if ((r.right > it->second.width) || (r.bottom > it->second.height))
				{
					req->ok = false;
					break;
				}
				gl.readback.resize(4ull * w * h);
				gl.glReadPixels(r.left, r.top, static_cast<GLsizei>(w), static_cast<GLsizei>(h),
				                GL_RGBA, GL_UNSIGNED_BYTE, gl.readback.data());
				if (!freerdp_image_copy_no_overlap(req->data, req->format, req->scanline, r.left,
				                                   r.top, w, h, gl.readback.data(),
				                                   PIXEL_FORMAT_RGBA32, 4 * w, 0, 0, nullptr,
				                                   FREERDP_FLIP_NONE))
				{
					req->ok = false;
					break;
				}
				gl.stats.readPx += 1ull * w * h;
			}
		}
		if (!req->ok)
			WLog_Print(_log, WLOG_ERROR,
			           "GPU video: surface %" PRIu16 ": the GPU's pixels cannot be read back",
			           req->surfaceId);
		gl.stats.reads++;
		gl.stats.readMs += msSince(t0);
		req->done = true;
	}
	if (!_reads.empty())
		_readDone.notify_all();
	_reads.clear();
#else
	WINPR_UNUSED(gl);
#endif
}

void SdlGpuVideo::drain(SDL_Renderer* renderer)
{
#if defined(SDL_GPU_VIDEO_EGL)
	if ((_mode == Mode::Off) || !renderer)
		return;

	if (!_gl)
		_gl = std::make_unique<Gl>();
	auto& gl = *_gl;
	bool flushed = false;
	bool saved = false;
	GLint prevFbo = 0;
	GLint prevBuffer = 0;
	UINT64 newestPool = 0;

	/* the pictures, then the read backs: a read waits for every picture handed over before it
	 * (the channel's thread posts no more while it waits, so this ends) */
	for (;;)
	{
		std::map<UINT16, Mail> mail;
		std::vector<UINT16> deleted;
		std::unique_lock lock(_lock);
		for (auto& kv : _mail)
		{
			if (!kv.second.picture)
				continue;
			Mail m;
			m.picture = kv.second.picture;
			m.region = kv.second.region; /* moved: the mailbox starts a new one */
			region16_init(&kv.second.region);
			m.rects.swap(kv.second.rects);
			m.cpu.swap(kv.second.cpu);
			m.width = kv.second.width;
			m.height = kv.second.height;
			m.skipped = kv.second.skipped;
			kv.second.picture = nullptr;
			kv.second.skipped = 0;
			mail.emplace(kv.first, std::move(m));
		}
		deleted.swap(_deleted);
		const bool reads = !_reads.empty();
		if (mail.empty() && deleted.empty() && !reads && (flushed || gl.pending.empty()))
			break;

		if (!flushed)
		{
			/* GL calls of our own in the renderer's context: SDL forgets its cached state */
			std::ignore = SDL_FlushRenderer(renderer);
			flushed = true;
			if (!gl.ready && !gl.failed)
				std::ignore = glInit(gl, _log);
		}
		if (gl.failed)
		{
			_failed = true;
			for (auto* req : _reads)
				req->done = true; /* ok stays false */
			_readDone.notify_all();
			_reads.clear();
			lock.unlock();
			for (auto& kv : mail)
			{
				freerdp_gpu_picture_free(kv.second.picture);
				region16_uninit(&kv.second.region);
			}
			return;
		}
		if (!saved)
		{
			gl.glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
			gl.glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prevBuffer);
			saved = true;
		}
		if (mail.empty() && deleted.empty())
		{
			/* nothing new before the reads: serve them under the lock */
			serveReads(gl);
			break;
		}
		lock.unlock();

		for (const UINT16 id : deleted)
		{
			auto it = gl.targets.find(id);
			if (it != gl.targets.end())
			{
				dropTarget(gl, it->second);
				gl.targets.erase(it);
			}
		}
		drawMail(gl, mail, newestPool);
	}
	if (!flushed)
		return;

	if (saved)
	{
		gl.glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
		gl.glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prevBuffer));
		gl.glActiveTexture(GL_TEXTURE0);
	}

	releaseFinished(gl, false, newestPool);

	if (std::chrono::steady_clock::now() - gl.lastLog > std::chrono::seconds(5))
	{
		gl.lastLog = std::chrono::steady_clock::now();
		const auto& s = gl.stats;
		const double np = s.pictures ? static_cast<double>(s.pictures) : 1.0;
		WLog_Print(_log, WLOG_INFO,
		           "GPUVIDEO pictures %" PRIu64 " skipped %" PRIu64 " rects %" PRIu64
		           " imports %" PRIu64 " (%.2f ms each) cache %" PRIuz " pools dropped %" PRIu64
		           " | per picture: cpu %.3f ms, gpu %.3f ms (%" PRIu64
		           " timed) | fences out %" PRIuz " (max %" PRIuz ") | check px %" PRIu64
		           " differ %" PRIu64 " max diff %d, pictures not compared %" PRIu64
		           " | on: blits %" PRIu64 " (%" PRIu64 " px), reads %" PRIu64 " (%" PRIu64
		           " px, %.3f ms each), pictures on the CPU %" PRIu64 ", lost %" PRIu64,
		           s.pictures, s.skipped, s.rects, s.imports,
		           s.imports ? s.importMs / static_cast<double>(s.imports) : 0.0, gl.imports.size(),
		           s.poolsDropped, s.drawMs / np,
		           s.gpuSamples ? s.gpuMs / static_cast<double>(s.gpuSamples) : 0.0, s.gpuSamples,
		           gl.pending.size(), s.maxPending, s.checkPx, s.diffPx, s.maxDiff,
		           s.checkSkipped, s.blits, s.blitPx, s.reads, s.readPx,
		           s.reads ? s.readMs / static_cast<double>(s.reads) : 0.0, s.cpuPictures, s.lost);
	}
#else
	WINPR_UNUSED(renderer);
#endif
}

#if defined(SDL_GPU_VIDEO_EGL)
/* blit()'s way, on a known pattern: our GL texture (row 0 = the surface's top row, R G B A),
 * wrapped for SDL, a part of it drawn at an offset into a target, read back. Empty: it holds */
static std::string blitSelfTest(SdlGpuVideo::Gl& gl, SDL_Renderer* renderer)
{
	constexpr int kSize = 64;
	std::vector<uint8_t> pattern(4 * kSize * kSize);
	for (int y = 0; y < kSize; y++)
	{
		for (int x = 0; x < kSize; x++)
		{
			uint8_t* p = &pattern[4ull * (1ull * y * kSize + x)];
			p[0] = static_cast<uint8_t>(x * 4);
			p[1] = static_cast<uint8_t>(y * 4);
			p[2] = 0x80;
			p[3] = 0xFF;
		}
	}
	GLint prevFbo = 0;
	gl.glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
	SDL_Texture* prevTarget = SDL_GetRenderTarget(renderer);
	SdlGpuVideo::Gl::Target t;
	gl.glGenTextures(1, &t.tex);
	gl.glBindTexture(GL_TEXTURE_2D, t.tex);
	gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	gl.glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	gl.glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, kSize, kSize, 0, GL_RGBA, GL_UNSIGNED_BYTE,
	                pattern.data());
	gl.glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
	gl.glActiveTexture(GL_TEXTURE0);

	std::string fail;
	SDL_PropertiesID props = SDL_CreateProperties();
	std::ignore = SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER,
	                                    SDL_PIXELFORMAT_ABGR8888);
	std::ignore = SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, kSize);
	std::ignore = SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, kSize);
	std::ignore =
	    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_OPENGLES2_TEXTURE_NUMBER, t.tex);
	t.sdl = SDL_CreateTextureWithProperties(renderer, props);
	SDL_DestroyProperties(props);
	SDL_Texture* dst = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_BGRA32,
	                                     SDL_TEXTUREACCESS_TARGET, kSize, kSize);
	SDL_Surface* read = nullptr;
	const SDL_Rect part = { 8, 16, 24, 20 }; /* of the pattern */
	const SDL_Point at = { 4, 6 };            /* in the target */
	if (!t.sdl)
		fail = std::string("SDL does not take a GL texture: ") + SDL_GetError();
	else if (!dst)
		fail = std::string("no target texture: ") + SDL_GetError();
	else
	{
		std::ignore = SDL_SetTextureBlendMode(t.sdl, SDL_BLENDMODE_NONE);
		std::ignore = SDL_SetTextureScaleMode(t.sdl, SDL_SCALEMODE_NEAREST);
		const SDL_FRect src = { static_cast<float>(part.x), static_cast<float>(part.y),
			                    static_cast<float>(part.w), static_cast<float>(part.h) };
		const SDL_FRect to = { static_cast<float>(at.x), static_cast<float>(at.y), src.w, src.h };
		const SDL_Rect back = { at.x, at.y, part.w, part.h };
		if (!SDL_SetRenderTarget(renderer, dst) ||
		    !SDL_SetRenderDrawColor(renderer, 0, 0, 0, 0) || !SDL_RenderClear(renderer) ||
		    !SDL_RenderTexture(renderer, t.sdl, &src, &to))
			fail = std::string("draw: ") + SDL_GetError();
		else if (!(read = SDL_RenderReadPixels(renderer, &back)))
			fail = std::string("read: ") + SDL_GetError();
	}
	if (read)
	{
		SDL_Surface* rgba = SDL_ConvertSurface(read, SDL_PIXELFORMAT_RGBA32);
		if (!rgba)
			fail = std::string("convert: ") + SDL_GetError();
		for (int y = 0; rgba && fail.empty() && (y < part.h); y++)
		{
			for (int x = 0; x < part.w; x++)
			{
				const auto* p = static_cast<const uint8_t*>(rgba->pixels) +
				                1ll * y * rgba->pitch + 4ll * x;
				const int ex = (part.x + x) * 4;
				const int ey = (part.y + y) * 4;
				if ((p[0] != ex) || (p[1] != ey) || (p[2] != 0x80))
				{
					char text[160] = {};
					std::ignore =
					    snprintf(text, sizeof(text),
					             "pixel %d,%d is %u,%u,%u, expected %d,%d,128 (rows flipped, "
					             "offset or channels wrong)",
					             x, y, p[0], p[1], p[2], ex, ey);
					fail = text;
					break;
				}
			}
		}
		SDL_DestroySurface(rgba);
		SDL_DestroySurface(read);
	}
	std::ignore = SDL_SetRenderTarget(renderer, prevTarget);
	if (dst)
		SDL_DestroyTexture(dst);
	dropTarget(gl, t);
	std::ignore = SDL_FlushRenderer(renderer);
	return fail;
}
#endif

void SdlGpuVideo::prepare(SDL_Renderer* renderer, const char* unsupported)
{
	if (_mode == Mode::Off)
		return;
#if defined(SDL_GPU_VIDEO_EGL)
	const char* why = nullptr;
	const char* name = renderer ? SDL_GetRendererName(renderer) : nullptr;
	if ((_mode == Mode::Only) && unsupported)
		why = unsupported;
	else if (!name || (strcmp(name, "opengles2") != 0))
		why = "the SDL renderer is not opengles2";
	if (why)
	{
		WLog_Print(_log, WLOG_WARN, "GPU video: off, %s: the pictures are read back", why);
		_mode = Mode::Off;
		return;
	}
	/* GL ready before the decoders hand a picture over: on has no CPU copy to fall back on */
	if (_gl && _gl->ready)
		return; /* windows made again: the same renderer */
	if (!_gl)
		_gl = std::make_unique<Gl>();
	std::ignore = SDL_FlushRenderer(renderer);
	if (!glInit(*_gl, _log))
	{
		_mode = Mode::Off;
		return;
	}
	if (_mode == Mode::Only)
	{
		const std::string fail = blitSelfTest(*_gl, renderer);
		if (!fail.empty())
		{
			WLog_Print(_log, WLOG_WARN,
			           "GPU video: off, blit self-test FAILED: %s: the pictures are read back",
			           fail.c_str());
			_mode = Mode::Off;
			return;
		}
		WLog_Print(_log, WLOG_INFO,
		           "GPU video: blit self-test ok (a GL texture through SDL, offset, rows, colours)");
	}
#else
	WINPR_UNUSED(renderer);
	WINPR_UNUSED(unsupported);
#endif
}

void SdlGpuVideo::blit(SDL_Renderer* renderer, SDL_Texture* target, SDL_Point offset,
                       const std::vector<SDL_Rect>& rects)
{
#if defined(SDL_GPU_VIDEO_EGL)
	if ((_mode != Mode::Only) || !renderer || !target || !_gl || !_gl->ready)
		return;
	auto& gl = *_gl;

	/* what is shown, copied: the channel's thread changes it */
	struct Part
	{
		UINT16 id;
		int dx;
		int dy;
		std::vector<RECTANGLE_16> rects;
	};
	std::vector<Part> parts;
	{
		std::scoped_lock lock(_lock);
		for (auto& kv : _shown)
		{
			UINT32 n = 0;
			const RECTANGLE_16* r = region16_rects(&kv.second.region, &n);
			if (n > 0)
				parts.push_back({ kv.first, kv.second.dx, kv.second.dy,
				                  std::vector<RECTANGLE_16>(r, r + n) });
		}
	}
	if (parts.empty())
		return;

	if (!SDL_SetRenderTarget(renderer, target))
		return;
	for (auto& part : parts)
	{
		auto it = gl.targets.find(part.id);
		if (it == gl.targets.end())
			continue;
		auto& t = it->second;
		if (!t.sdl)
		{
			SDL_PropertiesID props = SDL_CreateProperties();
			std::ignore = SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER,
			                                    SDL_PIXELFORMAT_ABGR8888);
			std::ignore = SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER,
			                                    t.width);
			std::ignore = SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER,
			                                    t.height);
			std::ignore = SDL_SetNumberProperty(
			    props, SDL_PROP_TEXTURE_CREATE_OPENGLES2_TEXTURE_NUMBER, t.tex);
			t.sdl = SDL_CreateTextureWithProperties(renderer, props);
			SDL_DestroyProperties(props);
			if (!t.sdl)
			{
				WLog_Print(_log, WLOG_ERROR, "GPU video: surface %" PRIu16 ": SDL: %s", part.id,
				           SDL_GetError());
				continue;
			}
			std::ignore = SDL_SetTextureBlendMode(t.sdl, SDL_BLENDMODE_NONE);
			std::ignore = SDL_SetTextureScaleMode(t.sdl, SDL_SCALEMODE_NEAREST);
		}
		for (const auto& r : part.rects)
		{
			/* the window's update rects (output coordinates; none: all) */
			const auto draw = [&](const RECTANGLE_16& d) {
				const SDL_FRect src = { static_cast<float>(d.left - part.dx),
					                    static_cast<float>(d.top - part.dy),
					                    static_cast<float>(d.right - d.left),
					                    static_cast<float>(d.bottom - d.top) };
				const SDL_FRect dst = { static_cast<float>(d.left + offset.x),
					                    static_cast<float>(d.top + offset.y), src.w, src.h };
				if (SDL_RenderTexture(renderer, t.sdl, &src, &dst))
				{
					gl.stats.blits++;
					gl.stats.blitPx += static_cast<uint64_t>(src.w * src.h);
				}
			};
			if (rects.empty())
			{
				draw(r);
				continue;
			}
			for (const auto& u : rects)
			{
				const RECTANGLE_16 ur = { static_cast<UINT16>(std::max(0, u.x)),
					                      static_cast<UINT16>(std::max(0, u.y)),
					                      static_cast<UINT16>(std::max(0, u.x + u.w)),
					                      static_cast<UINT16>(std::max(0, u.y + u.h)) };
				RECTANGLE_16 hit = {};
				if (rectangles_intersection(&r, &ur, &hit))
					draw(hit);
			}
		}
	}
#else
	WINPR_UNUSED(renderer);
	WINPR_UNUSED(target);
	WINPR_UNUSED(offset);
	WINPR_UNUSED(rects);
#endif
}

void SdlGpuVideo::shutdown(SDL_Renderer* renderer)
{
#if defined(SDL_GPU_VIDEO_EGL)
	if (!_gl || !_gl->ready || !renderer)
	{
		/* no context to wait in: the pictures go back to the decoder, their GL objects with
		 * the context */
		if (_gl)
		{
			for (auto& p : _gl->pending)
				freerdp_gpu_picture_free(p.picture);
		}
		_gl.reset();
		return;
	}
	auto& gl = *_gl;
	std::ignore = SDL_FlushRenderer(renderer);
	/* a reset waits for the GPU before the images go */
	releaseFinished(gl, true, 0);
	for (auto& kv : gl.imports)
		dropImport(gl, kv.second);
	gl.imports.clear();
	for (auto& kv : gl.targets)
		dropTarget(gl, kv.second);
	gl.targets.clear();
	for (auto& prog : gl.programs)
	{
		if (prog.id)
			gl.glDeleteProgram(prog.id);
	}
	_gl.reset();
#else
	WINPR_UNUSED(renderer);
#endif
}
