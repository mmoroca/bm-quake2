//
// q2_input_circle.cpp
//
// Phase 2 bare-metal Circle input backend for Yamagi Quake II.
// Provides full hot-plug USB keyboard (CUSBKeyboardDevice, ukbd1..2),
// FPS USB mouse (CMouseDevice, mouse1..4), and USB gamepad
// (CUSBGamePadDevice, upad1) support with lock-free IRQ->task queues,
// console/menu key autorepeat, keyboard LED sync in task context,
// F11 VSync toggle, F12 HUD toggle, and Ctrl+Alt+Del safe reboot.
//
#include "q2_circle_bridge.h"

#include <circle/devicenameservice.h>
#include <circle/input/mouse.h>
#include <circle/koptions.h>
#include <circle/usb/usbgamepad.h>
#include <circle/usb/usbkeyboard.h>

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern "C" {
#include "client/header/client.h"
#include "client/header/keyboard.h"
#include "client/input/header/input.h"
void CL_WriteConfiguration (void);
void Key_ClearTyping (void);
}

int              sys_frame_time          = 0;
qboolean         show_gamepad            = false;
qboolean         show_haptic             = false;
qboolean         show_gyro               = false;
qboolean         joy_altselector_pressed = false;
gamepad_labels_t joy_current_lbls        = LBL_SDL;
qboolean         japanese_confirm        = false;

cvar_t *freelook   = NULL;
cvar_t *lookstrafe = NULL;
cvar_t *m_forward  = NULL;
cvar_t *m_pitch    = NULL;
cvar_t *m_side     = NULL;
cvar_t *m_yaw      = NULL;
cvar_t *joy_layout = NULL;
cvar_t *gyro_mode  = NULL;

