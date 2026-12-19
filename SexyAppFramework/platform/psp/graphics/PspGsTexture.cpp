#ifdef PSP_PLATFORM

#include "PspGsTexture.h"
#include "PspConfig.h"
#include "PspVramAllocator.h"
#include "PspRenderer.h"
#include "misc/SexyLog.h"

#include <pspkernel.h>
#include <malloc.h>
#include <string.h>
#include <stdio.h>

// Los buffers de la eDRAM se escriben por el alias uncached para que el GE vea
// los datos sin depender de un writeback de cache.
static inline void* PspVramPtr(uint32_t offset)
{
	return (void*)(0x44000000u | offset);
}

// ---------------------------------------------------------------------------
// Spill de texturas a Main RAM (VRAM virtual para el GE)
// Cuando los 1.50 MB de eDRAM estan 100% activos en el frame actual (ej. Pausa
// o Huge Wave), en vez de expulsar texturas del mismo frame (thrashing a 2 FPS),
// el GE muestrea texturas swizzled directamente desde Main RAM alineada a 16B.
// ---------------------------------------------------------------------------
#define PSP_MAX_RAM_TEX         512
#define PSP_RAM_TEX_BUDGET_FAT  (2u * 1024u * 1024u)
#define PSP_RAM_TEX_BUDGET_SLIM (6u * 1024u * 1024u)
extern bool PspIsSlimMemory();
static inline uint32_t PspRamTexSoftLimit()
{
	return PspIsSlimMemory() ? (3u * 1024u * 1024u) : (1024u * 1024u);
}
static inline uint32_t PspRamTexBudget()
{
	return PspIsSlimMemory() ? PSP_RAM_TEX_BUDGET_SLIM : PSP_RAM_TEX_BUDGET_FAT;
}

struct PspRamTexEntry
{
	PspGsTexture* texture;
	uint32_t size;
	bool inUse;
};

static PspRamTexEntry sRamTexTable[PSP_MAX_RAM_TEX];
static int sRamTexCount = 0;
static uint32_t sRamTexBytes = 0;

static void PspRamTexRegister(PspGsTexture* texture, uint32_t size)
{
	for (int i = 0; i < sRamTexCount; ++i)
	{
		if (!sRamTexTable[i].inUse)
		{
			sRamTexTable[i].texture = texture;
			sRamTexTable[i].size = size;
			sRamTexTable[i].inUse = true;
			sRamTexBytes += size;
			return;
		}
	}
	if (sRamTexCount < PSP_MAX_RAM_TEX)
	{
		const int idx = sRamTexCount++;
		sRamTexTable[idx].texture = texture;
		sRamTexTable[idx].size = size;
		sRamTexTable[idx].inUse = true;
		sRamTexBytes += size;
	}
}

static void PspRamTexUnregister(PspGsTexture* texture)
{
	for (int i = 0; i < sRamTexCount; ++i)
	{
		if (sRamTexTable[i].inUse && sRamTexTable[i].texture == texture)
		{
			if (sRamTexTable[i].size > sRamTexBytes)
				sRamTexBytes = 0;
			else
				sRamTexBytes -= sRamTexTable[i].size;
			sRamTexTable[i].inUse = false;
			sRamTexTable[i].texture = NULL;
			sRamTexTable[i].size = 0;
			return;
		}
	}
}

