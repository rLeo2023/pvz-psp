#ifdef PSP_PLATFORM

#include "PspRenderer.h"
#include "PspGsTexture.h"
#include "PspConfig.h"
#include "PspVramAllocator.h"
#include "graphics/PspGraphicsInterface.h"
#include "misc/SexyLog.h"
#include "SexyAppBase.h"

#include <pspgu.h>
#include <pspdisplay.h>
#include <pspkernel.h>
#include <pspthreadman.h>
#include <malloc.h>
#include <string.h>
#include <math.h>
#include <stdio.h>

namespace Sexy
{
	unsigned int PspSoundPcmBytes();
	unsigned int PspSoundPcmEvictions();
}

// ---------------------------------------------------------------------------
// Formato de vertice del GE para 2D (24 bytes, multiplo de 4)
// ---------------------------------------------------------------------------
struct PspGuVertex
{
	float          u;
	float          v;
	uint32_t       color;
	float          x;
	float          y;
	float          z;
};

// Arena de vertices por frame (accedido siempre por alias uncached 0x40000000).
// En PSP fisica el GE lee vertices por DMA de forma asincrona respecto a la CPU;
// reutilizar un buffer pequeno en cada draw sobrescribia los vertices antes de
// que el GE los leyera, rompiendo los graficos en hardware real.
static PspGuVertex sVertices[PSP_FRAME_MAX_VERTICES] __attribute__((aligned(64)));
static int sArenaCursor = 0;   // inicio del lote actual dentro de sVertices
static int sVertexCount = 0;   // vertices acumulados en el lote actual
static PspGsTexture* sBatchTexture = NULL;
static bool sBatchAdditive = false;
static bool sBatchTextured = false;
static int sBatchPrim = GU_TRIANGLES;

// Cache de estado GE por display list para evitar comandos redundantes en cada bind.
static int sGuTex2DEnabled = -1;
static int sGuTexPsm = -1;
static bool sGuClutModeSet = false;
static bool sGuTexFilterSet = false;

static bool sGuReady = false;
static bool sFrameOpen = false;
static uint32_t sList[0x8000] __attribute__((aligned(64)));

static inline PspGuVertex* PspUncachedVertices(void)
{
	return (PspGuVertex*)((uintptr_t)sVertices | 0x40000000u);
}

static inline void* PspUncachedList(void)
{
	return (void*)((uintptr_t)sList | 0x40000000u);
}

static int sLogicalWidth = 800;
static int sLogicalHeight = 600;
static int sViewportX = 0;
static int sViewportY = 0;
static int sViewportW = PSP_FB_WIDTH;
static int sViewportH = PSP_FB_HEIGHT;
static float sViewportXf = 0.0f;
static float sViewportYf = 0.0f;
static float sScaleX = (float)PSP_FB_WIDTH / 800.0f;
static float sScaleY = (float)PSP_FB_HEIGHT / 600.0f;

static inline void PspUpdateViewportScale(void)
{
	sViewportXf = (float)sViewportX;
	sViewportYf = (float)sViewportY;
	sScaleX = (float)sViewportW / (float)sLogicalWidth;
	sScaleY = (float)sViewportH / (float)sLogicalHeight;
}

static int sDrawCalls = 0;
static int sTextureBinds = 0;
static uint32_t sBatchFlushes = 0;
static uint32_t sListWords = 0;

// VRAM del frame actual (para que el allocator no lo expulse).
int sLastBoundTexture = -1;
uintptr_t sLastBoundTexAddr = 0;
static const uint32_t* sLastBoundClut = NULL;
static uint32_t sFrameCounter = 0;
static uint32_t sPrevPresentUs = 0;
static uint32_t sWorstFrameUs = 0;
static uint32_t sWorstDrawScreenUs = 0;

static inline uint32_t PspGuColor(uint32_t color)
{
	return color;
}

static inline float PspToScreenX(float x)
{
	return sViewportXf + x * sScaleX;
}

static inline float PspToScreenY(float y)
{
	return sViewportYf + y * sScaleY;
}

static void PspApplyBlend(bool additive)
{
	if (additive)
		sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_FIX, 0, 0xFFFFFFFF);
	else
		sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
}