namespace {

// =========================================================================
// Engine input cvars owned by this backend
// =========================================================================
static cvar_t *s_Sensitivity          = NULL;
static cvar_t *s_MFilter              = NULL;
static cvar_t *s_ExponentialSpeedup   = NULL;
static cvar_t *s_JoySensitivity       = NULL;
static cvar_t *s_JoyYawSpeed          = NULL;
static cvar_t *s_JoyPitchSpeed        = NULL;
static cvar_t *s_JoyForwardSens       = NULL;
static cvar_t *s_JoySideSens          = NULL;
static cvar_t *s_JoyLeftDeadzone      = NULL;
static cvar_t *s_JoyRightDeadzone     = NULL;

static bool s_MLooking = false;

// =========================================================================
// Lock-free SPSC event queue (USB IRQ producers -> task-level IN_Update)
// =========================================================================
struct TKeyQueueEvent
{
	int      q2key;
	int      ascii;
	qboolean down;
	qboolean special;
};

constexpr unsigned KEY_QUEUE_CAP = 128U;
static TKeyQueueEvent    s_KeyQueue[KEY_QUEUE_CAP];
static volatile unsigned s_KeyHead = 0U;
static volatile unsigned s_KeyTail = 0U;

static volatile uint32_t s_PendingToggleHud   = 0U;
static volatile uint32_t s_PendingToggleVsync = 0U;
static volatile uint32_t s_PendingSafeReboot  = 0U;

static void PushKeyEvent (int q2key, int ascii, qboolean down, qboolean special)
{
	const unsigned head = __atomic_load_n (&s_KeyHead, __ATOMIC_RELAXED);
	const unsigned next = (head + 1U) & (KEY_QUEUE_CAP - 1U);
	const unsigned tail = __atomic_load_n (&s_KeyTail, __ATOMIC_ACQUIRE);
	if (next == tail)
	{
		return;
	}
	s_KeyQueue[head].q2key   = q2key;
	s_KeyQueue[head].ascii   = ascii;
	s_KeyQueue[head].down    = down;
	s_KeyQueue[head].special = special;
	__atomic_store_n (&s_KeyHead, next, __ATOMIC_RELEASE);
}

// =========================================================================
// Keyboard state (supports up to 2 USB keyboards, e.g. combo receivers)
// =========================================================================
constexpr unsigned MAX_KBDS = 2U;

struct TKbdSlot
{
	CUSBKeyboardDevice *pDevice;
	uint8_t             prevMods;
	uint8_t             prevKeys[6];
};

static TKbdSlot s_Kbds[MAX_KBDS];
static bool     s_SpanishKeymap = false;
static bool     s_CapsLockOn    = false;
static bool     s_NumLockOn     = true;
static bool     s_ScrollLockOn  = false;
static bool     s_LedsDirty     = false;

// Task-level key autorepeat for console/menu navigation
static int      s_RepeatKey       = 0;
static int      s_RepeatAscii     = 0;
static qboolean s_RepeatSpecial   = false;
static int      s_RepeatNextMs    = 0;

static void ToggleLockKey (uint8_t hid)
{
	if (hid == 0x39U)
	{
		s_CapsLockOn = !s_CapsLockOn;
		s_LedsDirty  = true;
	}
	else if (hid == 0x53U)
	{
		s_NumLockOn = !s_NumLockOn;
		s_LedsDirty = true;
	}
	else if (hid == 0x47U)
	{
		s_ScrollLockOn = !s_ScrollLockOn;
		s_LedsDirty    = true;
	}
}

static int MapHidToQ2Key (uint8_t hid, uint8_t mods, int *outAscii, qboolean *outSpecial)
{
	const bool shift = (mods & (LSHIFT | RSHIFT)) != 0U;
	const bool upper = shift ^ s_CapsLockOn;
	*outAscii   = 0;
	*outSpecial = false;

	if (hid >= 0x04U && hid <= 0x1DU)
	{
		const int ch = 'a' + (int) (hid - 0x04U);
		*outAscii = upper ? (ch - 'a' + 'A') : ch;
		return ch;
	}
	if (hid >= 0x1EU && hid <= 0x26U)
	{
		static const char shiftedUs[] = "!@#$%^&*(";
		static const char shiftedEs[] = "!\"#$%&/()";
		const int idx = (int) (hid - 0x1EU);
		*outAscii = shift ? (int) (s_SpanishKeymap ? shiftedEs[idx] : shiftedUs[idx]) : ('1' + idx);
		return '1' + idx;
	}

	switch (hid)
	{
	case 0x27U: *outAscii = shift ? (s_SpanishKeymap ? '=' : ')') : '0'; return '0';
	case 0x28U: *outSpecial = true; return K_ENTER;
	case 0x29U: *outSpecial = true; return K_ESCAPE;
	case 0x2AU: *outSpecial = true; return K_BACKSPACE;
	case 0x2BU: *outSpecial = true; return K_TAB;
	case 0x2CU: *outAscii = ' '; return K_SPACE;
	case 0x2DU:
		if (s_SpanishKeymap) { *outAscii = shift ? '?' : '\''; return '\''; }
		*outAscii = shift ? '_' : '-'; return '-';
	case 0x2EU:
		if (s_SpanishKeymap) { *outAscii = 0; *outSpecial = true; return K_SC_EQUALS; }
		*outAscii = shift ? '+' : '='; return '=';
	case 0x2FU:
		if (s_SpanishKeymap) { *outAscii = shift ? '^' : '`'; return '['; }
		*outAscii = shift ? '{' : '['; return '[';
	case 0x30U:
		if (s_SpanishKeymap) { *outAscii = shift ? '*' : '+'; return '+'; }
		*outAscii = shift ? '}' : ']'; return ']';
	case 0x31U: *outAscii = shift ? '|' : '\\'; return '\\';
	case 0x32U: *outAscii = shift ? '~' : '#'; return '#';
	case 0x33U: *outAscii = shift ? ':' : ';'; return ';';
	case 0x34U: *outAscii = shift ? '"' : '\''; return '\'';
	case 0x35U:
		// Key beneath Esc / left of '1' (physical HID 0x35, layout-independent).
		// Yamagi Quake II toggles the console on K_CONSOLE with special=true.
		*outSpecial = true;
		return K_CONSOLE;
	case 0x36U:
		if (s_SpanishKeymap) { *outAscii = shift ? ';' : ','; return ','; }
		*outAscii = shift ? '<' : ','; return ',';
	case 0x37U:
		if (s_SpanishKeymap) { *outAscii = shift ? ':' : '.'; return '.'; }
		*outAscii = shift ? '>' : '.'; return '.';
	case 0x38U:
		if (s_SpanishKeymap) { *outAscii = shift ? '_' : '-'; return '-'; }
		*outAscii = shift ? '?' : '/'; return '/';
	case 0x39U: *outSpecial = true; return K_CAPSLOCK;
	case 0x3AU: *outSpecial = true; return K_F1;
	case 0x3BU: *outSpecial = true; return K_F2;
	case 0x3CU: *outSpecial = true; return K_F3;
	case 0x3DU: *outSpecial = true; return K_F4;
	case 0x3EU: *outSpecial = true; return K_F5;
	case 0x3FU: *outSpecial = true; return K_F6;
	case 0x40U: *outSpecial = true; return K_F7;
	case 0x41U: *outSpecial = true; return K_F8;
	case 0x42U: *outSpecial = true; return K_F9;
	case 0x43U: *outSpecial = true; return K_F10;
	case 0x44U: *outSpecial = true; return K_F11;
	case 0x45U: *outSpecial = true; return K_F12;
	case 0x46U: *outSpecial = true; return K_PRINT;
	case 0x47U: *outSpecial = true; return K_SCROLLOCK;
	case 0x48U: *outSpecial = true; return K_PAUSE;
	case 0x49U: *outSpecial = true; return K_INS;
	case 0x4AU: *outSpecial = true; return K_HOME;
	case 0x4BU: *outSpecial = true; return K_PGUP;
	case 0x4CU: *outSpecial = true; return K_DEL;
	case 0x4DU: *outSpecial = true; return K_END;
	case 0x4EU: *outSpecial = true; return K_PGDN;
	case 0x4FU: *outSpecial = true; return K_RIGHTARROW;
	case 0x50U: *outSpecial = true; return K_LEFTARROW;
	case 0x51U: *outSpecial = true; return K_DOWNARROW;
	case 0x52U: *outSpecial = true; return K_UPARROW;
	case 0x53U: *outSpecial = true; return K_KP_NUMLOCK;
	case 0x54U: *outAscii = '/'; return K_KP_SLASH;
	case 0x55U: *outAscii = '*'; return K_KP_STAR;
	case 0x56U: *outAscii = '-'; return K_KP_MINUS;
	case 0x57U: *outAscii = '+'; return K_KP_PLUS;
	case 0x58U: *outSpecial = true; return K_KP_ENTER;
	case 0x59U: *outAscii = s_NumLockOn ? '1' : 0; *outSpecial = s_NumLockOn ? false : true; return K_KP_END;
	case 0x5AU: *outAscii = s_NumLockOn ? '2' : 0; *outSpecial = s_NumLockOn ? false : true; return K_KP_DOWNARROW;
	case 0x5BU: *outAscii = s_NumLockOn ? '3' : 0; *outSpecial = s_NumLockOn ? false : true; return K_KP_PGDN;
	case 0x5CU: *outAscii = s_NumLockOn ? '4' : 0; *outSpecial = s_NumLockOn ? false : true; return K_KP_LEFTARROW;
	case 0x5DU: *outAscii = s_NumLockOn ? '5' : 0; *outSpecial = s_NumLockOn ? false : true; return K_KP_5;
	case 0x5EU: *outAscii = s_NumLockOn ? '6' : 0; *outSpecial = s_NumLockOn ? false : true; return K_KP_RIGHTARROW;
	case 0x5FU: *outAscii = s_NumLockOn ? '7' : 0; *outSpecial = s_NumLockOn ? false : true; return K_KP_HOME;
	case 0x60U: *outAscii = s_NumLockOn ? '8' : 0; *outSpecial = s_NumLockOn ? false : true; return K_KP_UPARROW;
	case 0x61U: *outAscii = s_NumLockOn ? '9' : 0; *outSpecial = s_NumLockOn ? false : true; return K_KP_PGUP;
	case 0x62U: *outAscii = s_NumLockOn ? '0' : 0; *outSpecial = s_NumLockOn ? false : true; return K_KP_INS;
	case 0x63U: *outAscii = s_NumLockOn ? '.' : 0; *outSpecial = s_NumLockOn ? false : true; return K_KP_DEL;
	case 0x64U: *outAscii = shift ? '>' : '<'; return K_SC_NONUSBACKSLASH;
	case 0x65U: *outSpecial = true; return K_MENU;
	case 0x67U: *outAscii = '='; return K_KP_EQUALS;
	default:    return 0;
	}
}

static bool ContainsKey (const uint8_t keys[6], uint8_t code)
{
	for (int i = 0; i < 6; ++i)
	{
		if (keys[i] == code)
		{
			return true;
		}
	}
	return false;
}

static void OnKeyStatusRawEx (unsigned char ucModifiers, const unsigned char RawKeys[6], void *pArg)
{
	TKbdSlot *slot = (TKbdSlot *) pArg;
	if (slot == 0)
	{
		return;
	}

	// Modifier transitions (Ctrl / Shift / Alt / Super)
	struct TModMap { uint8_t mask; int key; };
	static const TModMap kMods[] = {
		{ LCTRL | RCTRL,   K_CTRL    },
		{ LSHIFT | RSHIFT, K_SHIFT   },
		{ ALT | ALTGR,     K_ALT     },
		{ LWIN | RWIN,     K_COMMAND }
	};
	for (unsigned i = 0U; i < 4U; ++i)
	{
		const bool wasDown = (slot->prevMods & kMods[i].mask) != 0U;
		const bool isDown  = (ucModifiers & kMods[i].mask) != 0U;
		if (wasDown != isDown)
		{
			PushKeyEvent (kMods[i].key, 0, isDown ? true : false, true);
		}
	}

	// Released keys
	for (int i = 0; i < 6; ++i)
	{
		const uint8_t code = slot->prevKeys[i];
		if (code != 0U && !ContainsKey (RawKeys, code))
		{
			if (code == 0x44U || code == 0x45U)
			{
				continue;
			}
			int ascii = 0;
			qboolean special = false;
			const int q2k = MapHidToQ2Key (code, ucModifiers, &ascii, &special);
			if (q2k != 0)
			{
				PushKeyEvent (q2k, 0, false, special);
			}
		}
	}

	// Newly pressed keys
	const bool ctrlHeld = (ucModifiers & (LCTRL | RCTRL)) != 0U;
	const bool altHeld  = (ucModifiers & (ALT | ALTGR)) != 0U;

	for (int i = 0; i < 6; ++i)
	{
		const uint8_t code = RawKeys[i];
		if (code != 0U && !ContainsKey (slot->prevKeys, code))
		{
			// Ctrl+Alt+Del triggers safe FatFs flush + reboot in task context
			if (ctrlHeld && altHeld && (code == 0x4CU || code == 0x63U))
			{
				__atomic_store_n (&s_PendingSafeReboot, 1U, __ATOMIC_RELEASE);
				continue;
			}
			// F11 toggles VSync (r_vsync 0/1) in task context
			if (code == 0x44U)
			{
				__atomic_store_n (&s_PendingToggleVsync, 1U, __ATOMIC_RELEASE);
				continue;
			}
			// F12 toggles circle-v3d performance HUD in task context
			if (code == 0x45U)
			{
				__atomic_store_n (&s_PendingToggleHud, 1U, __ATOMIC_RELEASE);
				continue;
			}

			ToggleLockKey (code);

			int ascii = 0;
			qboolean special = false;
			const int q2k = MapHidToQ2Key (code, ucModifiers, &ascii, &special);
			if (q2k != 0)
			{
				PushKeyEvent (q2k, ascii, true, special);
			}
		}
	}

	slot->prevMods = ucModifiers;
	memcpy (slot->prevKeys, RawKeys, 6U);
}

static void OnKeyboardRemoved (CDevice *pDevice, void *pContext)
{
	(void) pDevice;
	TKbdSlot *slot = (TKbdSlot *) pContext;
	if (slot != 0)
	{
		slot->pDevice  = 0;
		slot->prevMods = 0U;
		memset (slot->prevKeys, 0, sizeof (slot->prevKeys));
	}
}

static void ScanKeyboards (void)
{
	CDeviceNameService *pDNS = CDeviceNameService::Get ();
	if (pDNS == 0)
	{
		return;
	}
	for (unsigned i = 0U; i < MAX_KBDS; ++i)
	{
		if (s_Kbds[i].pDevice != 0)
		{
			continue;
		}
		char devName[16];
		snprintf (devName, sizeof (devName), "ukbd%u", i + 1U);
		CUSBKeyboardDevice *pKbd = (CUSBKeyboardDevice *) pDNS->GetDevice (devName, FALSE);
		if (pKbd != 0)
		{
			s_Kbds[i].pDevice  = pKbd;
			s_Kbds[i].prevMods = 0U;
			memset (s_Kbds[i].prevKeys, 0, sizeof (s_Kbds[i].prevKeys));
			pKbd->RegisterRemovedHandler (OnKeyboardRemoved, &s_Kbds[i]);
			pKbd->RegisterKeyStatusHandlerRaw (OnKeyStatusRawEx, FALSE, &s_Kbds[i]);
			s_LedsDirty = true;
		}
	}
}

static void SyncKeyboardLEDs (void)
{
	if (!s_LedsDirty)
	{
		return;
	}
	s_LedsDirty = false;

	uint8_t mask = 0U;
	if (s_NumLockOn)    { mask |= LED_NUM_LOCK; }
	if (s_CapsLockOn)   { mask |= LED_CAPS_LOCK; }
	if (s_ScrollLockOn) { mask |= LED_SCROLL_LOCK; }

	for (unsigned i = 0U; i < MAX_KBDS; ++i)
	{
		if (s_Kbds[i].pDevice != 0)
		{
			s_Kbds[i].pDevice->SetLEDs (mask);
		}
	}
}

// =========================================================================
// USB Mouse state (scans mouse1..mouse4 for combo receivers / multi-mice)
// =========================================================================
constexpr unsigned MAX_MICE = 4U;

struct TMouseSlot
{
	CMouseDevice *pDevice;
	unsigned      prevButtons;
};

static TMouseSlot   s_Mice[MAX_MICE];
static volatile int s_MouseAccumX = 0;
static volatile int s_MouseAccumY = 0;

static void OnMouseStatus (unsigned nButtons, int nDisplacementX, int nDisplacementY,
			   int nWheelMove, void *pArg)
{
	TMouseSlot *slot = (TMouseSlot *) pArg;
	if (slot == 0)
	{
		return;
	}

	if (nDisplacementX != 0)
	{
		__atomic_fetch_add (&s_MouseAccumX, nDisplacementX, __ATOMIC_RELAXED);
	}
	if (nDisplacementY != 0)
	{
		__atomic_fetch_add (&s_MouseAccumY, nDisplacementY, __ATOMIC_RELAXED);
	}

	static const struct { unsigned mask; int q2key; } kMouseBtns[] = {
		{ MOUSE_BUTTON_LEFT,   K_MOUSE1 },
		{ MOUSE_BUTTON_RIGHT,  K_MOUSE2 },
		{ MOUSE_BUTTON_MIDDLE, K_MOUSE3 },
		{ MOUSE_BUTTON_SIDE1,  K_MOUSE4 },
		{ MOUSE_BUTTON_SIDE2,  K_MOUSE5 }
	};

	const unsigned changed = nButtons ^ slot->prevButtons;
	if (changed != 0U)
	{
		for (unsigned i = 0U; i < 5U; ++i)
		{
			if ((changed & kMouseBtns[i].mask) != 0U)
			{
				const qboolean down = ((nButtons & kMouseBtns[i].mask) != 0U) ? true : false;
				PushKeyEvent (kMouseBtns[i].q2key, 0, down, true);
			}
		}
		slot->prevButtons = nButtons;
	}

	if (nWheelMove > 0)
	{
		PushKeyEvent (K_MWHEELUP, 0, true, true);
		PushKeyEvent (K_MWHEELUP, 0, false, true);
	}
	else if (nWheelMove < 0)
	{
		PushKeyEvent (K_MWHEELDOWN, 0, true, true);
		PushKeyEvent (K_MWHEELDOWN, 0, false, true);
	}
}

static void OnMouseRemoved (CDevice *pDevice, void *pContext)
{
	(void) pDevice;
	TMouseSlot *slot = (TMouseSlot *) pContext;
	if (slot != 0)
	{
		slot->pDevice     = 0;
		slot->prevButtons = 0U;
	}
}

static void ScanMice (void)
{
	CDeviceNameService *pDNS = CDeviceNameService::Get ();
	if (pDNS == 0)
	{
		return;
	}
	for (unsigned i = 0U; i < MAX_MICE; ++i)
	{
		if (s_Mice[i].pDevice != 0)
		{
			continue;
		}
		char devName[16];
		snprintf (devName, sizeof (devName), "mouse%u", i + 1U);
		CMouseDevice *pMouse = (CMouseDevice *) pDNS->GetDevice (devName, FALSE);
		if (pMouse != 0)
		{
			s_Mice[i].pDevice     = pMouse;
			s_Mice[i].prevButtons = 0U;
			pMouse->RegisterRemovedHandler (OnMouseRemoved, &s_Mice[i]);
			pMouse->RegisterStatusHandler (OnMouseStatus, &s_Mice[i]);
		}
	}
}

// =========================================================================
// USB Gamepad state (upad1: known Xbox/PS/Switch/8BitDo + generic HID)
// =========================================================================
static CUSBGamePadDevice *s_pPad          = 0;
static bool               s_PadKnown      = false;
static unsigned           s_PadPrevBtns   = 0U;
static uint8_t            s_PadPrevTrigs  = 0U; // bit 0 = LT, bit 1 = RT
static uint8_t            s_PadPrevHat    = 0U; // bits 0..3 = U/D/L/R for generic HID hats
static bool               s_PadStickNav[4] = { false, false, false, false }; // L/R/U/D menu nav
static volatile int       s_PadLeftX      = 0;  // normalized -1000..+1000
static volatile int       s_PadLeftY      = 0;
static volatile int       s_PadRightX     = 0;
static volatile int       s_PadRightY     = 0;

static int NormalizePadAxis (const TGamePadState *st, int idx)
{
	if (st == 0 || idx < 0 || idx >= st->naxes || idx >= MAX_AXIS)
	{
		return 0;
	}
	const int lo = st->axes[idx].minimum;
	const int hi = st->axes[idx].maximum;
	if (hi <= lo)
	{
		return 0;
	}
	const int mid  = (lo + hi) / 2;
	const int half = (hi - lo) / 2;
	if (half <= 0)
	{
		return 0;
	}
	int v = ((st->axes[idx].value - mid) * 1000) / half;
	if (v < -1000) { v = -1000; }
	if (v >  1000) { v =  1000; }
	return v;
}

static bool IsAnalogTriggerPressed (const TGamePadState *st, int idx)
{
	if (st == 0 || idx < 0 || idx >= st->naxes || idx >= MAX_AXIS)
	{
		return false;
	}
	const int lo = st->axes[idx].minimum;
	const int hi = st->axes[idx].maximum;
	if (hi <= lo)
	{
		return false;
	}
	const int thresh = lo + ((hi - lo) * 25) / 100;
	return st->axes[idx].value >= thresh;
}

static void OnGamePadStatus (unsigned nDeviceIndex, const TGamePadState *pState)
{
	(void) nDeviceIndex;
	if (pState == 0)
	{
		return;
	}

	if (s_PadKnown)
	{
		__atomic_store_n (&s_PadLeftX,  NormalizePadAxis (pState, GamePadAxisLeftX),  __ATOMIC_RELAXED);
		__atomic_store_n (&s_PadLeftY,  NormalizePadAxis (pState, GamePadAxisLeftY),  __ATOMIC_RELAXED);
		__atomic_store_n (&s_PadRightX, NormalizePadAxis (pState, GamePadAxisRightX), __ATOMIC_RELAXED);
		__atomic_store_n (&s_PadRightY, NormalizePadAxis (pState, GamePadAxisRightY), __ATOMIC_RELAXED);

		static const struct { unsigned mask; int q2key; } kKnownBtns[] = {
			{ GamePadButtonA,      K_BTN_SOUTH      },
			{ GamePadButtonB,      K_BTN_EAST       },
			{ GamePadButtonX,      K_BTN_WEST       },
			{ GamePadButtonY,      K_BTN_NORTH      },
			{ GamePadButtonSelect, K_BTN_BACK       },
			{ GamePadButtonGuide,  K_BTN_GUIDE      },
			{ GamePadButtonStart,  K_ESCAPE         },
			{ GamePadButtonPlus,   K_ESCAPE         },
			{ GamePadButtonMinus,  K_BTN_BACK       },
			{ GamePadButtonL3,     K_STICK_LEFT     },
			{ GamePadButtonR3,     K_STICK_RIGHT    },
			{ GamePadButtonLB,     K_SHOULDER_LEFT  },
			{ GamePadButtonRB,     K_SHOULDER_RIGHT },
			{ GamePadButtonUp,     K_DPAD_UP        },
			{ GamePadButtonDown,   K_DPAD_DOWN      },
			{ GamePadButtonLeft,   K_DPAD_LEFT      },
			{ GamePadButtonRight,  K_DPAD_RIGHT     }
		};

		const unsigned changed = pState->buttons ^ s_PadPrevBtns;
		if (changed != 0U)
		{
			for (unsigned i = 0U; i < (unsigned) (sizeof (kKnownBtns) / sizeof (kKnownBtns[0])); ++i)
			{
				if ((changed & kKnownBtns[i].mask) != 0U)
				{
					const qboolean down = ((pState->buttons & kKnownBtns[i].mask) != 0U) ? true : false;
					PushKeyEvent (kKnownBtns[i].q2key, 0, down, true);
				}
			}
			s_PadPrevBtns = pState->buttons;
		}

		// Triggers (digital or analog)
		const bool ltDown = ((pState->buttons & GamePadButtonLT) != 0U) ||
				    IsAnalogTriggerPressed (pState, GamePadAxisButtonLT);
		const bool rtDown = ((pState->buttons & GamePadButtonRT) != 0U) ||
				    IsAnalogTriggerPressed (pState, GamePadAxisButtonRT);
		const uint8_t trigBits = (uint8_t) ((ltDown ? 1U : 0U) | (rtDown ? 2U : 0U));
		const uint8_t trigDiff = (uint8_t) (trigBits ^ s_PadPrevTrigs);
		if ((trigDiff & 1U) != 0U)
		{
			PushKeyEvent (K_TRIG_LEFT, 0, ltDown ? true : false, true);
		}
		if ((trigDiff & 2U) != 0U)
		{
			PushKeyEvent (K_TRIG_RIGHT, 0, rtDown ? true : false, true);
		}
		s_PadPrevTrigs = trigBits;
	}
	else
	{
		// Generic HID gamepad (e.g., 2-axis/4-axis USB pads)
		__atomic_store_n (&s_PadLeftX,  NormalizePadAxis (pState, 0), __ATOMIC_RELAXED);
		__atomic_store_n (&s_PadLeftY,  NormalizePadAxis (pState, 1), __ATOMIC_RELAXED);
		__atomic_store_n (&s_PadRightX, (pState->naxes >= 4) ? NormalizePadAxis (pState, 2) : 0, __ATOMIC_RELAXED);
		__atomic_store_n (&s_PadRightY, (pState->naxes >= 4) ? NormalizePadAxis (pState, 3) : 0, __ATOMIC_RELAXED);

		static const int kGenericBtns[10] = {
			K_BTN_SOUTH, K_BTN_EAST, K_BTN_WEST, K_BTN_NORTH,
			K_SHOULDER_LEFT, K_SHOULDER_RIGHT, K_TRIG_LEFT, K_TRIG_RIGHT,
			K_BTN_BACK, K_ESCAPE
		};
		const unsigned changed = pState->buttons ^ s_PadPrevBtns;
		if (changed != 0U)
		{
			for (unsigned i = 0U; i < 10U; ++i)
			{
				if ((changed & (1U << i)) != 0U)
				{
					const qboolean down = ((pState->buttons & (1U << i)) != 0U) ? true : false;
					PushKeyEvent (kGenericBtns[i], 0, down, true);
				}
			}
			s_PadPrevBtns = pState->buttons;
		}

		// Generic HID hat switch (0..7 = N/NE/E/SE/S/SW/W/NW, 8 = centered)
		uint8_t hatBits = 0U;
		if (pState->nhats > 0)
		{
			static const uint8_t kHatLut[8] = {
				0x01U, 0x09U, 0x08U, 0x0AU, 0x02U, 0x06U, 0x04U, 0x05U
			};
			const int hv = pState->hats[0];
			if (hv >= 0 && hv < 8)
			{
				hatBits = kHatLut[hv];
			}
		}
		const uint8_t hatDiff = (uint8_t) (hatBits ^ s_PadPrevHat);
		if (hatDiff != 0U)
		{
			static const int kHatKeys[4] = {
				K_DPAD_UP, K_DPAD_DOWN, K_DPAD_LEFT, K_DPAD_RIGHT
			};
			for (unsigned i = 0U; i < 4U; ++i)
			{
				if ((hatDiff & (1U << i)) != 0U)
				{
					const qboolean down = ((hatBits & (1U << i)) != 0U) ? true : false;
					PushKeyEvent (kHatKeys[i], 0, down, true);
				}
			}
			s_PadPrevHat = hatBits;
		}
	}
}

static void OnGamePadRemoved (CDevice *pDevice, void *pContext)
{
	(void) pDevice;
	(void) pContext;
	s_pPad         = 0;
	s_PadKnown     = false;
	s_PadPrevBtns  = 0U;
	s_PadPrevTrigs = 0U;
	s_PadPrevHat   = 0U;
	show_gamepad   = false;
	__atomic_store_n (&s_PadLeftX,  0, __ATOMIC_RELAXED);
	__atomic_store_n (&s_PadLeftY,  0, __ATOMIC_RELAXED);
	__atomic_store_n (&s_PadRightX, 0, __ATOMIC_RELAXED);
	__atomic_store_n (&s_PadRightY, 0, __ATOMIC_RELAXED);
}

static void ScanGamePads (void)
{
	if (s_pPad != 0)
	{
		return;
	}
	CDeviceNameService *pDNS = CDeviceNameService::Get ();
	if (pDNS == 0)
	{
		return;
	}
	CUSBGamePadDevice *pPad = (CUSBGamePadDevice *) pDNS->GetDevice ("upad1", FALSE);
	if (pPad != 0)
	{
		s_pPad           = pPad;
		s_PadKnown       = (pPad->GetProperties () & GamePadPropertyIsKnown) != 0U;
		s_PadPrevBtns    = 0U;
		s_PadPrevTrigs   = 0U;
		s_PadPrevHat     = 0U;
		show_gamepad     = true;
		joy_current_lbls = s_PadKnown ? LBL_XBOX : LBL_SDL;
		pPad->RegisterRemovedHandler (OnGamePadRemoved);
		pPad->GetInitialState ();
		pPad->RegisterStatusHandler (OnGamePadStatus);
	}
}

static void EnsureDefaultGamepadBindings (void)
{
	// Only install out-of-the-box FPS controller bindings when the user has
	// not bound any gamepad button yet (e.g. fresh pak0.pak default.cfg).
	// Existing bindings from SD:/baseq2/config.cfg are preserved untouched.
	for (int k = K_JOY_FIRST_BTN; k < K_LAST; ++k)
	{
		if (keybindings[k] != NULL && keybindings[k][0] != '\0')
		{
			return;
		}
	}

	static const struct { int key; const char *cmd; } kDefaults[] = {
		{ K_TRIG_RIGHT,     "+attack"  },
		{ K_BTN_SOUTH,      "+moveup"  },
		{ K_TRIG_LEFT,      "+moveup"  },
		{ K_BTN_EAST,       "+movedown"},
		{ K_STICK_RIGHT,    "+movedown"},
		{ K_SHOULDER_RIGHT, "weapnext" },
		{ K_SHOULDER_LEFT,  "weapprev" },
		{ K_BTN_WEST,       "invuse"   },
		{ K_BTN_NORTH,      "inven"    },
		{ K_BTN_BACK,       "cmd help" },
		{ K_DPAD_UP,        "weapnext" },
		{ K_DPAD_DOWN,      "weapprev" },
		{ K_DPAD_LEFT,      "invprev"  },
		{ K_DPAD_RIGHT,     "invnext"  }
	};

	for (unsigned i = 0U; i < (unsigned) (sizeof (kDefaults) / sizeof (kDefaults[0])); ++i)
	{
		Key_SetBinding (kDefaults[i].key, (char *) kDefaults[i].cmd);
	}
}

static float ApplyDeadzone (int rawMilli, float deadzone)
{
	const float v = (float) rawMilli * 0.001f;
	const float mag = fabsf (v);
	if (mag <= deadzone)
	{
		return 0.0f;
	}
	const float scale = (deadzone < 0.99f) ? ((mag - deadzone) / (1.0f - deadzone)) : 0.0f;
	return (v >= 0.0f) ? scale : -scale;
}

static void IN_MLookDown (void)
{
	s_MLooking = true;
}

static void IN_MLookUp (void)
{
	s_MLooking = false;
	IN_CenterView ();
}

static void IN_Restart_f (void)
{
	IN_Shutdown ();
	IN_Init ();
}

static bool IsRepeatableUiKey (int q2key)
{
	if (q2key == K_BACKSPACE || q2key == K_DEL ||
	    q2key == K_LEFTARROW || q2key == K_RIGHTARROW ||
	    q2key == K_UPARROW   || q2key == K_DOWNARROW ||
	    q2key == K_DPAD_UP   || q2key == K_DPAD_DOWN ||
	    q2key == K_DPAD_LEFT || q2key == K_DPAD_RIGHT ||
	    q2key == K_PGUP      || q2key == K_PGDN)
	{
		return true;
	}
	return (q2key >= 32 && q2key < 127);
}

} // namespace

