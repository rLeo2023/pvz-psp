#ifdef PSP_PLATFORM

#include "PspVramAllocator.h"
#include "PspConfig.h"
#include "graphics/PspGsTexture.h"
#include "misc/SexyLog.h"
#include <stdio.h>

// Allocator best-fit con lista de huecos ordenada por direccion, retraccion de
// bumps y LRU consciente de bloques contiguos cuando la VRAM se llena.

#define PSP_MAX_VRAM_FREE   512
#define PSP_MAX_VRAM_ALLOCS 1024

struct PspVramBlock
{
	uint32_t vram;
	uint32_t size;
};

struct PspVramAllocInfo
{
	uint32_t vram;
	uint32_t size;
	PspGsTexture* texture;
	uint32_t lastUsedFrame;
	uint32_t uploadToken;
	bool inUse;
	bool pinned;
	uint8_t kind; // PSP_VRAM_KIND_*, metrics breakdown only
};

// Size at or above which an allocation is packed against the top of the region
// instead of the bottom, keeping large tiles grouped together.
#define PSP_VRAM_BIG_THRESHOLD (8u << 10)

static PspVramBlock sVramFree[PSP_MAX_VRAM_FREE];
static int sVramFreeCount = 0;
static uint32_t sVramBump = PSP_TEXTURE_BASE;    // small allocations grow up
static uint32_t sVramBigBump = PSP_TEXTURE_END;  // large allocations grow down
static uint32_t sVramUsed = 0;

static PspVramAllocInfo sVramAllocs[PSP_MAX_VRAM_ALLOCS];
static int sVramAllocCount = 0;
static uint32_t sCurrentFrame = 0;
static uint32_t sActiveUploadToken = 0;
static uint32_t sNextUploadToken = 1;

static uint32_t sVramEvictions = 0;

extern int sLastBoundTexture; // desde PspRenderer.cpp
extern uintptr_t sLastBoundTexAddr; // desde PspRenderer.cpp

static inline uint32_t PspVramAlign(uint32_t size)
{
	return (size + (PSP_VRAM_ALIGN - 1u)) & ~(PSP_VRAM_ALIGN - 1u);
}

static void PspVramRemoveBlock(int index)
{
	for (int i = index; i + 1 < sVramFreeCount; ++i)
		sVramFree[i] = sVramFree[i + 1];
	--sVramFreeCount;
}

// Reclaim free-list blocks that touch sVramBump or sVramBigBump so the central
// contiguous gap grows back instead of staying permanently split after churn.
static void PspVramRetractBumps(void)
{
	bool aChanged = true;
	while (aChanged)
	{
		aChanged = false;
		for (int i = 0; i < sVramFreeCount; ++i)
		{
			if (sVramFree[i].vram + sVramFree[i].size == sVramBump)
			{
				sVramBump = sVramFree[i].vram;
				PspVramRemoveBlock(i);
				aChanged = true;
				break;
			}
			if (sVramFree[i].vram == sVramBigBump)
			{
				sVramBigBump += sVramFree[i].size;
				PspVramRemoveBlock(i);
				aChanged = true;
				break;
			}
		}
	}
}

// Insert a freed range keeping sVramFree sorted by address and coalesced with
// its neighbours, then retract bumps if adjacent.
static void PspVramInsertFreeBlock(uint32_t vram, uint32_t size)
{
	if (size == 0)
		return;

	if (vram + size == sVramBump)
	{
		sVramBump = vram;
		PspVramRetractBumps();
		return;
	}
	if (vram == sVramBigBump)
	{
		sVramBigBump += size;
		PspVramRetractBumps();
		return;
	}

	int pos = 0;
	while (pos < sVramFreeCount && sVramFree[pos].vram < vram)
		++pos;

	if (pos > 0 && sVramFree[pos - 1].vram + sVramFree[pos - 1].size == vram)
	{
		sVramFree[pos - 1].size += size;
		if (pos < sVramFreeCount &&
			sVramFree[pos - 1].vram + sVramFree[pos - 1].size == sVramFree[pos].vram)
		{
			sVramFree[pos - 1].size += sVramFree[pos].size;
			PspVramRemoveBlock(pos);
		}
		PspVramRetractBumps();
		return;
	}
	if (pos < sVramFreeCount && vram + size == sVramFree[pos].vram)
	{
		sVramFree[pos].vram = vram;
		sVramFree[pos].size += size;
		PspVramRetractBumps();
		return;
	}

	if (sVramFreeCount >= PSP_MAX_VRAM_FREE)
		return;

	for (int i = sVramFreeCount; i > pos; --i)
		sVramFree[i] = sVramFree[i - 1];
	sVramFree[pos].vram = vram;
	sVramFree[pos].size = size;
	++sVramFreeCount;
}

