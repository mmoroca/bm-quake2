//
// q2_vid_circle.cpp
//
// Bare-metal Circle EGL 1.5 video backend for Yamagi Quake II.
// Implements the GLimp_* client-side window interface and the Q2Vid_* EGL
// context/swap bridge called by q2_gl3_circle.c inside ref_gles3_reloc.o.
//
#include "q2_circle_bridge.h"

#include <circle/bcmframebuffer.h>
#include <circle/logger.h>
#include <v3d/gl/v3d_egl_circle.h>
#include <v3d/v3d_device.h>
#include <v3d/v3d_perf_hud.h>

#include <EGL/egl.h>
#include <string.h>

extern "C" {
#include "common/header/common.h"
#include "client/vid/header/ref.h"
#include "client/vid/header/vid.h"

extern refexport_t re;
extern void CL_WriteConfiguration (void);
}

float glimp_refreshRate = 60.0f;

namespace {

static const char *s_DisplayIndices[2] = { "0", NULL };

static EGLDisplay  s_Display       = EGL_NO_DISPLAY;
static EGLConfig   s_Config        = 0;
static EGLSurface  s_Surface       = EGL_NO_SURFACE;
static EGLContext  s_Context       = EGL_NO_CONTEXT;
static int         s_SwapInterval  = 1;
static int         s_HasStencil    = 0;
static int         s_WantStencil   = 1;
static int         s_MsaaSamples   = 0;
static int         s_Width         = 640;
static int         s_Height        = 480;
static bool        s_InitOk        = false;
static bool        s_HudEnabled    = false;

static CV3DPerfHud s_PerfHud;
static uint64_t    s_LastSwapUs      = 0ULL;
static uint64_t    s_LastSwapExitUs  = 0ULL;
static uint64_t    s_LastBeginEndUs  = 0ULL;
static uint64_t    s_LastRenderEndUs = 0ULL;
static uint32_t    s_LastPreUs       = 0U;
static uint32_t    s_LastBeginUs     = 0U;
static uint32_t    s_LastViewPrepUs  = 0U;
static uint32_t    s_LastInputUs     = 0U;
static uint32_t    s_LastRenderUs    = 0U;
static uint32_t    s_Last2DUs        = 0U;
static uint32_t    s_LastEndFrameUs  = 0U;
static uint32_t    s_LastHudDrawUs   = 0U;

static void DestroyEGL (void)
{
	if (s_Display != EGL_NO_DISPLAY)
	{
		eglMakeCurrent (s_Display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
		if (s_Context != EGL_NO_CONTEXT)
		{
			eglDestroyContext (s_Display, s_Context);
			s_Context = EGL_NO_CONTEXT;
		}
		if (s_Surface != EGL_NO_SURFACE)
		{
			eglDestroySurface (s_Display, s_Surface);
			s_Surface = EGL_NO_SURFACE;
		}
		eglTerminate (s_Display);
		s_Display = EGL_NO_DISPLAY;
	}
	s_Config     = 0;
	s_HasStencil = 0;
}

} // namespace

// =========================================================================
// Q2Vid_* bridge (called from q2_gl3_circle.c inside ref_gles3_reloc.o)
// =========================================================================

extern "C" int Q2Vid_PrepareWindow (int wantStencil, int msaaSamples)
{
	s_WantStencil = wantStencil ? 1 : 0;
	s_MsaaSamples = (msaaSamples > 0) ? msaaSamples : 0;
	s_HasStencil  = s_WantStencil;
	return 1;
}

extern "C" int Q2Vid_CreateContext (void *nativeWin)
{
	CBcmFrameBuffer *pFB = (CBcmFrameBuffer *) nativeWin;
	if (pFB == 0)
	{
		return 0;
	}

	DestroyEGL ();

	s_Display = eglGetDisplay (EGL_DEFAULT_DISPLAY);
	if (s_Display == EGL_NO_DISPLAY)
	{
		Com_Printf ("Q2Vid_CreateContext: eglGetDisplay failed\n");
		return 0;
	}

	EGLint maj = 0;
	EGLint min = 0;
	if (!eglInitialize (s_Display, &maj, &min))
	{
		Com_Printf ("Q2Vid_CreateContext: eglInitialize failed (0x%x)\n", (unsigned) eglGetError ());
		DestroyEGL ();
		return 0;
	}

	if (!eglBindAPI (EGL_OPENGL_ES_API))
	{
		Com_Printf ("Q2Vid_CreateContext: eglBindAPI(GLES) failed\n");
		DestroyEGL ();
		return 0;
	}

	const EGLint cfgAttribs[] = {
		EGL_SURFACE_TYPE,    EGL_WINDOW_BIT,
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
		EGL_RED_SIZE,        8,
		EGL_GREEN_SIZE,      8,
		EGL_BLUE_SIZE,       8,
		EGL_ALPHA_SIZE,      8,
		EGL_DEPTH_SIZE,      24,
		EGL_STENCIL_SIZE,    s_WantStencil ? 8 : 0,
		EGL_SAMPLE_BUFFERS,  s_MsaaSamples > 0 ? 1 : 0,
		EGL_SAMPLES,         s_MsaaSamples,
		EGL_NONE
	};

	EGLint numCfg = 0;
	if (!eglChooseConfig (s_Display, cfgAttribs, &s_Config, 1, &numCfg) || numCfg < 1)
	{
		// Fallback without MSAA / stencil if requested config was unavailable
		const EGLint fallbackAttribs[] = {
			EGL_SURFACE_TYPE,    EGL_WINDOW_BIT,
			EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
			EGL_RED_SIZE,        8,
			EGL_GREEN_SIZE,      8,
			EGL_BLUE_SIZE,       8,
			EGL_DEPTH_SIZE,      24,
			EGL_NONE
		};
		if (!eglChooseConfig (s_Display, fallbackAttribs, &s_Config, 1, &numCfg) || numCfg < 1)
		{
			Com_Printf ("Q2Vid_CreateContext: eglChooseConfig failed (0x%x)\n",
				(unsigned) eglGetError ());
			DestroyEGL ();
			return 0;
		}
	}

	EGLint stencilBits = 0;
	eglGetConfigAttrib (s_Display, s_Config, EGL_STENCIL_SIZE, &stencilBits);
	s_HasStencil = (stencilBits >= 8) ? 1 : 0;

	s_Surface = eglCreateWindowSurface (s_Display, s_Config, (EGLNativeWindowType) pFB, NULL);
	if (s_Surface == EGL_NO_SURFACE)
	{
		Com_Printf ("Q2Vid_CreateContext: eglCreateWindowSurface failed (0x%x)\n",
			(unsigned) eglGetError ());
		DestroyEGL ();
		return 0;
	}

	const EGLint ctxAttribs[] = {
		EGL_CONTEXT_MAJOR_VERSION, 3,
		EGL_CONTEXT_MINOR_VERSION, 0,
		EGL_NONE
	};

	s_Context = eglCreateContext (s_Display, s_Config, EGL_NO_CONTEXT, ctxAttribs);
	if (s_Context == EGL_NO_CONTEXT)
	{
		Com_Printf ("Q2Vid_CreateContext: eglCreateContext(GLES 3.0) failed (0x%x)\n",
			(unsigned) eglGetError ());
		DestroyEGL ();
		return 0;
	}

	if (!eglMakeCurrent (s_Display, s_Surface, s_Surface, s_Context))
	{
		Com_Printf ("Q2Vid_CreateContext: eglMakeCurrent failed (0x%x)\n",
			(unsigned) eglGetError ());
		DestroyEGL ();
		return 0;
	}

	s_Width  = (int) pFB->GetWidth ();
	s_Height = (int) pFB->GetHeight ();

	const char *screenName = eglCircleGetScreenName (s_Display);
	Com_Printf ("circle-v3d EGL %d.%d ready: %dx%d zero-copy=%s (%s)\n",
		(int) maj, (int) min, s_Width, s_Height,
		eglCircleIsZeroCopy (s_Surface) ? "yes" : "no",
		screenName ? screenName : "V3D");

	// Stop early boot log from writing directly to the framebuffer now that GLES3 owns it.
	Q2Kernel_SetBootScreenActive (0);

	// Initialize optional performance HUD (toggled with F12, preserves state across vid_restart).
	const uint64_t initUs = Q2Kernel_GetMicros ();
	s_PerfHud.BindDevice (Q2Kernel_GetV3D ());
	s_PerfHud.SetEnabled (s_HudEnabled);
	s_PerfHud.BeginFrame (initUs);
	s_LastSwapUs     = initUs;
	s_LastSwapExitUs = initUs;
	s_LastBeginEndUs = 0ULL;
	s_LastRenderEndUs = 0ULL;

	return 1;
}

extern "C" void Q2Vid_DestroyContext (void)
{
	DestroyEGL ();
}

extern "C" void Q2Vid_GetDrawableSize (int *width, int *height)
{
	if (width != NULL)
	{
		*width = s_Width;
	}
	if (height != NULL)
	{
		*height = s_Height;
	}
}

extern "C" void Q2Vid_SwapBuffers (void)
{
	if (s_Display == EGL_NO_DISPLAY || s_Surface == EGL_NO_SURFACE)
	{
		return;
	}

	const uint64_t nowUs = Q2Kernel_GetMicros ();
	s_PerfHud.MarkCpuDone (nowUs);
	s_LastSwapUs = nowUs;

	if (s_HudEnabled)
	{
		static uint32_t s_PrevCl  = 0U;
		static uint32_t s_PrevBo  = 0U;
		static uint64_t s_PrevBcl = 0ULL;
		static uint64_t s_PrevRcl = 0ULL;
		static uint64_t s_PrevCln = 0ULL;
		static uint64_t s_PrevMmu = 0ULL;
		static bool     s_HasPrev = false;

		uint8_t *pBackBuf = 0;
		uint32_t w = 0U, h = 0U, pitch = 0U;
		uint64_t gpuUs = 0ULL;
		if (eglCircleBeginOverlay (s_Display, s_Surface, &pBackBuf, &w, &h, &pitch, &gpuUs))
		{
			s_PerfHud.EndFrame (Q2Kernel_GetMicros (), gpuUs);
			char netStr[40];
			const int netState = Q2Kernel_GetNetStatus (netStr, sizeof (netStr));
			char title[128];
			if (netState >= 0 && netStr[0] != '\0')
			{
				snprintf (title, sizeof (title), "bm-quake2 (GLES3) | %ux%u | %s | %s",
					(unsigned) w, (unsigned) h,
					(s_SwapInterval != 0) ? "VSync" : "UNCAPPED",
					netStr);
			}
			else
			{
				snprintf (title, sizeof (title), "bm-quake2 (GLES3) | %ux%u | %s",
					(unsigned) w, (unsigned) h,
					(s_SwapInterval != 0) ? "VSync" : "UNCAPPED");
			}

			const CV3DDevice *pV3D = Q2Kernel_GetV3D ();
			uint32_t dCl = 0U, dBo = 0U, liveBo = 0U;
			float bclMs = 0.0f, rclMs = 0.0f, clnMs = 0.0f, mmuMs = 0.0f;
			if (pV3D != 0)
			{
				const uint32_t curCl  = pV3D->GetSubmitClCount ();
				const uint32_t curBo  = pV3D->GetCreateBoCount ();
				const uint64_t curBcl = pV3D->GetTotalBclUs ();
				const uint64_t curRcl = pV3D->GetTotalRclUs ();
				const uint64_t curCln = pV3D->GetTotalCleanUs ();
				const uint64_t curMmu = pV3D->GetTotalMmuFlushUs ();
				liveBo = pV3D->GetActiveBoCount ();
				if (s_HasPrev)
				{
					dCl   = curCl - s_PrevCl;
					dBo   = curBo - s_PrevBo;
					bclMs = (float) (curBcl - s_PrevBcl) * 0.001f;
					rclMs = (float) (curRcl - s_PrevRcl) * 0.001f;
					clnMs = (float) (curCln - s_PrevCln) * 0.001f;
					mmuMs = (float) (curMmu - s_PrevMmu) * 0.001f;
				}
				s_PrevCl  = curCl;
				s_PrevBo  = curBo;
				s_PrevBcl = curBcl;
				s_PrevRcl = curRcl;
				s_PrevCln = curCln;
				s_PrevMmu = curMmu;
				s_HasPrev = true;
			}

			const char *lastErr = Q2Kernel_GetLastError ();
			char extra[160];
			if (lastErr != 0 && lastErr[0] != '\0')
			{
				snprintf (extra, sizeof (extra), "CL:%u BO:+%u(%u) ERR:%s",
					(unsigned) dCl, (unsigned) dBo, (unsigned) liveBo, lastErr);
			}
			else
			{
				(void) clnMs;
				(void) mmuMs;
				(void) s_LastInputUs;
				(void) s_LastEndFrameUs;
				(void) s_LastBeginUs;
				(void) s_LastViewPrepUs;
				snprintf (extra, sizeof (extra),
					"P:%4.1f G3:%4.1f 2D:%4.1f HD:%4.1f | B:%4.1f R:%4.1f | F11=VSync F12=HUD",
					(double) s_LastPreUs * 0.001,
					(double) s_LastRenderUs * 0.001,
					(double) s_Last2DUs * 0.001,
					(double) s_LastHudDrawUs * 0.001,
					(double) bclMs, (double) rclMs);
			}
			const uint64_t hudT0 = Q2Kernel_GetMicros ();
			s_PerfHud.Draw (pBackBuf, w, h, pitch, title, extra);
			eglCircleEndOverlay (s_Surface, CV3DPerfHud::kBarHeight);
			const uint64_t hudT1 = Q2Kernel_GetMicros ();
			s_LastHudDrawUs = (hudT1 >= hudT0) ? (uint32_t) (hudT1 - hudT0) : 0U;
		}
	}

	eglSwapBuffers (s_Display, s_Surface);
	const uint64_t swapExitUs = Q2Kernel_GetMicros ();
	s_LastSwapExitUs  = swapExitUs;
	s_LastBeginEndUs  = 0ULL;
	s_LastRenderEndUs = 0ULL;
	s_PerfHud.BeginFrame (swapExitUs);
}

extern "C" void Q2Vid_NoteInputUs (uint32_t us)
{
	s_LastInputUs = us;
}

extern "C" void Q2Vid_NotePreBeginFrame (uint64_t nowUs)
{
	s_LastPreUs = (s_LastSwapExitUs != 0ULL && nowUs >= s_LastSwapExitUs)
		? (uint32_t) (nowUs - s_LastSwapExitUs) : 0U;
	s_LastViewPrepUs = 0U;
	s_LastRenderUs   = 0U;
	s_Last2DUs       = 0U;
}

extern "C" void Q2Vid_NoteBeginFrameDone (uint32_t durUs, uint64_t nowUs)
{
	s_LastBeginUs    = durUs;
	s_LastBeginEndUs = nowUs;
}

extern "C" void Q2Vid_NoteRenderFrameStart (uint64_t nowUs)
{
	s_LastViewPrepUs = (s_LastBeginEndUs != 0ULL && nowUs >= s_LastBeginEndUs)
		? (uint32_t) (nowUs - s_LastBeginEndUs) : 0U;
}

extern "C" void Q2Vid_NoteRenderFrameUs (uint32_t us)
{
	s_LastRenderUs = us;
}

extern "C" void Q2Vid_NoteRenderFrameDone (uint32_t durUs, uint64_t nowUs)
{
	s_LastRenderUs    = durUs;
	s_LastRenderEndUs = nowUs;
}

extern "C" void Q2Vid_NoteEndFrameStart (uint64_t nowUs)
{
	const uint64_t refUs = (s_LastRenderEndUs != 0ULL) ? s_LastRenderEndUs : s_LastBeginEndUs;
	s_Last2DUs = (refUs != 0ULL && nowUs >= refUs) ? (uint32_t) (nowUs - refUs) : 0U;
}

extern "C" void Q2Vid_NoteEndFrameUs (uint32_t us)
{
	s_LastEndFrameUs = us;
}

extern "C" int Q2Vid_SetSwapInterval (int interval)
{
	s_SwapInterval = (interval != 0) ? 1 : 0;
	if (s_Display != EGL_NO_DISPLAY)
	{
		eglSwapInterval (s_Display, s_SwapInterval);
	}
	return 1;
}

extern "C" int Q2Vid_GetSwapInterval (void)
{
	return s_SwapInterval;
}

extern "C" int Q2Vid_HasStencil (void)
{
	return s_HasStencil;
}

extern "C" void *Q2Vid_GetProcAddress (const char *name)
{
	return (void *) eglGetProcAddress (name);
}

extern "C" void Q2Kernel_ToggleHud (void)
{
	s_HudEnabled = !s_HudEnabled;
	s_PerfHud.SetEnabled (s_HudEnabled);
}

// =========================================================================
// Yamagi Quake II GLimp_* interface
// =========================================================================

extern "C" qboolean GLimp_Init (void)
{
	CBcmFrameBuffer *pFB = Q2Kernel_GetFrameBuffer ();
	if (pFB == 0)
	{
		Com_Printf ("GLimp_Init: no Circle framebuffer available.\n");
		return false;
	}
	s_Width  = (int) pFB->GetWidth ();
	s_Height = (int) pFB->GetHeight ();
	glimp_refreshRate = 60.0f;
	return true;
}

extern "C" void GLimp_Shutdown (void)
{
	DestroyEGL ();
	s_InitOk = false;
}

extern "C" qboolean GLimp_InitGraphics (int fullscreen, int *pwidth, int *pheight)
{
	(void) fullscreen;

	CBcmFrameBuffer *pFB = Q2Kernel_GetFrameBuffer ();
	if (pFB == 0)
	{
		return false;
	}

	const int reqW = (pwidth != NULL && *pwidth >= 320) ? *pwidth : (int) pFB->GetWidth ();
	const int reqH = (pheight != NULL && *pheight >= 240) ? *pheight : (int) pFB->GetHeight ();

	if (s_InitOk && s_Context != EGL_NO_CONTEXT && reqW == s_Width && reqH == s_Height)
	{
		if (pwidth != NULL)  { *pwidth  = s_Width; }
		if (pheight != NULL) { *pheight = s_Height; }
		viddef.width  = s_Width;
		viddef.height = s_Height;
		return true;
	}

	// Tear down any active EGL surface/BO before asking VideoCore firmware
	// to reallocate the scanout framebuffer at a new resolution.
	DestroyEGL ();
	s_InitOk = false;

	pFB = Q2Kernel_ResizeFrameBuffer ((unsigned) reqW, (unsigned) reqH);
	if (pFB == 0)
	{
		return false;
	}

	const int flags = re.PrepareForWindow ();
	if (flags == -1)
	{
		return false;
	}

	if (!re.InitContext ((void *) pFB))
	{
		return false;
	}

	re.GetDrawableSize (&viddef.width, &viddef.height);
	if (pwidth != NULL)  { *pwidth  = viddef.width; }
	if (pheight != NULL) { *pheight = viddef.height; }

	Com_Printf ("Bare-metal Circle display ready: %ix%i@%.0fHz\n",
		viddef.width, viddef.height, glimp_refreshRate);

	s_InitOk = true;
	// Persist updated video cvars (r_mode, r_vsync, r_anisotropic, etc.) to
	// SD:/baseq2/config.cfg immediately after a runtime vid_restart / Video menu
	// Apply. Safe no-op during initial boot while cls.state == ca_uninitialized.
	CL_WriteConfiguration ();
	return true;
}

extern "C" void GLimp_ShutdownGraphics (void)
{
	DestroyEGL ();
	s_InitOk = false;
}

extern "C" void GLimp_GrabInput (qboolean grab)
{
	(void) grab;
}

extern "C" float GLimp_GetRefreshRate (void)
{
	return glimp_refreshRate;
}

extern "C" qboolean GLimp_GetDesktopMode (int *pwidth, int *pheight)
{
	int w = 0;
	int h = 0;
	Q2Kernel_GetNativeResolution (&w, &h);
	if (w <= 0 || h <= 0)
	{
		CBcmFrameBuffer *pFB = Q2Kernel_GetFrameBuffer ();
		if (pFB == 0)
		{
			return false;
		}
		w = (int) pFB->GetWidth ();
		h = (int) pFB->GetHeight ();
	}
	if (pwidth != NULL)
	{
		*pwidth = w;
	}
	if (pheight != NULL)
	{
		*pheight = h;
	}
	return true;
}

extern "C" const char **GLimp_GetDisplayIndices (void)
{
	return s_DisplayIndices;
}

extern "C" int GLimp_GetNumVideoDisplays (void)
{
	return 1;
}

extern "C" int GLimp_GetWindowDisplayIndex (void)
{
	return 0;
}

extern "C" int GLimp_GetFrameworkVersion (void)
{
	// Must match GL3_GetSDLVersion() in q2_gl3_circle.c
	return 1;
}