// =========================================================================
// Yamagi Quake II IN_* interface
// =========================================================================

extern "C" void IN_Init (void)
{
	memset (s_Kbds, 0, sizeof (s_Kbds));
	memset (s_Mice, 0, sizeof (s_Mice));
	memset (s_PadStickNav, 0, sizeof (s_PadStickNav));
	s_pPad          = 0;
	s_PadKnown      = false;
	s_PadPrevHat    = 0U;
	s_MLooking      = false;
	s_RepeatKey     = 0;
	s_RepeatAscii   = 0;
	s_RepeatSpecial = false;
	s_RepeatNextMs  = 0;
	s_SpanishKeymap = false;
	if (CKernelOptions::Get () != 0)
	{
		const char *km = CKernelOptions::Get ()->GetKeyMap ();
		if (km != 0 && (strcmp (km, "ES") == 0 || strcmp (km, "es") == 0))
		{
			s_SpanishKeymap = true;
		}
	}
	__atomic_store_n (&s_MouseAccumX, 0, __ATOMIC_RELAXED);
	__atomic_store_n (&s_MouseAccumY, 0, __ATOMIC_RELAXED);

	freelook             = Cvar_Get ("freelook", "1", CVAR_ARCHIVE);
	lookstrafe           = Cvar_Get ("lookstrafe", "0", CVAR_ARCHIVE);
	m_forward            = Cvar_Get ("m_forward", "1", CVAR_ARCHIVE);
	m_pitch              = Cvar_Get ("m_pitch", "0.022", CVAR_ARCHIVE);
	m_side               = Cvar_Get ("m_side", "0.8", CVAR_ARCHIVE);
	m_yaw                = Cvar_Get ("m_yaw", "0.022", CVAR_ARCHIVE);
	s_Sensitivity        = Cvar_Get ("sensitivity", "3", CVAR_ARCHIVE);
	s_MFilter            = Cvar_Get ("m_filter", "0", CVAR_ARCHIVE);
	s_ExponentialSpeedup = Cvar_Get ("exponential_speedup", "0", CVAR_ARCHIVE);

	joy_layout           = Cvar_Get ("joy_layout", "0", CVAR_ARCHIVE);
	gyro_mode            = Cvar_Get ("gyro_mode", "0", CVAR_ARCHIVE);
	s_JoySensitivity     = Cvar_Get ("joy_sensitivity", "3", CVAR_ARCHIVE);
	s_JoyYawSpeed        = Cvar_Get ("joy_yawspeed", "160", CVAR_ARCHIVE);
	s_JoyPitchSpeed      = Cvar_Get ("joy_pitchspeed", "120", CVAR_ARCHIVE);
	s_JoyForwardSens     = Cvar_Get ("joy_forwardsensitivity", "1.0", CVAR_ARCHIVE);
	s_JoySideSens        = Cvar_Get ("joy_sidesensitivity", "1.0", CVAR_ARCHIVE);
	s_JoyLeftDeadzone    = Cvar_Get ("joy_left_deadzone", "0.16", CVAR_ARCHIVE);
	s_JoyRightDeadzone   = Cvar_Get ("joy_right_deadzone", "0.16", CVAR_ARCHIVE);

	Cmd_AddCommand ("+mlook", IN_MLookDown);
	Cmd_AddCommand ("-mlook", IN_MLookUp);
	Cmd_AddCommand ("in_restart", IN_Restart_f);

	ScanKeyboards ();
	ScanMice ();
	ScanGamePads ();
	SyncKeyboardLEDs ();
	EnsureDefaultGamepadBindings ();

	Com_Printf ("Circle input backend initialized (USB keyboard + mouse + gamepad).\n");
}