void PspRendererInit(int logicalWidth, int logicalHeight)
{
	if (sGuReady)
		return;

	// Bajar e invalidar cache antes de acceder a sList/sVertices por el alias
	// uncached 0x40000000 (regla MIPS: nunca mezclar escrituras cacheadas y
	// uncached sobre la misma linea de cache).
	sceKernelDcacheWritebackInvalidateRange(sList, sizeof(sList));
	sceKernelDcacheWritebackInvalidateRange(sVertices, sizeof(sVertices));

	sceGuInit();

	sceGuStart(GU_DIRECT, PspUncachedList());
	sceGuDrawBuffer(GU_PSM_5650, (void*)PSP_FB_DRAW_OFFSET, PSP_FB_STRIDE);
	sceGuDispBuffer(PSP_FB_WIDTH, PSP_FB_HEIGHT, (void*)PSP_FB_DISP_OFFSET, PSP_FB_STRIDE);

	sceGuOffset(2048 - (PSP_FB_WIDTH / 2), 2048 - (PSP_FB_HEIGHT / 2));
	sceGuViewport(2048, 2048, PSP_FB_WIDTH, PSP_FB_HEIGHT);

	sceGuScissor(0, 0, PSP_FB_WIDTH, PSP_FB_HEIGHT);
	sceGuEnable(GU_SCISSOR_TEST);
	sceGuDisable(GU_DEPTH_TEST);
	// Prohibir escrituras al Depth Buffer para que el GE nunca pise VRAM de texturas.
	sceGuDepthMask(GU_TRUE);
	sceGuDisable(GU_CULL_FACE);
	sceGuDisable(GU_ALPHA_TEST);
	sceGuShadeModel(GU_SMOOTH);

	PspApplyBlend(false);
	sceGuEnable(GU_BLEND);

	sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
	sceGuTexFilter(GU_LINEAR, GU_LINEAR);
	sceGuTexWrap(GU_CLAMP, GU_CLAMP);

	// Limpiar AMBOS framebuffers antes de encender el display para eliminar
	// basura grafica residual del XMB en el primer segundo.
	sceGuClearColor(0xFF000000);
	sceGuClear(GU_COLOR_BUFFER_BIT);
	sceGuFinish();
	sceGuSync(0, 0);
	sceDisplayWaitVblankStart();
	sceGuSwapBuffers();

	sceGuStart(GU_DIRECT, PspUncachedList());
	sceGuClearColor(0xFF000000);
	sceGuClear(GU_COLOR_BUFFER_BIT);
	sceGuFinish();
	sceGuSync(0, 0);
	sceDisplayWaitVblankStart();
	sceGuSwapBuffers();

	sceGuDisplay(GU_TRUE);

	sGuReady = true;
	sFrameOpen = false;
	sArenaCursor = 0;
	sVertexCount = 0;
	sBatchFlushes = 0;
	sListWords = 0;
	sLastBoundTexture = -1;
	sLastBoundTexAddr = 0;
	sLastBoundClut = NULL;
	sGuTex2DEnabled = -1;
	sGuTexPsm = -1;
	sGuClutModeSet = false;
	sGuTexFilterSet = false;

	PspRendererSetLogicalSize(logicalWidth, logicalHeight);
	PspRendererSetViewport(0, 0, PSP_FB_WIDTH, PSP_FB_HEIGHT);
}

static void PspBeginFrame(void)
{
	if (!sFrameOpen)
	{
		sceGuStart(GU_DIRECT, PspUncachedList());
		sFrameOpen = true;
	}
}

void PspRendererSetLogicalSize(int logicalWidth, int logicalHeight)
{
	if (logicalWidth > 0)
		sLogicalWidth = logicalWidth;
	if (logicalHeight > 0)
		sLogicalHeight = logicalHeight;
	PspUpdateViewportScale();
}

void PspRendererSetViewport(int x, int y, int width, int height)
{
	sViewportX = x;
	sViewportY = y;
	sViewportW = width;
	sViewportH = height;
	PspUpdateViewportScale();

	PspBeginFrame();
	sceGuScissor(0, 0, PSP_FB_WIDTH, PSP_FB_HEIGHT);
}

void PspRendererSetBlendAdditive(bool additive)
{
	if (sBatchAdditive == additive)
		return;
	PspRendererFlushBatch();
	sBatchAdditive = additive;
	PspBeginFrame();
	PspApplyBlend(additive);
}

// Drain the GE before the CPU writes into eDRAM (a texture upload, or a block
// about to be reused after eviction) or when the vertex arena / display list
// fills up mid-frame.
void PspRendererSyncForVramWrite(void)
{
#if PSP_TRACE_VERBOSE
	SexyLogForcePrintf("[PSP] tid=%d vramwrite\n", (int)sceKernelGetThreadId());
#endif
	if (!sGuReady)
		return;
	// Vaciar cualquier lote de vertices pendiente antes de cerrar el frame del GE;
	// de lo contrario, subir una textura a mitad de frame descarta el ultimo lote
	// (haciendo parpadear en negro tiles/sprites previos, sobre todo a la derecha).
	if (sVertexCount > 0)
		PspRendererFlushBatch();
	if (sFrameOpen)
	{
		sceGuFinish();
		sceGuSync(0, 0);
		sFrameOpen = false;
	}
	sBatchFlushes = 0;
	sListWords = 0;
	sArenaCursor = 0;
	sVertexCount = 0;
	sBatchTexture = NULL;
	sBatchTextured = false;
	sLastBoundTexture = -1;
	sLastBoundTexAddr = 0;
	sLastBoundClut = NULL;
	sGuTex2DEnabled = -1;
	sGuTexPsm = -1;
	sGuClutModeSet = false;
	sGuTexFilterSet = false;
}

