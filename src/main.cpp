//
// main.cpp
//
// Bare-metal entry point for bm-quake2 on Raspberry Pi 4 / Pi 400 / Pi 5.
//
#include "kernel.h"
#include <circle/memorymap.h>
#include <circle/startup.h>

static_assert (KERNEL_MAX_SIZE >= 0x5000000U,
	       "bm-quake2 requires KERNEL_MAX_SIZE >= 0x5000000 (80 MiB) in Circle Config2.mk");

int main (void)
{
	CKernel Kernel;
	if (!Kernel.Initialize ())
	{
		halt ();
		return EXIT_HALT;
	}

	TShutdownMode ShutdownMode = Kernel.Run ();

	switch (ShutdownMode)
	{
	case ShutdownReboot:
		reboot ();
		return EXIT_REBOOT;

	case ShutdownHalt:
	default:
		halt ();
		return EXIT_HALT;
	}
}
