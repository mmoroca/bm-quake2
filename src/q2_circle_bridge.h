//
// q2_circle_bridge.h
//
// Internal C/C++ bridge between the Circle bare-metal kernel, the FatFs POSIX
// layer, the EGL/V3D video backend, and the statically linked Yamagi Quake II
// ref_gles3 / game modules.
//
#ifndef BM_QUAKE2_CIRCLE_BRIDGE_H
#define BM_QUAKE2_CIRCLE_BRIDGE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// -------------------------------------------------------------------------
// Video bridge called from q2_gl3_circle.c (inside ref_gles3_reloc.o)
// -------------------------------------------------------------------------
int   Q2Vid_PrepareWindow (int wantStencil, int msaaSamples);
int   Q2Vid_CreateContext (void *nativeWin);
void  Q2Vid_DestroyContext (void);
void  Q2Vid_GetDrawableSize (int *width, int *height);
void  Q2Vid_SwapBuffers (void);
int   Q2Vid_SetSwapInterval (int interval);
int   Q2Vid_GetSwapInterval (void);
int   Q2Vid_HasStencil (void);
void *Q2Vid_GetProcAddress (const char *name);
void  Q2Vid_NoteInputUs (uint32_t us);
void  Q2Vid_NotePreBeginFrame (uint64_t nowUs);
void  Q2Vid_NoteBeginFrameDone (uint32_t durUs, uint64_t nowUs);
void  Q2Vid_NoteRenderFrameStart (uint64_t nowUs);
void  Q2Vid_NoteRenderFrameUs (uint32_t us);
void  Q2Vid_NoteRenderFrameDone (uint32_t durUs, uint64_t nowUs);
void  Q2Vid_NoteEndFrameStart (uint64_t nowUs);
void  Q2Vid_NoteEndFrameUs (uint32_t us);
void  Q2Sound_Shutdown (void);

// -------------------------------------------------------------------------
// Kernel services exposed to C/C++ Quake II backend files
// -------------------------------------------------------------------------
uint64_t Q2Kernel_GetMicros (void);
void     Q2Kernel_SleepMicros (uint32_t us);
void     Q2Kernel_PollUSB (void);
void     Q2Kernel_PollNet (void);
void     Q2Kernel_PollNetBudget (unsigned maxYields, unsigned capMicros);
int      Q2Kernel_GetNetStatus (char *buf, size_t len);
int      Q2Kernel_IsNetWifi (void);
void     Q2Kernel_SetBootScreenActive (int active);
void     Q2Kernel_LogLine (const char *text);
void     Q2Kernel_PanicHalt (const char *msg);
void     Q2Kernel_RequestShutdown (void);
void     Q2Kernel_RequestReboot (void);
void     Q2Kernel_ToggleHud (void);
const char *Q2Kernel_GetLastError (void);

// -------------------------------------------------------------------------
// FatFs path helper (normalizes Q2 paths to "SD:/..." for FatFs)
// -------------------------------------------------------------------------
int      Q2FatFs_NormalizePath (const char *inPath, char *outBuf, size_t outSize, int *outIsRoot);
int      Q2FatFs_IsMounted (void);
void     Q2FatFs_SetMounted (int mounted);
void     Q2FatFs_SyncAll (void);

// -------------------------------------------------------------------------
// Statically linked Yamagi Quake II module entry points
// (exported from build/q2_game_reloc.o and build/q2_ref_gles3_reloc.o)
// -------------------------------------------------------------------------
void *GetGameAPI (void *importPtr);

#ifdef __cplusplus
}
#endif

#ifdef __cplusplus
class CBcmFrameBuffer;
class CV3DDevice;
class CCPUThrottle;
class CInterruptSystem;
class CNetSubSystem;

CBcmFrameBuffer  *Q2Kernel_GetFrameBuffer (void);
CBcmFrameBuffer  *Q2Kernel_ResizeFrameBuffer (unsigned width, unsigned height);
void              Q2Kernel_GetNativeResolution (int *width, int *height);
CV3DDevice       *Q2Kernel_GetV3D (void);
CCPUThrottle     *Q2Kernel_GetCPUThrottle (void);
CInterruptSystem *Q2Kernel_GetInterrupt (void);
CNetSubSystem    *Q2Kernel_GetNet (void);
#endif

#endif // BM_QUAKE2_CIRCLE_BRIDGE_H
