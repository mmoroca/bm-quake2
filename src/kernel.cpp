//
// kernel.cpp
//
// Circle bare-metal kernel for bm-quake2 (Yamagi Quake II over circle-v3d).
// Initializes framebuffer, interrupts, timer, USB, SD/FatFs ("SD:"), and V3D GPU,
// then launches Yamagi Quake II's Qcommon_Init() with OpenGL ES 3.0 renderer.
//
#include "kernel.h"
#include "q2_circle_bridge.h"

#include <circle/bcm2835.h>
#include <circle/machineinfo.h>
#include <circle/memio.h>
#include <circle/startup.h>
#include <circle/string.h>
#include <circle/synchronize.h>
#include <v3d/drm_shim/v3d_drm_shim.h>
#include <v3d/v3d_uapi.h>

#include <ctype.h>
#include <stdio.h>
#include <string.h>

extern "C" {
#include "common/header/common.h"
}

static const char FromQ2[] = "bm-quake2";
static CKernel *s_pKernel = 0;

static char s_LastError[128] = { 0 };
static char s_LastPanic[256] = { 0 };
static FIL  s_DiagLogFile;
static bool s_DiagLogOpen    = false;

static void AppendDiagLog (const char *pLine)
{
	if (!s_DiagLogOpen || pLine == 0 || pLine[0] == '\0')
	{
		return;
	}
	UINT written = 0U;
	f_write (&s_DiagLogFile, pLine, (UINT) strlen (pLine), &written);
	f_write (&s_DiagLogFile, "\n", 1U, &written);
	f_sync (&s_DiagLogFile);
}

static void OnLoggerEvent (void)
{
	CLogger *pLogger = CLogger::Get ();
	if (pLogger == 0)
	{
		return;
	}

	TLogSeverity sev;
	char source[LOG_MAX_SOURCE];
	char message[LOG_MAX_MESSAGE];
	time_t t;
	unsigned hundredth;
	int tz;

	while (pLogger->ReadEvent (&sev, source, message, &t, &hundredth, &tz))
	{
		if (sev == LogPanic)
		{
			snprintf (s_LastPanic, sizeof (s_LastPanic), "%s: %s", source, message);
		}
		else if (sev == LogError)
		{
			snprintf (s_LastError, sizeof (s_LastError), "%s: %s", source, message);
			AppendDiagLog (s_LastError);
		}
	}
}

static void OnLoggerPanic (void)
{
	// Drain any pending panic event first (no heap/SD I/O inside exception context).
	CLogger *pLogger = CLogger::Get ();
	if (pLogger != 0)
	{
		TLogSeverity sev;
		char source[LOG_MAX_SOURCE];
		char message[LOG_MAX_MESSAGE];
		time_t t;
		unsigned hundredth;
		int tz;
		while (pLogger->ReadEvent (&sev, source, message, &t, &hundredth, &tz))
		{
			if (sev == LogPanic || sev == LogError)
			{
				snprintf (s_LastPanic, sizeof (s_LastPanic), "%s: %s", source, message);
			}
		}
	}

	if (s_pKernel != 0 && s_pKernel->GetBootLog () != 0)
	{
		s_pKernel->GetBootLog ()->RevealFatalBanner (
			"BM-QUAKE2 FATAL ERROR / PANIC",
			(s_LastPanic[0] != '\0') ? s_LastPanic :
			(s_LastError[0] != '\0') ? s_LastError : "Unhandled fatal panic");
	}
}

// =========================================================================
// CTeeBootLogDevice (pure black background + crisp light-grey boot text)
// =========================================================================

CTeeBootLogDevice::CTeeBootLogDevice (CDevice *pSerial, CBcmFrameBuffer *pFB)
:	m_pSerial (pSerial),
	m_pFB (pFB),
	m_bScreenActive (TRUE),
	m_nCol (0U),
	m_nRow (0U)
{
}

void CTeeBootLogDevice::SetFrameBuffer (CBcmFrameBuffer *pFB)
{
	m_pFB = pFB;
}

void CTeeBootLogDevice::SetScreenActive (boolean bActive)
{
	m_bScreenActive = bActive;
}

void CTeeBootLogDevice::DrawStrOnPage (uint8_t *pPage, uint32_t w, uint32_t h, uint32_t pitch,
				       uint32_t bpp, uint32_t x0, uint32_t y0, const char *pText,
				       uint32_t fgBgra, uint32_t bgBgra)
{
	const uint32_t cw  = m_Font.GetCharWidth ();
	const uint32_t chH = m_Font.GetCharHeight ();
	if (pPage == 0 || pText == 0 || cw == 0U || chH == 0U)
	{
		return;
	}
	uint32_t col = 0U;
	uint32_t row = 0U;
	const uint32_t maxCols = (w > x0 + 16U) ? ((w - x0 - 16U) / cw) : 1U;

	for (const char *s = pText; *s != '\0'; ++s)
	{
		char ch = *s;
		if (ch == '\r') { continue; }
		if (ch == '\n') { col = 0U; ++row; continue; }
		if ((unsigned char) ch < 0x20U || (unsigned char) ch > 0x7EU) { ch = ' '; }

		const uint32_t px = x0 + col * cw;
		const uint32_t py = y0 + row * chH;
		if (py + chH > h) { break; }

		for (uint32_t y = 0U; y < chH; ++y)
		{
			const CCharGenerator::TPixelLine line = m_Font.GetPixelLine (ch, y);
			if (bpp == 4U)
			{
				uint32_t *pRow = (uint32_t *) (pPage + (size_t) (py + y) * pitch) + px;
				for (uint32_t x = 0U; x < cw; ++x)
				{
					pRow[x] = m_Font.GetPixel (x, line) ? fgBgra : bgBgra;
				}
			}
			else if (bpp == 2U)
			{
				uint16_t *pRow = (uint16_t *) (pPage + (size_t) (py + y) * pitch) + px;
				const uint16_t fg16 = (fgBgra == 0xFFFFFFFFU) ? 0xFFFFU : 0xFFE0U;
				const uint16_t bg16 = 0x4000U;
				for (uint32_t x = 0U; x < cw; ++x)
				{
					pRow[x] = m_Font.GetPixel (x, line) ? fg16 : bg16;
				}
			}
		}

		++col;
		if (col >= maxCols)
		{
			col = 0U;
			++row;
		}
	}
}