uint32_t PspRamTexturesEvictOld(uint32_t minAgeFrames)
{
	const uint32_t now = PspVramGetFrame();
	uint32_t freed = 0;
	bool synced = false;

	for (int i = 0; i < sRamTexCount; ++i)
	{
		if (!sRamTexTable[i].inUse || !sRamTexTable[i].texture)
			continue;
		PspGsTexture* tex = sRamTexTable[i].texture;
		if (now - tex->mLastUsed <= minAgeFrames)
			continue;

		if (!synced)
		{
			PspRendererSyncForVramWrite();
			synced = true;
		}
		PspRendererInvalidateTextureState(tex);
		if (tex->mRamPtr)
		{
			free(tex->mRamPtr);
			tex->mRamPtr = NULL;
		}
		freed += sRamTexTable[i].size;
		if (sRamTexTable[i].size > sRamTexBytes)
			sRamTexBytes = 0;
		else
			sRamTexBytes -= sRamTexTable[i].size;

		tex->mVram = 0xFFFFFFFFu;
		tex->mVramSize = 0;
		tex->mVramAllocIdx = -1;
		tex->mInRam = false;
		tex->mUploaded = false;
		tex->mValid = false;

		sRamTexTable[i].inUse = false;
		sRamTexTable[i].texture = NULL;
		sRamTexTable[i].size = 0;
	}
	return freed;
}

void PspRamTexturesEvictAll(void)
{
	bool synced = false;
	for (int i = 0; i < sRamTexCount; ++i)
	{
		if (!sRamTexTable[i].inUse || !sRamTexTable[i].texture)
			continue;
		if (!synced)
		{
			PspRendererSyncForVramWrite();
			synced = true;
		}
		PspGsTexture* tex = sRamTexTable[i].texture;
		PspRendererInvalidateTextureState(tex);
		if (tex->mRamPtr)
		{
			free(tex->mRamPtr);
			tex->mRamPtr = NULL;
		}
		tex->mVram = 0xFFFFFFFFu;
		tex->mVramSize = 0;
		tex->mVramAllocIdx = -1;
		tex->mInRam = false;
		tex->mUploaded = false;
		tex->mValid = false;

		sRamTexTable[i].inUse = false;
		sRamTexTable[i].texture = NULL;
		sRamTexTable[i].size = 0;
	}
	sRamTexCount = 0;
	sRamTexBytes = 0;
}

uint32_t PspRamTexturesUsedBytes(void)
{
	return sRamTexBytes;
}

uint32_t PspTextureVramFreeBytes(void)
{
	return PspVramFreeBytes();
}

// ---------------------------------------------------------------------------
// Alta de texturas
// ---------------------------------------------------------------------------
void PspGsTextureInit(PspGsTexture* texture)
{
	memset(texture, 0, sizeof(*texture));
	texture->mVram = 0xFFFFFFFFu;
	texture->mRamPtr = NULL;
	texture->mClutPtr = NULL;
	texture->mVramAllocIdx = -1;
	texture->mInRam = false;
}

void PspGsTextureRelease(PspGsTexture* texture)
{
	if (!texture)
		return;

	if (texture->mUploaded)
	{
		PspRendererInvalidateTextureState(texture);
		if (texture->mInRam)
		{
			PspRendererSyncForVramWrite();
			PspRamTexUnregister(texture);
			if (texture->mRamPtr)
			{
				free(texture->mRamPtr);
				texture->mRamPtr = NULL;
			}
		}
		else
		{
			PspVramFree(texture->mVram, texture->mVramSize);
		}
	}

	texture->mVram = 0xFFFFFFFFu;
	texture->mVramSize = 0;
	texture->mRamPtr = NULL;
	texture->mVramAllocIdx = -1;
	texture->mClutPtr = NULL;
	texture->mInRam = false;
	texture->mUploaded = false;
	texture->mValid = false;
}

static uint32_t sTextureUploads = 0;