void PspRendererClear(uint8_t red, uint8_t green, uint8_t blue, uint8_t alpha)
{
	PspBeginFrame();
	PspRendererFlushBatch();

	sceGuClearColor((uint32_t)red | ((uint32_t)green << 8) | ((uint32_t)blue << 16) | ((uint32_t)alpha << 24));
	sceGuClear(GU_COLOR_BUFFER_BIT);
}

// ---------------------------------------------------------------------------
// Lotes
// ---------------------------------------------------------------------------
void PspRendererFlushBatch(void)
{
	if (sVertexCount == 0)
		return;

	if (sBatchTextured && sBatchTexture &&
		(!PspGsTextureEnsureResident(sBatchTexture) ||
		 (sBatchTexture->mPsm == GU_PSM_T8 && sBatchTexture->mClutPtr == NULL)))
	{
#if PSP_TRACE_VERBOSE
		static int sBadTexLogs = 0;
		if (sBadTexLogs < 20)
		{
			++sBadTexLogs;
			SexyLogForcePrintf("[PSP] draw skipped: textura invalida vram=%08x clut=%p\n",
				(unsigned)sBatchTexture->mVram, (const void*)sBatchTexture->mClutPtr);
		}
#endif
		sVertexCount = 0;
		return;
	}

	++sBatchFlushes;

	PspBeginFrame();

	if (sBatchTextured && sBatchTexture)
	{
		if (sBatchTexture->mInRam)
			sBatchTexture->mLastUsed = sFrameCounter;
		else
			PspVramTouchTexture(sBatchTexture);

		void* aTexAddr = sBatchTexture->mInRam
			? sBatchTexture->mRamPtr
			: (void*)(0x04000000u | sBatchTexture->mVram);
		const uintptr_t aTexKey = (uintptr_t)aTexAddr;

		if (sGuTex2DEnabled != 1)
		{
			sceGuEnable(GU_TEXTURE_2D);
			sGuTex2DEnabled = 1;
		}

		if (sLastBoundTexAddr != aTexKey)
		{
			const int aPsm = (sBatchTexture->mPsm == GU_PSM_T8) ? GU_PSM_T8 : GU_PSM_4444;
			if (sGuTexPsm != aPsm)
			{
				sceGuTexMode(aPsm, 0, 0, GU_TRUE);
				sGuTexPsm = aPsm;
			}
			sceGuTexImage(0, sBatchTexture->mGs.Width, sBatchTexture->mGs.Height,
				sBatchTexture->mGs.Width, aTexAddr);
			sceGuTexFlush();
			if (aPsm == GU_PSM_T8 && sBatchTexture->mClutPtr != NULL)
			{
				if (!sGuClutModeSet)
				{
					sceGuClutMode(GU_PSM_8888, 0, 0xFF, 0);
					sGuClutModeSet = true;
				}
				if (sLastBoundClut != sBatchTexture->mClutPtr)
				{
					sceGuClutLoad(32, sBatchTexture->mClutPtr);
					sLastBoundClut = sBatchTexture->mClutPtr;
				}
			}
			if (!sGuTexFilterSet)
			{
				sceGuTexFilter(GU_LINEAR, GU_LINEAR);
				sGuTexFilterSet = true;
			}
			sLastBoundTexAddr = aTexKey;
			sLastBoundTexture = sBatchTexture->mInRam ? -1 : (int)sBatchTexture->mVram;
			++sTextureBinds;
			sListWords += 16;
		}
		else
		{
			sListWords += 6;
		}
	}
	else
	{
		if (sGuTex2DEnabled != 0)
		{
			sceGuDisable(GU_TEXTURE_2D);
			sGuTex2DEnabled = 0;
		}
		sLastBoundTexture = -1;
		sLastBoundTexAddr = 0;
		sListWords += 8;
	}

	PspGuVertex* aBatchPtr = &sVertices[sArenaCursor];
	sceKernelDcacheWritebackRange(aBatchPtr, (unsigned int)sVertexCount * sizeof(PspGuVertex));
	sceGuDrawArray(sBatchPrim,
		GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D,
		sVertexCount, NULL, aBatchPtr);

	++sDrawCalls;
	sArenaCursor += sVertexCount;
	sVertexCount = 0;

	if (sListWords > 0x6000)
		PspRendererSyncForVramWrite();
}