void CTeeBootLogDevice::RevealFatalBanner (const char *pTitle, const char *pDetail)
{
	if (m_pFB == 0 || m_pFB->GetBuffer () == 0)
	{
		return;
	}
	const uint32_t w     = m_pFB->GetWidth ();
	const uint32_t h     = m_pFB->GetHeight ();
	const uint32_t virtH = m_pFB->GetVirtHeight ();
	const uint32_t pitch = m_pFB->GetPitch ();
	const uint32_t bpp   = (w > 0U) ? (pitch / w) : 0U;
	if ((bpp != 4U && bpp != 2U) || h < 120U)
	{
		return;
	}

	const uint32_t bannerH = (h > 220U) ? 220U : h;
	const uint32_t pages   = (virtH >= h * 2U) ? 2U : 1U;
	uint8_t *pBase = (uint8_t *) (uintptr) m_pFB->GetBuffer ();

	// Paint directly onto ALL framebuffer pages so whichever page HVS is
	// currently scanning out immediately shows the fatal diagnostic banner.
	for (uint32_t page = 0U; page < pages; ++page)
	{
		uint8_t *pPage = pBase + (size_t) page * (size_t) h * pitch;
		for (uint32_t y = 0U; y < bannerH; ++y)
		{
			if (bpp == 4U)
			{
				uint32_t *pRow = (uint32_t *) (pPage + (size_t) y * pitch);
				const uint32_t bg = (y < 36U) ? 0xFF881111U : 0xFF1A0808U;
				for (uint32_t x = 0U; x < w; ++x)
				{
					pRow[x] = bg;
				}
			}
			else
			{
				uint16_t *pRow = (uint16_t *) (pPage + (size_t) y * pitch);
				const uint16_t bg = (y < 36U) ? 0x8000U : 0x2000U;
				for (uint32_t x = 0U; x < w; ++x)
				{
					pRow[x] = bg;
				}
			}
		}

		DrawStrOnPage (pPage, w, h, pitch, bpp, 16U, 10U, pTitle, 0xFFFFFFFFU, 0xFF881111U);
		DrawStrOnPage (pPage, w, h, pitch, bpp, 16U, 52U, pDetail, 0xFFFFFF88U, 0xFF1A0808U);
		if (s_LastError[0] != '\0' && strcmp (s_LastError, pDetail) != 0)
		{
			DrawStrOnPage (pPage, w, h, pitch, bpp, 16U, 136U, s_LastError, 0xFFFFCCCCU, 0xFF1A0808U);
		}
		CleanDataCacheRange ((uintptr) pPage, (size_t) bannerH * pitch);
	}
}

void CTeeBootLogDevice::ShowLoadingScreen (const char *pTitle, const char *pSubtitle)
{
	if (m_pFB == 0 || m_pFB->GetBuffer () == 0)
	{
		return;
	}
	const uint32_t w     = m_pFB->GetWidth ();
	const uint32_t h     = m_pFB->GetHeight ();
	const uint32_t virtH = m_pFB->GetVirtHeight ();
	const uint32_t pitch = m_pFB->GetPitch ();
	const uint32_t bpp   = (w > 0U) ? (pitch / w) : 0U;
	const uint32_t cw    = m_Font.GetCharWidth ();
	const uint32_t chH   = m_Font.GetCharHeight ();
	if ((bpp != 4U && bpp != 2U) || cw == 0U || chH == 0U || w < cw * 8U || h < chH * 6U)
	{
		return;
	}

	const uint32_t pages = (virtH >= h * 2U) ? 2U : 1U;
	uint8_t *pBase = (uint8_t *) (uintptr) m_pFB->GetBuffer ();

	const size_t titleLen = (pTitle != 0) ? strlen (pTitle) : 0U;
	const size_t subLen   = (pSubtitle != 0) ? strlen (pSubtitle) : 0U;
	const uint32_t titleW = (uint32_t) titleLen * cw;
	const uint32_t subW   = (uint32_t) subLen * cw;
	const uint32_t titleX = (w > titleW) ? ((w - titleW) / 2U) : 8U;
	const uint32_t subX   = (w > subW)   ? ((w - subW) / 2U)   : 8U;
	const uint32_t midY   = h / 2U;
	const uint32_t titleY = (midY > chH * 2U) ? (midY - chH * 2U) : 8U;
	const uint32_t subY   = titleY + chH + 12U;

	for (uint32_t page = 0U; page < pages; ++page)
	{
		uint8_t *pPage = pBase + (size_t) page * (size_t) h * pitch;
		memset (pPage, 0, (size_t) h * pitch);
		if (pTitle != 0 && pTitle[0] != '\0')
		{
			DrawStrOnPage (pPage, w, h, pitch, bpp, titleX, titleY, pTitle, 0xFFFFD060U, 0xFF000000U);
		}
		if (pSubtitle != 0 && pSubtitle[0] != '\0')
		{
			DrawStrOnPage (pPage, w, h, pitch, bpp, subX, subY, pSubtitle, 0xFFE8EEF5U, 0xFF000000U);
		}
		CleanDataCacheRange ((uintptr) pPage, (size_t) h * pitch);
	}
	m_nCol = 0U;
	m_nRow = 0U;
}

void CTeeBootLogDevice::PutCharOnFB (char ch)
{
	if (!m_bScreenActive || m_pFB == 0 || m_pFB->GetBuffer () == 0)
	{
		return;
	}

	const uint32_t w     = m_pFB->GetWidth ();
	const uint32_t h     = m_pFB->GetHeight ();
	const uint32_t pitch = m_pFB->GetPitch ();
	const uint32_t bpp   = (w > 0U) ? (pitch / w) : 0U;
	const uint32_t cw    = m_Font.GetCharWidth ();
	const uint32_t chH   = m_Font.GetCharHeight ();
	if ((bpp != 4U && bpp != 2U) || cw == 0U || chH == 0U || w < cw * 4U || h < chH * 4U)
	{
		return;
	}

	const uint32_t maxCols = (w - 16U) / cw;
	const uint32_t maxRows = (h - 16U) / chH;

	if (ch == '\r')
	{
		m_nCol = 0U;
		return;
	}
	if (ch == '\n')
	{
		m_nCol = 0U;
		++m_nRow;
		if (m_nRow >= maxRows)
		{
			m_nRow = 0U;
		}
		return;
	}
	if ((unsigned char) ch < 0x20U || (unsigned char) ch > 0x7EU)
	{
		ch = ' ';
	}

	const uint32_t x0 = 8U + m_nCol * cw;
	const uint32_t y0 = 8U + m_nRow * chH;
	uint8_t *pBuf = (uint8_t *) (uintptr) m_pFB->GetBuffer ();

	for (uint32_t y = 0U; y < chH && (y0 + y) < h; ++y)
	{
		const CCharGenerator::TPixelLine line = m_Font.GetPixelLine (ch, y);
		if (bpp == 4U)
		{
			uint32_t *pRow = (uint32_t *) (pBuf + (size_t) (y0 + y) * pitch) + x0;
			for (uint32_t x = 0U; x < cw; ++x)
			{
				pRow[x] = m_Font.GetPixel (x, line) ? 0xFFF2F6FCU : 0xFF000000U;
			}
		}
		else
		{
			uint16_t *pRow = (uint16_t *) (pBuf + (size_t) (y0 + y) * pitch) + x0;
			for (uint32_t x = 0U; x < cw; ++x)
			{
				pRow[x] = m_Font.GetPixel (x, line) ? 0xF7DFU : 0x0000U;
			}
		}
	}
	CleanDataCacheRange ((uintptr) (pBuf + (size_t) y0 * pitch), (size_t) chH * pitch);

	++m_nCol;
	if (m_nCol >= maxCols)
	{
		m_nCol = 0U;
		++m_nRow;
		if (m_nRow >= maxRows)
		{
			m_nRow = 0U;
		}
	}
}

