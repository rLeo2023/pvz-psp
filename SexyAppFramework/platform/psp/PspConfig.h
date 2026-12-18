#pragma once

#ifdef PSP_PLATFORM

#include <pspgu.h>

// El GE comparte el limite de 512x512 del GS: por encima hay que trocear.
#define PSP_MAX_TEXTURE_SIZE        512

// Bajar todas las texturas 2x al subirlas. Es lo que hace viable el puerto:
// a 1 byte/px y mitad de resolucion, un fondo de 1400x600 ocupa ~96 KB de VRAM
// en vez de ~380 KB. La geometria no cambia porque el motor sigue trabajando
// con las dimensiones logicas.
#define PSP_TEXTURE_SHRINK_SHIFT    1

// Colores por defecto de una paleta T8.
#define PSP_CLUT_ENTRIES            256

// Tamano del arena de vertices por frame (accedido por alias uncached).
// En hardware real el GE lee vertices por DMA de forma asincrona respecto a la
// CPU, asi que cada draw call ocupa un slice propio del arena hasta que
// sceGuSync(0, 0) drena el frame (o si el arena se llena, se sincroniza y
// reinicia en 0). 6144 vertices = 144 KB (~1024 quads por flush de sync).
#define PSP_FRAME_MAX_VERTICES      6144
#define PSP_BATCH_MAX_VERTICES      2048

// Emits one metrics line (RAM/VRAM/draw calls) to log.txt every
// PSP_MEM_METRICS_FRAMES frames. Off by default in release: SexyLogForcePrintf
// opens/writes/closes log.txt on the Memory Stick, which causes periodic
// stutters on real hardware. Set to 1 only when profiling.
#define PSP_MEM_METRICS             1
#define PSP_MEM_METRICS_FRAMES      300

// Per-texture/per-decode tracing (create/upload/decode/recreate). Very useful
// while bringing the port up, very expensive in release: SexyLogForcePrintf
// opens and closes log.txt per line, so a level load writes thousands of lines
// to the Memory Stick. Keep it off in release.
#define PSP_TRACE_VERBOSE           0

#endif // PSP_PLATFORM