static bool PspAllocTexture(PspGsTexture* texture, int width, int height, int bytesPerPixel)
{
	if (texture->mUploaded)
		PspGsTextureRelease(texture);

	const uint32_t aSize = (uint32_t)width * (uint32_t)height * (uint32_t)bytesPerPixel;
	const uint32_t aVram = PspVramAlloc(aSize);
	if (aVram != 0xFFFFFFFFu)
	{
		// Reutilizando eDRAM que el GE podria estar muestreando: drenar antes de escribir.
		PspRendererSyncForVramWrite();

		texture->mVram = aVram;
		texture->mVramSize = aSize;
		texture->mRamPtr = NULL;
		texture->mInRam = false;
		PspVramRegisterAlloc(texture->mVram, texture->mVramSize, texture,
			(bytesPerPixel == 1) ? PSP_VRAM_KIND_T8 : PSP_VRAM_KIND_4444);
	}
	else
	{
		// eDRAM 100% activa en este frame: derivar a Main RAM alineada a 16B
		// (el GE lee texturas swizzled directo de RAM sin stalls ni re-decodes).
		if (sRamTexBytes > PspRamTexSoftLimit())
			PspRamTexturesEvictOld(60);
		if (sRamTexBytes + aSize > PspRamTexBudget())
			PspRamTexturesEvictOld(2);

		void* aRam = memalign(16, aSize);
		if (!aRam)
		{
			PspRamTexturesEvictOld(1);
			aRam = memalign(16, aSize);
		}
		if (!aRam)
		{
			static int sAllocFailLogs = 0;
			if (sAllocFailLogs < 16)
			{
				++sAllocFailLogs;
				SexyLogForcePrintf("[PSP] tex alloc FAILED %ux%u (%u bytes) vramFree=%uKB ramTex=%uKB\n",
					(unsigned)width, (unsigned)height, (unsigned)aSize,
					(unsigned)(PspVramFreeBytes() >> 10), (unsigned)(sRamTexBytes >> 10));
			}
			texture->mVram = 0xFFFFFFFFu;
			texture->mVramSize = 0;
			texture->mRamPtr = NULL;
			texture->mVramAllocIdx = -1;
			texture->mInRam = false;
			return false;
		}

		texture->mVram = 0xFFFFFFFFu;
		texture->mVramSize = aSize;
		texture->mRamPtr = aRam;
		texture->mVramAllocIdx = -1;
		texture->mInRam = true;
		texture->mLastUsed = PspVramGetFrame();
		PspRamTexRegister(texture, aSize);
	}

	texture->mGs.Width = width;
	texture->mGs.Height = height;
	texture->mLogicalWidth = width;
	texture->mLogicalHeight = height;
	texture->mUploaded = true;
	texture->mValid = true;
	++sTextureUploads;
	return true;
}

static inline uint8_t PspShrinkFor(int width, int height, int bytesPerPixel)
{
#if PSP_TEXTURE_SHRINK_SHIFT > 0
	const int minWidth = (bytesPerPixel == 1) ? (16 << PSP_TEXTURE_SHRINK_SHIFT) : (8 << PSP_TEXTURE_SHRINK_SHIFT);
	const int minHeight = (bytesPerPixel == 1) ? (8 << PSP_TEXTURE_SHRINK_SHIFT) : (8 << PSP_TEXTURE_SHRINK_SHIFT);

	if (width < minWidth || height < minHeight)
		return 0;

	if (bytesPerPixel != 1 && (uint32_t)width * (uint32_t)height >= (256u * 256u))
		return PSP_TEXTURE_SHRINK_SHIFT + 1;

	return PSP_TEXTURE_SHRINK_SHIFT;
#else
	(void)width; (void)height; (void)bytesPerPixel;
	return 0;
#endif
}