extern "C" void IN_Shutdown (void)
{
	Cmd_RemoveCommand ("+mlook");
	Cmd_RemoveCommand ("-mlook");
	Cmd_RemoveCommand ("in_restart");

	for (unsigned i = 0U; i < MAX_KBDS; ++i)
	{
		s_Kbds[i].pDevice = 0;
	}
	for (unsigned i = 0U; i < MAX_MICE; ++i)
	{
		s_Mice[i].pDevice = 0;
	}
	s_pPad       = 0;
	show_gamepad = false;
}

extern "C" void IN_Update (void)
{
	const uint64_t t0 = Q2Kernel_GetMicros ();
	Q2Kernel_PollUSB ();
	Q2Kernel_PollNet ();
	ScanKeyboards ();
	ScanMice ();
	ScanGamePads ();
	SyncKeyboardLEDs ();

	sys_frame_time = Sys_Milliseconds ();

	// Process deferred hotkeys safely in task context
	if (__atomic_exchange_n (&s_PendingSafeReboot, 0U, __ATOMIC_ACQ_REL) != 0U)
	{
		CL_WriteConfiguration ();
		Q2Kernel_RequestReboot ();
	}
	if (__atomic_exchange_n (&s_PendingToggleHud, 0U, __ATOMIC_ACQ_REL) != 0U)
	{
		Q2Kernel_ToggleHud ();
	}
	if (__atomic_exchange_n (&s_PendingToggleVsync, 0U, __ATOMIC_ACQ_REL) != 0U)
	{
		const int cur = Q2Vid_GetSwapInterval ();
		Cvar_SetValue ("r_vsync", cur ? 0.0f : 1.0f);
		Q2Vid_SetSwapInterval (cur ? 0 : 1);
		CL_WriteConfiguration ();
	}

	while (__atomic_load_n (&s_KeyTail, __ATOMIC_RELAXED) !=
	       __atomic_load_n (&s_KeyHead, __ATOMIC_ACQUIRE))
	{
		const unsigned tail = __atomic_load_n (&s_KeyTail, __ATOMIC_RELAXED);
		const TKeyQueueEvent ev = s_KeyQueue[tail];
		__atomic_store_n (&s_KeyTail, (tail + 1U) & (KEY_QUEUE_CAP - 1U), __ATOMIC_RELEASE);

		Key_Event (ev.q2key, ev.down, ev.special);
		if (ev.down && ev.q2key == K_CONSOLE)
		{
			Key_ClearTyping ();
		}
		if (ev.down && !ev.special && ev.ascii >= 32 && ev.ascii < 127)
		{
			Char_Event (ev.ascii);
		}

		// Track repeatable key for console/menu typing and scrolling
		// (includes both printable ASCII and special nav/edit keys).
		if (ev.down && IsRepeatableUiKey (ev.q2key))
		{
			s_RepeatKey     = ev.q2key;
			s_RepeatAscii   = ev.ascii;
			s_RepeatSpecial = ev.special;
			s_RepeatNextMs  = sys_frame_time + 400;
		}
		else if (!ev.down && ev.q2key == s_RepeatKey)
		{
			s_RepeatKey = 0;
		}
	}

	// Virtual menu navigation keys from gamepad left stick (matches sdl2.c)
	{
		const bool inMenu = (cls.key_dest == key_menu && s_pPad != 0);
		const int lx = inMenu ? __atomic_load_n (&s_PadLeftX, __ATOMIC_RELAXED) : 0;
		const int ly = inMenu ? __atomic_load_n (&s_PadLeftY, __ATOMIC_RELAXED) : 0;
		const bool want[4] = {
			lx < -550,
			lx >  550,
			ly < -550,
			ly >  550
		};
		static const int kStickKeys[4] = {
			K_LEFTARROW, K_RIGHTARROW, K_UPARROW, K_DOWNARROW
		};
		for (unsigned i = 0U; i < 4U; ++i)
		{
			if (want[i] != s_PadStickNav[i])
			{
				s_PadStickNav[i] = want[i];
				Key_Event (kStickKeys[i], want[i] ? true : false, true);
			}
		}
	}

	// Emit key autorepeat only while in console/menu/message (not gameplay)
	if (s_RepeatKey != 0 && cls.key_dest != key_game && sys_frame_time >= s_RepeatNextMs)
	{
		s_RepeatNextMs = sys_frame_time + 45;
		Key_Event (s_RepeatKey, true, s_RepeatSpecial);
		if (!s_RepeatSpecial && s_RepeatAscii >= 32 && s_RepeatAscii < 127)
		{
			Char_Event (s_RepeatAscii);
		}
	}
	else if (cls.key_dest == key_game)
	{
		s_RepeatKey = 0;
	}

	const uint64_t t1 = Q2Kernel_GetMicros ();
	Q2Vid_NoteInputUs ((t1 >= t0) ? (uint32_t) (t1 - t0) : 0U);
}

