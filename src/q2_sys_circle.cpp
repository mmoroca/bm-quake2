//
// q2_sys_circle.cpp
//
// Bare-metal Circle system backend for Yamagi Quake II (Sys_*, Hunk_*,
// FatFs directory enumeration, and static module loading for game + ref_gles3).
//
#include "q2_circle_bridge.h"

#include <circle/memory.h>
#include <fatfs/ff.h>

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

extern "C" {
#include "common/header/common.h"
#include "common/header/glob.h"
#include "client/vid/header/ref.h"

// Exported from build/q2_ref_gles3_reloc.o
extern refexport_t GetRefAPI (refimport_t imp);
}

int curtime = 0;

namespace {

static uint64_t s_StartMicros = 0ULL;
static int      s_TimeInit    = 0;

static char     s_FindBase[MAX_OSPATH];
static char     s_FindPath[MAX_OSPATH];
static char     s_FindPattern[MAX_OSPATH];
static ::DIR    s_FindDir;
static bool     s_FindOpen    = false;

static byte    *s_HunkBase    = 0;
static size_t   s_HunkMax     = 0U;
static size_t   s_HunkCur     = 0U;

static bool EndsWith (const char *str, const char *suffix)
{
	if (str == 0 || suffix == 0)
	{
		return false;
	}
	const size_t slen = strlen (str);
	const size_t plen = strlen (suffix);
	if (plen > slen)
	{
		return false;
	}
	return strcmp (str + (slen - plen), suffix) == 0;
}

static bool MatchPatternCI (const char *pattern, const char *name)
{
	if (pattern[0] == '\0')
	{
		return true;
	}
	if (glob_match ((char *) pattern, (char *) name))
	{
		return true;
	}
	// FAT32 short/legacy filenames may come back in uppercase; retry lowercased.
	char lower[256];
	size_t i = 0U;
	for (; name[i] != '\0' && i + 1U < sizeof (lower); ++i)
	{
		lower[i] = (char) tolower ((unsigned char) name[i]);
	}
	lower[i] = '\0';
	return glob_match ((char *) pattern, lower) != 0;
}

} // namespace

// =========================================================================
// Console & lifecycle
// =========================================================================

extern "C" char *Sys_ConsoleInput (void)
{
	return NULL;
}

extern "C" void Sys_ConsoleOutput (char *string)
{
	if (string == NULL)
	{
		return;
	}
	if (string[0] == 0x01 || string[0] == 0x02)
	{
		++string;
	}
	Q2Kernel_LogLine (string);
}

extern "C" void Sys_Error (const char *error, ...)
{
	char msg[1024];
	va_list ap;
	va_start (ap, error);
	vsnprintf (msg, sizeof (msg), error, ap);
	va_end (ap);

	Q2Kernel_SetBootScreenActive (1);
	Q2Kernel_LogLine ("Sys_Error: ");
	Q2Kernel_LogLine (msg);
	Q2Kernel_LogLine ("\n");

	Q2Kernel_PanicHalt (msg);
	for (;;)
	{
		__asm__ volatile ("wfe");
	}
}

extern "C" void Sys_Quit (void)
{
	// Match upstream unix/system.c: shut down client (which writes config.cfg
	// and console history), close UDP sockets, and finalize common subsystems
	// before syncing and unmounting the SD card.
	CL_Shutdown ();
	NET_Shutdown ();
	Qcommon_Shutdown ();

	Q2Kernel_SetBootScreenActive (1);
	Q2Kernel_LogLine ("Sys_Quit() called.\n");
	Q2Kernel_RequestShutdown ();
	for (;;)
	{
		__asm__ volatile ("wfe");
	}
}

extern "C" void Sys_Init (void)
{
	Q2Kernel_LogLine ("Circle bare-metal Sys_Init() complete.\n");
}

extern "C" void Sys_SetupFPU (void)
{
}

// =========================================================================
// Timing
// =========================================================================

