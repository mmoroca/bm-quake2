//
// q2_fatfs_posix.cpp
//
// Bare-metal POSIX / newlib file-I/O bridge for bm-quake2.
// Preserves all circle-v3d DRM/syncobj/prime FDs and /dev/dri/* nodes from
// v3d_posix_shim.cpp while routing regular files (FDs 16..79) to Circle's
// FatFs volume ("SD:").
//
#include "q2_circle_bridge.h"

#include <circle/logger.h>
#include <fatfs/ff.h>
#include <v3d/drm_shim/v3d_drm_shim.h>

#include <errno.h>
#include <fcntl.h>
#include <reent.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <unistd.h>

namespace {

constexpr int    V3D_NULL_FD       = 99;
constexpr int    Q2_FATFS_FD_BASE  = 16;
constexpr int    Q2_FATFS_MAX_FDS  = 64; // FDs 16..79 (disjoint from 0..2, 99, 100..1556)

struct TFatFdSlot
{
	bool    used;
	bool    writable;
	FIL     file;
};

static TFatFdSlot s_FdTable[Q2_FATFS_MAX_FDS];
static int        s_FatMounted = 0;

static char       s_ConsoleBuf[256];
static size_t     s_ConsoleLen = 0U;

static void FlushConsoleLine (TLogSeverity sev)
{
	if (s_ConsoleLen == 0U)
	{
		return;
	}
	s_ConsoleBuf[s_ConsoleLen] = '\0';
	if (CLogger::Get () != 0)
	{
		CLogger::Get ()->Write ("q2", sev, "%s", s_ConsoleBuf);
	}
	s_ConsoleLen = 0U;
}

static void EmitConsoleBytes (const char *buf, size_t len, TLogSeverity sev)
{
	for (size_t i = 0U; i < len; ++i)
	{
		const char c = buf[i];
		if (c == '\r')
		{
			continue;
		}
		if (c == '\n')
		{
			FlushConsoleLine (sev);
		}
		else
		{
			if (s_ConsoleLen + 1U >= sizeof (s_ConsoleBuf))
			{
				FlushConsoleLine (sev);
			}
			s_ConsoleBuf[s_ConsoleLen++] = c;
		}
	}
}

static int MapFatError (FRESULT fr)
{
	switch (fr)
	{
	case FR_OK:              return 0;
	case FR_NO_FILE:
	case FR_NO_PATH:         return ENOENT;
	case FR_INVALID_NAME:
	case FR_INVALID_DRIVE:   return EINVAL;
	case FR_DENIED:
	case FR_WRITE_PROTECTED: return EACCES;
	case FR_EXIST:           return EEXIST;
	case FR_NOT_ENOUGH_CORE: return ENOMEM;
	case FR_TOO_MANY_OPEN_FILES: return EMFILE;
	default:                 return EIO;
	}
}

static bool IsFatFd (int fd)
{
	return (fd >= Q2_FATFS_FD_BASE) && (fd < (Q2_FATFS_FD_BASE + Q2_FATFS_MAX_FDS));
}

static TFatFdSlot *GetFatSlot (int fd)
{
	if (!IsFatFd (fd))
	{
		return 0;
	}
	TFatFdSlot *slot = &s_FdTable[fd - Q2_FATFS_FD_BASE];
	return slot->used ? slot : 0;
}

} // namespace

extern "C" int Q2FatFs_IsMounted (void)
{
	return s_FatMounted;
}

extern "C" void Q2FatFs_SetMounted (int mounted)
{
	s_FatMounted = mounted ? 1 : 0;
}

