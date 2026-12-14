//
// q2_sound_circle.cpp
//
// Phase 3 bare-metal Circle audio backend for Yamagi Quake II.
// Implements the 9 SDL2 audio primitives expected by upstream
// third_party/yquake2/src/client/sound/sdl.c, driving Circle's hardware DMA
// CHDMISoundBaseDevice (default HDMI0/HDMI1 on Pi 4 / Pi 400 / Pi 5) or
// CPWMSoundBaseDevice (3.5mm jack on Pi 4 via cmdline.txt sounddev=sndpwm).
//
#include "q2_circle_bridge.h"
#include "sdl_audio_shim/SDL2/SDL.h"

#include <circle/interrupt.h>
#include <circle/koptions.h>
#include <circle/logger.h>
#include <circle/sound/hdmisoundbasedevice.h>
#if RASPPI <= 4
#include <circle/sound/pwmsoundbasedevice.h>
#endif
#include <circle/sound/soundbasedevice.h>
#include <circle/spinlock.h>
#include <circle/timer.h>

#include <stdint.h>
#include <string.h>

namespace {

static const char FromSnd[] = "q2-snd";

static bool              s_SdlAudioInited = false;
static CSoundBaseDevice *s_pSound         = 0;
static SDL_AudioCallback s_Callback       = 0;
static void             *s_UserData       = 0;
static unsigned          s_SampleRate     = 48000U;
static unsigned          s_Channels       = 2U;
static unsigned          s_FrameBytes     = 4U;
static volatile uint32_t s_Paused         = 1U;
static volatile uint32_t s_Started        = 0U;
static volatile uint32_t s_ShuttingDown   = 0U;
static const char       *s_DriverName     = "circle-hdmi";
static char              s_LastError[128] = { 0 };

// IRQ-level spinlock matching SDL_LockAudio()/SDL_UnlockAudio() semantics so
// DMA NeedData IRQ never runs while yquake2's SDL_Update() mixes into sound.buffer.
static CSpinLock         s_AudioLock (IRQ_LEVEL);

static void SetSdlError (const char *msg)
{
	if (msg == 0)
	{
		s_LastError[0] = '\0';
		return;
	}
	strncpy (s_LastError, msg, sizeof (s_LastError) - 1U);
	s_LastError[sizeof (s_LastError) - 1U] = '\0';
}

static void StopAndDeleteSound (void)
{
	__atomic_store_n (&s_ShuttingDown, 1U, __ATOMIC_RELEASE);
	__atomic_store_n (&s_Paused, 1U, __ATOMIC_RELEASE);

	if (s_pSound != 0)
	{
		if (s_pSound->IsActive ())
		{
			s_pSound->Cancel ();
			const uint64_t t0 = CTimer::GetClockTicks64 ();
			while (s_pSound->IsActive () &&
			       (CTimer::GetClockTicks64 () - t0) < 250000ULL)
			{
				CTimer::SimpleusDelay (1000U);
			}
		}
		delete s_pSound;
		s_pSound = 0;
	}

	s_Callback = 0;
	s_UserData = 0;
	__atomic_store_n (&s_Started, 0U, __ATOMIC_RELEASE);
	__atomic_store_n (&s_ShuttingDown, 0U, __ATOMIC_RELEASE);
}

// Invoked from Circle DMA IRQ context whenever the hardware output queue drops
// below its half-full threshold (CSoundBaseDevice::m_SpinLock is already released).
static void OnSoundNeedData (void *pParam)
{
	(void) pParam;

	if (__atomic_load_n (&s_ShuttingDown, __ATOMIC_ACQUIRE) != 0U || s_pSound == 0)
	{
		return;
	}

	const unsigned queueFrames = s_pSound->GetQueueSizeFrames ();
	const unsigned availFrames = s_pSound->GetQueueFramesAvail ();
	if (queueFrames <= availFrames + 16U)
	{
		return;
	}

	unsigned freeFrames = queueFrames - availFrames;
	// Leave a small safety margin so ring write never touches read pointer
	if (freeFrames > 32U)
	{
		freeFrames -= 32U;
	}

	// Pull in stack-allocated 512-frame chunks (2048 B at 16-bit stereo, zero heap allocs)
	static constexpr unsigned kMaxChunkBytes = 2048U;
	uint8_t buf[kMaxChunkBytes];
	const unsigned maxChunkFrames = kMaxChunkBytes / s_FrameBytes;

	unsigned remaining = freeFrames;
	// Cap work per IRQ callback to avoid starving other interrupts
	if (remaining > 2048U)
	{
		remaining = 2048U;
	}

	while (remaining > 0U)
	{
		const unsigned nFrames = (remaining > maxChunkFrames) ? maxChunkFrames : remaining;
		const unsigned nBytes  = nFrames * s_FrameBytes;

		if (__atomic_load_n (&s_Paused, __ATOMIC_ACQUIRE) == 0U && s_Callback != 0)
		{
			s_Callback (s_UserData, buf, (int) nBytes);
		}
		else
		{
			memset (buf, 0, nBytes);
		}

		const int written = s_pSound->Write (buf, nBytes);
		if (written <= 0)
		{
			break;
		}
		remaining -= nFrames;
	}
}

} // namespace