extern "C" long long Sys_Microseconds (void)
{
	const uint64_t now = Q2Kernel_GetMicros ();
	if (!s_TimeInit)
	{
		// Start 1 ms ahead so Sys_Microseconds() and Sys_Milliseconds() never return 0.
		s_StartMicros = (now > 1000ULL) ? (now - 1000ULL) : 0ULL;
		s_TimeInit = 1;
	}
	const uint64_t elapsed = (now >= s_StartMicros) ? (now - s_StartMicros + 1000ULL) : 1000ULL;
	return (long long) elapsed;
}

extern "C" int Sys_Milliseconds (void)
{
	curtime = (int) (Sys_Microseconds () / 1000LL);
	return curtime;
}

extern "C" void Sys_Nanosleep (int nanosec)
{
	if (nanosec > 0)
	{
		uint32_t us = (uint32_t) (nanosec / 1000);
		if (us == 0U)
		{
			us = 1U;
		}
		Q2Kernel_SleepMicros (us);
	}
}

// =========================================================================
// Filesystem & directory helpers (FatFs "SD:")
// =========================================================================

extern "C" const char *Sys_GetBinaryDir (void)
{
	return "SD:/";
}

extern "C" char *Sys_GetHomeDir (void)
{
	static char home[] = "SD:/";
	return home;
}

extern "C" void Sys_GetWorkDir (char *buffer, size_t len)
{
	if (buffer != NULL && len > 0U)
	{
		Q_strlcpy (buffer, "SD:", (int) len);
	}
}

extern "C" qboolean Sys_SetWorkDir (char *path)
{
	(void) path;
	return true;
}

extern "C" qboolean Sys_Realpath (const char *in, char *out, size_t size)
{
	if (in == NULL || out == NULL || size < 4U)
	{
		return false;
	}
	char norm[512];
	int isRoot = 0;
	if (!Q2FatFs_NormalizePath (in, norm, sizeof (norm), &isRoot))
	{
		return false;
	}
	if (isRoot)
	{
		Q_strlcpy (out, "SD:", (int) size);
		return true;
	}
	Q_strlcpy (out, norm, (int) size);
	return true;
}

extern "C" void Sys_Mkdir (const char *path)
{
	if (path == NULL || path[0] == '\0')
	{
		return;
	}
	if (!Sys_IsDir (path))
	{
		mkdir (path, 0755);
	}
}

extern "C" qboolean Sys_IsDir (const char *path)
{
	if (path == NULL || path[0] == '\0')
	{
		return false;
	}
	struct stat sb;
	if (stat (path, &sb) == 0 && S_ISDIR (sb.st_mode))
	{
		return true;
	}
	return false;
}

extern "C" qboolean Sys_IsFile (const char *path)
{
	if (path == NULL || path[0] == '\0')
	{
		return false;
	}
	// Report our statically linked OpenGL ES 3.0 renderer and game modules as present.
	if (EndsWith (path, "ref_gles3.so") || EndsWith (path, "game.so"))
	{
		return true;
	}
	struct stat sb;
	if (stat (path, &sb) == 0 && S_ISREG (sb.st_mode))
	{
		return true;
	}
	return false;
}

extern "C" void Sys_Remove (const char *path)
{
	if (path != NULL)
	{
		unlink (path);
	}
}

extern "C" int Sys_Rename (const char *from, const char *to)
{
	if (from == NULL || to == NULL)
	{
		return -1;
	}
	return rename (from, to);
}

extern "C" void Sys_RemoveDir (const char *path)
{
	if (!Sys_IsDir (path))
	{
		return;
	}
	char norm[512];
	int isRoot = 0;
	if (!Q2FatFs_NormalizePath (path, norm, sizeof (norm), &isRoot) || isRoot)
	{
		return;
	}

	::DIR dir;
	if (f_opendir (&dir, norm) == FR_OK)
	{
		FILINFO fno;
		while (f_readdir (&dir, &fno) == FR_OK && fno.fname[0] != '\0')
		{
			char child[600];
			snprintf (child, sizeof (child), "%s/%s", norm, fno.fname);
			f_unlink (child);
		}
		f_closedir (&dir);
	}
	f_unlink (norm);
}