static void PspEnsureBatch(PspGsTexture* texture, bool additive, int prim = GU_TRIANGLES)
{
	const bool textured = texture != NULL;
	const int aNeed = (prim == GU_SPRITES) ? 2 : 3;
	if (sVertexCount + aNeed > PSP_BATCH_MAX_VERTICES ||
		sArenaCursor + sVertexCount + aNeed > PSP_FRAME_MAX_VERTICES ||
		sBatchTexture != texture ||
		sBatchTextured != textured ||
		sBatchAdditive != additive ||
		sBatchPrim != prim)
	{
		PspRendererFlushBatch();
		if (sArenaCursor + aNeed > PSP_FRAME_MAX_VERTICES)
			PspRendererSyncForVramWrite();
		sBatchTexture = texture;
		sBatchTextured = textured;
		sBatchPrim = prim;
	}
	if (texture)
	{
		if (texture->mInRam)
			texture->mLastUsed = sFrameCounter;
		else
			PspVramTouchTexture(texture);
	}

	if (sBatchAdditive != additive)
	{
		sBatchAdditive = additive;
		PspApplyBlend(additive);
	}
}

static void PspPushSprite(const PspGuVertex& a, const PspGuVertex& d)
{
	if (sVertexCount + 2 > PSP_BATCH_MAX_VERTICES ||
		sArenaCursor + sVertexCount + 2 > PSP_FRAME_MAX_VERTICES)
	{
		PspRendererFlushBatch();
		if (sArenaCursor + 2 > PSP_FRAME_MAX_VERTICES)
			PspRendererSyncForVramWrite();
	}
	PspGuVertex* aDst = &sVertices[sArenaCursor + sVertexCount];
	aDst[0] = a;
	aDst[1] = d;
	sVertexCount += 2;
}

static void PspPushTriangle(const PspGuVertex& a, const PspGuVertex& b, const PspGuVertex& c)
{
	if (sVertexCount + 3 > PSP_BATCH_MAX_VERTICES ||
		sArenaCursor + sVertexCount + 3 > PSP_FRAME_MAX_VERTICES)
	{
		PspRendererFlushBatch();
		if (sArenaCursor + 3 > PSP_FRAME_MAX_VERTICES)
			PspRendererSyncForVramWrite();
	}
	PspGuVertex* aDst = &sVertices[sArenaCursor + sVertexCount];
	aDst[0] = a;
	aDst[1] = b;
	aDst[2] = c;
	sVertexCount += 3;
}

static inline PspGuVertex PspMakeScreenVertex(float sx, float sy, float u, float v, uint32_t color)
{
	PspGuVertex aVertex;
	aVertex.u = u;
	aVertex.v = v;
	aVertex.color = PspGuColor(color);
	aVertex.x = sx;
	aVertex.y = sy;
	aVertex.z = 0.0f;
	return aVertex;
}

// ---------------------------------------------------------------------------
// Recorte al viewport [0, 480] x [0, 272] para GU_TRANSFORM_2D
//
// En PSP fisica, pasar coordenadas negativas o fuera del guardband en modo
// GU_TRANSFORM_2D genera triangulos corruptos y lineas cruzadas (streaks) por
// toda la pantalla. PPSSPP suele ocultarlo.
// ---------------------------------------------------------------------------
static inline PspGuVertex PspLerpVertex(const PspGuVertex& a, const PspGuVertex& b, float t)
{
	PspGuVertex out;
	out.x = a.x + (b.x - a.x) * t;
	out.y = a.y + (b.y - a.y) * t;
	out.z = 0.0f;
	out.u = a.u + (b.u - a.u) * t;
	out.v = a.v + (b.v - a.v) * t;
	if (a.color == b.color)
	{
		out.color = a.color;
	}
	else
	{
		const uint32_t r = (uint32_t)((int)(a.color & 0xFF) + (int)(((int)(b.color & 0xFF) - (int)(a.color & 0xFF)) * t));
		const uint32_t g = (uint32_t)((int)((a.color >> 8) & 0xFF) + (int)(((int)((b.color >> 8) & 0xFF) - (int)((a.color >> 8) & 0xFF)) * t));
		const uint32_t bl = (uint32_t)((int)((a.color >> 16) & 0xFF) + (int)(((int)((b.color >> 16) & 0xFF) - (int)((a.color >> 16) & 0xFF)) * t));
		const uint32_t al = (uint32_t)((int)((a.color >> 24) & 0xFF) + (int)(((int)((b.color >> 24) & 0xFF) - (int)((a.color >> 24) & 0xFF)) * t));
		out.color = (r & 0xFFu) | ((g & 0xFFu) << 8) | ((bl & 0xFFu) << 16) | ((al & 0xFFu) << 24);
	}
	return out;
}