extern "C" int Q2FatFs_NormalizePath (const char *inPath, char *outBuf, size_t outSize, int *outIsRoot)
{
	if (outIsRoot != 0)
	{
		*outIsRoot = 0;
	}
	if (inPath == 0 || outBuf == 0 || outSize < 5U)
	{
		return 0;
	}
	if (strncmp (inPath, "/dev/", 5U) == 0)
	{
		return 0;
	}

	const char *p = inPath;
	if ((p[0] == 'S' || p[0] == 's') && (p[1] == 'D' || p[1] == 'd') && p[2] == ':')
	{
		p += 3;
	}

	// Normalize segments (handles '.', '..', '//', '\') into "SD:/a/b/c".
	char rel[512];
	size_t relLen = 0U;

	while (*p != '\0')
	{
		while (*p == '/' || *p == '\\')
		{
			++p;
		}
		if (*p == '\0')
		{
			break;
		}

		const char *segStart = p;
		while (*p != '\0' && *p != '/' && *p != '\\')
		{
			++p;
		}
		const size_t segLen = (size_t) (p - segStart);

		if (segLen == 1U && segStart[0] == '.')
		{
			continue;
		}
		if (segLen == 2U && segStart[0] == '.' && segStart[1] == '.')
		{
			while (relLen > 0U && rel[relLen - 1U] != '/')
			{
				--relLen;
			}
			if (relLen > 0U && rel[relLen - 1U] == '/')
			{
				--relLen;
			}
			continue;
		}

		if (relLen > 0U)
		{
			if (relLen + 1U >= sizeof (rel))
			{
				return 0;
			}
			rel[relLen++] = '/';
		}
		if (relLen + segLen >= sizeof (rel))
		{
			return 0;
		}
		memcpy (rel + relLen, segStart, segLen);
		relLen += segLen;
	}

	rel[relLen] = '\0';

	if (relLen == 0U)
	{
		if (outIsRoot != 0)
		{
			*outIsRoot = 1;
		}
		snprintf (outBuf, outSize, "SD:/");
		return 1;
	}

	const int written = snprintf (outBuf, outSize, "SD:/%s", rel);
	return (written > 0 && (size_t) written < outSize) ? 1 : 0;
}

// =========================================================================
// Newlib / POSIX syscall overrides (preserve v3d_drm_shim + add FatFs)
// =========================================================================

extern "C" int _open_r (struct _reent *r, const char *path, int flags, int mode)
{
	(void) mode;
	if (path == 0)
	{
		errno = EINVAL;
		r->_errno = EINVAL;
		return -1;
	}

	// 1. Preserve v3d_drm_shim render/primary device nodes and /dev/null
	const int drmFd = v3d_drm_open_render_node (path);
	if (drmFd >= 0)
	{
		return drmFd;
	}
	if (strcmp (path, "/dev/null") == 0)
	{
		return V3D_NULL_FD;
	}

	if (!s_FatMounted)
	{
		errno = ENOENT;
		r->_errno = ENOENT;
		return -1;
	}

	char fatPath[512];
	int isRoot = 0;
	if (!Q2FatFs_NormalizePath (path, fatPath, sizeof (fatPath), &isRoot) || isRoot)
	{
		errno = isRoot ? EISDIR : ENOENT;
		r->_errno = errno;
		return -1;
	}

	int slotIdx = -1;
	for (int i = 0; i < Q2_FATFS_MAX_FDS; ++i)
	{
		if (!s_FdTable[i].used)
		{
			slotIdx = i;
			break;
		}
	}
	if (slotIdx < 0)
	{
		errno = EMFILE;
		r->_errno = EMFILE;
		return -1;
	}

	BYTE fmode = 0U;
	const int acc = flags & O_ACCMODE;
	if (acc == O_RDONLY)
	{
		fmode = FA_READ;
	}
	else if (acc == O_WRONLY)
	{
		fmode = FA_WRITE;
	}
	else
	{
		fmode = FA_READ | FA_WRITE;
	}

	if (flags & O_CREAT)
	{
		if (flags & O_EXCL)
		{
			fmode |= FA_CREATE_NEW;
		}
		else if (flags & O_TRUNC)
		{
			fmode |= FA_CREATE_ALWAYS;
		}
		else if (flags & O_APPEND)
		{
			fmode |= FA_OPEN_APPEND;
		}
		else
		{
			fmode |= FA_OPEN_ALWAYS;
		}
	}
	else if (flags & O_TRUNC)
	{
		fmode |= FA_CREATE_ALWAYS;
	}
	else if (flags & O_APPEND)
	{
		fmode |= FA_OPEN_APPEND;
	}
	else
	{
		fmode |= FA_OPEN_EXISTING;
	}

	TFatFdSlot *slot = &s_FdTable[slotIdx];
	memset (&slot->file, 0, sizeof (slot->file));
	const FRESULT fr = f_open (&slot->file, fatPath, fmode);
	if (fr != FR_OK)
	{
		const int err = MapFatError (fr);
		errno = err;
		r->_errno = err;
		return -1;
	}

	slot->used = true;
	slot->writable = (acc != O_RDONLY);
	return Q2_FATFS_FD_BASE + slotIdx;
}