extern "C" char *Sys_FindFirst (const char *path, unsigned musthave, unsigned canhave)
{
	(void) musthave;
	(void) canhave;

	if (s_FindOpen)
	{
		f_closedir (&s_FindDir);
		s_FindOpen = false;
	}

	if (path == NULL || !Q2FatFs_IsMounted ())
	{
		return NULL;
	}

	Q_strlcpy (s_FindBase, path, sizeof (s_FindBase));
	char *slash = strrchr (s_FindBase, '/');
	if (slash != NULL)
	{
		*slash = '\0';
		Q_strlcpy (s_FindPattern, slash + 1, sizeof (s_FindPattern));
	}
	else
	{
		Q_strlcpy (s_FindPattern, "*", sizeof (s_FindPattern));
	}

	if (strcmp (s_FindPattern, "*.*") == 0)
	{
		Q_strlcpy (s_FindPattern, "*", sizeof (s_FindPattern));
	}

	char fatDir[512];
	int isRoot = 0;
	if (!Q2FatFs_NormalizePath (s_FindBase, fatDir, sizeof (fatDir), &isRoot))
	{
		return NULL;
	}

	if (f_opendir (&s_FindDir, fatDir) != FR_OK)
	{
		return NULL;
	}
	s_FindOpen = true;

	return Sys_FindNext (musthave, canhave);
}

extern "C" char *Sys_FindNext (unsigned musthave, unsigned canhave)
{
	(void) musthave;
	(void) canhave;

	if (!s_FindOpen)
	{
		return NULL;
	}

	FILINFO fno;
	while (f_readdir (&s_FindDir, &fno) == FR_OK && fno.fname[0] != '\0')
	{
		if (strcmp (fno.fname, ".") == 0 || strcmp (fno.fname, "..") == 0)
		{
			continue;
		}
		if (MatchPatternCI (s_FindPattern, fno.fname))
		{
			Com_sprintf (s_FindPath, sizeof (s_FindPath), "%s/%s", s_FindBase, fno.fname);
			return s_FindPath;
		}
	}

	return NULL;
}

extern "C" void Sys_FindClose (void)
{
	if (s_FindOpen)
	{
		f_closedir (&s_FindDir);
		s_FindOpen = false;
	}
}

// =========================================================================
// Static module loading (replaces dlopen/dlsym for game.so & ref_gles3.so)
// =========================================================================

extern "C" void *Sys_GetGameAPI (void *parms)
{
	Com_Printf ("Loading static game module: baseq2\n");
	return GetGameAPI (parms);
}

extern "C" void Sys_UnloadGame (void)
{
}

static void (*s_RealBeginFrame) (float camera_separation) = NULL;
static void (*s_RealRenderFrame) (refdef_t *fd) = NULL;
static void (*s_RealEndFrame) (void) = NULL;

static void Wrapped_BeginFrame (float camera_separation)
{
	if (s_RealBeginFrame == NULL)
	{
		return;
	}
	const uint64_t t0 = Q2Kernel_GetMicros ();
	Q2Vid_NotePreBeginFrame (t0);
	s_RealBeginFrame (camera_separation);
	const uint64_t t1 = Q2Kernel_GetMicros ();
	Q2Vid_NoteBeginFrameDone ((t1 >= t0) ? (uint32_t) (t1 - t0) : 0U, t1);
}

static void Wrapped_RenderFrame (refdef_t *fd)
{
	if (s_RealRenderFrame == NULL)
	{
		return;
	}
	const uint64_t t0 = Q2Kernel_GetMicros ();
	Q2Vid_NoteRenderFrameStart (t0);
	s_RealRenderFrame (fd);
	const uint64_t t1 = Q2Kernel_GetMicros ();
	Q2Vid_NoteRenderFrameDone ((t1 >= t0) ? (uint32_t) (t1 - t0) : 0U, t1);
}

static void Wrapped_EndFrame (void)
{
	if (s_RealEndFrame == NULL)
	{
		return;
	}
	Q2Vid_NoteEndFrameStart (Q2Kernel_GetMicros ());
	s_RealEndFrame ();
}

