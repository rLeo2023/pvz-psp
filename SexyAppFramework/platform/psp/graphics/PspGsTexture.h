#pragma once

#ifdef PSP_PLATFORM

#include <stdint.h>

#include "PspTextureConversion.h"

// Textura residente en la eDRAM del GE.
//
// El GE entiende los formatos utiles para este juego:
//   GU_PSM_T8    indices de 8 bits + CLUT de 256 colores en RAM (1 byte/px VRAM)
//   GU_PSM_4444  RGBA4444 directo (2 bytes/px VRAM)
//   GU_PSM_5650  RGB565 opaco directo (2 bytes/px VRAM)
struct PspGsTexture
{
	// Compatibilidad de campos con el codigo de dibujo heredado del backend
	// PS2: solo se consultan Width/Height para estadisticas y UVs.
	struct
	{
		int Width;
		int Height;
	} mGs;

	uint32_t mVram;          // offset dentro de la eDRAM (0xFFFFFFFF si esta en RAM)
	uint32_t mVramSize;
	void* mRamPtr;           // buffer swizzled alineado a 16B en Main RAM (spill virtual VRAM)
	const uint32_t* mClutPtr; // paleta GU_PSM_8888 alineada a 16B en RAM (compartida por TextureData)

	uint32_t mLastUsed;
	int mLogicalWidth;
	int mLogicalHeight;
	int mClutEntryCount;
	int mPsm;                // GU_PSM_T8 / GU_PSM_4444 / GU_PSM_5650
	int16_t mVramAllocIdx;   // indice en sVramAllocs para PspVramTouchTexture O(1)
	uint8_t mShrink;         // 0, 1 o 2 (downscale 1x/2x/4x al subir)
	bool mClutShared;
	bool mInRam;
	bool mUploaded;
	bool mValid;
	bool mLinear;
};

void PspGsTextureInit(PspGsTexture* texture);
void PspGsTextureRelease(PspGsTexture* texture);

// Sube pixeles en cualquiera de los formatos de PspSourcePixelFormat.
// width/height son las dimensiones del trozo ya rellenado (potencias de dos).
bool PspGsTextureSetPixels(PspGsTexture* texture, const void* pixels, int width, int height,
	int pitchBytes, PspSourcePixelFormat format, bool allowShrink = true);

// Sube indices de 8 bits; sharedClut es la paleta GU_PSM_8888 (256 entradas,
// alineada a 16 bytes y ya con DcacheWritebackRange) propiedad de TextureData.
bool PspGsTextureSetIndexed(PspGsTexture* texture, const uint8_t* indices, int width, int height,
	int pitch, const uint32_t* sharedClut, int paletteCount, bool allowShrink = true);

void PspGsTextureSetLinearFilter(PspGsTexture* texture, bool linear);
bool PspGsTextureEnsureResident(const PspGsTexture* texture);

// Pieces uploaded to VRAM since the previous call, then reset.
uint32_t PspGsTextureTakeUploads(void);

// Reconstruccion de pixeles para RecoverBits (sin copia CPU).
bool PspGsTextureRead(const PspGsTexture* texture, int x, int y, int width, int height,
	uint32_t* output, int outputPitchPixels);

uint32_t PspTextureVramFreeBytes(void);
uint32_t PspRamTexturesEvictOld(uint32_t minAgeFrames);
void     PspRamTexturesEvictAll(void);
uint32_t PspRamTexturesUsedBytes(void);

#endif // PSP_PLATFORM