static int PspClipPolyAxis(const PspGuVertex* in, int inCount, PspGuVertex* out,
	int axis, float bound, bool keepGreater)
{
	if (inCount < 3)
		return 0;

	int outCount = 0;
	const PspGuVertex* prev = &in[inCount - 1];
	float prevVal = (axis == 0) ? prev->x : prev->y;
	bool prevIn = keepGreater ? (prevVal >= bound) : (prevVal <= bound);

	for (int i = 0; i < inCount; ++i)
	{
		const PspGuVertex* cur = &in[i];
		float curVal = (axis == 0) ? cur->x : cur->y;
		bool curIn = keepGreater ? (curVal >= bound) : (curVal <= bound);

		if (curIn)
		{
			if (!prevIn)
			{
				float denom = curVal - prevVal;
				float t = (denom != 0.0f) ? ((bound - prevVal) / denom) : 0.0f;
				PspGuVertex v = PspLerpVertex(*prev, *cur, t);
				if (axis == 0) v.x = bound; else v.y = bound;
				if (outCount < 8) out[outCount++] = v;
			}
			if (outCount < 8) out[outCount++] = *cur;
		}
		else if (prevIn)
		{
			float denom = curVal - prevVal;
			float t = (denom != 0.0f) ? ((bound - prevVal) / denom) : 0.0f;
			PspGuVertex v = PspLerpVertex(*prev, *cur, t);
			if (axis == 0) v.x = bound; else v.y = bound;
			if (outCount < 8) out[outCount++] = v;
		}

		prev = cur;
		prevVal = curVal;
		prevIn = curIn;
	}
	return outCount;
}

static inline float PspMinF(float a, float b) { return (a < b) ? a : b; }
static inline float PspMaxF(float a, float b) { return (a > b) ? a : b; }

static void PspPushClippedTriangle(const PspGuVertex& v0, const PspGuVertex& v1, const PspGuVertex& v2)
{
	const float minX = PspMinF(v0.x, PspMinF(v1.x, v2.x));
	const float maxX = PspMaxF(v0.x, PspMaxF(v1.x, v2.x));
	const float minY = PspMinF(v0.y, PspMinF(v1.y, v2.y));
	const float maxY = PspMaxF(v0.y, PspMaxF(v1.y, v2.y));

	const float kMaxX = (float)PSP_FB_WIDTH;
	const float kMaxY = (float)PSP_FB_HEIGHT;

	// Frustum cull: completamente fuera de pantalla.
	if (maxX <= 0.0f || minX >= kMaxX || maxY <= 0.0f || minY >= kMaxY)
		return;

	// Fast-path: totalmente dentro de pantalla.
	if (minX >= 0.0f && maxX <= kMaxX && minY >= 0.0f && maxY <= kMaxY)
	{
		PspPushTriangle(v0, v1, v2);
		return;
	}

	// Recorte Sutherland-Hodgman contra [0, 480] x [0, 272].
	PspGuVertex bufA[8];
	PspGuVertex bufB[8];
	bufA[0] = v0;
	bufA[1] = v1;
	bufA[2] = v2;
	int n = 3;

	if (minX < 0.0f) { n = PspClipPolyAxis(bufA, n, bufB, 0, 0.0f, true); memcpy(bufA, bufB, n * sizeof(PspGuVertex)); }
	if (n < 3) return;
	if (maxX > kMaxX) { n = PspClipPolyAxis(bufA, n, bufB, 0, kMaxX, false); memcpy(bufA, bufB, n * sizeof(PspGuVertex)); }
	if (n < 3) return;
	if (minY < 0.0f) { n = PspClipPolyAxis(bufA, n, bufB, 1, 0.0f, true); memcpy(bufA, bufB, n * sizeof(PspGuVertex)); }
	if (n < 3) return;
	if (maxY > kMaxY) { n = PspClipPolyAxis(bufA, n, bufB, 1, kMaxY, false); memcpy(bufA, bufB, n * sizeof(PspGuVertex)); }
	if (n < 3) return;

	for (int i = 1; i + 1 < n; ++i)
		PspPushTriangle(bufA[0], bufA[i], bufA[i + 1]);
}

// ---------------------------------------------------------------------------
// Primitivas
// ---------------------------------------------------------------------------
void PspRendererDrawSolidSprite(float x1, float y1, float x2, float y2, uint32_t color)
{
	if ((color >> 24) == 0)
		return;

	float sx1 = PspToScreenX(x1);
	float sy1 = PspToScreenY(y1);
	float sx2 = PspToScreenX(x2);
	float sy2 = PspToScreenY(y2);

	if (sx1 > sx2) { float t = sx1; sx1 = sx2; sx2 = t; }
	if (sy1 > sy2) { float t = sy1; sy1 = sy2; sy2 = t; }

	const float kMaxX = (float)PSP_FB_WIDTH;
	const float kMaxY = (float)PSP_FB_HEIGHT;
	if (sx2 <= 0.0f || sx1 >= kMaxX || sy2 <= 0.0f || sy1 >= kMaxY)
		return;

	if (sx1 < 0.0f) sx1 = 0.0f;
	if (sy1 < 0.0f) sy1 = 0.0f;
	if (sx2 > kMaxX) sx2 = kMaxX;
	if (sy2 > kMaxY) sy2 = kMaxY;

	PspEnsureBatch(NULL, sBatchAdditive, GU_SPRITES);

	PspGuVertex a = PspMakeScreenVertex(sx1, sy1, 0.0f, 0.0f, color);
	PspGuVertex d = PspMakeScreenVertex(sx2, sy2, 0.0f, 0.0f, color);
	PspPushSprite(a, d);
}