static refexport_t Wrapped_GetRefAPI (refimport_t imp)
{
	refexport_t re = GetRefAPI (imp);
	if (re.BeginFrame != NULL)
	{
		s_RealBeginFrame = re.BeginFrame;
		re.BeginFrame    = Wrapped_BeginFrame;
	}
	if (re.RenderFrame != NULL)
	{
		s_RealRenderFrame = re.RenderFrame;
		re.RenderFrame    = Wrapped_RenderFrame;
	}
	if (re.EndFrame != NULL)
	{
		s_RealEndFrame = re.EndFrame;
		re.EndFrame    = Wrapped_EndFrame;
	}
	return re;
}

extern "C" void *Sys_LoadLibrary (const char *path, const char *sym, void **handle)
{
	if (handle != NULL)
	{
		*handle = NULL;
	}

	if (path != NULL && EndsWith (path, "ref_gles3.so"))
	{
		if (handle != NULL)
		{
			*handle = (void *) (uintptr_t) 0x1U;
		}
		if (sym != NULL && strcmp (sym, "GetRefAPI") == 0)
		{
			return (void *) &Wrapped_GetRefAPI;
		}
		return NULL;
	}

	Com_Printf ("Sys_LoadLibrary: unsupported dynamic library '%s'\n", path ? path : "(null)");
	return NULL;
}

extern "C" void *Sys_GetProcAddress (void *handle, const char *sym)
{
	if (handle == (void *) (uintptr_t) 0x1U && sym != NULL && strcmp (sym, "GetRefAPI") == 0)
	{
		return (void *) &Wrapped_GetRefAPI;
	}
	return NULL;
}

extern "C" void Sys_FreeLibrary (void *handle)
{
	(void) handle;
}

// =========================================================================
// Hunk memory allocator (HEAP_ANY high-memory allocation; no mmap on bare metal)
// Circle keeps malloc() in HEAP_LOW for 30-bit DMA drivers (e.g. BCM4343 Wi-Fi),
// so large CPU-only BSP/model hunks go into HEAP_ANY (2.6+ GiB HEAP_HIGH).
// =========================================================================

extern "C" void *Hunk_Begin (int maxsize)
{
	if (maxsize < 0)
	{
		Sys_Error ("Hunk_Begin: invalid maxsize %d", maxsize);
	}

	s_HunkMax = (size_t) maxsize + sizeof (size_t) + 64U;
	s_HunkCur = 0U;
	s_HunkBase = (byte *) CMemorySystem::HeapAllocate (s_HunkMax, HEAP_ANY);
	if (s_HunkBase == NULL)
	{
		Sys_Error ("Hunk_Begin: out of memory allocating %d bytes", maxsize);
	}
	memset (s_HunkBase, 0, s_HunkMax);

	*((size_t *) s_HunkBase) = 0U;
	return s_HunkBase + sizeof (size_t);
}

extern "C" void *Hunk_Alloc (int size)
{
	if (size < 0)
	{
		Sys_Error ("Hunk_Alloc: negative size %d", size);
	}

	const size_t aligned = ((size_t) size + 31U) & ~((size_t) 31U);
	if (s_HunkCur + aligned + sizeof (size_t) > s_HunkMax)
	{
		Sys_Error ("Hunk_Alloc: overflow %u > %u",
			(unsigned) (s_HunkCur + aligned), (unsigned) s_HunkMax);
	}

	byte *buf = s_HunkBase + sizeof (size_t) + s_HunkCur;
	s_HunkCur += aligned;
	return buf;
}

extern "C" int Hunk_End (void)
{
	if (s_HunkBase != NULL)
	{
		*((size_t *) s_HunkBase) = s_HunkCur + sizeof (size_t);
	}
	return (int) s_HunkCur;
}

extern "C" void Hunk_Free (void *base)
{
	if (base != NULL)
	{
		byte *raw = ((byte *) base) - sizeof (size_t);
		CMemorySystem::HeapFree (raw);
	}
}