int CTeeBootLogDevice::Write (const void *pBuffer, size_t nCount)
{
	if (m_pSerial != 0)
	{
		m_pSerial->Write (pBuffer, nCount);
	}
	if (m_bScreenActive && pBuffer != 0)
	{
		const char *p = (const char *) pBuffer;
		for (size_t i = 0U; i < nCount; ++i)
		{
			PutCharOnFB (p[i]);
		}
	}
	return (int) nCount;
}

// =========================================================================
// Optional QEMU V3D 4.2 Mock Backend (verifies boot + EGL + GLES3 shaders)
// =========================================================================
#ifdef QEMU_V3D_MOCK
namespace {

struct TMockBo
{
	bool     used;
	bool     external;
	uint32_t size;
	uint32_t gpuOffset;
	void    *raw;
	void    *aligned;
};

static constexpr uint32_t kMockMaxBos = 4096U;
static TMockBo  s_MockBos[kMockMaxBos];
static uint32_t s_NextVa    = 0x00100000U;
static uint32_t s_Submits   = 0U;
static uint32_t s_LiveBos   = 0U;
static uint32_t s_PeakBos   = 0U;

static int MockGetParam (void *, uint32_t param, uint64_t *val)
{
	switch (param)
	{
	case 0U:  *val = 0x00000E00U; return 0; // HUB_IDENT3 (V3D 4.2 rev 14)
	case 1U:  *val = 0x00000045U; return 0; // HUB_UIFCFG
	case 2U:  *val = 0x000E1124U; return 0; // HUB_IDENT1
	case 3U:  *val = 0x00000100U; return 0; // HUB_IDENT2
	case 4U:  *val = 0x04443356U; return 0; // CORE0_IDENT0
	case 5U:  *val = 0x81001422U; return 0; // CORE0_IDENT1
	case 6U:  *val = 0x40078121U; return 0; // CORE0_IDENT2
	case 7U:  *val = 1ULL; return 0;        // SUPPORTS_TFU
	case 8U:  *val = 1ULL; return 0;        // SUPPORTS_CSD
	case 9U:  *val = 1ULL; return 0;        // SUPPORTS_CACHE_FLUSH
	case 10U: *val = 0ULL; return 0;        // SUPPORTS_PERFMON
	case 11U: *val = 1ULL; return 0;        // SUPPORTS_MULTISYNC_EXT
	case 12U: *val = 1ULL; return 0;        // SUPPORTS_CPU_QUEUE
	case 13U: *val = 0ULL; return 0;        // MAX_PERF_COUNTERS
	case 14U: *val = 0ULL; return 0;        // SUPPORTS_SUPER_PAGES
	case 15U: *val = 1ULL; return 0;        // GLOBAL_RESET_COUNTER
	case 16U: *val = 0ULL; return 0;        // CONTEXT_RESET_COUNTER
	default:  return -1;
	}
}

static int MockCreateBo (void *, uint32_t size, TV3DDrmBoInfo *out)
{
	const uint32_t aligned = (size + 4095U) & ~4095U;
	for (uint32_t i = 1U; i < kMockMaxBos; ++i)
	{
		if (!s_MockBos[i].used)
		{
			uint8_t *raw = new uint8_t[aligned + 4096U];
			if (raw == 0) { return -1; }
			const uintptr_t p = ((uintptr_t) raw + 4095U) & ~(uintptr_t) 4095U;
			memset ((void *) p, 0, aligned);
			s_MockBos[i].used      = true;
			s_MockBos[i].external  = false;
			s_MockBos[i].size      = aligned;
			s_MockBos[i].gpuOffset = s_NextVa;
			s_MockBos[i].raw       = raw;
			s_MockBos[i].aligned   = (void *) p;
			s_NextVa += aligned;
			++s_LiveBos;
			if (s_LiveBos > s_PeakBos) { s_PeakBos = s_LiveBos; }
			out->handle     = i;
			out->gpu_offset = s_MockBos[i].gpuOffset;
			out->size       = aligned;
			out->cpu_addr   = s_MockBos[i].aligned;
			return 0;
		}
	}
	return -1;
}

static int MockImportBo (void *, void *phys, uint32_t size, TV3DDrmBoInfo *out)
{
	const uint32_t aligned = (size + 4095U) & ~4095U;
	for (uint32_t i = 1U; i < kMockMaxBos; ++i)
	{
		if (!s_MockBos[i].used)
		{
			s_MockBos[i].used      = true;
			s_MockBos[i].external  = true;
			s_MockBos[i].size      = aligned;
			s_MockBos[i].gpuOffset = s_NextVa;
			s_MockBos[i].raw       = 0;
			s_MockBos[i].aligned   = phys;
			s_NextVa += aligned;
			++s_LiveBos;
			if (s_LiveBos > s_PeakBos) { s_PeakBos = s_LiveBos; }
			out->handle     = i;
			out->gpu_offset = s_MockBos[i].gpuOffset;
			out->size       = aligned;
			out->cpu_addr   = phys;
			return 0;
		}
	}
	return -1;
}

static int MockDestroyBo (void *, uint32_t h)
{
	if (h >= 1U && h < kMockMaxBos && s_MockBos[h].used)
	{
		if (!s_MockBos[h].external && s_MockBos[h].raw != 0)
		{
			delete[] (uint8_t *) s_MockBos[h].raw;
		}
		memset (&s_MockBos[h], 0, sizeof (s_MockBos[h]));
		if (s_LiveBos > 0U) { --s_LiveBos; }
		return 0;
	}
	return -1;
}

static int MockLookupBo (void *, uint32_t h, TV3DDrmBoInfo *out)
{
	if (h >= 1U && h < kMockMaxBos && s_MockBos[h].used)
	{
		out->handle     = h;
		out->gpu_offset = s_MockBos[h].gpuOffset;
		out->size       = s_MockBos[h].size;
		out->cpu_addr   = s_MockBos[h].aligned;
		return 0;
	}
	return -1;
}

static int MockSubmitCL (void *, const TV3DDrmSubmitCL *)
{
	++s_Submits;
	if (s_Submits <= 10U && CLogger::Get () != 0)
	{
		CLogger::Get ()->Write (FromQ2, LogNotice,
			"QEMU_V3D_MOCK SubmitCL #%u (liveBos=%u peakBos=%u)",
			(unsigned) s_Submits, (unsigned) s_LiveBos, (unsigned) s_PeakBos);
	}
	return 0;
}
static int MockSubmitTFU (void *, const TV3DDrmSubmitTFU *) { ++s_Submits; return 0; }
static int MockSubmitCSD (void *, const TV3DDrmSubmitCSD *) { ++s_Submits; return 0; }
static uint64_t MockNowNs (void *) { return CTimer::GetClockTicks64 () * 1000ULL; }

static const TV3DDrmBackend kMockBackend = {
	0,
	MockGetParam,
	MockCreateBo,
	MockImportBo,
	MockDestroyBo,
	MockLookupBo,
	0,
	0,
	MockSubmitCL,
	MockSubmitTFU,
	MockSubmitCSD,
	MockNowNs
};

// RAM-backed block device for QEMU raspi4b testing (QEMU's raspi4b emmc2 clock
// is unemulated). Load a FAT image at 0x20000000 via QEMU -device loader.
class CQemuRamDiskDevice : public CDevice
{
public:
	CQemuRamDiskDevice (uint8_t *pBase, uint64_t nSize)
	:	m_pBase (pBase),
		m_nSize (nSize),
		m_nOffset (0ULL)
	{
	}