bool PspGsTextureSetPixels(PspGsTexture* texture, const void* pixels, int width, int height,
	int pitchBytes, PspSourcePixelFormat format, bool allowShrink)
{
	if (!texture || !pixels || width <= 0 || height <= 0)
		return false;

	const int bytesPerPixel = PspSourcePixelBytes(format);
	const uint8_t shrink = allowShrink ? PspShrinkFor(width, height, 2) : 0;
	const int block = 1 << shrink;
	const int dstWidth = (width + block - 1) >> shrink;
	const int dstHeight = (height + block - 1) >> shrink;

	if (!PspAllocTexture(texture, dstWidth, dstHeight, 2))
		return false;

	// Buffer scratch estatico de 8 filas (max 512x8x2 = 8 KB): evita malloc/free
	// y fragmentacion de heap en cada subida a VRAM manteniendo escritura cacheada.
	static uint16_t sSwizzleStrip[512 * 8] __attribute__((aligned(64)));
	const int blocksPerRow = dstWidth >> 3;
	const bool useStrip = (!texture->mInRam && dstWidth <= 512 && (dstWidth & 7) == 0 && (dstHeight & 7) == 0);
	uint16_t* dstBase = texture->mInRam ? (uint16_t*)texture->mRamPtr : (uint16_t*)PspVramPtr(texture->mVram);

	for (int y0 = 0; y0 < dstHeight; y0 += 8)
	{
		const int yEnd = (y0 + 8 <= dstHeight) ? (y0 + 8) : dstHeight;
		uint16_t* bandDst = useStrip ? sSwizzleStrip : (dstBase + ((y0 >> 3) * blocksPerRow << 6));

		if (shrink == 0)
		{
			// Fast path sin shrink: sin bucles internos ni divisiones enteras por pixel.
			for (int y = y0; y < yEnd; ++y)
			{
				const uint8_t* row = (const uint8_t*)pixels + (size_t)y * pitchBytes;
				const int rowSub = (y & 7) << 3;
				for (int x = 0; x < dstWidth; ++x)
				{
					uint8_t bgra[4];
					PspDecodeSourcePixel(row + (size_t)x * bytesPerPixel, format, bgra);
					const int aOffset = ((x >> 3) << 6) + rowSub + (x & 7);
					bandDst[aOffset] = bgra[3] ? PspBgraTo4444(bgra) : 0u;
				}
			}
		}
		else
		{
			for (int y = y0; y < yEnd; ++y)
			{
				const int rowSub = (y & 7) << 3;
				for (int x = 0; x < dstWidth; ++x)
				{
					uint32_t sumA = 0, sumR = 0, sumG = 0, sumB = 0, samples = 0;

					for (int by = 0; by < block; ++by)
					{
						const int sy = (y << shrink) + by;
						if (sy >= height)
							break;
						const uint8_t* row = (const uint8_t*)pixels + (size_t)sy * pitchBytes;

						for (int bx = 0; bx < block; ++bx)
						{
							const int sx = (x << shrink) + bx;
							if (sx >= width)
								break;

							uint8_t bgra[4];
							PspDecodeSourcePixel(row + (size_t)sx * bytesPerPixel, format, bgra);
							sumB += bgra[0] * bgra[3];
							sumG += bgra[1] * bgra[3];
							sumR += bgra[2] * bgra[3];
							sumA += bgra[3];
							++samples;
						}
					}

					uint8_t out[4];
					if (sumA)
					{
						out[0] = (uint8_t)(sumB / sumA);
						out[1] = (uint8_t)(sumG / sumA);
						out[2] = (uint8_t)(sumR / sumA);
					}
					else
					{
						out[0] = out[1] = out[2] = 0;
					}
					out[3] = samples ? (uint8_t)(sumA / samples) : 0;

					const int aOffset = ((x >> 3) << 6) + rowSub + (x & 7);
					bandDst[aOffset] = PspBgraTo4444(out);
				}
			}
		}

		if (useStrip)
		{
			memcpy(dstBase + ((y0 >> 3) * blocksPerRow << 6), sSwizzleStrip,
				(size_t)dstWidth * 8 * sizeof(uint16_t));
		}
	}

	if (texture->mInRam)
	{
		sceKernelDcacheWritebackRange(texture->mRamPtr, texture->mVramSize);
	}

	texture->mPsm = GU_PSM_4444;
	texture->mShrink = shrink;
	texture->mClutPtr = NULL;
	texture->mClutEntryCount = 0;
	texture->mClutShared = false;
	return true;
}

