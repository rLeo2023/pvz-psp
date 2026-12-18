#ifndef SDL_H
#define SDL_H

#ifdef PSP_PLATFORM
// En PSP el tiempo y los eventos los da el kernel de la consola, no un SDL
// real: el render va por GU y el input por sceCtrl. El shim vive en
// SexyAppFramework/platform/psp/SDL.h y se incluye por delante del generico.
#include "platform/psp/SDL.h"
#else

#define DECLSPEC
#define SDLCALL
#define MIXCALL
#define SDL_bool int

typedef unsigned char Uint8;
typedef unsigned short Uint16;
typedef unsigned int Uint32;
typedef signed short Sint16;
typedef signed int Sint32;

struct _SDL_RWops;
typedef struct _SDL_RWops SDL_RWops;

typedef struct {
    Uint8 major;
    Uint8 minor;
    Uint8 patch;
} SDL_version;

typedef struct {
    int freq;
    Uint16 format;
    Uint8 channels;
    Uint16 samples;
    Uint16 padding;
    Uint32 size;
    void (*callback)(void *userdata, Uint8 *stream, int len);
    void *userdata;
} SDL_AudioSpec;

inline unsigned int SDL_GetTicks() { return 0; }

#endif // PSP_PLATFORM

#endif // SDL_H