// =========================================================================
// Kernel shutdown hook
// =========================================================================

extern "C" void Q2Sound_Shutdown (void)
{
	StopAndDeleteSound ();
}

// =========================================================================
// Minimal SDL2 audio API for upstream third_party/yquake2/src/client/sound/sdl.c
// =========================================================================

extern "C" int SDL_Init (Uint32 flags)
{
	if ((flags & SDL_INIT_AUDIO) != 0U)
	{
		s_SdlAudioInited = true;
	}
	return 0;
}

extern "C" Uint32 SDL_WasInit (Uint32 flags)
{
	if ((flags & SDL_INIT_AUDIO) != 0U && s_SdlAudioInited)
	{
		return SDL_INIT_AUDIO;
	}
	return 0U;
}

extern "C" void SDL_QuitSubSystem (Uint32 flags)
{
	if ((flags & SDL_INIT_AUDIO) != 0U)
	{
		StopAndDeleteSound ();
		s_SdlAudioInited = false;
	}
}

extern "C" const char *SDL_GetError (void)
{
	return s_LastError;
}

extern "C" const char *SDL_GetCurrentAudioDriver (void)
{
	return s_DriverName;
}

extern "C" int SDL_OpenAudio (SDL_AudioSpec *desired, SDL_AudioSpec *obtained)
{
#ifdef QEMU_V3D_MOCK
	(void) desired;
	(void) obtained;
	SetSdlError ("Audio disabled under QEMU_V3D_MOCK");
	return -1;
#else
	if (desired == 0 || desired->callback == 0)
	{
		SetSdlError ("Invalid SDL_AudioSpec");
		return -1;
	}

	CInterruptSystem *pInterrupt = Q2Kernel_GetInterrupt ();
	if (pInterrupt == 0)
	{
		SetSdlError ("No Circle interrupt system");
		return -1;
	}

	StopAndDeleteSound ();

	unsigned freq = (desired->freq > 0) ? (unsigned) desired->freq : 48000U;
	// HDMI TVs/monitors reliably support 44100 and 48000 Hz; clamp legacy low rates up.
	if (freq < 22050U)
	{
		freq = 44100U;
	}
	const unsigned channels = (desired->channels == 1U) ? 1U : 2U;
	const TSoundFormat fmt  = (desired->format == AUDIO_U8) ? SoundFormatUnsigned8 : SoundFormatSigned16;
	const unsigned sampleBytes = (fmt == SoundFormatUnsigned8) ? 1U : 2U;

	const char *soundDev = 0;
	unsigned soundOpt    = 0U;
	if (CKernelOptions::Get () != 0)
	{
		soundDev = CKernelOptions::Get ()->GetSoundDevice ();
		soundOpt = CKernelOptions::Get ()->GetSoundOption ();
	}

	CSoundBaseDevice *pDev = 0;
#if RASPPI <= 4
	if (soundDev != 0 && strcmp (soundDev, "sndpwm") == 0)
	{
		s_DriverName = "circle-pwm";
		pDev = new CPWMSoundBaseDevice (pInterrupt, freq, 2048U);
	}
	else
#else
	(void) soundDev;
#endif
	{
		const unsigned hdmiPort = (soundOpt == 1U) ? 1U : 0U;
		s_DriverName = (hdmiPort == 1U) ? "circle-hdmi1" : "circle-hdmi0";
		// HDMI chunk size must be a multiple of 384 words (192 stereo frames).
		// 384 * 4 = 1536 words = 768 stereo frames (~16 ms @ 48 kHz).
		pDev = new CHDMISoundBaseDevice (pInterrupt, freq, 384U * 4U, hdmiPort);
	}

	if (pDev == 0)
	{
		SetSdlError ("Out of memory allocating Circle sound device");
		return -1;
	}

	pDev->SetWriteFormat (fmt, channels);
	if (!pDev->AllocateQueue (120U))
	{
		delete pDev;
		SetSdlError ("Circle sound AllocateQueue(120ms) failed");
		return -1;
	}

	s_pSound     = pDev;
	s_Callback   = desired->callback;
	s_UserData   = desired->userdata;
	s_SampleRate = freq;
	s_Channels   = channels;
	s_FrameBytes = channels * sampleBytes;
	__atomic_store_n (&s_Paused, 1U, __ATOMIC_RELEASE);
	__atomic_store_n (&s_Started, 0U, __ATOMIC_RELEASE);

	// Pre-fill 60 ms of silence before arming DMA so startup is click-free
	uint8_t zeroBuf[2048];
	memset (zeroBuf, (fmt == SoundFormatUnsigned8) ? 0x80 : 0x00, sizeof (zeroBuf));
	unsigned prefillBytes = (freq * 60U / 1000U) * s_FrameBytes;
	while (prefillBytes > 0U)
	{
		const unsigned chunk = (prefillBytes > sizeof (zeroBuf)) ? (unsigned) sizeof (zeroBuf) : prefillBytes;
		const int w = s_pSound->Write (zeroBuf, chunk);
		if (w <= 0)
		{
			break;
		}
		prefillBytes -= (unsigned) w;
	}

	s_pSound->RegisterNeedDataCallback (OnSoundNeedData, 0);

	desired->freq     = (int) freq;
	desired->channels = (Uint8) channels;
	desired->format   = (fmt == SoundFormatUnsigned8) ? AUDIO_U8 : AUDIO_S16SYS;
	desired->silence  = (fmt == SoundFormatUnsigned8) ? 0x80U : 0U;
	desired->size     = (Uint32) desired->samples * (Uint32) s_FrameBytes;

	if (obtained != 0)
	{
		*obtained = *desired;
	}

	if (CLogger::Get () != 0)
	{
		CLogger::Get ()->Write (FromSnd, LogNotice,
			"Circle audio ready: %s %u Hz %u ch %u-bit (120 ms DMA queue)",
			s_DriverName, freq, channels, sampleBytes * 8U);
	}

	return 0;
#endif
}

extern "C" void SDL_PauseAudio (int pause_on)
{
	__atomic_store_n (&s_Paused, pause_on ? 1U : 0U, __ATOMIC_RELEASE);

	if (!pause_on && s_pSound != 0 &&
	    __atomic_load_n (&s_Started, __ATOMIC_ACQUIRE) == 0U)
	{
		if (s_pSound->Start ())
		{
			__atomic_store_n (&s_Started, 1U, __ATOMIC_RELEASE);
		}
		else
		{
			SetSdlError ("Circle sound Start() failed (no HDMI audio sink?)");
			if (CLogger::Get () != 0)
			{
				CLogger::Get ()->Write (FromSnd, LogWarning,
					"Circle audio %s Start() failed (no HDMI audio sink?)", s_DriverName);
			}
			StopAndDeleteSound ();
		}
	}
}

extern "C" void SDL_LockAudio (void)
{
	s_AudioLock.Acquire ();
}

extern "C" void SDL_UnlockAudio (void)
{
	s_AudioLock.Release ();
}

extern "C" void SDL_CloseAudio (void)
{
	StopAndDeleteSound ();
}