bool PspGsTextureSetIndexed(PspGsTexture* texture, const uint8_t* indices, int width, int height,
	int pitch, const uint32_t* sharedClut, int paletteCount, bool allowShrink)
{
	if (!texture || !indices || !sharedClut || width <= 0 || height <= 0 || paletteCount <= 0)
		return false;

	if (paletteCount > 256)
		paletteCount = 256;

	const uint8_t shrink = allowShrink ? PspShrinkFor(width, height, 1) : 0;
	const int block = 1 << shrink;
	const int dstWidth = (width + block - 1) >> shrink;
	const int dstHeight = (height + block - 1) >> shrink;

	if (!PspAllocTexture(texture, dstWidth, dstHeight, 1))
		return false;

	// Buffer scratch estatico de 8 filas T8 (max 512x8 = 4 KB): sin malloc/free
	// y copia por bloques de 16 bytes contiguos cuando shrink == 0.
	static uint8_t sSwizzleStripT8[512 * 8] __attribute__((aligned(64)));
	const int blocksPerRow = dstWidth >> 4;
	const bool useStrip = (!texture->mInRam && dstWidth <= 512 && (dstWidth & 15) == 0 && (dstHeight & 7) == 0);
	uint8_t* dstBase = texture->mInRam ? (uint8_t*)texture->mRamPtr : (uint8_t*)PspVramPtr(texture->mVram);

	for (int y0 = 0; y0 < dstHeight; y0 += 8)
	{
		const int yEnd = (y0 + 8 <= dstHeight) ? (y0 + 8) : dstHeight;
		uint8_t* bandDst = useStrip ? sSwizzleStripT8 : (dstBase + (((y0 >> 3) * blocksPerRow) << 7));

		if (shrink == 0 && (dstWidth & 15) == 0)
		{
			for (int y = y0; y < yEnd; ++y)
			{
				const uint8_t* srcRow = indices + (size_t)y * pitch;
				const int rowOff = (y & 7) << 4;
				for (int bx = 0; bx < blocksPerRow; ++bx)
				{
					memcpy(bandDst + (bx << 7) + rowOff, srcRow + (bx << 4), 16);
				}
			}
		}
		else
		{
			for (int y = y0; y < yEnd; ++y)
			{
				const uint8_t* srcRow = indices + (size_t)(y << shrink) * pitch;
				const int rowOff = (y & 7) << 4;
				for (int x = 0; x < dstWidth; ++x)
				{
					const int aOffset = ((x >> 4) << 7) + rowOff + (x & 15);
					bandDst[aOffset] = srcRow[x << shrink];
				}
			}
		}

		if (useStrip)
		{
			memcpy(dstBase + (((y0 >> 3) * blocksPerRow) << 7), sSwizzleStripT8, (size_t)dstWidth * 8);
		}
	}

	if (texture->mInRam)
	{
		sceKernelDcacheWritebackRange(texture->mRamPtr, texture->mVramSize);
	}

	texture->mPsm = GU_PSM_T8;
	texture->mShrink = shrink;
	texture->mClutPtr = sharedClut;
	texture->mClutEntryCount = paletteCount;
	texture->mClutShared = true;
	return true;
}

void PspGsTextureSetLinearFilter(PspGsTexture* texture, bool linear)
{
	if (texture)
		texture->mLinear = linear;
}

bool PspGsTextureEnsureResident(const PspGsTexture* texture)
{
	if (texture == NULL || !texture->mUploaded || !texture->mValid)
		return false;
	return texture->mInRam ? (texture->mRamPtr != NULL) : (texture->mVram != 0xFFFFFFFFu);
}

uint32_t PspGsTextureTakeUploads(void)
{
	const uint32_t aCount = sTextureUploads;
	sTextureUploads = 0;
	return aCount;
}

bool PspGsTextureRead(const PspGsTexture* texture, int x, int y, int width, int height,
	uint32_t* output, int outputPitchPixels)
{
	(void)texture; (void)x; (void)y; (void)width; (void)height;
	(void)output; (void)outputPitchPixels;
	return false;
}

#endif // PSP_PLATFORM
