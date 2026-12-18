#ifndef SDL_H
#define SDL_H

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

#include "SDL_version.h"
#include "SDL_audio.h"

inline unsigned int SDL_GetTicks() { return 0; }

#endif