extern "C" int open (const char *path, int flags, ...)
{
	int mode = 0;
	if (flags & O_CREAT)
	{
		va_list ap;
		va_start (ap, flags);
		mode = va_arg (ap, int);
		va_end (ap);
	}
	return _open_r (_REENT, path, flags, mode);
}

extern "C" int _close_r (struct _reent *r, int fd)
{
	if (fd == V3D_NULL_FD || fd == 0 || fd == 1 || fd == 2)
	{
		return 0;
	}
	if (v3d_drm_is_shim_fd (fd))
	{
		const int rc = v3d_drm_close_fd (fd);
		if (rc < 0)
		{
			r->_errno = errno;
		}
		return rc;
	}
	TFatFdSlot *slot = GetFatSlot (fd);
	if (slot != 0)
	{
		if (slot->writable)
		{
			f_sync (&slot->file);
		}
		const FRESULT fr = f_close (&slot->file);
		slot->used = false;
		slot->writable = false;
		if (fr != FR_OK)
		{
			errno = MapFatError (fr);
			r->_errno = errno;
			return -1;
		}
		return 0;
	}
	errno = EBADF;
	r->_errno = EBADF;
	return -1;
}

extern "C" int close (int fd)
{
	return _close_r (_REENT, fd);
}

extern "C" _ssize_t _write_r (struct _reent *r, int fd, const void *buf, size_t cnt)
{
	if (fd == 1 || fd == 2)
	{
		EmitConsoleBytes ((const char *) buf, cnt, (fd == 2) ? LogWarning : LogNotice);
		return (_ssize_t) cnt;
	}
	if (fd == V3D_NULL_FD)
	{
		return (_ssize_t) cnt;
	}
	TFatFdSlot *slot = GetFatSlot (fd);
	if (slot != 0)
	{
		UINT written = 0U;
		const FRESULT fr = f_write (&slot->file, buf, (UINT) cnt, &written);
		if (fr != FR_OK)
		{
			errno = MapFatError (fr);
			r->_errno = errno;
			return -1;
		}
		return (_ssize_t) written;
	}
	errno = EBADF;
	r->_errno = EBADF;
	return -1;
}

extern "C" _READ_WRITE_RETURN_TYPE write (int fd, const void *buf, size_t cnt)
{
	return (_READ_WRITE_RETURN_TYPE) _write_r (_REENT, fd, buf, cnt);
}

extern "C" _ssize_t _read_r (struct _reent *r, int fd, void *buf, size_t cnt)
{
	if (fd == V3D_NULL_FD)
	{
		return 0;
	}
	TFatFdSlot *slot = GetFatSlot (fd);
	if (slot != 0)
	{
		UINT br = 0U;
		const FRESULT fr = f_read (&slot->file, buf, (UINT) cnt, &br);
		if (fr != FR_OK)
		{
			errno = MapFatError (fr);
			r->_errno = errno;
			return -1;
		}
		return (_ssize_t) br;
	}
	errno = EBADF;
	r->_errno = EBADF;
	return -1;
}

extern "C" _READ_WRITE_RETURN_TYPE read (int fd, void *buf, size_t cnt)
{
	return (_READ_WRITE_RETURN_TYPE) _read_r (_REENT, fd, buf, cnt);
}

extern "C" _off_t _lseek_r (struct _reent *r, int fd, _off_t pos, int whence)
{
	if (fd == V3D_NULL_FD)
	{
		return 0;
	}
	if (fd >= V3D_BARE_PRIME_FD_BASE && fd < V3D_BARE_PRIME_FD_MAX)
	{
		const int64_t sz = v3d_drm_prime_fd_size (fd);
		if (sz < 0)
		{
			errno = EBADF;
			r->_errno = EBADF;
			return -1;
		}
		if (whence == SEEK_END)
		{
			return (_off_t) (sz + pos);
		}
		if (whence == SEEK_SET)
		{
			return pos;
		}
		return 0;
	}
	TFatFdSlot *slot = GetFatSlot (fd);
	if (slot != 0)
	{
		int64_t target = 0;
		if (whence == SEEK_SET)
		{
			target = (int64_t) pos;
		}
		else if (whence == SEEK_CUR)
		{
			target = (int64_t) f_tell (&slot->file) + (int64_t) pos;
		}
		else if (whence == SEEK_END)
		{
			target = (int64_t) f_size (&slot->file) + (int64_t) pos;
		}
		else
		{
			errno = EINVAL;
			r->_errno = EINVAL;
			return -1;
		}

		if (target < 0)
		{
			errno = EINVAL;
			r->_errno = EINVAL;
			return -1;
		}

		const FRESULT fr = f_lseek (&slot->file, (FSIZE_t) target);
		if (fr != FR_OK)
		{
			errno = MapFatError (fr);
			r->_errno = errno;
			return -1;
		}
		return (_off_t) f_tell (&slot->file);
	}
	errno = ESPIPE;
	r->_errno = ESPIPE;
	return -1;
}

