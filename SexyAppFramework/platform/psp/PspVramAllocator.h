#pragma once

#ifdef PSP_PLATFORM

#include <stdint.h>

// Reparto de los 2 MB de eDRAM del GE:
//
//   0x000000  framebuffer de dibujo   512*272*2 = 0x44000
//   0x044000  framebuffer de display  512*272*2 = 0x44000
//   0x088000  texturas                resto (~1.50 MB, alineado a 32 KB)
//
// El framebuffer va en 5650 (16 bits) y no en 8888: con 8888 los dos buffers
// solos se comen 1.06 MB y no queda VRAM para texturas. El juego no necesita
// alpha en el framebuffer final; el blending se hace contra RGB.
// Las paletas (CLUT) viven en RAM principal alineadas a 16 bytes (compartidas
// por TextureData), liberando 100-200 KB extra de eDRAM y evitando fragmentacion.
#define PSP_FB_STRIDE        512
#define PSP_FB_WIDTH         480
#define PSP_FB_HEIGHT        272
#define PSP_FB_BPP           2
#define PSP_FB_DRAW_OFFSET   0x000000u
#define PSP_FB_DISP_OFFSET   0x044000u
#define PSP_TEXTURE_BASE     0x088000u
#define PSP_TEXTURE_END      0x200000u

// Alineacion comoda para el GE: 16 bytes basta para texturas, 256 evita
// compartir linea de cache entre recursos distintos.
#define PSP_VRAM_ALIGN       256u

uint32_t PspVramAlloc(uint32_t size);
void     PspVramFree(uint32_t vram, uint32_t size);
void     PspVramEvictAll(void);

// LRU eviction: llamar una vez por frame con un contador monotono.
void     PspVramSetFrame(uint32_t frame);
uint32_t PspVramGetFrame(void);
// Marcar una textura como usada este frame (se llama al bindear).
void     PspVramTouchAlloc(uint32_t vram);
// Fast O(1) touch using the cached allocator slot index stored on PspGsTexture.
void     PspVramTouchTexture(struct PspGsTexture* texture);
void     PspVramSetPinned(uint32_t vram, bool pinned);
// Protege las piezas de la textura que se esta subiendo en el bucle actual
// para que el Pass 3 del LRU no expulse piezas de la misma imagen.
void     PspVramBeginUpload(void);
void     PspVramEndUpload(void);

// Allocation class, used only to break VRAM down in the metrics line.
enum
{
	PSP_VRAM_KIND_4444 = 0,
	PSP_VRAM_KIND_T8   = 1,
	PSP_VRAM_KIND_CLUT = 2
};

// Registrar una nueva asignacion (se llama en PspAllocTexture).
struct PspGsTexture;
void     PspVramRegisterAlloc(uint32_t vram, uint32_t size, PspGsTexture* texture, uint8_t kind);

uint32_t PspVramFreeBytes(void);
uint32_t PspVramUsedBytes(void);

// Textures evicted since the previous call, then reset (metrics line).
uint32_t PspVramTakeEvictions(void);
// Read the same counter without resetting it (diagnostics).
uint32_t PspVramPeekEvictions(void);

// Breakdown of resident VRAM for the metrics line, by allocation class.
void PspVramStats(uint32_t* t8Bytes, uint32_t* c4444Bytes, uint32_t* clutBytes);

#endif // PSP_PLATFORM