void PspRendererDrawTriangle(float x1, float y1, uint32_t color1,
	float x2, float y2, uint32_t color2,
	float x3, float y3, uint32_t color3)
{
	PspEnsureBatch(NULL, sBatchAdditive);

	PspPushClippedTriangle(
		PspMakeScreenVertex(PspToScreenX(x1), PspToScreenY(y1), 0.0f, 0.0f, color1),
		PspMakeScreenVertex(PspToScreenX(x2), PspToScreenY(y2), 0.0f, 0.0f, color2),
		PspMakeScreenVertex(PspToScreenX(x3), PspToScreenY(y3), 0.0f, 0.0f, color3));
}

void PspRendererDrawTexturedSprite(PspGsTexture* texture,
	float x1, float y1, float u1, float v1,
	float x2, float y2, float u2, float v2,
	uint32_t color)
{
	if (!texture || (color >> 24) == 0)
		return;

	float sx1 = PspToScreenX(x1);
	float sy1 = PspToScreenY(y1);
	float sx2 = PspToScreenX(x2);
	float sy2 = PspToScreenY(y2);

	const float tw = (float)texture->mGs.Width;
	const float th = (float)texture->mGs.Height;
	float tu1 = u1 * tw;
	float tv1 = v1 * th;
	float tu2 = u2 * tw;
	float tv2 = v2 * th;

	if (sx1 > sx2) { float t = sx1; sx1 = sx2; sx2 = t; float tu = tu1; tu1 = tu2; tu2 = tu; }
	if (sy1 > sy2) { float t = sy1; sy1 = sy2; sy2 = t; float tv = tv1; tv1 = tv2; tv2 = tv; }

	const float kMaxX = (float)PSP_FB_WIDTH;
	const float kMaxY = (float)PSP_FB_HEIGHT;
	if (sx2 <= 0.0f || sx1 >= kMaxX || sy2 <= 0.0f || sy1 >= kMaxY)
		return;

	const float dx = sx2 - sx1;
	const float dy = sy2 - sy1;
	if (dx <= 0.0f || dy <= 0.0f)
		return;

	const float du = tu2 - tu1;
	const float dv = tv2 - tv1;
	if (sx1 < 0.0f) { tu1 += (0.0f - sx1) / dx * du; sx1 = 0.0f; }
	if (sx2 > kMaxX) { tu2 -= (sx2 - kMaxX) / dx * du; sx2 = kMaxX; }
	if (sy1 < 0.0f) { tv1 += (0.0f - sy1) / dy * dv; sy1 = 0.0f; }
	if (sy2 > kMaxY) { tv2 -= (sy2 - kMaxY) / dy * dv; sy2 = kMaxY; }

	PspEnsureBatch(texture, sBatchAdditive, GU_SPRITES);

	PspGuVertex a = PspMakeScreenVertex(sx1, sy1, tu1, tv1, color);
	PspGuVertex d = PspMakeScreenVertex(sx2, sy2, tu2, tv2, color);
	PspPushSprite(a, d);
}

void PspRendererDrawTexturedTriangle(PspGsTexture* texture,
	float x1, float y1, float u1, float v1, uint32_t color1,
	float x2, float y2, float u2, float v2, uint32_t color2,
	float x3, float y3, float u3, float v3, uint32_t color3)
{
	if (!texture)
		return;
	if (((color1 | color2 | color3) >> 24) == 0)
		return;

	const float sx1 = PspToScreenX(x1);
	const float sy1 = PspToScreenY(y1);
	const float sx2 = PspToScreenX(x2);
	const float sy2 = PspToScreenY(y2);
	const float sx3 = PspToScreenX(x3);
	const float sy3 = PspToScreenY(y3);

	// Frustum cull ANTES de PspEnsureBatch: evita romper el batch y re-bindear
	// texturas por huesos o particulas fuera de pantalla.
	const float kMaxX = (float)PSP_FB_WIDTH;
	const float kMaxY = (float)PSP_FB_HEIGHT;
	if ((sx1 <= 0.0f && sx2 <= 0.0f && sx3 <= 0.0f) ||
	    (sx1 >= kMaxX && sx2 >= kMaxX && sx3 >= kMaxX) ||
	    (sy1 <= 0.0f && sy2 <= 0.0f && sy3 <= 0.0f) ||
	    (sy1 >= kMaxY && sy2 >= kMaxY && sy3 >= kMaxY))
		return;

	const float tw = (float)texture->mGs.Width;
	const float th = (float)texture->mGs.Height;

	PspEnsureBatch(texture, sBatchAdditive);

	PspPushClippedTriangle(
		PspMakeScreenVertex(sx1, sy1, u1 * tw, v1 * th, color1),
		PspMakeScreenVertex(sx2, sy2, u2 * tw, v2 * th, color2),
		PspMakeScreenVertex(sx3, sy3, u3 * tw, v3 * th, color3));
}