extern "C" off_t lseek (int fd, off_t pos, int whence)
{
	return (off_t) _lseek_r (_REENT, fd, (_off_t) pos, whence);
}

extern "C" int _fstat_r (struct _reent *r, int fd, struct stat *st)
{
	if (st == 0)
	{
		errno = EINVAL;
		r->_errno = EINVAL;
		return -1;
	}
	memset (st, 0, sizeof (*st));

	if (fd == V3D_BARE_RENDER_FD)
	{
		st->st_mode = S_IFCHR | 0666;
		st->st_rdev = (dev_t) makedev (226, 128);
		st->st_ino  = 128;
		return 0;
	}
	if (fd == V3D_BARE_PRIMARY_FD)
	{
		st->st_mode = S_IFCHR | 0666;
		st->st_rdev = (dev_t) makedev (226, 0);
		st->st_ino  = 1;
		return 0;
	}
	if (v3d_drm_is_shim_fd (fd) || fd == 0 || fd == 1 || fd == 2 || fd == V3D_NULL_FD)
	{
		st->st_mode = S_IFCHR | 0666;
		st->st_ino  = (ino_t) fd;
		return 0;
	}
	TFatFdSlot *slot = GetFatSlot (fd);
	if (slot != 0)
	{
		st->st_mode    = S_IFREG | 0644;
		st->st_nlink   = 1;
		st->st_size    = (off_t) f_size (&slot->file);
		st->st_blksize = 4096;
		st->st_ino     = (ino_t) fd;
		return 0;
	}

	errno = EBADF;
	r->_errno = EBADF;
	return -1;
}

extern "C" int fstat (int fd, struct stat *st)
{
	return _fstat_r (_REENT, fd, st);
}

extern "C" int _stat_r (struct _reent *r, const char *path, struct stat *st)
{
	if (path == 0 || st == 0)
	{
		errno = EINVAL;
		r->_errno = EINVAL;
		return -1;
	}
	if (strcmp (path, "/dev/dri/renderD128") == 0)
	{
		return _fstat_r (r, V3D_BARE_RENDER_FD, st);
	}
	if (strcmp (path, "/dev/dri/card0") == 0)
	{
		return _fstat_r (r, V3D_BARE_PRIMARY_FD, st);
	}
	if (!s_FatMounted)
	{
		errno = ENOENT;
		r->_errno = ENOENT;
		return -1;
	}

	char fatPath[512];
	int isRoot = 0;
	if (!Q2FatFs_NormalizePath (path, fatPath, sizeof (fatPath), &isRoot))
	{
		errno = ENOENT;
		r->_errno = ENOENT;
		return -1;
	}

	memset (st, 0, sizeof (*st));
	if (isRoot)
	{
		st->st_mode    = S_IFDIR | 0755;
		st->st_nlink   = 1;
		st->st_blksize = 4096;
		return 0;
	}

	FILINFO fno;
	memset (&fno, 0, sizeof (fno));
	const FRESULT fr = f_stat (fatPath, &fno);
	if (fr != FR_OK)
	{
		errno = MapFatError (fr);
		r->_errno = errno;
		return -1;
	}

	st->st_mode    = (fno.fattrib & AM_DIR) ? (S_IFDIR | 0755) : (S_IFREG | 0644);
	st->st_nlink   = 1;
	st->st_size    = (off_t) fno.fsize;
	st->st_blksize = 4096;
	return 0;
}

extern "C" int stat (const char *path, struct stat *st)
{
	return _stat_r (_REENT, path, st);
}

extern "C" int fcntl (int fd, int cmd, ...)
{
	va_list ap;
	va_start (ap, cmd);
	const int arg = va_arg (ap, int);
	va_end (ap);
	(void) arg;

	if (!v3d_drm_is_shim_fd (fd) && fd != V3D_NULL_FD && fd > 2 && GetFatSlot (fd) == 0)
	{
		errno = EBADF;
		return -1;
	}

	switch (cmd)
	{
	case F_DUPFD:
#ifdef F_DUPFD_CLOEXEC
	case F_DUPFD_CLOEXEC:
#endif
		return fd;
	default:
		return 0;
	}
}

