//
// q2_gl3_circle.c
//
// Bare-metal Circle / EGL 1.5 replacement for Yamagi Quake II's gl3_sdl.c.
// Compiled directly inside build/q2_ref_gles3_reloc.o so it shares the
// renderer's isolated gl3config/gl3state/glad namespace while delegating
// EGL surface/context lifecycle to q2_vid_circle.cpp via Q2Vid_*.
//
#include "client/refresh/gl3/header/local.h"
#include "q2_circle_bridge.h"

static qboolean s_vsyncActive = false;
qboolean IsHighDPIaware = false;

void
GL3_EndFrame(void)
{
	const uint64_t t0 = Q2Kernel_GetMicros();
	if (gl3config.useBigVBO)
	{
		GL3_BindVAO(gl3state.vao3D);
		GL3_BindVBO(gl3state.vbo3D);
		glBufferData(GL_ARRAY_BUFFER, gl3state.vbo3Dsize, NULL, GL_STREAM_DRAW);
		gl3state.vbo3DcurOffset = 0;
	}
	const uint64_t t1 = Q2Kernel_GetMicros();
	Q2Vid_NoteEndFrameUs((t1 >= t0) ? (uint32_t) (t1 - t0) : 0U);

	Q2Vid_SwapBuffers();
}

qboolean
GL3_IsVsyncActive(void)
{
	s_vsyncActive = (Q2Vid_GetSwapInterval() != 0) ? true : false;
	return s_vsyncActive;
}

void
GL3_SetVsync(void)
{
	int interval = 0;

	if (r_vsync != NULL && r_vsync->value != 0.0f)
	{
		interval = 1;
	}

	Q2Vid_SetSwapInterval(interval);
	s_vsyncActive = (Q2Vid_GetSwapInterval() != 0) ? true : false;
}

int
GL3_PrepareForWindow(void)
{
	int msaaSamples = 0;

	if (gl_msaa_samples != NULL && gl_msaa_samples->value > 0.0f)
	{
		msaaSamples = (int) gl_msaa_samples->value;
	}

	if (!Q2Vid_PrepareWindow(1, msaaSamples))
	{
		Com_Printf("GL3_PrepareForWindow(): Circle EGL window preparation failed.\n");
		return -1;
	}

	gl3config.stencil = Q2Vid_HasStencil() ? true : false;
	return 1;
}

int
GL3_InitContext(void *win)
{
	if (win == NULL)
	{
		Com_Error(ERR_FATAL, "GL3_InitContext() must not be called with NULL argument!");
		return false;
	}

	if (!Q2Vid_CreateContext(win))
	{
		Com_Printf("GL3_InitContext(): Creating Circle EGL OpenGL ES 3.0 context failed.\n");
		return false;
	}

	gl3config.stencil = Q2Vid_HasStencil() ? true : false;

	GL3_SetVsync();

	if (!gladLoadGLES2Loader((GLADloadproc) Q2Vid_GetProcAddress))
	{
		Com_Printf("GL3_InitContext(): ERROR: loading OpenGL ES function pointers via glad failed!\n");
		Q2Vid_DestroyContext();
		return false;
	}

	if (GLVersion.major < 3)
	{
		Com_Printf("GL3_InitContext(): ERROR: glad only got GLES version %d.%d!\n",
			GLVersion.major, GLVersion.minor);
		Q2Vid_DestroyContext();
		return false;
	}

	Com_Printf("Successfully loaded OpenGL ES %d.%d function pointers via circle-v3d EGL 1.5!\n",
		GLVersion.major, GLVersion.minor);

	gl3config.debug_output = (GLAD_GL_KHR_debug != 0) ? true : false;
	gl3config.anisotropic = (GLAD_GL_EXT_texture_filter_anisotropic != 0) ? true : false;
	gl3config.major_version = GLVersion.major;
	gl3config.minor_version = GLVersion.minor;

	IsHighDPIaware = false;
	return true;
}

void
GL3_GetDrawableSize(int *width, int *height)
{
	Q2Vid_GetDrawableSize(width, height);
}

void
GL3_ShutdownContext(void)
{
	extern gl3lightmapstate_t gl3_lms;
	extern gl3image_t gl3textures[MAX_GL3TEXTURES];
	extern int numgl3textures;
	extern gl3image_t *draw_chars;

	Q2Vid_DestroyContext();

	// Because ref_gles3 is statically linked into the bare-metal kernel
	// (Sys_FreeLibrary is a no-op), explicitly reset all renderer globals to
	// match a fresh dlopen() on desktop platforms. Without this, cached GL
	// bindings in gl3state (currentVAO/VBO/EBO/UBO/ShaderProgram/texture/tmu)
	// collide with newly allocated object IDs (1..N) after vid_restart,
	// skipping glBind* calls and corrupting 3D vertex/sky state.
	memset(&gl3_lms, 0, sizeof(gl3_lms));
	memset(gl3textures, 0, sizeof(gl3textures));
	numgl3textures = 0;
	draw_chars = NULL;

	memset(&gl3state, 0, sizeof(gl3state));
	gl3state.currentlightmap = -1;
	memset(&gl3config, 0, sizeof(gl3config));

	gl3_worldmodel = NULL;
	gl3_notexture = NULL;
	gl3_particletexture = NULL;
	gl3_visframecount = 0;
	gl3_framecount = 0;
	gl3_viewcluster = 0;
	gl3_viewcluster2 = 0;
	gl3_oldviewcluster = 0;
	gl3_oldviewcluster2 = 0;
	c_brush_polys = 0;
	c_alias_polys = 0;
	gl3depthmin = 0.0f;
	gl3depthmax = 1.0f;
	gl_filter_min = GL_LINEAR_MIPMAP_NEAREST;
	gl_filter_max = GL_LINEAR;
	registration_sequence = 0;
	s_vsyncActive = false;
}

int
GL3_GetSDLVersion(void)
{
	// Must match GLimp_GetFrameworkVersion() in q2_vid_circle.cpp
	return 1;
}