	int Read (void *pBuffer, size_t nCount) override
	{
		if (m_nOffset >= m_nSize) { return 0; }
		const uint64_t avail = m_nSize - m_nOffset;
		const size_t n = ((uint64_t) nCount > avail) ? (size_t) avail : nCount;
		memcpy (pBuffer, m_pBase + m_nOffset, n);
		m_nOffset += n;
		return (int) n;
	}

	int Write (const void *pBuffer, size_t nCount) override
	{
		if (m_nOffset >= m_nSize) { return 0; }
		const uint64_t avail = m_nSize - m_nOffset;
		const size_t n = ((uint64_t) nCount > avail) ? (size_t) avail : nCount;
		memcpy (m_pBase + m_nOffset, pBuffer, n);
		m_nOffset += n;
		return (int) n;
	}

	u64 Seek (u64 ullOffset) override
	{
		m_nOffset = (ullOffset <= m_nSize) ? ullOffset : m_nSize;
		return m_nOffset;
	}

	u64 GetSize (void) const override
	{
		return m_nSize;
	}

private:
	uint8_t *m_pBase;
	uint64_t m_nSize;
	uint64_t m_nOffset;
};

static CQemuRamDiskDevice s_QemuRamDisk ((uint8_t *) (uintptr_t) 0x20000000ULL, 4ULL * 1024ULL * 1024ULL);

} // namespace
#endif

// =========================================================================
// CKernel
// =========================================================================

CKernel::CKernel (void)
:	m_Serial (0, FALSE),
	m_Timer (&m_Interrupt),
	m_pFrameBuffer (0),
	m_nNativeWidth (0U),
	m_nNativeHeight (0U),
	m_BootLog (&m_Serial, 0),
	m_Logger (m_Options.GetLogLevel (), &m_Timer),
#ifndef QEMU_V3D_MOCK
	m_CPUThrottle (CPUSpeedMaximum),
#endif
	m_USBHCI (&m_Interrupt, &m_Timer, TRUE),
	m_EMMC (&m_Interrupt, &m_Timer, &m_ActLED),
	m_pWLAN (0),
	m_pNet (0),
	m_pWPASupplicant (0),
	m_V3D (&m_Interrupt),
	m_bUsbReady (FALSE),
	m_bNetIsWifi (FALSE),
	m_bNetLinkLogged (FALSE),
	m_bShutdownRequested (FALSE)
{
	s_pKernel = this;
	m_ActLED.Blink (2);
}

CKernel::~CKernel (void)
{
	delete m_pWPASupplicant;
	m_pWPASupplicant = 0;
	delete m_pNet;
	m_pNet = 0;
	m_pWLAN = 0;
	m_BootLog.SetFrameBuffer (0);
	delete m_pFrameBuffer;
	m_pFrameBuffer = 0;
	s_pKernel = 0;
}

CBcmFrameBuffer *CKernel::ResizeFrameBuffer (unsigned nWidth, unsigned nHeight)
{
	if (m_pFrameBuffer == 0)
	{
		return 0;
	}

#if RASPPI >= 5
	// Pi 5 firmware ignores runtime SET_PHYS_WIDTH_HEIGHT (Circle issue #511).
	(void) nWidth;
	(void) nHeight;
	return m_pFrameBuffer;
#else
	if (nWidth < 320U || nHeight < 240U)
	{
		return m_pFrameBuffer;
	}
	if (m_nNativeWidth > 0U && nWidth > m_nNativeWidth)
	{
		nWidth = m_nNativeWidth;
	}
	if (m_nNativeHeight > 0U && nHeight > m_nNativeHeight)
	{
		nHeight = m_nNativeHeight;
	}
	if (nWidth == m_pFrameBuffer->GetWidth () && nHeight == m_pFrameBuffer->GetHeight ())
	{
		return m_pFrameBuffer;
	}

	CBcmFrameBuffer *pNew = new CBcmFrameBuffer (nWidth, nHeight, 32, 0, 0, 0, TRUE);
	if (pNew == 0 || !pNew->Initialize ())
	{
		delete pNew;
		m_Logger.Write (FromQ2, LogWarning,
				"ResizeFrameBuffer(%ux%u) failed; keeping %ux%u",
				nWidth, nHeight,
				(unsigned) m_pFrameBuffer->GetWidth (),
				(unsigned) m_pFrameBuffer->GetHeight ());
		return m_pFrameBuffer;
	}

	const u32 newW     = pNew->GetWidth ();
	const u32 newH     = pNew->GetHeight ();
	const u32 newPitch = pNew->GetPitch ();
	const u32 newSize  = pNew->GetSize ();
	if (pNew->GetBuffer () == 0 || newW != nWidth || newH != nHeight ||
	    newPitch < newW * 4U || (newPitch / newW) != 4U ||
	    newSize < newPitch * newH)
	{
		delete pNew;
		m_Logger.Write (FromQ2, LogWarning,
				"ResizeFrameBuffer(%ux%u) returned incompatible layout (pitch=%u size=%u); keeping %ux%u",
				nWidth, nHeight, (unsigned) newPitch, (unsigned) newSize,
				(unsigned) m_pFrameBuffer->GetWidth (),
				(unsigned) m_pFrameBuffer->GetHeight ());
		return m_pFrameBuffer;
	}

	pNew->SetVirtualOffset (0U, 0U);
	m_BootLog.SetFrameBuffer (pNew);
	delete m_pFrameBuffer;
	m_pFrameBuffer = pNew;

	char resMsg[64];
	snprintf (resMsg, sizeof (resMsg), "Loading Quake II (%ux%u)...",
		(unsigned) m_pFrameBuffer->GetWidth (),
		(unsigned) m_pFrameBuffer->GetHeight ());
	m_BootLog.ShowLoadingScreen ("BM-QUAKE2", resMsg);

	m_Logger.Write (FromQ2, LogNotice,
			"Framebuffer resized to %ux%u (virt %u, pitch %u)",
			(unsigned) m_pFrameBuffer->GetWidth (),
			(unsigned) m_pFrameBuffer->GetHeight (),
			(unsigned) m_pFrameBuffer->GetVirtHeight (),
			(unsigned) m_pFrameBuffer->GetPitch ());
	return m_pFrameBuffer;
#endif
}