static bool PspVramCanFitContiguous(uint32_t size)
{
	if (sVramBigBump >= sVramBump && (sVramBigBump - sVramBump) >= size)
		return true;
	for (int i = 0; i < sVramFreeCount; ++i)
	{
		if (sVramFree[i].size >= size)
			return true;
	}
	return false;
}

// Registra una asignacion en la tabla LRU.
void PspVramRegisterAlloc(uint32_t vram, uint32_t size, PspGsTexture* texture, uint8_t kind)
{
	if (sVramAllocCount >= PSP_MAX_VRAM_ALLOCS)
	{
		int aKept = 0;
		for (int i = 0; i < sVramAllocCount; ++i)
		{
			if (sVramAllocs[i].inUse)
			{
				sVramAllocs[aKept] = sVramAllocs[i];
				if (sVramAllocs[aKept].texture && sVramAllocs[aKept].texture->mVram == sVramAllocs[aKept].vram)
					sVramAllocs[aKept].texture->mVramAllocIdx = (int16_t)aKept;
				++aKept;
			}
		}
		sVramAllocCount = aKept;

		if (sVramAllocCount >= PSP_MAX_VRAM_ALLOCS)
		{
			SexyLogForcePrintf("[PSP] vram alloc table FULL (%d live)\n", sVramAllocCount);
			return;
		}
	}

	const int idx = sVramAllocCount++;
	sVramAllocs[idx].vram = vram;
	sVramAllocs[idx].size = size;
	sVramAllocs[idx].texture = texture;
	sVramAllocs[idx].lastUsedFrame = sCurrentFrame;
	sVramAllocs[idx].uploadToken = sActiveUploadToken;
	sVramAllocs[idx].inUse = true;
	sVramAllocs[idx].pinned = false;
	sVramAllocs[idx].kind = kind;
	if (texture && texture->mVram == vram)
		texture->mVramAllocIdx = (int16_t)idx;
}

static void PspVramUnregisterAlloc(uint32_t vram)
{
	for (int i = 0; i < sVramAllocCount; ++i)
	{
		if (sVramAllocs[i].vram == vram && sVramAllocs[i].inUse)
		{
			if (sVramAllocs[i].texture && sVramAllocs[i].texture->mVramAllocIdx == i)
				sVramAllocs[i].texture->mVramAllocIdx = -1;
			sVramAllocs[i].inUse = false;
			return;
		}
	}
}

void PspVramSetFrame(uint32_t frame)
{
	sCurrentFrame = frame;
}

uint32_t PspVramGetFrame(void)
{
	return sCurrentFrame;
}

void PspVramTouchTexture(PspGsTexture* texture)
{
	if (!texture || texture->mVram == 0xFFFFFFFFu)
		return;

	const int idx = (int)texture->mVramAllocIdx;
	if (idx >= 0 && idx < sVramAllocCount &&
		sVramAllocs[idx].inUse && sVramAllocs[idx].vram == texture->mVram)
	{
		sVramAllocs[idx].lastUsedFrame = sCurrentFrame;
		return;
	}

	// Fallback if table was compacted or index unset.
	for (int i = 0; i < sVramAllocCount; ++i)
	{
		if (sVramAllocs[i].inUse && sVramAllocs[i].vram == texture->mVram)
		{
			sVramAllocs[i].lastUsedFrame = sCurrentFrame;
			texture->mVramAllocIdx = (int16_t)i;
			return;
		}
	}
}

void PspVramTouchAlloc(uint32_t vram)
{
	if (vram == 0xFFFFFFFFu)
		return;
	for (int i = 0; i < sVramAllocCount; ++i)
	{
		if (sVramAllocs[i].vram == vram && sVramAllocs[i].inUse)
		{
			sVramAllocs[i].lastUsedFrame = sCurrentFrame;
			if (sVramAllocs[i].texture && sVramAllocs[i].texture->mVram == vram)
				sVramAllocs[i].texture->mVramAllocIdx = (int16_t)i;
			return;
		}
	}
}