extern "C" int mkdir (const char *path, mode_t mode)
{
	(void) mode;
	if (!s_FatMounted)
	{
		errno = EIO;
		return -1;
	}
	char fatPath[512];
	int isRoot = 0;
	if (!Q2FatFs_NormalizePath (path, fatPath, sizeof (fatPath), &isRoot))
	{
		errno = EINVAL;
		return -1;
	}
	if (isRoot)
	{
		return 0;
	}
	const FRESULT fr = f_mkdir (fatPath);
	if (fr == FR_OK || fr == FR_EXIST)
	{
		return 0;
	}
	errno = MapFatError (fr);
	return -1;
}

extern "C" int _unlink_r (struct _reent *r, const char *path)
{
	if (!s_FatMounted)
	{
		errno = ENOENT;
		r->_errno = ENOENT;
		return -1;
	}
	char fatPath[512];
	int isRoot = 0;
	if (!Q2FatFs_NormalizePath (path, fatPath, sizeof (fatPath), &isRoot) || isRoot)
	{
		errno = EINVAL;
		r->_errno = EINVAL;
		return -1;
	}
	const FRESULT fr = f_unlink (fatPath);
	if (fr != FR_OK)
	{
		errno = MapFatError (fr);
		r->_errno = errno;
		return -1;
	}
	return 0;
}

extern "C" int unlink (const char *path)
{
	return _unlink_r (_REENT, path);
}

extern "C" int _rename_r (struct _reent *r, const char *oldPath, const char *newPath)
{
	if (!s_FatMounted)
	{
		errno = ENOENT;
		r->_errno = ENOENT;
		return -1;
	}
	char oldFat[512];
	char newFat[512];
	int oldRoot = 0;
	int newRoot = 0;
	if (!Q2FatFs_NormalizePath (oldPath, oldFat, sizeof (oldFat), &oldRoot) || oldRoot ||
	    !Q2FatFs_NormalizePath (newPath, newFat, sizeof (newFat), &newRoot) || newRoot)
	{
		errno = EINVAL;
		r->_errno = EINVAL;
		return -1;
	}
	if (strcmp (oldFat, newFat) != 0)
	{
		FILINFO existing;
		if (f_stat (newFat, &existing) == FR_OK)
		{
			f_unlink (newFat);
		}
	}
	const FRESULT fr = f_rename (oldFat, newFat);
	if (fr != FR_OK)
	{
		errno = MapFatError (fr);
		r->_errno = errno;
		return -1;
	}
	return 0;
}

extern "C" int rename (const char *oldPath, const char *newPath)
{
	return _rename_r (_REENT, oldPath, newPath);
}

extern "C" int access (const char *path, int amode)
{
	(void) amode;
	struct stat st;
	return (_stat_r (_REENT, path, &st) == 0) ? 0 : -1;
}

extern "C" char *getcwd (char *buf, size_t size)
{
	if (buf == 0 || size < 4U)
	{
		errno = EINVAL;
		return 0;
	}
	snprintf (buf, size, "SD:");
	return buf;
}

extern "C" int chdir (const char *path)
{
	(void) path;
	return 0;
}

extern "C" int fsync (int fd)
{
	TFatFdSlot *slot = GetFatSlot (fd);
	if (slot != 0 && slot->writable)
	{
		const FRESULT fr = f_sync (&slot->file);
		if (fr != FR_OK)
		{
			errno = MapFatError (fr);
			return -1;
		}
	}
	return 0;
}

extern "C" void Q2FatFs_SyncAll (void)
{
	if (!s_FatMounted)
	{
		return;
	}
	for (int i = 0; i < Q2_FATFS_MAX_FDS; ++i)
	{
		if (s_FdTable[i].used && s_FdTable[i].writable)
		{
			f_sync (&s_FdTable[i].file);
		}
	}
}

extern "C" char *basename (char *path)
{
	static char dot[] = ".";
	static char slash[] = "/";

	if (path == 0 || path[0] == '\0')
	{
		return dot;
	}

	size_t len = strlen (path);
	while (len > 1U && path[len - 1U] == '/')
	{
		path[--len] = '\0';
	}
	if (len == 1U && path[0] == '/')
	{
		return slash;
	}

	char *lastSlash = strrchr (path, '/');
	return (lastSlash != 0) ? (lastSlash + 1) : path;
}