void CKernel::PollUSB (void)
{
	if (m_bUsbReady)
	{
		m_USBHCI.UpdatePlugAndPlay ();
	}
}

namespace {

enum TNetModePref
{
	NetModeAuto = 0,
	NetModeEthernet,
	NetModeWifi,
	NetModeOff
};

struct TNetConf
{
	TNetModePref mode;
	bool         hasIP;
	bool         hasMask;
	bool         hasGW;
	bool         hasDNS;
	u8           ip[4];
	u8           mask[4];
	u8           gw[4];
	u8           dns[4];
	char         hostname[32];
};

static bool ParseIPv4 (const char *s, u8 out[4])
{
	if (s == 0 || s[0] == '\0')
	{
		return false;
	}
	unsigned octets[4] = { 0U, 0U, 0U, 0U };
	int idx = 0;
	const char *p = s;
	while (*p != '\0' && idx < 4)
	{
		if (*p < '0' || *p > '9')
		{
			return false;
		}
		unsigned val = 0U;
		while (*p >= '0' && *p <= '9')
		{
			val = val * 10U + (unsigned) (*p - '0');
			if (val > 255U)
			{
				return false;
			}
			++p;
		}
		octets[idx++] = val;
		if (idx < 4)
		{
			if (*p != '.')
			{
				return false;
			}
			++p;
		}
	}
	if (idx != 4 || *p != '\0')
	{
		return false;
	}
	for (int i = 0; i < 4; ++i)
	{
		out[i] = (u8) octets[i];
	}
	return true;
}

static char *TrimInPlace (char *s)
{
	while (*s != '\0' && isspace ((unsigned char) *s))
	{
		++s;
	}
	size_t len = strlen (s);
	while (len > 0U && isspace ((unsigned char) s[len - 1U]))
	{
		s[--len] = '\0';
	}
	return s;
}

static bool EqualsCI (const char *a, const char *b)
{
	while (*a != '\0' && *b != '\0')
	{
		if (tolower ((unsigned char) *a) != tolower ((unsigned char) *b))
		{
			return false;
		}
		++a;
		++b;
	}
	return (*a == '\0' && *b == '\0');
}

static void LoadOptionalNetConf (TNetConf *cfg)
{
	memset (cfg, 0, sizeof (*cfg));
	cfg->mode = NetModeAuto;
	cfg->mask[0] = 255U; cfg->mask[1] = 255U; cfg->mask[2] = 255U; cfg->mask[3] = 0U;
	Q_strlcpy (cfg->hostname, "bm-quake2", sizeof (cfg->hostname));

	FIL f;
	if (f_open (&f, "SD:/net.conf", FA_READ) != FR_OK)
	{
		return;
	}

	char buf[1024];
	UINT br = 0U;
	const FRESULT fr = f_read (&f, buf, sizeof (buf) - 1U, &br);
	f_close (&f);
	if (fr != FR_OK || br == 0U)
	{
		return;
	}
	buf[br] = '\0';

	char *p = buf;
	while (*p != '\0')
	{
		char *line = p;
		while (*p != '\0' && *p != '\n' && *p != '\r')
		{
			++p;
		}
		while (*p == '\n' || *p == '\r')
		{
			*p++ = '\0';
		}

		// Strip '#' or ';' comments
		for (char *c = line; *c != '\0'; ++c)
		{
			if (*c == '#' || *c == ';')
			{
				*c = '\0';
				break;
			}
		}

		char *eq = strchr (line, '=');
		if (eq == 0)
		{
			continue;
		}
		*eq = '\0';
		char *key = TrimInPlace (line);
		char *val = TrimInPlace (eq + 1);
		if (key[0] == '\0' || val[0] == '\0')
		{
			continue;
		}

		if (EqualsCI (key, "mode"))
		{
			if (EqualsCI (val, "ethernet") || EqualsCI (val, "eth"))
			{
				cfg->mode = NetModeEthernet;
			}
			else if (EqualsCI (val, "wifi") || EqualsCI (val, "wlan"))
			{
				cfg->mode = NetModeWifi;
			}
			else if (EqualsCI (val, "off") || EqualsCI (val, "none"))
			{
				cfg->mode = NetModeOff;
			}
			else
			{
				cfg->mode = NetModeAuto;
			}
		}
		else if (EqualsCI (key, "ip"))
		{
			cfg->hasIP = ParseIPv4 (val, cfg->ip);
		}
		else if (EqualsCI (key, "netmask") || EqualsCI (key, "mask"))
		{
			cfg->hasMask = ParseIPv4 (val, cfg->mask);
		}
		else if (EqualsCI (key, "gateway") || EqualsCI (key, "gw"))
		{
			cfg->hasGW = ParseIPv4 (val, cfg->gw);
		}
		else if (EqualsCI (key, "dns"))
		{
			cfg->hasDNS = ParseIPv4 (val, cfg->dns);
		}
		else if (EqualsCI (key, "hostname"))
		{
			Q_strlcpy (cfg->hostname, val, sizeof (cfg->hostname));
		}
	}
}

} // namespace