void PspVramSetPinned(uint32_t vram, bool pinned)
{
	for (int i = 0; i < sVramAllocCount; ++i)
	{
		if (sVramAllocs[i].vram == vram && sVramAllocs[i].inUse)
		{
			sVramAllocs[i].pinned = pinned;
		}
	}
}

void PspVramBeginUpload(void)
{
	++sNextUploadToken;
	if (sNextUploadToken == 0)
		sNextUploadToken = 1;
	sActiveUploadToken = sNextUploadToken;
}

void PspVramEndUpload(void)
{
	sActiveUploadToken = 0;
}

// Expulsa las asignaciones mas antiguas hasta que exista un hueco CONTIGUO
// de al menos neededSize bytes (o no queden candidatas expulsables).
static bool PspVramEvictLRU(uint32_t neededSize)
{
	while (!PspVramCanFitContiguous(neededSize))
	{
		int victim = -1;
		uint32_t oldest = 0xFFFFFFFFu;
		bool allowPinned = false;

		for (int i = 0; i < sVramAllocCount; ++i)
		{
			if (!sVramAllocs[i].inUse)
				continue;
			if (sVramAllocs[i].pinned)
				continue;

			if (sLastBoundTexture >= 0)
			{
				const uint32_t bound = (uint32_t)sLastBoundTexture;
				if (sVramAllocs[i].vram == bound)
					continue;
				if (sVramAllocs[i].texture && sVramAllocs[i].texture->mVram == bound)
					continue;
			}

			// Proteger texturas usadas en los ultimos 20 frames (~0.33s): evita
			// expulsar y resubir sprites de animacion en oleadas grandes (thrashing)
			// y deja que el exceso pase limpio a Main RAM (ramTex).
			if (sCurrentFrame - sVramAllocs[i].lastUsedFrame <= 20)
				continue;

			if (sVramAllocs[i].lastUsedFrame < oldest)
			{
				oldest = sVramAllocs[i].lastUsedFrame;
				victim = i;
			}
		}

		if (victim < 0)
		{
			// Fallback: allow evicting pinned entries if all unpinned are in use.
			allowPinned = true;
			for (int i = 0; i < sVramAllocCount; ++i)
			{
				if (!sVramAllocs[i].inUse)
					continue;
				if (sLastBoundTexture >= 0)
				{
					const uint32_t bound = (uint32_t)sLastBoundTexture;
					if (sVramAllocs[i].vram == bound)
						continue;
					if (sVramAllocs[i].texture && sVramAllocs[i].texture->mVram == bound)
						continue;
				}
				if (sCurrentFrame - sVramAllocs[i].lastUsedFrame <= 20)
					continue;
				if (sVramAllocs[i].lastUsedFrame < oldest)
				{
					oldest = sVramAllocs[i].lastUsedFrame;
					victim = i;
				}
			}
			if (victim < 0)
			{
				// Toda la eDRAM esta en uso en el frame actual/anterior:
				// no expulsar del mismo frame (evita thrashing a 2 FPS en Pausa/HugeWave);
				// PspAllocTexture derivara esta textura a Main RAM alineada a 16B.
				break;
			}
		}

		PspGsTexture* victimTex = sVramAllocs[victim].texture;

		for (int i = 0; i < sVramAllocCount; ++i)
		{
			if (!sVramAllocs[i].inUse)
				continue;
			if (!allowPinned && sVramAllocs[i].pinned)
				continue;
			if (i != victim && (victimTex == NULL || sVramAllocs[i].texture != victimTex))
				continue;

			uint32_t vram = sVramAllocs[i].vram;
			uint32_t size = PspVramAlign(sVramAllocs[i].size);

			sVramAllocs[i].inUse = false;

			if (size > sVramUsed)
				sVramUsed = 0;
			else
				sVramUsed -= size;

			PspVramInsertFreeBlock(vram, size);
		}

		if (victimTex)
		{
			victimTex->mVram = 0xFFFFFFFFu;
			victimTex->mVramSize = 0;
			victimTex->mVramAllocIdx = -1;
			victimTex->mUploaded = false;
			victimTex->mValid = false;
			++sVramEvictions;
#if PSP_TRACE_VERBOSE
			static int sEvictLogs = 0;
			if (sEvictLogs < 60)
			{
				++sEvictLogs;
				SexyLogForcePrintf("[PSP] evict psm=%d %dx%d need=%u free=%uKB\n",
					(int)victimTex->mPsm, victimTex->mGs.Width, victimTex->mGs.Height,
					(unsigned)neededSize, (unsigned)(PspVramFreeBytes() >> 10));
			}
#endif
		}
	}

	return PspVramCanFitContiguous(neededSize);
}