extern "C" void IN_Move (usercmd_t *cmd)
{
	static float s_OldMouseX = 0.0f;
	static float s_OldMouseY = 0.0f;

	const int rawX = __atomic_exchange_n (&s_MouseAccumX, 0, __ATOMIC_ACQ_REL);
	const int rawY = __atomic_exchange_n (&s_MouseAccumY, 0, __ATOMIC_ACQ_REL);

	float mx = (float) rawX;
	float my = (float) rawY;

	if (s_MFilter != NULL && s_MFilter->value != 0.0f)
	{
		if (mx > 1.0f || mx < -1.0f)
		{
			mx = (mx + s_OldMouseX) * 0.5f;
		}
		if (my > 1.0f || my < -1.0f)
		{
			my = (my + s_OldMouseY) * 0.5f;
		}
	}
	s_OldMouseX = mx;
	s_OldMouseY = my;

	if (mx != 0.0f || my != 0.0f)
	{
		if (s_ExponentialSpeedup == NULL || s_ExponentialSpeedup->value == 0.0f)
		{
			const float sens = (s_Sensitivity != NULL) ? s_Sensitivity->value : 3.0f;
			mx *= sens;
			my *= sens;
		}
		else
		{
			if (mx > 0.5f || my > 0.5f || mx < -0.5f || my < -0.5f)
			{
				mx = (mx * mx * mx) * 0.25f;
				my = (my * my * my) * 0.25f;
				if (mx >  3000.0f) { mx =  3000.0f; }
				if (mx < -3000.0f) { mx = -3000.0f; }
				if (my >  3000.0f) { my =  3000.0f; }
				if (my < -3000.0f) { my = -3000.0f; }
			}
		}

		const bool strafing = (in_strafe.state & 1) != 0;
		const bool lstrafe  = (lookstrafe != NULL && lookstrafe->value != 0.0f);
		const bool flook    = (freelook != NULL && freelook->value != 0.0f);

		if (strafing || (lstrafe && s_MLooking))
		{
			const float sideScale = (m_side != NULL) ? m_side->value : 0.8f;
			cmd->sidemove = (short) ((float) cmd->sidemove + sideScale * mx);
		}
		else
		{
			const float yawScale = (m_yaw != NULL) ? m_yaw->value : 0.022f;
			cl.viewangles[YAW] -= yawScale * mx;
		}

		if ((s_MLooking || flook) && !strafing)
		{
			const float pitchScale = (m_pitch != NULL) ? m_pitch->value : 0.022f;
			cl.viewangles[PITCH] += pitchScale * my;
		}
		else
		{
			const float fwdScale = (m_forward != NULL) ? m_forward->value : 1.0f;
			cmd->forwardmove = (short) ((float) cmd->forwardmove - fwdScale * my);
		}
	}

	// Analog gamepad movement & look
	if (s_pPad != 0)
	{
		const float dzL = (s_JoyLeftDeadzone  != NULL) ? s_JoyLeftDeadzone->value  : 0.16f;
		const float dzR = (s_JoyRightDeadzone != NULL) ? s_JoyRightDeadzone->value : 0.16f;

		const float lx = ApplyDeadzone (__atomic_load_n (&s_PadLeftX,  __ATOMIC_RELAXED), dzL);
		const float ly = ApplyDeadzone (__atomic_load_n (&s_PadLeftY,  __ATOMIC_RELAXED), dzL);
		const float rx = ApplyDeadzone (__atomic_load_n (&s_PadRightX, __ATOMIC_RELAXED), dzR);
		const float ry = ApplyDeadzone (__atomic_load_n (&s_PadRightY, __ATOMIC_RELAXED), dzR);

		if (lx != 0.0f || ly != 0.0f)
		{
			const float fwdSpd  = (cl_forwardspeed != NULL) ? cl_forwardspeed->value : 200.0f;
			const float sideSpd = (cl_sidespeed    != NULL) ? cl_sidespeed->value    : 200.0f;
			const float fwdSens = (s_JoyForwardSens != NULL) ? s_JoyForwardSens->value : 1.0f;
			const float sidSens = (s_JoySideSens    != NULL) ? s_JoySideSens->value    : 1.0f;

			cmd->forwardmove = (short) ((float) cmd->forwardmove - ly * fwdSpd  * fwdSens);
			cmd->sidemove    = (short) ((float) cmd->sidemove    + lx * sideSpd * sidSens);
		}

		if (rx != 0.0f || ry != 0.0f)
		{
			const float dt        = (cls.rframetime > 0.0f && cls.rframetime < 0.25f) ? cls.rframetime : 0.016f;
			const float sens      = (s_JoySensitivity != NULL) ? (s_JoySensitivity->value / 3.0f) : 1.0f;
			const float yawRate   = (s_JoyYawSpeed    != NULL) ? s_JoyYawSpeed->value   : 160.0f;
			const float pitchRate = (s_JoyPitchSpeed  != NULL) ? s_JoyPitchSpeed->value : 120.0f;

			cl.viewangles[YAW]   -= rx * yawRate   * sens * dt;
			cl.viewangles[PITCH] += ry * pitchRate * sens * dt;
		}
	}
}