void CKernel::InitNetwork (void)
{
#ifdef QEMU_V3D_MOCK
	return;
#else
	TNetConf cfg;
	LoadOptionalNetConf (&cfg);

	if (cfg.mode == NetModeOff)
	{
		m_Logger.Write (FromQ2, LogNotice, "Network disabled by SD:/net.conf");
		return;
	}

	FILINFO wpaInfo;
	const bool hasWpaConf = (f_stat ("SD:/wpa_supplicant.conf", &wpaInfo) == FR_OK);
	bool wantWifi = false;
	if (cfg.mode == NetModeWifi)
	{
		if (hasWpaConf)
		{
			wantWifi = true;
		}
		else
		{
			m_Logger.Write (FromQ2, LogWarning,
					"Net: mode=wifi requested but SD:/wpa_supplicant.conf not found; falling back to Ethernet");
		}
	}
	else if (cfg.mode == NetModeAuto && hasWpaConf)
	{
		wantWifi = true;
	}

	TNetDeviceType devType = NetDeviceTypeEthernet;
	m_bNetIsWifi = FALSE;

	if (wantWifi)
	{
		m_pWLAN = new CBcm4343Device ("SD:/firmware/");
		if (m_pWLAN != 0 && m_pWLAN->Initialize ())
		{
			devType = NetDeviceTypeWLAN;
			m_bNetIsWifi = TRUE;
			m_Logger.Write (FromQ2, LogNotice, "Net: Wi-Fi (BCM4343) initialized");
		}
		else
		{
			// Do not delete m_pWLAN on early init failure: ~CBcm4343Device()
			// asserts s_EtherDevice.shutdown != 0.
			m_pWLAN = 0;
			m_Logger.Write (FromQ2, LogWarning,
					"Net: Wi-Fi init failed (copy RPi Wi-Fi firmware blobs to SD:/firmware/); falling back to Ethernet");
		}
	}

	const u8 *pIP   = cfg.hasIP ? cfg.ip : 0;
	const u8 *pMask = cfg.hasIP ? cfg.mask : 0;
	const u8 *pGW   = (cfg.hasIP && cfg.hasGW) ? cfg.gw : 0;
	const u8 *pDNS  = (cfg.hasIP && cfg.hasDNS) ? cfg.dns : 0;

	m_pNet = new CNetSubSystem (pIP, pMask, pGW, pDNS, cfg.hostname, devType);
	if (m_pNet == 0 || !m_pNet->Initialize (FALSE))
	{
		m_Logger.Write (FromQ2, LogWarning, "Net: CNetSubSystem initialization failed");
		delete m_pNet;
		m_pNet = 0;
		m_bNetIsWifi = FALSE;
		return;
	}

	if (m_bNetIsWifi)
	{
		m_pWPASupplicant = new CWPASupplicant ("SD:/wpa_supplicant.conf");
		if (m_pWPASupplicant == 0 || !m_pWPASupplicant->Initialize ())
		{
			m_Logger.Write (FromQ2, LogWarning, "Net: wpa_supplicant initialization failed");
		}
	}

	m_Logger.Write (FromQ2, LogNotice, "Net: %s started (%s, host=%s)",
			m_bNetIsWifi ? "Wi-Fi" : "Ethernet",
			cfg.hasIP ? "static IP" : "DHCP",
			cfg.hostname);

	// Non-blocking boot kick: let wpa_supplicant finish reading and closing
	// SD:/wpa_supplicant.conf (~70 ms on Pi 4) before Quake II opens pak0.pak,
	// without stalling boot waiting for Wi-Fi association or DHCP.
	const unsigned kickMs = m_bNetIsWifi ? 250U : 20U;
	for (unsigned ms = 0U; ms < kickMs; ++ms)
	{
		m_Scheduler.Yield ();
		if (m_pNet->IsRunning ())
		{
			break;
		}
		CTimer::SimpleMsDelay (1);
	}
	PollNet ();
#endif
}

void CKernel::PollNetBudget (unsigned nMaxYields, unsigned nCapMicros)
{
	if (m_pNet == 0 || nMaxYields == 0U)
	{
		return;
	}
	const uint64_t t0 = Q2Kernel_GetMicros ();
	for (unsigned i = 0U; i < nMaxYields; ++i)
	{
		m_Scheduler.Yield ();
		if (nCapMicros > 0U && (Q2Kernel_GetMicros () - t0) >= (uint64_t) nCapMicros)
		{
			break;
		}
	}
	if (!m_bNetLinkLogged && m_pNet->IsRunning ())
	{
		CString ipStr;
		m_pNet->GetConfig ()->GetIPAddress ()->Format (&ipStr);
		m_bNetLinkLogged = TRUE;
		m_Logger.Write (FromQ2, LogNotice, "Net: %s ready — IP %s",
				m_bNetIsWifi ? "Wi-Fi" : "Ethernet",
				(const char *) ipStr);
	}
}

void CKernel::PollNet (void)
{
	if (m_pNet == 0)
	{
		return;
	}
	// Circle's Plan 9 Wi-Fi compat layer (p9proc.cpp:97-114) calls Yield() on
	// every qlock()/qunlock(), so BCM43455/43456 ether4330.c needs ~18+ Yield()
	// round-trips to advance SDIO RX/TX & SDPCM credit updates alongside CNetTask.
	if (m_bNetIsWifi)
	{
		PollNetBudget (24U, 600U);
	}
	else
	{
		PollNetBudget (2U, 200U);
	}
}

int CKernel::GetNetStatus (char *pBuf, size_t nLen) const
{
	if (pBuf == 0 || nLen == 0U)
	{
		return -1;
	}
	pBuf[0] = '\0';
	if (m_pNet == 0)
	{
		return -1;
	}
	const char *iface = m_bNetIsWifi ? "WiFi" : "Eth";
	if (m_pNet->IsRunning ())
	{
		CString ipStr;
		m_pNet->GetConfig ()->GetIPAddress ()->Format (&ipStr);
		snprintf (pBuf, nLen, "%s %s", iface, (const char *) ipStr);
		return 1;
	}
	snprintf (pBuf, nLen, "%s ...", iface);
	return 0;
}

boolean CKernel::Initialize (void)
{
	boolean bOK = TRUE;

	m_Serial.Initialize (115200);

	if (bOK) { bOK = m_Interrupt.Initialize (); }
	if (bOK) { bOK = m_Timer.Initialize (); }
	if (bOK)
	{
		m_pFrameBuffer = new CBcmFrameBuffer (m_Options.GetWidth (), m_Options.GetHeight (), 32, 0, 0, 0,
#if RASPPI <= 4
						      TRUE
#else
						      FALSE
#endif
						     );
		bOK = (m_pFrameBuffer != 0) && m_pFrameBuffer->Initialize ();
	}
	if (bOK)
	{
		m_nNativeWidth  = m_pFrameBuffer->GetWidth ();
		m_nNativeHeight = m_pFrameBuffer->GetHeight ();
		m_pFrameBuffer->SetVirtualOffset (0U, 0U);
		m_BootLog.SetFrameBuffer (m_pFrameBuffer);
		bOK = m_Logger.Initialize (&m_BootLog);
		if (bOK)
		{
			m_Logger.RegisterEventNotificationHandler (OnLoggerEvent);
			m_Logger.RegisterPanicHandler (OnLoggerPanic);
		}
	}
#ifndef QEMU_V3D_MOCK
	if (bOK)
	{
		m_bUsbReady = m_USBHCI.Initialize ();
	}
#endif
#ifdef QEMU_V3D_MOCK
	if (bOK)
	{
		m_DeviceNameService.AddDevice ("emmc1", &s_QemuRamDisk, TRUE);
	}
#else
	if (bOK)
	{
		if (!m_EMMC.Initialize ())
		{
			m_Logger.Write (FromQ2, LogWarning, "EMMC init failed (no SD card?)");
		}
	}
#endif

	return bOK;
}