static uint32_t PspVramAllocNoEvict(uint32_t size)
{
	int best = -1;
	for (int i = 0; i < sVramFreeCount; ++i)
	{
		if (sVramFree[i].size >= size &&
			(best < 0 || sVramFree[i].size < sVramFree[best].size))
			best = i;
	}

	if (best >= 0)
	{
		uint32_t aVram = sVramFree[best].vram;
		if (sVramFree[best].size == size)
			PspVramRemoveBlock(best);
		else
		{
			sVramFree[best].vram += size;
			sVramFree[best].size -= size;
		}
		sVramUsed += size;
		return aVram;
	}

	if (size >= PSP_VRAM_BIG_THRESHOLD)
	{
		if (sVramBigBump >= sVramBump + size)
		{
			sVramBigBump -= size;
			sVramUsed += size;
			return sVramBigBump;
		}
	}
	else if (sVramBump + size <= sVramBigBump)
	{
		const uint32_t aVram = sVramBump;
		sVramBump += size;
		sVramUsed += size;
		return aVram;
	}

	return 0xFFFFFFFFu;
}

uint32_t PspVramAlloc(uint32_t size)
{
	if (size == 0)
		return 0;

	size = PspVramAlign(size);

	uint32_t aVram = PspVramAllocNoEvict(size);
	if (aVram != 0xFFFFFFFFu)
		return aVram;

	if (PspVramEvictLRU(size))
		return PspVramAllocNoEvict(size);

	return 0xFFFFFFFFu;
}

void PspVramFree(uint32_t vram, uint32_t size)
{
	if (vram == 0xFFFFFFFFu || size == 0)
		return;

	size = PspVramAlign(size);
	if (size > sVramUsed)
		sVramUsed = 0;
	else
		sVramUsed -= size;

	PspVramUnregisterAlloc(vram);
	PspVramInsertFreeBlock(vram, size);
}

void PspVramEvictAll(void)
{
	for (int i = 0; i < sVramAllocCount; ++i)
	{
		if (sVramAllocs[i].inUse && sVramAllocs[i].texture != NULL)
		{
			sVramAllocs[i].texture->mVram = 0xFFFFFFFFu;
			sVramAllocs[i].texture->mVramSize = 0;
			sVramAllocs[i].texture->mVramAllocIdx = -1;
			sVramAllocs[i].texture->mUploaded = false;
			sVramAllocs[i].texture->mValid = false;
		}
	}
	PspRamTexturesEvictAll();
	sLastBoundTexture = -1;
	sLastBoundTexAddr = 0;

	sVramFreeCount = 0;
	sVramBump = PSP_TEXTURE_BASE;
	sVramBigBump = PSP_TEXTURE_END;
	sVramUsed = 0;
	sVramAllocCount = 0;
	sActiveUploadToken = 0;
}

uint32_t PspVramFreeBytes(void)
{
	uint32_t aFree = sVramBigBump - sVramBump;
	for (int i = 0; i < sVramFreeCount; ++i)
		aFree += sVramFree[i].size;
	return aFree;
}

uint32_t PspVramUsedBytes(void)
{
	return sVramUsed;
}

uint32_t PspVramTakeEvictions(void)
{
	const uint32_t aCount = sVramEvictions;
	sVramEvictions = 0;
	return aCount;
}

uint32_t PspVramPeekEvictions(void)
{
	return sVramEvictions;
}

void PspVramStats(uint32_t* t8Bytes, uint32_t* c4444Bytes, uint32_t* clutBytes)
{
	uint32_t aT8 = 0;
	uint32_t a4444 = 0;
	uint32_t aClut = 0;

	for (int i = 0; i < sVramAllocCount; ++i)
	{
		if (!sVramAllocs[i].inUse)
			continue;

		const uint32_t aSize = PspVramAlign(sVramAllocs[i].size);
		switch (sVramAllocs[i].kind)
		{
			case PSP_VRAM_KIND_T8:   aT8 += aSize; break;
			case PSP_VRAM_KIND_CLUT: aClut += aSize; break;
			default:                 a4444 += aSize; break;
		}
	}

	if (t8Bytes)
		*t8Bytes = aT8;
	if (c4444Bytes)
		*c4444Bytes = a4444;
	if (clutBytes)
		*clutBytes = aClut;
}

#endif // PSP_PLATFORM