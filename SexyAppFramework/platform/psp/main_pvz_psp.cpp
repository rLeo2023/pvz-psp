#ifdef PSP_PLATFORM

#include <pspkernel.h>
#include <pspdebug.h>
#include <psppower.h>
#include <pspaudio.h>
#include <pspgu.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <malloc.h>
#include <sys/stat.h>
#include <exception>
#include <new>
#include <typeinfo>

#include "LawnApp.h"
#include "Lawn/Board.h"
#include "Lawn/System/ProfileMgr.h"
#include "platform/psp/sound/PspSoundManager.h"
#include "Resources.h"
#include "Sexy.TodLib/TodStringFile.h"
#include "Sexy.TodLib/TodDebug.h"
#include "Sexy.TodLib/Reanimator.h"
#include "misc/SexyLog.h"
#include "sound/SoundManager.h"
#include "PspServices.h"
#include "graphics/PspGsTexture.h"
#include "graphics/PspRenderer.h"

using namespace Sexy;

// ---------------------------------------------------------------------------
// Modulo PSP
//
// VFPU: la Allegrex solo tiene FPU simple; el flag le dice al kernel que el
// hilo principal puede usar los registros VFPU (el compilador los usa con
// -mfp32 en algunas rutinas).
// ---------------------------------------------------------------------------
PSP_MODULE_INFO("PvZ PSP", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
PSP_MAIN_THREAD_STACK_SIZE_KB(512);

// El heap de newlib cubre toda la RAM libre menos 2 MB (pilas de threads,
// kernel, codecs). En PSP-3000 son ~55 MB utiles; en PSP-1000 ~21 MB.
// Reservamos solo 1 MB para dejar mas margen al heap (el maxfree cae a ~124 KB
// con -2048 y el decode del titulo no entra).
PSP_HEAP_SIZE_KB(-1024);

extern void PspPakResetSharedHandles();

namespace
{
	volatile bool sExitRequested = false;
	volatile bool sPowerResumePending = false;
	bool sHardwareShutdownDone = false;
}

static int PspExitCallback(int, int, void*)
{
	// NUNCA llamar a sceKernelExitGame() directo desde el callback mientras
	// el GE/GU, el hilo de audio y el codec MP3 del Media Engine siguen activos:
	// en PSP real cuelga el kernel al volver al XMB y puede corromper flash1.
	// Marcamos la bandera para que el bucle principal guarde y cierre limpio.
	sExitRequested = true;
	return 0;
}

static int PspPowerCallback(int, int thePowerInfo, void*)
{
	if (thePowerInfo & (PSP_POWER_CB_SUSPENDING | PSP_POWER_CB_STANDBY))
	{
		PspAudioOnSuspend();
	}
	else if (thePowerInfo & PSP_POWER_CB_RESUME_COMPLETE)
	{
		sPowerResumePending = true;
	}
	return 0;
}

static int PspCallbackThread(SceSize, void*)
{
	int aExitCb = sceKernelCreateCallback("PvZ Exit Callback", PspExitCallback, NULL);
	if (aExitCb >= 0)
		sceKernelRegisterExitCallback(aExitCb);

	int aPowerCb = sceKernelCreateCallback("PvZ Power Callback", PspPowerCallback, NULL);
	if (aPowerCb >= 0)
		scePowerRegisterCallback(-1, aPowerCb);

	sceKernelSleepThreadCB();
	return 0;
}

static void PspInstallCallbacks()
{
	int aThreadId = sceKernelCreateThread("PvZ Update Thread", PspCallbackThread,
		0x11, 0xFA0, 0, 0);
	if (aThreadId >= 0)
		sceKernelStartThread(aThreadId, 0, 0);
}

static void PspShutdownHardware()
{
	if (sHardwareShutdownDone)
		return;
	sHardwareShutdownDone = true;

	PspMusicStop();
	if (gLawnApp && gLawnApp->mSoundManager)
	{
		delete gLawnApp->mSoundManager;
		gLawnApp->mSoundManager = nullptr;
	}
	PspSoundShutdownHardware();
	PspPakResetSharedHandles();
	PspRendererSyncForVramWrite();
	sceGuDisplay(GU_FALSE);
	sceGuTerm();
}

bool PspIsSlimMemory()
{
	extern int sce_newlib_heap_kb_size;
	return sce_newlib_heap_kb_size > 30000;
}

bool PspExitRequested()
{
	return sExitRequested;
}

void PspHandlePowerResumeIfNeeded()
{
	if (!sPowerResumePending)
		return;
	sPowerResumePending = false;

	// Restaurar perfil de reloj tras salir de suspension.
	scePowerSetClockFrequency(333, 333, 166);

	// Esperar brevemente a que la Memory Stick termine de remontarse tras Sleep.
	struct stat aSt;
	for (int i = 0; i < 40 && !sExitRequested; ++i)
	{
		if (stat("main.pak", &aSt) == 0)
			break;
		sceKernelDelayThread(50000);
	}

	// Descartar descriptores viejos de main.pak y reabrir el stream MP3.
	PspPakResetSharedHandles();
	PspAudioOnResume();
}

// blank.tga no siempre esta en el pak. El ResourceManager lo busca como
// "images/blank"; si no existe, se escribe uno minimo de 4x4 en la Memory
// Stick. 4x4 y no 1x1 porque algunos samples de textura asumen un bloque
// minimo.
static void EnsureBlankTga()
{
	FILE* aFile = fopen("images/blank.tga", "rb");
	if (aFile)
	{
		fclose(aFile);
		return;
	}

	mkdir("images", 0777);

	aFile = fopen("images/blank.tga", "wb");
	if (!aFile)
		return;

	static const unsigned char kHeader[18] = {
		0, 0, 2, 0,0,0,0,0, 0,0, 0,0, 4,0, 4,0, 32, 0x28
	};
	fwrite(kHeader, 1, sizeof(kHeader), aFile);

	static const unsigned char kWhite[4] = { 0xFF, 0xFF, 0xFF, 0xFF };
	for (int i = 0; i < 16; ++i)
		fwrite(kWhite, 1, 4, aFile);

	fclose(aFile);
}

// Un throw no capturado en el hilo principal deja el juego congelado con el
// ultimo frame en pantalla y sin rastro en log.txt. Se registra el motivo y se
// termina el proceso para que el fallo sea visible.
static void PspFatalDie(const char* theWhat)
{
	struct mallinfo mi = mallinfo();
	char aLine[512];
	snprintf(aLine, sizeof(aLine),
		"[FATAL] %s (used=%uKB free=%uKB arena=%uKB sysfree=%uKB img=%uKB)\n",
		(theWhat != NULL && theWhat[0] != '\0') ? theWhat : "(sin mensaje)",
		(unsigned)(mi.uordblks >> 10),
		(unsigned)(mi.fordblks >> 10),
		(unsigned)(mi.arena >> 10),
		(unsigned)(sceKernelTotalFreeMemSize() >> 10),
		(unsigned)(gSexyAppBase ? (gSexyAppBase->GetResidentImageBytes() >> 10) : 0));
	SexyLogForce(aLine);

	PspShutdownHardware();
	sceKernelExitGame();
	for (;;)
		sceKernelDelayThread(1000000);
}

// ---------------------------------------------------------------------------
// Arena contigua de 4.0 MB para decodificacion de imagenes grandes (>=256 KB)
// Evita fallos por fragmentacion de dlmalloc (AwardScreen_Back, background1,
// SELECTORSCREEN_BG_LEFT) tras varios niveles en PSP-1000.
// ---------------------------------------------------------------------------
static const size_t kPspBigArenaBytes = (2688u << 10); // 2.625 MB contiguos (0 KB usados tras Init; deja +2.4 MB libres a dlmalloc en PSP-1000)
// Umbral primario de 768 KB (deja fuera musica OGG <=737 KB) + fallback >=32 KB
// cuando dlmalloc se fragmenta (cubre fuentes, alfas de Crazy Dave/casa y arbol).
static const size_t kPspBigThreshold  = (768u << 10);
static const size_t kPspBigFallbackMin = (32u << 10);
static const size_t kPspBigAlign      = 64u;
static const uint32_t kPspBigMagic    = 0xB16B10C5u;

struct PspBigBlock
{
	size_t mSize;
	uint32_t mFree;
	uint32_t mMagic;
};

static uint8_t* sBigArena = NULL;
static SceUID sBigSema = -1;
static size_t sBigUsed = 0;
static bool sBigArenaArmed = false;

static inline size_t PspBigAlignUp(size_t v)
{
	return (v + kPspBigAlign - 1u) & ~(kPspBigAlign - 1u);
}

static inline size_t PspBigHeaderBytes()
{
	return PspBigAlignUp(sizeof(PspBigBlock));
}

static inline bool PspBigInRange(const void* ptr)
{
	if (!sBigArena || !ptr)
		return false;
	const uint8_t* b = (const uint8_t*)ptr;
	return b >= sBigArena && b < sBigArena + kPspBigArenaBytes;
}

static inline PspBigBlock* PspBigNext(PspBigBlock* blk)
{
	return (PspBigBlock*)((uint8_t*)blk + PspBigHeaderBytes() + blk->mSize);
}

static void PspBigCoalesceLocked()
{
	for (PspBigBlock* blk = (PspBigBlock*)sBigArena;
	     PspBigInRange(blk) && blk->mMagic == kPspBigMagic;
	     blk = PspBigNext(blk))
	{
		if (!blk->mFree)
			continue;
		PspBigBlock* next = PspBigNext(blk);
		while (PspBigInRange(next) && next->mMagic == kPspBigMagic && next->mFree)
		{
			blk->mSize += PspBigHeaderBytes() + next->mSize;
			next = PspBigNext(blk);
		}
	}
}

static void PspBigArenaInit()
{
	if (sBigArena != NULL)
		return;
	sBigSema = sceKernelCreateSema("pspBigArena", 0, 1, 1, NULL);
	sBigArena = (uint8_t*)memalign(kPspBigAlign, kPspBigArenaBytes);
	if (sBigArena == NULL)
	{
		SexyLogForcePrintf("[PSP] big arena: FAILED to reserve %uKB\n",
			(unsigned)(kPspBigArenaBytes >> 10));
		return;
	}
	PspBigBlock* first = (PspBigBlock*)sBigArena;
	first->mSize = kPspBigArenaBytes - PspBigHeaderBytes();
	first->mFree = 1u;
	first->mMagic = kPspBigMagic;
	sBigUsed = 0;
	SexyLogForcePrintf("[PSP] big arena: reserved %uKB @ %p\n",
		(unsigned)(kPspBigArenaBytes >> 10), (void*)sBigArena);
}

static void* PspBigAlloc(size_t size)
{
	if (!sBigArena || sBigSema < 0 || size == 0 || size > kPspBigArenaBytes - PspBigHeaderBytes())
		return NULL;
	const size_t need = PspBigAlignUp(size);
	sceKernelWaitSema(sBigSema, 1, NULL);
	PspBigBlock* best = NULL;
	for (PspBigBlock* blk = (PspBigBlock*)sBigArena;
	     PspBigInRange(blk) && blk->mMagic == kPspBigMagic;
	     blk = PspBigNext(blk))
	{
		if (!blk->mFree || blk->mSize < need)
			continue;
		if (best == NULL || blk->mSize < best->mSize)
			best = blk;
	}
	void* result = NULL;
	if (best != NULL)
	{
		if (best->mSize >= need + PspBigHeaderBytes() + kPspBigAlign)
		{
			PspBigBlock* rest = (PspBigBlock*)((uint8_t*)best + PspBigHeaderBytes() + need);
			rest->mSize = best->mSize - need - PspBigHeaderBytes();
			rest->mFree = 1u;
			rest->mMagic = kPspBigMagic;
			best->mSize = need;
		}
		best->mFree = 0u;
		sBigUsed += best->mSize;
		result = (uint8_t*)best + PspBigHeaderBytes();
	}
	sceKernelSignalSema(sBigSema, 1);
	return result;
}

static void PspBigFree(void* ptr)
{
	if (!PspBigInRange(ptr) || sBigSema < 0)
		return;
	sceKernelWaitSema(sBigSema, 1, NULL);
	PspBigBlock* blk = (PspBigBlock*)((uint8_t*)ptr - PspBigHeaderBytes());
	if (blk->mMagic == kPspBigMagic && !blk->mFree)
	{
		blk->mFree = 1u;
		if (blk->mSize <= sBigUsed)
			sBigUsed -= blk->mSize;
		else
			sBigUsed = 0;
		PspBigCoalesceLocked();
	}
	sceKernelSignalSema(sBigSema, 1);
}

static bool PspTryOomRescue()
{
	// Rescate ante OOM en PSP-1000/fragmentacion de heap: soltar solo recursos
	// frios/recargables (texturas RAM viejas, bits CPU lazy, reanims sin uso y
	// cache PCM). NUNCA llamar PurgeUnusedAssets(true)/PspVramEvictAll aqui.
	static bool sInRescue = false;
	static uint32_t sLastRescueUs = 0;
	const uint32_t aNowUs = sceKernelGetSystemTimeLow();
	if (sInRescue || (sLastRescueUs != 0 && (aNowUs - sLastRescueUs) < 250000u))
		return false;
	sInRescue = true;
	sLastRescueUs = aNowUs;

	struct mallinfo aBefore = mallinfo();
	const size_t aBigBefore = sBigUsed;
	PspRamTexturesEvictOld(2);
	if (gSexyAppBase != NULL)
	{
		gSexyAppBase->PurgeLazyImageBits(true);
	}
	if (gLawnApp != NULL)
	{
#ifdef LOW_MEMORY
		gLawnApp->PurgeRuntimeAssets();
#endif
		if (gLawnApp->mSoundManager != NULL)
			gLawnApp->mSoundManager->PurgeSounds();
	}
	struct mallinfo aAfter = mallinfo();
	SexyLogForcePrintf("[PSP] OOM rescue: used=%uKB->%uKB free=%uKB->%uKB big=%uKB->%uKB ramTex=%uKB vramFree=%uKB\n",
		(unsigned)(aBefore.uordblks >> 10), (unsigned)(aAfter.uordblks >> 10),
		(unsigned)(aBefore.fordblks >> 10), (unsigned)(aAfter.fordblks >> 10),
		(unsigned)(aBigBefore >> 10), (unsigned)(sBigUsed >> 10),
		(unsigned)(PspRamTexturesUsedBytes() >> 10),
		(unsigned)(PspTextureVramFreeBytes() >> 10));

	sInRescue = false;
	const bool aFreedHeap = ((size_t)aAfter.uordblks + (32u << 10) < (size_t)aBefore.uordblks);
	const bool aFreedBig  = (sBigUsed + (32u << 10) < aBigBefore);
	return aFreedHeap || aFreedBig;
}

static void PspNewHandler()
{
	if (!PspTryOomRescue())
		throw std::bad_alloc();
}

static void* PspGlobalAlloc(std::size_t size)
{
	if (size == 0)
		size = 1;

	if (sBigArenaArmed && size >= kPspBigThreshold && sBigArena != NULL)
	{
		void* p = PspBigAlloc(size);
		if (p != NULL)
			return p;

		// Liberar buffers CPU recargables ya subidos a GPU para desocupar la arena.
		static bool sInBigPurge = false;
		if (!sInBigPurge && gSexyAppBase != NULL)
		{
			sInBigPurge = true;
			gSexyAppBase->PurgeLazyImageBits(false);
			p = PspBigAlloc(size);
			if (p == NULL)
			{
				gSexyAppBase->PurgeLazyImageBits(true);
				p = PspBigAlloc(size);
			}
			sInBigPurge = false;
			if (p != NULL)
				return p;
		}
	}

	void* p = malloc(size);
	if (p != NULL)
		return p;

	// Si dlmalloc fallo por fragmentacion en un bloque mediano (>=32 KB),
	// usar PspBigArena (contigua y coalescente) en lugar de fallar el decode.
	if (sBigArenaArmed && size >= kPspBigFallbackMin && sBigArena != NULL)
	{
		p = PspBigAlloc(size);
		if (p != NULL)
			return p;
	}

	if (PspTryOomRescue())
	{
		if (sBigArenaArmed && size >= kPspBigFallbackMin && sBigArena != NULL)
		{
			p = PspBigAlloc(size);
			if (p != NULL)
				return p;
		}
		p = malloc(size);
	}
	return p;
}

static void PspGlobalFree(void* ptr)
{
	if (ptr == NULL)
		return;
	if (PspBigInRange(ptr))
	{
		PspBigFree(ptr);
		return;
	}
	free(ptr);
}

void* operator new(std::size_t size)
{
	void* p = PspGlobalAlloc(size);
	if (p == NULL)
		throw std::bad_alloc();
	return p;
}

void* operator new[](std::size_t size)
{
	void* p = PspGlobalAlloc(size);
	if (p == NULL)
		throw std::bad_alloc();
	return p;
}

void* operator new(std::size_t size, const std::nothrow_t&) noexcept
{
	return PspGlobalAlloc(size);
}

void* operator new[](std::size_t size, const std::nothrow_t&) noexcept
{
	return PspGlobalAlloc(size);
}

void operator delete(void* p) noexcept { PspGlobalFree(p); }
void operator delete[](void* p) noexcept { PspGlobalFree(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { PspGlobalFree(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { PspGlobalFree(p); }
#if __cplusplus >= 201402L
void operator delete(void* p, std::size_t) noexcept { PspGlobalFree(p); }
void operator delete[](void* p, std::size_t) noexcept { PspGlobalFree(p); }
#endif

static void PspTerminateHandler()
{
	if (std::current_exception())
	{
		try { std::rethrow_exception(std::current_exception()); }
		catch (const std::exception& e) { PspFatalDie(e.what()); }
		catch (...) { PspFatalDie("std::terminate: excepcion desconocida"); }
	}
	PspFatalDie("std::terminate sin excepcion activa");
}

// Bring-up probe for the audio backend, which used to take the game down before
// it could log. printf is gated off at SEXY_LOG_LEVEL 0, so every step forces a
// line into log.txt; the sink fcloses per line, so the missing step names the
// call that died. Only runs when `audio_probe.flag` sits next to the EBOOT.
static int PspAudioProbeThread(SceSize, void*)
{
	SexyLogForcePrintf("[PSP] audio probe: thread running\n");
	return 0;
}

static void PspAudioSelfTest()
{
	SexyLogForcePrintf("[PSP] audio probe: begin\n");

	int aChannel = sceAudioChReserve(PSP_AUDIO_NEXT_CHANNEL, 512, PSP_AUDIO_FORMAT_STEREO);
	SexyLogForcePrintf("[PSP] audio probe: reserve(512) -> %d\n", aChannel);
	if (aChannel >= 0)
	{
		static short aSilence[512 * 2];
		SexyLogForcePrintf("[PSP] audio probe: output(512) -> %d\n",
			sceAudioOutputBlocking(aChannel, PSP_AUDIO_VOLUME_MAX, aSilence));
		SexyLogForcePrintf("[PSP] audio probe: release -> %d\n", sceAudioChRelease(aChannel));
	}

	int aChannel1024 = sceAudioChReserve(PSP_AUDIO_NEXT_CHANNEL, 1024, PSP_AUDIO_FORMAT_STEREO);
	SexyLogForcePrintf("[PSP] audio probe: reserve(1024) -> %d\n", aChannel1024);
	if (aChannel1024 >= 0)
		sceAudioChRelease(aChannel1024);

	SceUID aThread = sceKernelCreateThread("audioProbe", PspAudioProbeThread, 0x12, 0x2000, 0, NULL);
	SexyLogForcePrintf("[PSP] audio probe: createThread -> %d\n", (int)aThread);
	if (aThread >= 0)
	{
		SexyLogForcePrintf("[PSP] audio probe: startThread -> %d\n", sceKernelStartThread(aThread, 0, NULL));
		sceKernelDelayThread(50000);
		sceKernelWaitThreadEnd(aThread, NULL);
		SexyLogForcePrintf("[PSP] audio probe: thread joined\n");
	}

	SexyLogForcePrintf("[PSP] audio probe: done\n");
}

static void PspAudioSelfTestIfRequested()
{
	struct stat aStat;
	if (stat("audio_probe.flag", &aStat) == 0)
		PspAudioSelfTest();
}

bool (*gAppCloseRequest)() = nullptr;
bool (*gAppHasUsedCheatKeys)() = nullptr;
SexyString (*gGetCurrentLevelName)() = nullptr;

int main(int argc, char** argv)
{
	PspInstallCallbacks();

	// 333/166 es el perfil de juego de PSP; 222/111 es el de menu. El juego es
	// 2D y ya va a 60 fps, pero el mixer y las animaciones agradecen el reloj
	// alto. scePowerSetClockFrequency requiere el modulo psppower.
	scePowerSetClockFrequency(333, 333, 166);

	const char* aArgv0 = (argc > 0 && argv != NULL && argv[0] != NULL) ? argv[0] : "";

	PspInitPaths(aArgv0);

	// Guardados y registry en savedata/, log al lado del EBOOT.
	Sexy::SetAppDataFolder(PspGetSaveDir());


	// Abrir log.
	TodAssertInitForApp();

	{
		extern int sce_newlib_heap_kb_size;
		struct mallinfo mi = mallinfo();
		SexyLogForcePrintf("[PSP] mem boot: heap_kb=%d total_free=%uKB max_free=%uKB arena=%uKB\n",
			sce_newlib_heap_kb_size,
			(unsigned)(sceKernelTotalFreeMemSize() >> 10),
			(unsigned)(sceKernelMaxFreeMemSize() >> 10),
			(unsigned)(mi.arena >> 10));
	}

	// Reservar arena contigua de 4.0 MB antes de cualquier fragmentacion del heap.
	PspBigArenaInit();

	// Audio bring-up diagnostic (only with audio_probe.flag next to the EBOOT).
	PspAudioSelfTestIfRequested();

	EnsureBlankTga();

	TodStringListSetColors(gLawnStringFormats, gLawnStringFormatCount);
	gGetCurrentLevelName    = LawnGetCurrentLevelName;
	gAppCloseRequest        = LawnGetCloseRequest;
	gAppHasUsedCheatKeys    = LawnHasUsedCheatKeys;
	gExtractResourcesByName = Sexy::ExtractResourcesByName;

	std::set_new_handler(PspNewHandler);
	std::set_terminate(PspTerminateHandler);

	try
	{
		gLawnApp = new LawnApp();
		// Diagnostico Suspect B: correr todo en el hilo principal, sin hilo de
		// carga concurrente. Si deja de crashear, el problema es la concurrencia.
		gLawnApp->mAutoStartLoadingThread = false;
		gLawnApp->Init();
		// Armar PspBigArena recien despues de Init(): las estructuras fijas de
		// arranque quedan compactas al fondo de dlmalloc y los 5 MB contiguos
		// arrancan 100% libres (0 KB ocupados) para decodes grandes/transitorios.
		sBigArenaArmed = true;
		gLawnApp->Start();
		// Guardar partida, perfil y registro antes de volver al XMB.
		if (gLawnApp->mBoard)
		{
			gLawnApp->mBoardResult = BoardResult::BOARDRESULT_QUIT_APP;
			gLawnApp->mBoard->TryToSaveGame();
		}
		gLawnApp->WriteCurrentUserConfig();
		gLawnApp->WriteToRegistry();
		if (gLawnApp->mProfileMgr)
			gLawnApp->mProfileMgr->Save();
		SexyLogForcePrintf("[PSP] quit: saved, stopping audio/GU and exiting to XMB\n");
		// Detener audio y GE de forma limpia antes de sceKernelExitGame().
		// No llamamos a LawnApp::Shutdown() + delete gLawnApp porque Shutdown()
		// libera FreeGlobalAllocators()/mEffectSystem antes de que ~SexyAppBase()
		// destruya mWidgetManager (GameSelector), causando una excepcion de memoria
		// en PSP real que apaga la consola. El kernel libera toda la RAM al salir.
		PspShutdownHardware();
	}
	catch (const std::exception& e)
	{
		PspFatalDie(e.what());
	}
	catch (...)
	{
		PspFatalDie("excepcion no capturada de tipo desconocido");
	}

	sceKernelExitGame();
	return 0;
}

#endif // PSP_PLATFORM