TShutdownMode CKernel::Run (void)
{
	m_Logger.Write (FromQ2, LogNotice,
			"bm-quake2 (Yamagi Quake II bare metal) on %s | FB %ux%u (virt %u)",
			CMachineInfo::Get ()->GetMachineName (),
			(unsigned) m_pFrameBuffer->GetWidth (),
			(unsigned) m_pFrameBuffer->GetHeight (),
			(unsigned) m_pFrameBuffer->GetVirtHeight ());

	// 1. Mount SD card FatFs volume at "SD:"
	const FRESULT fr = f_mount (&m_FileSystem, "SD:", 1);
	if (fr == FR_OK)
	{
		Q2FatFs_SetMounted (1);
		m_Logger.Write (FromQ2, LogNotice, "SD card mounted at SD:");
		if (f_open (&s_DiagLogFile, "SD:/bm-quake2.log", FA_CREATE_ALWAYS | FA_WRITE) == FR_OK)
		{
			s_DiagLogOpen = true;
			AppendDiagLog ("bm-quake2 boot log started");
		}
	}
	else
	{
		Q2FatFs_SetMounted (0);
		m_Logger.Write (FromQ2, LogError,
				"Failed to mount SD card (FatFs error %u). Place baseq2/pak0.pak on SD:/baseq2/.",
				(unsigned) fr);
		return ShutdownHalt;
	}

	// Verify baseq2/pak0.pak is present before starting the engine so the user
	// gets a clear message instead of a generic Quake II fatal error.
	FILINFO pakInfo;
	if (f_stat ("SD:/baseq2/pak0.pak", &pakInfo) != FR_OK)
	{
		m_Logger.Write (FromQ2, LogError,
				"Missing SD:/baseq2/pak0.pak! Copy Quake II retail or shareware demo pak0.pak to /baseq2/ on the SD card.");
		return ShutdownHalt;
	}
	m_Logger.Write (FromQ2, LogNotice, "Found SD:/baseq2/pak0.pak (%u bytes)",
			(unsigned) pakInfo.fsize);

	FILINFO plInfo;
	if (f_stat ("SD:/baseq2/players/male/tris.md2", &plInfo) != FR_OK)
	{
		m_Logger.Write (FromQ2, LogNotice,
				"Note: SD:/baseq2/players/ not found (copy retail baseq2/players/ for multiplayer player models)");
	}

	// 2. Initialize networking (non-blocking Ethernet / Wi-Fi over Circle net stack)
	InitNetwork ();

	// 3. Initialize V3D GPU (or QEMU V3D 4.2 mock)
#ifdef QEMU_V3D_MOCK
	const boolean bWcOk = m_V3D.SelfTestWcPool ();
	m_Logger.Write (FromQ2, LogNotice, "QEMU WC MMU remap self-test: %s", bWcOk ? "PASS" : "FAIL");
	v3d_drm_shim_set_backend (&kMockBackend);
	m_Logger.Write (FromQ2, LogNotice, "QEMU_V3D_MOCK active (V3D 4.2.14 mock, %u BOs)",
			(unsigned) kMockMaxBos);
#else
	if (!m_V3D.Initialize ())
	{
		m_Logger.Write (FromQ2, LogError, "V3D hardware initialization FAILED");
		return ShutdownHalt;
	}
	const TV3DHardwareInfo &Hw = m_V3D.GetHardwareInfo ();
	u32 activeClockHz = Hw.nClockRateHz;
	if (Hw.nClockMaxHz > Hw.nClockRateHz)
	{
		const u32 setHz = m_V3D.SetClockRate (Hw.nClockMaxHz);
		if (setHz > 0U)
		{
			activeClockHz = setHz;
		}
	}
	v3d_drm_shim_bind_circle (&m_V3D);
	m_Logger.Write (FromQ2, LogNotice, "V3D %u.%u ready (%u MHz)",
			(unsigned) (Hw.nVer / 10U), (unsigned) (Hw.nVer % 10U),
			(unsigned) (activeClockHz / 1000000U));
#endif

	// 4. Configure Yamagi Quake II portable SD:/ filesystem and launch engine.
	//    Always pass bare-metal hardware invariants (GLES3 renderer, big VBO,
	//    r_clear, 48 kHz sound). Only seed user-editable video defaults
	//    (vid_fullscreen, r_mode, r_vsync) on first boot when config.cfg does
	//    not exist yet so user changes in SD:/baseq2/config.cfg persist!
	is_portable = true;
	Q_strlcpy (datadir, "SD:", sizeof (datadir));

	FILINFO cfgInfo;
	const bool hasConfig = (f_stat ("SD:/baseq2/config.cfg", &cfgInfo) == FR_OK);
	m_Logger.Write (FromQ2, LogNotice, "%s",
			hasConfig ? "Found SD:/baseq2/config.cfg (preserving user video settings)"
				  : "No SD:/baseq2/config.cfg yet (seeding first-boot defaults)");

	char arg0[]  = "bm-quake2";
	char aSet[]  = "+set";
	char kRend[] = "vid_renderer";
	char vRend[] = "gles3";
	char kVbo[]  = "gl3_usebigvbo";
	char vOne[]  = "1";
	char kClr[]  = "r_clear";
	char kSnd[]  = "s_initsound";
	char kKhz[]  = "s_khz";
	char vKhz[]  = "48";
	char kFs[]   = "vid_fullscreen";
	char kMode[] = "r_mode";
	char vAuto[] = "-2";
	char kVs[]   = "r_vsync";

	char *argv[32];
	int argc = 0;
	argv[argc++] = arg0;
	argv[argc++] = aSet; argv[argc++] = kRend; argv[argc++] = vRend;
	argv[argc++] = aSet; argv[argc++] = kVbo;  argv[argc++] = vOne;
	argv[argc++] = aSet; argv[argc++] = kClr;  argv[argc++] = vOne;
	argv[argc++] = aSet; argv[argc++] = kSnd;  argv[argc++] = vOne;
	argv[argc++] = aSet; argv[argc++] = kKhz;  argv[argc++] = vKhz;
	if (!hasConfig)
	{
		argv[argc++] = aSet; argv[argc++] = kFs;   argv[argc++] = vOne;
		argv[argc++] = aSet; argv[argc++] = kMode; argv[argc++] = vAuto;
		argv[argc++] = aSet; argv[argc++] = kVs;   argv[argc++] = vOne;
	}

	m_Logger.Write (FromQ2, LogNotice, "Launching Yamagi Quake II (ref_gles3)...");
	m_BootLog.ShowLoadingScreen ("BM-QUAKE2", "Loading Quake II...");
	m_BootLog.SetScreenActive (FALSE);
	Qcommon_Init (argc, argv);

	return m_bShutdownRequested ? ShutdownHalt : ShutdownHalt;
}

// =========================================================================
// Bridge accessors for C/C++ Quake II backend modules
// =========================================================================