void PspRendererDrawLine(float x1, float y1, float x2, float y2, uint32_t color)
{
	float dx = x2 - x1;
	float dy = y2 - y1;
	float aLen = dx * dx + dy * dy;
	if (aLen < 0.0001f)
		return;
	aLen = 1.0f / sqrtf(aLen);

	const float nx = -dy * aLen * 0.5f;
	const float ny = dx * aLen * 0.5f;

	PspEnsureBatch(NULL, sBatchAdditive);

	PspGuVertex a = PspMakeScreenVertex(PspToScreenX(x1 - nx), PspToScreenY(y1 - ny), 0.0f, 0.0f, color);
	PspGuVertex b = PspMakeScreenVertex(PspToScreenX(x1 + nx), PspToScreenY(y1 + ny), 0.0f, 0.0f, color);
	PspGuVertex c = PspMakeScreenVertex(PspToScreenX(x2 - nx), PspToScreenY(y2 - ny), 0.0f, 0.0f, color);
	PspGuVertex d = PspMakeScreenVertex(PspToScreenX(x2 + nx), PspToScreenY(y2 + ny), 0.0f, 0.0f, color);

	PspPushClippedTriangle(a, b, c);
	PspPushClippedTriangle(c, b, d);
}

// ---------------------------------------------------------------------------
// Franjas del 4:3
// ---------------------------------------------------------------------------
static void PspDrawVertGradient(float theX0, uint32_t theColor0,
	float theX1, uint32_t theColor1, float theTop, float theBottom)
{
	PspRendererDrawTriangle(theX0, theTop, theColor0, theX1, theTop, theColor1, theX0, theBottom, theColor0);
	PspRendererDrawTriangle(theX1, theTop, theColor1, theX1, theBottom, theColor1, theX0, theBottom, theColor0);
}

static void PspDrawLetterboxArt(void)
{
	if (sLogicalWidth <= 0 || sLogicalHeight <= 0 || sViewportW <= 0)
		return;

	const int aRightPx = PSP_FB_WIDTH - (sViewportX + sViewportW);
	if (sViewportX <= 0 && aRightPx <= 0)
		return;

	PspRendererSetBlendAdditive(false);

	const uint32_t aEdge = 0xFF050A04;
	const uint32_t aMid = 0xFF11220C;
	const uint32_t aPlay = 0xFF1F4A1A;

	const float aScale = (float)sLogicalWidth / (float)sViewportW;
	const float aBottom = (float)sLogicalHeight;

	if (sViewportX > 0)
	{
		const float aOuter = (float)-sViewportX * aScale;
		const float aMidX = aOuter * 0.55f;
		PspDrawVertGradient(aOuter, aEdge, aMidX, aMid, 0.0f, aBottom);
		PspDrawVertGradient(aMidX, aMid, 0.0f, aPlay, 0.0f, aBottom);
	}

	if (aRightPx > 0)
	{
		const float aInner = (float)sLogicalWidth;
		const float aMidX = aInner + (float)aRightPx * aScale * 0.45f;
		const float aOuter = aInner + (float)aRightPx * aScale;
		PspDrawVertGradient(aInner, aPlay, aMidX, aMid, 0.0f, aBottom);
		PspDrawVertGradient(aMidX, aMid, aOuter, aEdge, 0.0f, aBottom);
	}
}

// ---------------------------------------------------------------------------
// Frame
// ---------------------------------------------------------------------------
void PspRendererFlushQueue(void)
{
	PspRendererFlushBatch();
}

void PspRendererSyncQueue(void)
{
}

