#pragma once

// Shim de SDL para PSP. El motor solo usa SDL para tiempo y unos pocos tipos:
// el render va por GU y el input por sceCtrl. Evitamos enlazar libSDL2 porque
// su backend de video tambien habla GU y pelearia por el estado del GE.
#ifndef SDL_H
#define SDL_H

#ifdef PSP_PLATFORM

#include <pspkernel.h>
#include <stdint.h>

#define DECLSPEC
#define SDLCALL
#define MIXCALL
#define SDL_bool int

typedef uint8_t  Uint8;
typedef uint16_t Uint16;
typedef uint32_t Uint32;
typedef int16_t  Sint16;
typedef int32_t  Sint32;
typedef uint64_t Uint64;

#define SDL_INIT_TIMER 0x00000001u
#define SDL_INIT_VIDEO 0x00000020u
#define SDL_INIT_AUDIO 0x00000010u
#define SDL_QUIT       0x100u

struct _SDL_RWops;
typedef struct _SDL_RWops SDL_RWops;

typedef struct SDL_QuitEvent
{
	Uint32 type;
	Uint32 timestamp;
} SDL_QuitEvent;

typedef union SDL_Event
{
	Uint32 type;
	SDL_QuitEvent quit;
} SDL_Event;

static inline int SDL_Init(Uint32)
{
	return 0;
}

static inline void SDL_Quit(void)
{
}

// sceKernelGetSystemTimeWide devuelve microsegundos del reloj del sistema y
// sigue avanzando mientras el hilo duerme; clock() de newlib no.
static inline Uint32 SDL_GetTicks(void)
{
	return (Uint32)(sceKernelGetSystemTimeWide() / 1000);
}

static inline Uint64 SDL_GetPerformanceCounter(void)
{
	return (Uint64)sceKernelGetSystemTimeWide();
}

static inline Uint64 SDL_GetPerformanceFrequency(void)
{
	return 1000000ULL;
}

static inline void SDL_Delay(Uint32 ms)
{
	sceKernelDelayThread((SceUInt)(ms * 1000));
}

static inline int SDL_PushEvent(SDL_Event*)
{
	return 0;
}

#endif // PSP_PLATFORM

#endif // SDL_H