CBcmFrameBuffer *Q2Kernel_GetFrameBuffer (void)
{
	return (s_pKernel != 0) ? s_pKernel->GetFrameBuffer () : 0;
}

CBcmFrameBuffer *Q2Kernel_ResizeFrameBuffer (unsigned width, unsigned height)
{
	return (s_pKernel != 0) ? s_pKernel->ResizeFrameBuffer (width, height) : 0;
}

void Q2Kernel_GetNativeResolution (int *width, int *height)
{
	if (s_pKernel == 0)
	{
		return;
	}
	if (width != 0)
	{
		*width = (int) s_pKernel->GetNativeWidth ();
	}
	if (height != 0)
	{
		*height = (int) s_pKernel->GetNativeHeight ();
	}
}

CV3DDevice *Q2Kernel_GetV3D (void)
{
	return (s_pKernel != 0) ? s_pKernel->GetV3D () : 0;
}

CCPUThrottle *Q2Kernel_GetCPUThrottle (void)
{
	return (s_pKernel != 0) ? s_pKernel->GetCPUThrottle () : 0;
}

CInterruptSystem *Q2Kernel_GetInterrupt (void)
{
	return (s_pKernel != 0) ? s_pKernel->GetInterrupt () : 0;
}

CNetSubSystem *Q2Kernel_GetNet (void)
{
	return (s_pKernel != 0) ? s_pKernel->GetNet () : 0;
}

extern "C" uint64_t Q2Kernel_GetMicros (void)
{
#ifdef QEMU_V3D_MOCK
	const uint64_t t = CTimer::GetClockTicks64 ();
	if (t != 0ULL)
	{
		return t;
	}
	uint64_t cnt = 0ULL;
	__asm__ volatile ("mrs %0, cntpct_el0" : "=r" (cnt));
	return cnt / 62ULL;
#else
	return CTimer::GetClockTicks64 ();
#endif
}

extern "C" void Q2Kernel_SleepMicros (uint32_t us)
{
	CTimer::SimpleusDelay (us);
}

extern "C" void Q2Kernel_PollUSB (void)
{
	if (s_pKernel != 0)
	{
		s_pKernel->PollUSB ();
	}
}

extern "C" void Q2Kernel_PollNet (void)
{
	if (s_pKernel != 0)
	{
		s_pKernel->PollNet ();
	}
}

extern "C" void Q2Kernel_PollNetBudget (unsigned maxYields, unsigned capMicros)
{
	if (s_pKernel != 0)
	{
		s_pKernel->PollNetBudget (maxYields, capMicros);
	}
}

extern "C" int Q2Kernel_GetNetStatus (char *buf, size_t len)
{
	if (s_pKernel == 0)
	{
		if (buf != 0 && len > 0U)
		{
			buf[0] = '\0';
		}
		return -1;
	}
	return s_pKernel->GetNetStatus (buf, len);
}

extern "C" int Q2Kernel_IsNetWifi (void)
{
	return (s_pKernel != 0 && s_pKernel->IsNetWifi ()) ? 1 : 0;
}

extern "C" void Q2Kernel_SetBootScreenActive (int active)
{
	if (s_pKernel != 0 && s_pKernel->GetBootLog () != 0)
	{
		s_pKernel->GetBootLog ()->SetScreenActive (active ? TRUE : FALSE);
	}
}

extern "C" void Q2Kernel_LogLine (const char *text)
{
	if (text == 0 || text[0] == '\0')
	{
		return;
	}
	if (s_pKernel != 0 && s_pKernel->GetBootLog () != 0)
	{
		s_pKernel->GetBootLog ()->Write (text, strlen (text));
	}
}

extern "C" void Q2Kernel_PanicHalt (const char *msg)
{
	snprintf (s_LastPanic, sizeof (s_LastPanic), "Sys_Error: %s", msg ? msg : "fatal error");
	AppendDiagLog (s_LastPanic);
	if (s_pKernel != 0 && s_pKernel->GetBootLog () != 0)
	{
		s_pKernel->GetBootLog ()->RevealFatalBanner ("BM-QUAKE2 SYS_ERROR", s_LastPanic);
	}
	if (CLogger::Get () != 0)
	{
		CLogger::Get ()->Write (FromQ2, LogPanic, "%s", msg ? msg : "fatal error");
	}
}

extern "C" const char *Q2Kernel_GetLastError (void)
{
	return s_LastError;
}

extern "C" void Q2Kernel_RequestShutdown (void)
{
	Q2Sound_Shutdown ();
	if (s_pKernel != 0 && s_pKernel->GetBootLog () != 0)
	{
		s_pKernel->GetBootLog ()->RevealFatalBanner (
			"BM-QUAKE2 SHUTDOWN",
			"SD card synced safely. Powering off Raspberry Pi...");
	}
	Q2FatFs_SyncAll ();
	if (s_DiagLogOpen)
	{
		AppendDiagLog ("Clean shutdown requested (power off)");
		f_sync (&s_DiagLogFile);
		f_close (&s_DiagLogFile);
		s_DiagLogOpen = false;
	}
	f_mount (0, "SD:", 0);
	Q2FatFs_SetMounted (0);
	if (s_pKernel != 0)
	{
		s_pKernel->RequestShutdown ();
	}

	CTimer::SimpleMsDelay (350);

#ifndef QEMU_V3D_MOCK
#if RASPPI >= 5
	poweroff ();
#else
	// BCM2711 firmware power-off sequence (matches Linux bcm2835_power_off):
	// set partition 63 (0x555) in PM_RSTS and trigger a watchdog full reset so
	// the Pi 4 / Pi 400 bootloader EEPROM enters clean power-off / halt state.
	PeripheralEntry ();
	uint32_t rsts = read32 (ARM_PM_RSTS);
	rsts &= (uint32_t) ARM_PM_RSTS_PART_CLEAR;
	rsts |= (uint32_t) ARM_PM_PASSWD | 0x00000555U;
	write32 (ARM_PM_RSTS, rsts);
	write32 (ARM_PM_WDOG, (uint32_t) ARM_PM_PASSWD | 10U);
	write32 (ARM_PM_RSTC, (uint32_t) ARM_PM_PASSWD | (uint32_t) ARM_PM_RSTC_REBOOT);
	for (;;)
	{
		__asm__ volatile ("wfe");
	}
#endif
#endif
}

extern "C" void Q2Kernel_RequestReboot (void)
{
	Q2Sound_Shutdown ();
	Q2FatFs_SyncAll ();
	if (s_DiagLogOpen)
	{
		AppendDiagLog ("Safe reboot requested (Ctrl+Alt+Del)");
		f_sync (&s_DiagLogFile);
		f_close (&s_DiagLogFile);
		s_DiagLogOpen = false;
	}
	f_mount (0, "SD:", 0);
	Q2FatFs_SetMounted (0);
	reboot ();
}
