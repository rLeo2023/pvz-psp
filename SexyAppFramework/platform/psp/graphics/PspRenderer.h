#pragma once

#ifdef PSP_PLATFORM

#include <stdint.h>

struct PspGsTexture;

// Interfaz de bajo nivel que consume el codigo de dibujo heredado del backend
// PS2. Todo se acumula en un display list del GE y se vuelca en Present().
void PspRendererInit(int logicalWidth, int logicalHeight);
void PspRendererSetLogicalSize(int logicalWidth, int logicalHeight);
void PspRendererSetViewport(int x, int y, int width, int height);
void PspRendererSetBlendAdditive(bool additive);
void PspRendererClear(uint8_t red, uint8_t green, uint8_t blue, uint8_t alpha);

void PspRendererDrawLine(float x1, float y1, float x2, float y2, uint32_t color);
void PspRendererDrawSolidSprite(float x1, float y1, float x2, float y2, uint32_t color);
void PspRendererDrawTriangle(float x1, float y1, uint32_t color1,
	float x2, float y2, uint32_t color2,
	float x3, float y3, uint32_t color3);
void PspRendererDrawTexturedSprite(PspGsTexture* texture,
	float x1, float y1, float u1, float v1,
	float x2, float y2, float u2, float v2,
	uint32_t color);
void PspRendererDrawTexturedTriangle(PspGsTexture* texture,
	float x1, float y1, float u1, float v1, uint32_t color1,
	float x2, float y2, float u2, float v2, uint32_t color2,
	float x3, float y3, float u3, float v3, uint32_t color3);

void PspRendererFlushBatch(void);
void PspRendererFlushQueue(void);
void PspRendererSyncQueue(void);
void PspRendererPresent(void);

void PspRendererInvalidateTextureState(PspGsTexture* texture);
void PspRendererQueueGuardBytes(unsigned int payloadBytes);

// Drain the GE before the CPU writes into eDRAM (texture upload / block reuse).
void PspRendererSyncForVramWrite(void);

// Diagnostico
int  PspRendererDrawCalls(void);
int  PspRendererTextureBinds(void);

// Records the duration (microseconds) of one game-logic/widget-draw phase. The
// metrics line reports the worst one in the window, which separates a CPU stall
// (game logic, purge, I/O) from a GPU one.
void PspRendererRecordDrawScreen(uint32_t micros);

#endif // PSP_PLATFORM