void PspRendererPresent(void)
{
	if (!sGuReady)
		return;

#if PSP_TRACE_VERBOSE
	if (sFrameCounter < 30)
		SexyLogForcePrintf("[PSP] tid=%d present: begin frame=%u maxfree=%u\n",
			(int)sceKernelGetThreadId(), (unsigned)sFrameCounter, (unsigned)sceKernelMaxFreeMemSize());
#endif

	PspRendererFlushBatch();

	PspDrawLetterboxArt();
	PspRendererFlushBatch();

	PspBeginFrame();

	++sFrameCounter;
	PspVramSetFrame(sFrameCounter);

	sceGuFinish();
	sceGuSync(0, 0);
	// Limite estable a 30 FPS (2 VBlanks = 33.3 ms): ahorra bateria y evita
	// caidas en oleadas grandes sin bajar a 20 FPS si un frame tarda >16.6 ms.
	static unsigned int sLastSwapVcount = 0;
	sceDisplayWaitVblankStart();
	while ((int)(sceDisplayGetVcount() - sLastSwapVcount) < 2)
		sceDisplayWaitVblankStart();
	sLastSwapVcount = sceDisplayGetVcount();
	sceGuSwapBuffers();
	sFrameOpen = false;
	sBatchFlushes = 0;
	sListWords = 0;
	sArenaCursor = 0;
	sVertexCount = 0;
	sBatchTexture = NULL;
	sBatchTextured = false;
	sLastBoundTexture = -1;
	sLastBoundTexAddr = 0;
	sLastBoundClut = NULL;
	sGuTex2DEnabled = -1;
	sGuTexPsm = -1;
	sGuClutModeSet = false;
	sGuTexFilterSet = false;

	const uint32_t aPresentUs = sceKernelGetSystemTimeLow();
	if (sPrevPresentUs != 0 && aPresentUs - sPrevPresentUs > sWorstFrameUs)
		sWorstFrameUs = aPresentUs - sPrevPresentUs;
	sPrevPresentUs = aPresentUs;

#if PSP_MEM_METRICS
	if (PSP_MEM_METRICS_FRAMES > 0 && (sFrameCounter % PSP_MEM_METRICS_FRAMES) == 0)
	{
		struct mallinfo mi = mallinfo();

		uint32_t aT8Bytes = 0;
		uint32_t a4444Bytes = 0;
		uint32_t aClutBytes = 0;
		PspVramStats(&aT8Bytes, &a4444Bytes, &aClutBytes);

		const float aWorstMs = (float)sWorstFrameUs / 1000.0f;
		const float aTexMs = (float)Sexy::PspTextureTakeCreateMicros() / 1000.0f;
		const float aScrMs = (float)sWorstDrawScreenUs / 1000.0f;
		sWorstFrameUs = 0;
		sWorstDrawScreenUs = 0;

		static uint32_t sLastMetricsTime = 0;
		const uint32_t aNow = sceKernelGetSystemTimeLow();
		float aFps = 0.0f;
		if (sLastMetricsTime != 0 && aNow > sLastMetricsTime)
			aFps = (float)PSP_MEM_METRICS_FRAMES * 1000000.0f / (float)(aNow - sLastMetricsTime);
		sLastMetricsTime = aNow;

		SexyLogForcePrintf(
			"[PSP] frame %u fps=%.1f worst=%.0fms scr=%.0fms tex=%.0fms ram=%.2f/%.2fMB sysfree=%uKB img=%.2fMB snd=%uKB vram=%u/%uKB ramTex=%uKB t8=%uKB c4444=%uKB draws=%d binds=%d up=%u ev=%u\n",
			(unsigned)sFrameCounter,
			(double)aFps,
			(double)aWorstMs,
			(double)aScrMs,
			(double)aTexMs,
			(double)mi.uordblks / (1024.0 * 1024.0),
			(double)mi.fordblks / (1024.0 * 1024.0),
			(unsigned)(sceKernelMaxFreeMemSize() >> 10),
			(double)Sexy::gSexyAppBase->GetResidentImageBytes() / (1024.0 * 1024.0),
			(unsigned)(Sexy::PspSoundPcmBytes() >> 10),
			(unsigned)(PspVramUsedBytes() >> 10),
			(unsigned)(PspVramFreeBytes() >> 10),
			(unsigned)(PspRamTexturesUsedBytes() >> 10),
			(unsigned)(aT8Bytes >> 10),
			(unsigned)(a4444Bytes >> 10),
			sDrawCalls, sTextureBinds,
			(unsigned)PspGsTextureTakeUploads(),
			(unsigned)PspVramTakeEvictions());
		sDrawCalls = 0;
		sTextureBinds = 0;
	}
#endif
}

void PspRendererInvalidateTextureState(PspGsTexture* texture)
{
	if (texture && sBatchTexture == texture)
	{
		PspRendererFlushBatch();
		sBatchTexture = NULL;
	}
	if (texture)
	{
		const uintptr_t aTexKey = texture->mInRam
			? (uintptr_t)texture->mRamPtr
			: (uintptr_t)(0x04000000u | texture->mVram);
		if (sLastBoundTexAddr == aTexKey)
			sLastBoundTexAddr = 0;
		if (!texture->mInRam && sLastBoundTexture == (int)texture->mVram)
			sLastBoundTexture = -1;
	}
	if (texture && texture->mClutPtr != NULL && sLastBoundClut == texture->mClutPtr)
		sLastBoundClut = NULL;
}

void PspRendererQueueGuardBytes(unsigned int payloadBytes)
{
	(void)payloadBytes;
}

void PspRendererRecordDrawScreen(uint32_t micros)
{
	if (micros > sWorstDrawScreenUs)
		sWorstDrawScreenUs = micros;
}

int PspRendererDrawCalls(void) { return sDrawCalls; }
int PspRendererTextureBinds(void) { return sTextureBinds; }

#endif // PSP_PLATFORM