extern "C" void In_FlushQueue (void)
{
	__atomic_store_n (&s_KeyTail, __atomic_load_n (&s_KeyHead, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
	__atomic_store_n (&s_MouseAccumX, 0, __ATOMIC_RELAXED);
	__atomic_store_n (&s_MouseAccumY, 0, __ATOMIC_RELAXED);
	s_RepeatKey = 0;
}

extern "C" void IN_GetClipboardText (char *out, size_t n)
{
	if (out != NULL && n > 0U)
	{
		out[0] = '\0';
	}
}

extern "C" int IN_SetClipboardText (const char *s)
{
	(void) s;
	return 0;
}

extern "C" qboolean IN_NumpadIsOn (void)
{
	return s_NumLockOn ? true : false;
}

extern "C" void Controller_Rumble (const char *name, vec3_t source, qboolean from_player,
	unsigned int duration, unsigned short int volume)
{
	(void) name;
	(void) source;
	(void) from_player;
	(void) duration;
	(void) volume;
}

extern "C" void Haptic_Feedback (const char *name, int effect_volume, int effect_duration,
	int effect_delay, int effect_attack, int effect_fade,
	int effect_x, int effect_y, int effect_z, float effect_distance)
{
	(void) name;
	(void) effect_volume;
	(void) effect_duration;
	(void) effect_delay;
	(void) effect_attack;
	(void) effect_fade;
	(void) effect_x;
	(void) effect_y;
	(void) effect_z;
	(void) effect_distance;
}

extern "C" void StartCalibration (void)
{
}

extern "C" qboolean IsCalibrationZero (void)
{
	return true;
}

extern "C" void IN_ApplyJoyPreset (void)
{
	static const float kYawPresets[9] = {
		90.0f, 115.0f, 140.0f, 165.0f, 195.0f, 230.0f, 270.0f, 320.0f, 380.0f
	};
	static const float kPitchPresets[9] = {
		70.0f,  90.0f, 110.0f, 130.0f, 155.0f, 180.0f, 210.0f, 250.0f, 300.0f
	};
	if (s_JoySensitivity == NULL)
	{
		return;
	}
	int idx = (int) (s_JoySensitivity->value + 0.5f);
	if (idx < 0) { idx = 0; }
	if (idx > 8) { idx = 8; }
	const float pitchSign = (s_JoyPitchSpeed != NULL && s_JoyPitchSpeed->value < 0.0f) ? -1.0f : 1.0f;
	Cvar_SetValue ("joy_yawspeed",   kYawPresets[idx]);
	Cvar_SetValue ("joy_pitchspeed", kPitchPresets[idx] * pitchSign);
	s_JoySensitivity->modified = false;
}

extern "C" qboolean IN_MatchJoyPreset (void)
{
	return true;
}
