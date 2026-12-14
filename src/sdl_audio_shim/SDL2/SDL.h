//
// SDL2/SDL.h — Minimal bare-metal SDL2 audio shim for bm-quake2.
// Allows compiling upstream third_party/yquake2/src/client/sound/sdl.c
// unmodified while routing audio output to Circle's CSoundBaseDevice
// (CHDMISoundBaseDevice / CPWMSoundBaseDevice) in src/q2_sound_circle.cpp.
//
#ifndef BM_QUAKE2_SDL2_AUDIO_SHIM_H
#define BM_QUAKE2_SDL2_AUDIO_SHIM_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t  Uint8;
typedef uint16_t Uint16;
typedef uint32_t Uint32;

#define SDL_INIT_AUDIO 0x00000010U

// Standard SDL2 format values (low byte encodes sample bit width, used by yquake2 sdl.c)
#define AUDIO_U8       0x0008U
#define AUDIO_S16LSB   0x8010U
#define AUDIO_S16SYS   AUDIO_S16LSB

typedef void (*SDL_AudioCallback) (void *userdata, Uint8 *stream, int len);

typedef struct SDL_AudioSpec
{
	int               freq;
	Uint16            format;
	Uint8             channels;
	Uint8             silence;
	Uint16            samples;
	Uint16            padding;
	Uint32            size;
	SDL_AudioCallback callback;
	void             *userdata;
} SDL_AudioSpec;

int         SDL_Init (Uint32 flags);
Uint32      SDL_WasInit (Uint32 flags);
void        SDL_QuitSubSystem (Uint32 flags);
const char *SDL_GetError (void);
const char *SDL_GetCurrentAudioDriver (void);

int         SDL_OpenAudio (SDL_AudioSpec *desired, SDL_AudioSpec *obtained);
void        SDL_PauseAudio (int pause_on);
void        SDL_LockAudio (void);
void        SDL_UnlockAudio (void);
void        SDL_CloseAudio (void);

#ifdef __cplusplus
}
#endif

#endif // BM_QUAKE2_SDL2_AUDIO_SHIM_H
