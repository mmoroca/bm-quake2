//
// kernel.h
//
// Circle bare-metal kernel for bm-quake2 (Yamagi Quake II over circle-v3d).
//
#ifndef BM_QUAKE2_KERNEL_H
#define BM_QUAKE2_KERNEL_H

#include <circle/actled.h>
#include <circle/bcmframebuffer.h>
#include <circle/chargenerator.h>
#include <circle/cputhrottle.h>
#include <circle/device.h>
#include <circle/devicenameservice.h>
#include <circle/exceptionhandler.h>
#include <circle/interrupt.h>
#include <circle/koptions.h>
#include <circle/logger.h>
#include <circle/net/netsubsystem.h>
#include <circle/sched/scheduler.h>
#include <circle/serial.h>
#include <circle/timer.h>
#include <circle/types.h>
#include <circle/usb/usbhcidevice.h>
#include <SDCard/emmc.h>
#include <fatfs/ff.h>
#include <wlan/bcm4343.h>
#include <wlan/hostap/wpa_supplicant/wpasupplicant.h>
#include <v3d/v3d_device.h>

enum TShutdownMode
{
	ShutdownNone,
	ShutdownHalt,
	ShutdownReboot
};

// Tees early boot logs to UART and (until GLES3 takes over) directly onto the
// framebuffer on a pure black background so errors are visible without a TTL cable.
class CTeeBootLogDevice : public CDevice
{
public:
	CTeeBootLogDevice (CDevice *pSerial, CBcmFrameBuffer *pFB);
	void SetFrameBuffer (CBcmFrameBuffer *pFB);
	void SetScreenActive (boolean bActive);
	// Reveal a fatal error directly on ALL framebuffer pages (no IRQ/mailbox needed).
	void RevealFatalBanner (const char *pTitle, const char *pDetail);
	// Clear framebuffer to black and show a clean centered loading status screen.
	void ShowLoadingScreen (const char *pTitle, const char *pSubtitle);
	int Write (const void *pBuffer, size_t nCount) override;

private:
	void PutCharOnFB (char ch);
	void DrawStrOnPage (uint8_t *pPage, uint32_t w, uint32_t h, uint32_t pitch,
			    uint32_t bpp, uint32_t x0, uint32_t y0, const char *pText,
			    uint32_t fgBgra, uint32_t bgBgra);

	CDevice         *m_pSerial;
	CBcmFrameBuffer *m_pFB;
	CCharGenerator   m_Font;
	boolean          m_bScreenActive;
	uint32_t         m_nCol;
	uint32_t         m_nRow;
};

class CKernel
{
public:
	CKernel (void);
	~CKernel (void);

	boolean Initialize (void);
	TShutdownMode Run (void);

	CBcmFrameBuffer  *GetFrameBuffer (void) { return m_pFrameBuffer; }
	CBcmFrameBuffer  *ResizeFrameBuffer (unsigned nWidth, unsigned nHeight);
	unsigned          GetNativeWidth (void) const  { return m_nNativeWidth; }
	unsigned          GetNativeHeight (void) const { return m_nNativeHeight; }
	CV3DDevice       *GetV3D (void)         { return &m_V3D; }
	CCPUThrottle     *GetCPUThrottle (void) { return &m_CPUThrottle; }
	CInterruptSystem *GetInterrupt (void)   { return &m_Interrupt; }
	CTimer           *GetTimer (void)       { return &m_Timer; }
	CTeeBootLogDevice *GetBootLog (void)   { return &m_BootLog; }
	CNetSubSystem    *GetNet (void)         { return m_pNet; }
	boolean           IsNetWifi (void) const { return m_bNetIsWifi; }
	void             PollUSB (void);
	void             PollNet (void);
	void             PollNetBudget (unsigned nMaxYields, unsigned nCapMicros);
	int              GetNetStatus (char *pBuf, size_t nLen) const;
	void             RequestShutdown (void) { m_bShutdownRequested = TRUE; }

private:
	void             InitNetwork (void);

	CActLED            m_ActLED;
	CKernelOptions     m_Options;
	CDeviceNameService m_DeviceNameService;
	CSerialDevice      m_Serial;
	CExceptionHandler  m_ExceptionHandler;
	CInterruptSystem   m_Interrupt;
	CTimer             m_Timer;
	CBcmFrameBuffer   *m_pFrameBuffer;
	unsigned           m_nNativeWidth;
	unsigned           m_nNativeHeight;
	CTeeBootLogDevice  m_BootLog;
	CLogger            m_Logger;
	CScheduler         m_Scheduler;
	CCPUThrottle       m_CPUThrottle;
	CUSBHCIDevice      m_USBHCI;
	CEMMCDevice        m_EMMC;
	FATFS              m_FileSystem;
	CBcm4343Device    *m_pWLAN;
	CNetSubSystem     *m_pNet;
	CWPASupplicant    *m_pWPASupplicant;
	CV3DDevice         m_V3D;
	boolean            m_bUsbReady;
	boolean            m_bNetIsWifi;
	boolean            m_bNetLinkLogged;
	boolean            m_bShutdownRequested;
};

#endif // BM_QUAKE2_KERNEL_H
