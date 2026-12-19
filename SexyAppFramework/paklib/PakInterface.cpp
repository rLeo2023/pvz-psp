#include <unistd.h>
#include "Common.h"
#include "PakInterface.h"
#include "fcaseopen/fcaseopen.h"
// The PopCap pak format stores its multibyte directory fields little-endian,
// so every one of them goes through SexyLE* on the way in.
#include "misc/SexyEndian.h"
#include "misc/PlatformIoLock.h"
#ifdef PS2_PLATFORM
#include "Ps2AssetIndex.h"
#include "platform/ps2/Ps2BigArena.h" // big pak records buffer in the reserved arena
#include "SexyAppBase.h" // purge-rescue for the per-record buffer malloc
#include <cstdlib> // malloc/free for per-record buffering
#include <map>     // shared pak read-handle cache
#endif

#ifdef WII_PLATFORM
#include <cstdlib>   // malloc/free for per-record buffering
#include <map>       // shared pak read-handle cache
#include <pthread.h> // serializes seek+read on the shared handle

// One persistent read handle per pak collection, opened on first use and kept
// for the life of the app — the same fix the PS2 branch above carries, and for
// the same reason: FOpen used to fcaseopen + fclose main.pak for EVERY record it
// served, and a load opens thousands of them (the ResourceManager probes several
// extensions per image, and every reanim/XML/compiled file is another open). On
// libfat each of those opens is a FAT directory walk of the volume root.
//
// One difference from PS2 matters: PS2 funnels all file IO through Ps2IoLock, so
// its helper inherits that serialization for free. The Wii has no such global
// lock and DOES run a loading thread concurrently with the main thread's
// lazy-image fault-in (LoadLazyImageBits), so a shared FILE* here needs its own
// mutex — otherwise one thread's fseek lands in the middle of another's fread
// and both get the wrong bytes. Callers must hold sWiiPakHandleMutex across the
// whole seek+read and must NOT fclose the handle.
static pthread_mutex_t sWiiPakHandleMutex = PTHREAD_MUTEX_INITIALIZER;

// Call with sWiiPakHandleMutex held: it guards the map as well as the handle.
	static FILE* WiiGetSharedPakHandle(PakCollection* theCollection, const char* thePath)
{
	static std::map<PakCollection*, FILE*> sPakHandles;
	FILE*& aFP = sPakHandles[theCollection];
	if (aFP == NULL)
		aFP = fcaseopen(thePath, "rb");
	return aFP;
}
#endif

#ifdef PSP_PLATFORM
#include <cstdlib>        // malloc/free for per-record buffering
#include <map>            // shared pak read-handle cache
#include <dirent.h>       // override de arte: escaneo del Memory Stick
#include <sys/stat.h>
#include <pspthreadman.h> // semaphore that serializes seek+read
#include <pspkernel.h>    // sceKernelGetSystemTimeLow for the open-probe timing
#include "misc/SexyLog.h" // forced diagnostics (slow fcaseopen probes)
#include "platform/psp/PspServices.h" // PspGetAppDir

// Same fix as the PS2/Wii branches: PSP's FOpen used to fcaseopen + fclose
// main.pak for EVERY record. On the Memory Stick that open dominates — measured
// ~112 ms per image regardless of size — so a batch of on-demand sprites stalled
// the frame for seconds. Keep one handle for the app's lifetime instead. The
// semaphore serializes seek+read because the loading thread and the main
// thread's lazy-image fault-in (LoadLazyImageBits) can read concurrently.
// Callers must hold it across the whole seek+read and must NOT fclose the handle.
static SceUID sPspPakHandleSema = -1;

static void PspPakHandleLock()
{
	if (sPspPakHandleSema < 0)
		sPspPakHandleSema = sceKernelCreateSema("pakIoLock", 0, 1, 1, NULL);
	if (sPspPakHandleSema >= 0)
		sceKernelWaitSema(sPspPakHandleSema, 1, NULL);
}

static void PspPakHandleUnlock()
{
	if (sPspPakHandleSema >= 0)
		sceKernelSignalSema(sPspPakHandleSema, 1);
}

static std::map<PakCollection*, FILE*> sPspPakHandles;

// Call with the semaphore held: it guards the map as well as the handle.
static FILE* PspGetSharedPakHandle(PakCollection* theCollection, const char* thePath)
{
	FILE*& aFP = sPspPakHandles[theCollection];
	if (aFP == NULL)
		aFP = fcaseopen(thePath, "rb");
	return aFP;
}

static void PspDropSharedPakHandleLocked(PakCollection* theCollection)
{
	std::map<PakCollection*, FILE*>::iterator it = sPspPakHandles.find(theCollection);
	if (it != sPspPakHandles.end())
	{
		if (it->second != NULL)
			fclose(it->second);
		sPspPakHandles.erase(it);
	}
}

void PspPakResetSharedHandles()
{
	PspPakHandleLock();
	for (std::map<PakCollection*, FILE*>::iterator it = sPspPakHandles.begin();
	     it != sPspPakHandles.end(); ++it)
	{
		if (it->second != NULL)
			fclose(it->second);
	}
	sPspPakHandles.clear();
	PspPakHandleUnlock();
}

// ---------------------------------------------------------------------------
// Override de arte desde el Memory Stick.
//
// El arte ancho del mod PvZWidescreen (fondos 1666x600, pantallas 1066x600) y
// cualquier reemplazo suelto que queramos probar van en
// <carpeta del juego>/override/, espejando el arbol del pak:
// override/images/background1unsodded.png
//
// El directorio se escanea UNA sola vez (la primera vez que se pide un archivo)
// y los nombres quedan en una lista. Asi el chequeo por imagen es un strcasecmp
// contra una lista corta en memoria y no un stat/opendir por asset — el costo
// por imagen que justamente se saco de encima al cargador.
#define PSP_ART_OVERRIDE_MAX 512
#define PSP_ART_OVERRIDE_NAME_LEN 160

static char sPspOverrideNames[PSP_ART_OVERRIDE_MAX][PSP_ART_OVERRIDE_NAME_LEN];
static int sPspOverrideCount = -1;

static void PspArtOverrideScanDir(const char* theDir, const char* thePrefix)
{
	DIR* aDir = opendir(theDir);
	if (aDir == NULL)
		return;
	struct dirent* anEntry;
	while ((anEntry = readdir(aDir)) != NULL)
	{
		if (anEntry->d_name[0] == '.')
			continue;
		if (sPspOverrideCount >= PSP_ART_OVERRIDE_MAX)
			break;
		char aPath[320];
		snprintf(aPath, sizeof(aPath), "%s/%s", theDir, anEntry->d_name);
		struct stat aStat;
		if (stat(aPath, &aStat) != 0 || !S_ISREG(aStat.st_mode))
			continue;
		snprintf(sPspOverrideNames[sPspOverrideCount], PSP_ART_OVERRIDE_NAME_LEN,
			"%s%s", thePrefix, anEntry->d_name);
		++sPspOverrideCount;
	}
	closedir(aDir);
}

static void PspArtOverrideEnsureScanned()
{
	if (sPspOverrideCount >= 0)
		return;

	sPspOverrideCount = 0;
	char aDir[320];
	snprintf(aDir, sizeof(aDir), "%soverride", PspGetAppDir());
	PspArtOverrideScanDir(aDir, "");

	// Un nivel de subcarpetas: override/images/, override/reanim/,
	// override/compiled/, ... espejando el arbol del pak.
	DIR* aRootDir = opendir(aDir);
	if (aRootDir != NULL)
	{
		struct dirent* anEntry;
		while ((anEntry = readdir(aRootDir)) != NULL && sPspOverrideCount < PSP_ART_OVERRIDE_MAX)
		{
			if (anEntry->d_name[0] == '.')
				continue;
			char aSub[320];
			snprintf(aSub, sizeof(aSub), "%s/%s", aDir, anEntry->d_name);
			struct stat aStat;
			if (stat(aSub, &aStat) != 0 || !S_ISDIR(aStat.st_mode))
				continue;
			char aPrefix[96];
			snprintf(aPrefix, sizeof(aPrefix), "%s/", anEntry->d_name);
			PspArtOverrideScanDir(aSub, aPrefix);
		}
		closedir(aRootDir);
	}
	SexyLogForcePrintf("[PSP] art override: %d archivo(s)\n", sPspOverrideCount);
}

// True si hay arte reemplazado en el Memory Stick. El arte ancho del mod se
// guarda a 2/3 para entrar en la VRAM, asi que quien lo dibuja tiene que
// re-escalarlo; el flag le dice si la imagen que tiene en la mano es la reducida.
bool PspArtOverrideInstalled()
{
	PspArtOverrideEnsureScanned();
	return sPspOverrideCount > 0;
}

// PFILE del archivo suelto si el nombre esta en la lista, NULL si no (y entonces
// sigue el camino normal del pak).
static PFILE* PspArtOverrideTryOpen(const char* theFileName, const char* anAccess)
{
	PspArtOverrideEnsureScanned();

	for (int i = 0; i < sPspOverrideCount; ++i)
	{
		if (strcasecmp(sPspOverrideNames[i], theFileName) != 0)
			continue;
		char aPath[512];
		snprintf(aPath, sizeof(aPath), "%soverride/%s", PspGetAppDir(), theFileName);
		FILE* aFile = fcaseopen(aPath, anAccess);
		if (aFile == NULL)
		{
			SexyLogForcePrintf("[PSP] art override FAILED '%s'\n", aPath);
			return NULL;
		}
#if PSP_TRACE_VERBOSE
		SexyLogForcePrintf("[PSP] art override '%s'\n", theFileName);
#endif
		PFILE* aPFP = new PFILE;
		aPFP->mRecord = NULL;
		aPFP->mPos = 0;
		aPFP->mFP = aFile;
		return aPFP;
	}
	return NULL;
}
#endif

typedef unsigned char uchar;
typedef unsigned short ushort;
typedef unsigned long ulong;

enum
{
	FILEFLAGS_END = 0x80
};

PakInterface* gPakInterface = new PakInterface();

#ifdef PS2_PLATFORM
// Read in bounded chunks instead of one giant fread. Two reasons, both
// real-hardware only: the legacy usbhdfsd driver is not trusted with single
// large transfers (log writes are already capped at 2KB for the same reason),
// and a multi-MB fread over USB 1.1 takes seconds — holding Ps2IoLock for that
// whole stretch starves the main thread's pad poll.
//
// theDropLockBetweenChunks: pass true only when theFP is PRIVATE to the
// calling PFILE (loose files, per-PFILE streaming fallback) — releasing the
// lock between chunks keeps the app responsive and another thread cannot
// disturb this handle's cursor. Pass false for the SHARED pak handle: its
// seek+read must stay atomic under Ps2IoLock or a concurrent reader moves the
// cursor mid-record.
static size_t Ps2ChunkedFRead(void* thePtr, size_t theSizeBytes, FILE* theFP,
                              bool theDropLockBetweenChunks)
{
	const size_t kChunk = 128 * 1024;
	size_t aTotal = 0;
	if (!theDropLockBetweenChunks)
		PlatformIoLockAcquire();
	while (aTotal < theSizeBytes)
	{
		size_t aWant = theSizeBytes - aTotal;
		if (aWant > kChunk)
			aWant = kChunk;
		if (theDropLockBetweenChunks)
			PlatformIoLockAcquire();
		size_t aGot = fread((unsigned char*)thePtr + aTotal, 1, aWant, theFP);
		if (theDropLockBetweenChunks)
			PlatformIoLockRelease();
		aTotal += aGot;
		if (aGot != aWant)
			break;
	}
	if (!theDropLockBetweenChunks)
		PlatformIoLockRelease();
	return aTotal;
}

// One persistent read handle per pak collection, opened on first use and kept
// for the life of the app. The previous code fcaseopen'd + fclose'd main.pak
// for EVERY record it served — thousands of open/close cycles over usbhdfsd
// (each one an IOP open RPC plus a FAT directory walk), which is exactly the
// fd/IO churn the legacy driver wedges under on real hardware. Callers must
// hold Ps2IoLock across their whole seek+read of this handle and must NOT
// fclose it.
static FILE* Ps2GetSharedPakHandle(PakCollection* theCollection, const char* thePath)
{
	static std::map<PakCollection*, FILE*> sPakHandles;
	PlatformIoLockAcquire();
	FILE*& aFP = sPakHandles[theCollection];
	if (aFP == NULL)
		aFP = fcaseopen(thePath, "rb");
	FILE* aResult = aFP;
	PlatformIoLockRelease();
	return aResult;
}
#endif

static std::string StringToUpper(const std::string& theString)
{
	std::string aString;

	for (unsigned i = 0; i < theString.length(); i++)
		aString += toupper(theString[i]);

	return aString;
}

PakInterface::PakInterface()
{
	//if (GetPakPtr() == NULL)
		//*gPakInterfaceP = this;
}

PakInterface::~PakInterface()
{
}

//0x5D84D0
static void FixFileName(const char* theFileName, char* theUpperName)
{
	// 检测路径是否为从盘符开始的绝对路径
	if ((theFileName[0] != 0) && (theFileName[1] == ':'))
	{
		char aDir[256];
		getcwd(aDir, 256);  // 取得当前工作路径
		int aLen = strlen(aDir);
		aDir[aLen++] = '/';
		aDir[aLen] = 0;

		// 判断 theFileName 文件是否位于当前目录下
		if (strncasecmp(aDir, theFileName, aLen) == 0)
			theFileName += aLen;  // 若是，则跳过从盘符到当前目录的部分，转化为相对路径
	}

	bool lastSlash = false;
	const char* aSrc = theFileName;
	char* aDest = theUpperName;

	for (;;)
	{
		char c = *(aSrc++);

		if ((c == '\\') || (c == '/'))
		{
			// 统一转为右斜杠，且多个斜杠的情况下只保留一个
			if (!lastSlash)
				*(aDest++) = '/';
			lastSlash = true;
		}
		else if ((c == '.') && (lastSlash) && (*aSrc == '.'))
		{
			// We have a '/..' on our hands
			aDest--;
			while ((aDest > theUpperName + 1) && (*(aDest-1) != '\\'))  // 回退到上一层目录
				--aDest;
			aSrc++;
			// 此处将形如“a\b\..\c”的路径简化为“a\c”
		}
		else
		{
			*(aDest++) = toupper((uchar) c);
			if (c == 0)
				break;
			lastSlash = false;				
		}
	}
}

bool PakInterface::AddPakFile(const std::string& theFileName)
{
#if defined(PS2_PLATFORM) || defined(WII_PLATFORM) || defined(PSP_PLATFORM)
	// Consoles: stream from disk instead of permanently loading the whole pak.
	// Parse the directory header now, then keep the pak path so each
	// FOpen() can open a private file handle for concurrent-safe reads.
	FILE* f = fcaseopen(theFileName.c_str(), "rb");
	if (!f) return false;
#ifdef PSP_PLATFORM
	setvbuf(f, NULL, _IOFBF, 32768);
#endif

	// Helper: read + XOR-decrypt a block from the file.
	auto xread = [f](void* dst, size_t sz) -> bool {
		if (fread(dst, 1, sz, f) != sz) return false;
		for (size_t i = 0; i < sz; i++)
			((uint8_t*)dst)[i] ^= 0xF7;
		return true;
	};

	uint32_t aMagic = 0;
	if (!xread(&aMagic, 4)) { fclose(f); return false; }
	aMagic = SexyLE32(aMagic);
	if (aMagic != 0xBAC04AC0) { fclose(f); return false; }
	uint32_t aVersion = 0;
	if (!xread(&aVersion, 4)) { fclose(f); return false; }
	aVersion = SexyLE32(aVersion);
	if (aVersion > 0) { fclose(f); return false; }

	mPakCollectionList.emplace_back(0);
	PakCollection* aPakCollection = &mPakCollectionList.back();
	aPakCollection->mPakPath = theFileName;

	int aPos = 0;
	int aRecordCount = 0;
	for (;;)
	{
		uchar aFlags = 0;
		if (fread(&aFlags, 1, 1, f) != 1) { printf("[PvZ PS2] pak dir: fread flags failed at entry %d\n", aRecordCount); break; }
		aFlags ^= 0xF7;
		if (aFlags & FILEFLAGS_END) { printf("[PvZ PS2] pak dir: END flag at entry %d\n", aRecordCount); break; }

		uchar aNameWidth = 0;
		char aName[256];
		if (fread(&aNameWidth, 1, 1, f) != 1) break;
		aNameWidth ^= 0xF7;
		if ((size_t)fread(aName, 1, aNameWidth, f) != (size_t)aNameWidth) break;
		for (int i = 0; i < aNameWidth; i++) aName[i] ^= 0xF7;
		aName[aNameWidth] = 0;

		int aSrcSize = 0;
		int64_t aFileTime = 0;
		if (!xread(&aSrcSize, sizeof(int))) break;
		if (!xread(&aFileTime, sizeof(int64_t))) break;
		aSrcSize = (int)SexyLE32((uint32_t)aSrcSize);
		aFileTime = (int64_t)SexyLE64((uint64_t)aFileTime);

		for (int i = 0; i < aNameWidth; i++)
			if (aName[i] == '\\') aName[i] = '/';

		char anUpperName[256];
		FixFileName(aName, anUpperName);

		PakRecordMap::iterator aRecordItr = mPakRecordMap.insert(
			PakRecordMap::value_type(StringToUpper(aName), PakRecord())).first;
		PakRecord* aPakRecord = &(aRecordItr->second);
		aPakRecord->mCollection = aPakCollection;
		aPakRecord->mFileName   = anUpperName;
		aPakRecord->mStartPos   = aPos;
		aPakRecord->mSize       = aSrcSize;
		aPakRecord->mFileTime   = aFileTime;
		aPos += aSrcSize;
		++aRecordCount;
	}

	int anOffset = (int)ftell(f);
	fclose(f);

	// Adjust all start positions to absolute offsets inside the pak file.
	for (auto& kv : mPakRecordMap)
	{
		if (kv.second.mCollection == aPakCollection)
			kv.second.mStartPos += anOffset;
	}

	printf("[PvZ] AddPakFile '%s': %d records, data_start=%d\n",
		theFileName.c_str(), aRecordCount, anOffset);
	// Print a few sample keys so we can verify the format
	{
		int n = 0;
		for (auto& kv : mPakRecordMap) {
			if (n++ >= 4) { printf("  ...\n"); break; }
			printf("  key[%d]='%s' start=%d size=%d\n",
				n, kv.first.c_str(), kv.second.mStartPos, kv.second.mSize);
		}
	}

	return true;

#else // PC-style in-memory pak

	/*
	HANDLE aFileHandle = CreateFile(theFileName.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);

	if (aFileHandle == INVALID_HANDLE_VALUE)
		return false;

	int aFileSize = GetFileSize(aFileHandle, 0);

	HANDLE aFileMapping = CreateFileMapping(aFileHandle, NULL, PAGE_READONLY, 0, aFileSize, NULL);
	if (aFileMapping == NULL)
	{
		CloseHandle(aFileHandle);
		return false;
	}

	void* aPtr = MapViewOfFile(aFileMapping, FILE_MAP_READ, 0, 0, aFileSize);
	if (aPtr == NULL)
	{
		CloseHandle(aFileMapping);
		CloseHandle(aFileHandle);
		return false;
	}
	*/

	FILE *aFileHandle = fcaseopen(theFileName.c_str(), "rb");
    if (!aFileHandle) return false;

    fseek(aFileHandle, 0, SEEK_END);
    size_t aFileSize = ftell(aFileHandle);
    fseek(aFileHandle, 0, SEEK_SET);

	mPakCollectionList.emplace_back(aFileSize);
	PakCollection* aPakCollection = &mPakCollectionList.back();
	/*
	aPakCollection->mFileHandle = aFileHandle;
	aPakCollection->mMappingHandle = aFileMapping;
	aPakCollection->mDataPtr = aPtr;
	*/

	if (fread(aPakCollection->mDataPtr, 1, aFileSize, aFileHandle) != aFileSize) {
        fclose(aFileHandle);
        return false;
    }
    fclose(aFileHandle);

    {
        auto *aDataPtr = static_cast<uint8_t *>(aPakCollection->mDataPtr);
        for (size_t i = 0; i < aFileSize; i++)
            *aDataPtr++ ^= 0xF7;
    }

	PakRecordMap::iterator aRecordItr = mPakRecordMap.insert(PakRecordMap::value_type(StringToUpper(theFileName), PakRecord())).first;
	PakRecord* aPakRecord = &(aRecordItr->second);
	aPakRecord->mCollection = aPakCollection;
	aPakRecord->mFileName = theFileName;
	aPakRecord->mStartPos = 0;
	aPakRecord->mSize = aFileSize;

	PFILE* aFP = FOpen(theFileName.c_str(), "rb");
	if (aFP == NULL)
		return false;

	uint32_t aMagic = 0;
	FRead(&aMagic, sizeof(uint32_t), 1, aFP);
	aMagic = SexyLE32(aMagic);
	if (aMagic != 0xBAC04AC0)
	{
		FClose(aFP);
		return false;
	}

	uint32_t aVersion = 0;
	FRead(&aVersion, sizeof(uint32_t), 1, aFP);
	aVersion = SexyLE32(aVersion);
	if (aVersion > 0)
	{
		FClose(aFP);
		return false;
	}

	int aPos = 0;

	for (;;)
	{
		uchar aFlags = 0;
		int aCount = FRead(&aFlags, 1, 1, aFP);
		if ((aFlags & FILEFLAGS_END) || (aCount == 0))
			break;

		uchar aNameWidth = 0;
		char aName[256];
		FRead(&aNameWidth, 1, 1, aFP);
		FRead(aName, 1, aNameWidth, aFP);
		aName[aNameWidth] = 0;
		int aSrcSize = 0;
		FRead(&aSrcSize, sizeof(int), 1, aFP);
		int64_t aFileTime;
		FRead(&aFileTime, sizeof(int64_t), 1, aFP);
		aSrcSize = (int)SexyLE32((uint32_t)aSrcSize);
		aFileTime = (int64_t)SexyLE64((uint64_t)aFileTime);

		for (int i=0; i<aNameWidth; i++)
		{
			if (aName[i] == '\\')
				aName[i] = '/'; // lol
		}

		char anUpperName[256];
		FixFileName(aName, anUpperName);

		PakRecordMap::iterator aRecordItr = mPakRecordMap.insert(PakRecordMap::value_type(StringToUpper(aName), PakRecord())).first;
		PakRecord* aPakRecord = &(aRecordItr->second);
		aPakRecord->mCollection = aPakCollection;
		aPakRecord->mFileName = anUpperName;
		aPakRecord->mStartPos = aPos;
		aPakRecord->mSize = aSrcSize;
		aPakRecord->mFileTime = aFileTime;

		aPos += aSrcSize;
	}

	int anOffset = FTell(aFP);

	// Now fix file starts
	aRecordItr = mPakRecordMap.begin();
	while (aRecordItr != mPakRecordMap.end())
	{
		PakRecord* aPakRecord = &(aRecordItr->second);
		if (aPakRecord->mCollection == aPakCollection)
			aPakRecord->mStartPos += anOffset;
		++aRecordItr;
	}

	FClose(aFP);

	return true;
#endif
}

// In-memory existence check: PSP callers use it to avoid an fcaseopen probe
// (a ~10 ms Memory Stick walk) for a name the pak does not carry.
bool PakInterface::FileExistsInPak(const std::string& theFileName) const
{
	char anUpperName[256];
	FixFileName(theFileName.c_str(), anUpperName);
	if (mPakRecordMap.find(anUpperName) != mPakRecordMap.end())
		return true;
	return mPakRecordMap.find(theFileName) != mPakRecordMap.end();
}

#ifdef PSP_PLATFORM
// Un nombre relativo que no esta en el pak ni en override/ no existe suelto.
// Solo se leen sueltos las rutas absolutas (ms0:/...) y los datos de usuario.
static bool PspLooseReadAllowed(const char* theFileName)
{
	if (strchr(theFileName, ':') != NULL) return true;      // ms0:/PSP/GAME/...
	if (theFileName[0] == '/') return true;
	if (strncasecmp(theFileName, "savedata", 8) == 0) return true;
	if (strncasecmp(theFileName, "userdata", 8) == 0) return true;
	if (strncasecmp(theFileName, "compiled", 8) == 0) return true; // loose compiled cache (.compiled)
	if (strncasecmp(theFileName, "sounds/", 7) == 0 || strncasecmp(theFileName, "sounds\\", 7) == 0)
	{
		const char* aDot = strrchr(theFileName, '.');
		if (aDot != NULL && (strcasecmp(aDot, ".mp3") == 0 || strcasecmp(aDot, ".ogg") == 0))
			return true; // loose soundtrack (.mp3 / .ogg) beside EBOOT.PBP
	}
	return false;
}
#endif

//0x5D85C0
PFILE* PakInterface::FOpen(const char* theFileName, const char* anAccess)
{
	if ((strcasecmp(anAccess, "r") == 0) || (strcasecmp(anAccess, "rb") == 0) || (strcasecmp(anAccess, "rt") == 0))
	{
		char anUpperName[256];
		FixFileName(theFileName, anUpperName);

#ifdef PSP_PLATFORM
		// El arte override del Memory Stick gana al registro del pak (ver
		// PspArtOverrideTryOpen): asi se puede probar el arte ancho sin repackear.
		PFILE* anOverride = PspArtOverrideTryOpen(theFileName, anAccess);
		if (anOverride != NULL)
			return anOverride;
#endif

#ifdef WII_PLATFORM
		// PC-authored compiled definitions in main.pak are not ABI-compatible
		// with big-endian PowerPC. Once Wii has compiled a native cache beside
		// the ELF, prefer that loose file over the pak entry on later loads.
		if (strncasecmp(theFileName, "compiled/", 9) == 0)
		{
			FILE* aNativeCache = fcaseopen(theFileName, anAccess);
			if (aNativeCache != NULL)
			{
				PFILE* aLoosePFile = new PFILE;
				aLoosePFile->mRecord = NULL;
				aLoosePFile->mPos = 0;
				aLoosePFile->mFP = aNativeCache;
				return aLoosePFile;
			}
		}
#endif

#ifdef PS2_PLATFORM
		static int sFOpenDbg = 0;
		if (sFOpenDbg < 8) {
			printf("[PvZ PS2] FOpen #%d map=%zu key='%s'\n",
				sFOpenDbg, mPakRecordMap.size(), anUpperName);
			++sFOpenDbg;
		}
#endif

		PakRecordMap::iterator anItr = mPakRecordMap.find(anUpperName);
		if (anItr == mPakRecordMap.end())
			anItr = mPakRecordMap.find(theFileName);

		if (anItr != mPakRecordMap.end())
		{
			PFILE* aPFP = new PFILE;
			aPFP->mRecord = &anItr->second;
			aPFP->mPos = 0;
#ifdef PS2_PLATFORM
			// Read the whole (decrypted) record into memory once, then serve all
			// reads from it. This avoids a per-call fseek+fread SIF RPC — the XML
			// parser reads records one byte at a time, which otherwise turns each
			// small file into hundreds of thousands of SIF RPC round-trips.
			aPFP->mFP = NULL;
			aPFP->mBuffer = NULL;
			int aSize = anItr->second.mSize;
			PlatformIoLockAcquire(); // printf is a fio RPC too — serialize with pak IO
			printf("[PAKREAD] '%s' size=%d start=%d ...\n",
				anItr->second.mFileName.c_str(), aSize, anItr->second.mStartPos);
			fflush(stdout); // ensure the record name is visible even if the read hangs
			PlatformIoLockRelease();
			// Big records buffer in the reserved arena so a 300KB+ read never
			// competes with general-heap fragmentation; the free() wrap routes
			// the pointer back to the arena when p_fclose releases it.
			unsigned char* aBuffer = NULL;
			if ((unsigned int)aSize >= PS2_BIG_ALLOC_THRESHOLD)
				aBuffer = (unsigned char*)Ps2BigAlloc((unsigned int)aSize);
			if (aBuffer == NULL)
				aBuffer = (unsigned char*)malloc(aSize > 0 ? aSize : 1);
			if (aBuffer == NULL && Sexy::gSexyAppBase != NULL)
			{
				// Raw malloc has no purge-rescue (the operator-new wrap never
				// sees it). A big record on a fragmented heap dies here first
				// — BACKGROUND1.PNG after a few levels — and the streaming
				// fallback then needs the same contiguous block for its
				// staging copy, so shed purgeable image bits and retry, then
				// textures too.
				Sexy::gSexyAppBase->PurgeLazyImageBits(true);
				if ((unsigned int)aSize >= PS2_BIG_ALLOC_THRESHOLD)
					aBuffer = (unsigned char*)Ps2BigAlloc((unsigned int)aSize);
				if (aBuffer == NULL)
					aBuffer = (unsigned char*)malloc(aSize > 0 ? aSize : 1);
				if (aBuffer == NULL)
				{
					Sexy::gSexyAppBase->PurgeLazyImages();
					aBuffer = (unsigned char*)malloc(aSize > 0 ? aSize : 1);
				}
			}
			if (aBuffer != NULL)
			{
				// Shared persistent handle: one open for the app's lifetime
				// instead of an open/close pair per record. Seek+read stay
				// atomic under Ps2IoLock (false below) because the handle is
				// shared between the loading and main threads.
				FILE* f = Ps2GetSharedPakHandle(anItr->second.mCollection,
					anItr->second.mCollection->mPakPath.c_str());
				if (f != NULL)
				{
					PlatformIoLockAcquire();
					fseek(f, anItr->second.mStartPos, SEEK_SET);
					size_t aRead = Ps2ChunkedFRead(aBuffer, (size_t)aSize, f, false);
					for (size_t i = 0; i < aRead; i++)
						aBuffer[i] ^= 0xF7;
					aPFP->mBuffer = aBuffer;
					printf("[PAKREAD] '%s' done (%u bytes)\n",
						anItr->second.mFileName.c_str(), (unsigned)aRead);
					PlatformIoLockRelease();
				}
				else
				{
					free(aBuffer);
					PlatformIoLockAcquire();
					printf("[PAKREAD] '%s' open FAILED\n", anItr->second.mFileName.c_str());
					PlatformIoLockRelease();
				}
			}
			else
			{
				PlatformIoLockAcquire();
				printf("[PAKREAD] '%s' malloc(%d) FAILED\n",
					anItr->second.mFileName.c_str(), aSize);
				PlatformIoLockRelease();
			}
			// Fallback: if buffering failed, keep a streaming handle open.
			if (aPFP->mBuffer == NULL)
				aPFP->mFP = fcaseopen(anItr->second.mCollection->mPakPath.c_str(), "rb");
#elif defined(PSP_PLATFORM)
			// PSP no mapea el pak entero en memoria: el backend de PC asume
			// mCollection->mDataPtr, que aca es NULL. Se lee el registro una vez
			// al abrirlo y se sirve desde mBuffer, igual que PS2/Wii.
			aPFP->mFP = NULL;
			aPFP->mBuffer = NULL;
			const int aSize = anItr->second.mSize;
			if (aSize > 0)
			{
				unsigned char* aBuffer = (unsigned char*)malloc((size_t)aSize);
				if (aBuffer != NULL)
				{
					// Shared persistent handle: one open for the app's lifetime
					// instead of an open/close pair per record (see
					// PspGetSharedPakHandle).
					PspPakHandleLock();
					FILE* f = PspGetSharedPakHandle(anItr->second.mCollection,
						anItr->second.mCollection->mPakPath.c_str());
					size_t aRead = 0;
					if (f != NULL)
					{
						fseek(f, anItr->second.mStartPos, SEEK_SET);
						aRead = fread(aBuffer, 1, (size_t)aSize, f);
					}
					// Si el descriptor de ms0: quedo invalido tras Sleep/Resume, reabrir una vez.
					if (aRead != (size_t)aSize)
					{
						PspDropSharedPakHandleLocked(anItr->second.mCollection);
						f = PspGetSharedPakHandle(anItr->second.mCollection,
							anItr->second.mCollection->mPakPath.c_str());
						if (f != NULL)
						{
							fseek(f, anItr->second.mStartPos, SEEK_SET);
							aRead = fread(aBuffer, 1, (size_t)aSize, f);
						}
					}
					PspPakHandleUnlock();
					if (aRead == (size_t)aSize)
					{
						for (size_t i = 0; i < aRead; ++i) aBuffer[i] ^= 0xF7;
						aPFP->mBuffer = aBuffer;
					}
					else free(aBuffer);
				}
			}
			// Fallback: si no entro el buffer, streaming con seek por lectura.
			if (aPFP->mBuffer == NULL)
				aPFP->mFP = fcaseopen(anItr->second.mCollection->mPakPath.c_str(), "rb");
#elif defined(WII_PLATFORM)
			// Keep only the currently-open resource in memory. This avoids the
			// permanent ~40 MB main.pak copy that exhausted Wii's MEM2 heap.
			aPFP->mFP = NULL;
			aPFP->mBuffer = NULL;
			const int aSize = anItr->second.mSize;
			unsigned char* aBuffer = (unsigned char*)malloc(aSize > 0 ? (size_t)aSize : 1u);
			if (aBuffer != NULL)
			{
				// Shared handle instead of a per-record open/close; the lock has
				// to span seek+read, not just the lookup. See the comment on
				// WiiGetSharedPakHandle.
				pthread_mutex_lock(&sWiiPakHandleMutex);
				FILE* f = WiiGetSharedPakHandle(anItr->second.mCollection,
					anItr->second.mCollection->mPakPath.c_str());
				size_t aRead = 0;
				if (f != NULL)
				{
					fseek(f, anItr->second.mStartPos, SEEK_SET);
					aRead = fread(aBuffer, 1, (size_t)aSize, f);
				}
				pthread_mutex_unlock(&sWiiPakHandleMutex);

				// Decrypt outside the lock: it is CPU work on a private buffer,
				// and for a multi-MB record it would otherwise block the other
				// thread's reads for the whole XOR pass.
				if (f != NULL && aRead == (size_t)aSize)
				{
					for (size_t i = 0; i < aRead; ++i) aBuffer[i] ^= 0xF7;
					aPFP->mBuffer = aBuffer;
				}
				else free(aBuffer);
			}
			// Low-memory fallback reads and decrypts directly from a private handle.
			if (aPFP->mBuffer == NULL)
				aPFP->mFP = fcaseopen(anItr->second.mCollection->mPakPath.c_str(), "rb");
#else
			aPFP->mFP = NULL;
#endif
			return aPFP;
		}
	}

#ifdef PS2_PLATFORM
	// The pak lookup already missed; for read-only opens consult the startup
	// asset index before paying a fio open round-trip. Image loading probes
	// dozens of candidate paths per asset, and each miss was a full RPC.
	bool aWrites = (strchr(anAccess, 'w') != NULL || strchr(anAccess, 'a') != NULL || strchr(anAccess, '+') != NULL);
	if (!aWrites && !Ps2AssetExists(theFileName))
		return NULL;
#endif

#ifdef PSP_PLATFORM
	const bool aPspWrites = (strchr(anAccess, 'w') != NULL ||
		strchr(anAccess, 'a') != NULL || strchr(anAccess, '+') != NULL);
	if (!aPspWrites && !PspLooseReadAllowed(theFileName))
	{
#if PSP_TRACE_VERBOSE
		static int sSkipLogs = 0;
		if (sSkipLogs < 40) { ++sSkipLogs; SexyLogForcePrintf("[PSP] loose skip '%s'\n", theFileName); }
#endif
		return NULL;
	}
#endif

#if defined(PSP_PLATFORM) && PSP_TRACE_VERBOSE
	static int sFcaseopenLogs = 0;
	const uint32_t aProbeStartUs = sceKernelGetSystemTimeLow();
#endif
	FILE* aFP = fcaseopen(theFileName, anAccess);
#if defined(PSP_PLATFORM) && PSP_TRACE_VERBOSE
	{
		const uint32_t aProbeUs = sceKernelGetSystemTimeLow() - aProbeStartUs;
		if (aProbeUs > 2000 && sFcaseopenLogs < 300)
		{
			++sFcaseopenLogs;
			SexyLogForcePrintf("[PSP] fcaseopen '%s' %ums %s\n",
				theFileName, (unsigned)(aProbeUs / 1000), aFP ? "hit" : "miss");
		}
	}
#endif
	if (aFP == NULL)
		return NULL;
#ifdef PS2_PLATFORM
	if (aWrites)
		Ps2AssetNoteCreated(theFileName);
#endif
	PFILE* aPFP = new PFILE;
	aPFP->mRecord = NULL;
	aPFP->mPos = 0;
	aPFP->mFP = aFP;
	return aPFP;
}

//0x5D8780
int PakInterface::FClose(PFILE* theFile)
{
#ifdef PS2_PLATFORM
	// Free the in-memory record buffer (normal pak-record path) or close the
	// streaming handle (fallback / non-record files).
	if (theFile->mBuffer != NULL)
		free(theFile->mBuffer);
	if (theFile->mFP != NULL)
	{
		PlatformIoLockAcquire();
		fclose(theFile->mFP);
		PlatformIoLockRelease();
	}
#elif defined(PSP_PLATFORM)
	if (theFile->mBuffer != NULL)
		free(theFile->mBuffer);
	if (theFile->mFP != NULL)
		fclose(theFile->mFP);
#elif defined(WII_PLATFORM)
	if (theFile->mBuffer != NULL)
		free(theFile->mBuffer);
	if (theFile->mFP != NULL)
		fclose(theFile->mFP);
#else
	if (theFile->mRecord == NULL)
		fclose(theFile->mFP);
#endif
	delete theFile;
	return 0;
}

//0x5D87B0
int PakInterface::FSeek(PFILE* theFile, long theOffset, int theOrigin)
{
	if (theFile->mRecord != NULL)
	{
		if (theOrigin == SEEK_SET)
			theFile->mPos = theOffset;
		else if (theOrigin == SEEK_END)
			theFile->mPos = theFile->mRecord->mSize - theOffset;
		else if (theOrigin == SEEK_CUR)
			theFile->mPos += theOffset;

		// 当前指针位置不能超过整个文件的大小，且不能小于 0
		theFile->mPos = std::max(std::min(theFile->mPos, theFile->mRecord->mSize), 0);
		return 0;
	}
	else
	{
#ifdef PS2_PLATFORM
		PlatformIoLockAcquire();
		int aResult = fseek(theFile->mFP, theOffset, theOrigin);
		PlatformIoLockRelease();
		return aResult;
#else
		return fseek(theFile->mFP, theOffset, theOrigin);
#endif
	}
}

//0x5D8830
int PakInterface::FTell(PFILE* theFile)
{
	if (theFile->mRecord != NULL)
		return theFile->mPos;
	else
	{
#ifdef PS2_PLATFORM
		PlatformIoLockAcquire();
		int aResult = ftell(theFile->mFP);
		PlatformIoLockRelease();
		return aResult;
#else
		return ftell(theFile->mFP);
#endif
	}
}

//0x5D8850
size_t PakInterface::FRead(void* thePtr, int theElemSize, int theCount, PFILE* theFile)
{
	if (theFile->mRecord != NULL)
	{
		if (theElemSize <= 0 || theCount <= 0)
			return 0;
		const size_t aRequested = (size_t)theElemSize * (size_t)theCount;
		const size_t aRemaining = (size_t)std::max(theFile->mRecord->mSize - theFile->mPos, 0);
		const size_t aSizeBytes = std::min(aRequested, aRemaining);
#ifdef PS2_PLATFORM
		if (theFile->mBuffer != NULL)
		{
			// Fast path: serve from the pre-read, pre-decrypted record buffer.
			memcpy(thePtr, theFile->mBuffer + theFile->mPos, aSizeBytes);
			theFile->mPos += aSizeBytes;
			return aSizeBytes / theElemSize;
		}
		// Fallback streaming: seek to the record's position and read + decrypt.
		FILE* f = theFile->mFP;
		if (f == NULL) return 0;
		PlatformIoLockAcquire();
		fseek(f, theFile->mRecord->mStartPos + theFile->mPos, SEEK_SET);
		PlatformIoLockRelease();
		size_t bytesRead = Ps2ChunkedFRead(thePtr, (size_t)aSizeBytes, f, true);
		uchar* p = (uchar*)thePtr;
		for (size_t i = 0; i < bytesRead; i++) p[i] ^= 0xF7;
		theFile->mPos += (int)bytesRead;
		return bytesRead / (size_t)theElemSize;
#elif defined(PSP_PLATFORM)
		if (theFile->mBuffer != NULL)
		{
			memcpy(thePtr, theFile->mBuffer + theFile->mPos, aSizeBytes);
			theFile->mPos += aSizeBytes;
			return aSizeBytes / theElemSize;
		}
		FILE* f = theFile->mFP;
		if (f == NULL) return 0;
		fseek(f, theFile->mRecord->mStartPos + theFile->mPos, SEEK_SET);
		size_t bytesRead = fread(thePtr, 1, (size_t)aSizeBytes, f);
		uchar* p = (uchar*)thePtr;
		for (size_t i = 0; i < bytesRead; ++i) p[i] ^= 0xF7;
		theFile->mPos += (int)bytesRead;
		return bytesRead / (size_t)theElemSize;
#elif defined(WII_PLATFORM)
		if (theFile->mBuffer != NULL)
		{
			memcpy(thePtr, theFile->mBuffer + theFile->mPos, aSizeBytes);
			theFile->mPos += aSizeBytes;
			return aSizeBytes / theElemSize;
		}
		FILE* f = theFile->mFP;
		if (f == NULL) return 0;
		fseek(f, theFile->mRecord->mStartPos + theFile->mPos, SEEK_SET);
		size_t bytesRead = fread(thePtr, 1, (size_t)aSizeBytes, f);
		uchar* p = (uchar*)thePtr;
		for (size_t i = 0; i < bytesRead; ++i) p[i] ^= 0xF7;
		theFile->mPos += (int)bytesRead;
		return bytesRead / (size_t)theElemSize;
#else
		uchar* src = (uchar*) theFile->mRecord->mCollection->mDataPtr + theFile->mRecord->mStartPos + theFile->mPos;
		uchar* dest = (uchar*) thePtr;
		memcpy(dest, src, aSizeBytes);
		theFile->mPos += aSizeBytes;
		return aSizeBytes / theElemSize;
#endif
	}

#ifdef PS2_PLATFORM
	// Loose files (e.g. the OGG soundtrack) can be multi-MB single reads too.
	size_t aBytes = Ps2ChunkedFRead(thePtr, (size_t)theElemSize * (size_t)theCount, theFile->mFP, true);
	return (theElemSize > 0) ? aBytes / (size_t)theElemSize : 0;
#else
	return fread(thePtr, theElemSize, theCount, theFile->mFP);
#endif
}

int PakInterface::FGetC(PFILE* theFile)
{
	if (theFile->mRecord != NULL)
	{
		for (;;)
		{
			if (theFile->mPos >= theFile->mRecord->mSize)
				return EOF;
#if defined(PS2_PLATFORM) || defined(WII_PLATFORM) || defined(PSP_PLATFORM)
			uchar aChar = 0;
			if (FRead(&aChar, 1, 1, theFile) != 1) return EOF;
			if (aChar != '\r') return (uchar)aChar;
#else
			char aChar = *((char*) theFile->mRecord->mCollection->mDataPtr + theFile->mRecord->mStartPos + theFile->mPos++);
			if (aChar != '\r')
				return (uchar) aChar;
#endif
		}
	}

	return fgetc(theFile->mFP);
}

int PakInterface::UnGetC(int theChar, PFILE* theFile)
{
	if (theFile->mRecord != NULL)
	{
		// This won't work if we're not pushing the same chars back in the stream
		theFile->mPos = std::max(theFile->mPos - 1, 0);
		return theChar;
	}

	return ungetc(theChar, theFile->mFP);
}

char* PakInterface::FGetS(char* thePtr, int theSize, PFILE* theFile)
{
	if (theFile->mRecord != NULL)
	{
		int anIdx = 0;
		while (anIdx < theSize)
		{
			if (theFile->mPos >= theFile->mRecord->mSize)
			{
				if (anIdx == 0)
					return NULL;
				break;
			}
#if defined(PS2_PLATFORM) || defined(WII_PLATFORM) || defined(PSP_PLATFORM)
			uchar aChar = 0;
			if (FRead(&aChar, 1, 1, theFile) != 1) break;
#else
			char aChar = *((char*) theFile->mRecord->mCollection->mDataPtr + theFile->mRecord->mStartPos + theFile->mPos++);
#endif
			if (aChar != '\r')
				thePtr[anIdx++] = (char)aChar;
			if (aChar == '\n')
				break;
		}
		thePtr[anIdx] = 0;
		return thePtr;
	}

	return fgets(thePtr, theSize, theFile->mFP);
}

int PakInterface::FEof(PFILE* theFile)
{
	if (theFile->mRecord != NULL)
		return theFile->mPos >= theFile->mRecord->mSize;
	else
		return feof(theFile->mFP);
}

/*
bool PakInterface::PFindNext(PFindData* theFindData, LPWIN32_FIND_DATA lpFindFileData)
{
	PakRecordMap::iterator anItr;
	if (theFindData->mLastFind.size() == 0)
		anItr = mPakRecordMap.begin();
	else
	{
		anItr = mPakRecordMap.find(theFindData->mLastFind);
		if (anItr != mPakRecordMap.end())
			anItr++;
	}

	while (anItr != mPakRecordMap.end())
	{
		const char* aFileName = anItr->first.c_str();
		PakRecord* aPakRecord = &anItr->second;

		int aStarPos = (int) theFindData->mFindCriteria.find('*');
		if (aStarPos != -1)
		{
			if (strncmp(theFindData->mFindCriteria.c_str(), aFileName, aStarPos) == 0)
			{				
				// First part matches
				const char* anEndData = theFindData->mFindCriteria.c_str() + aStarPos + 1;
				if ((*anEndData == 0) || (strcmp(anEndData, ".*") == 0) ||								
					(strcmp(theFindData->mFindCriteria.c_str() + aStarPos + 1, 
					aFileName + strlen(aFileName) - (theFindData->mFindCriteria.length() - aStarPos) + 1) == 0))
				{
					// Matches before and after star
					memset(lpFindFileData, 0, sizeof(WIN32_FIND_DATAA));
					
					int aLastSlashPos = (int) anItr->second.mFileName.rfind('/');
					if (aLastSlashPos == -1)
						strcpy(lpFindFileData->cFileName, anItr->second.mFileName.c_str());
					else
						strcpy(lpFindFileData->cFileName, anItr->second.mFileName.c_str() + aLastSlashPos + 1);

					const char* aEndStr = aFileName + strlen(aFileName) - (theFindData->mFindCriteria.length() - aStarPos) + 1;
					if (strchr(aEndStr, '/') != NULL)
						lpFindFileData->dwFileAttributes |= FILE_ATTRIBUTE_DIRECTORY;

					lpFindFileData->nFileSizeLow = aPakRecord->mSize;
					lpFindFileData->ftCreationTime = aPakRecord->mFileTime;
					lpFindFileData->ftLastWriteTime = aPakRecord->mFileTime;
					lpFindFileData->ftLastAccessTime = aPakRecord->mFileTime;
					theFindData->mLastFind = aFileName;

					return true;
				}
			}
		}

		++anItr;
	}

	return false;
}

HANDLE PakInterface::FindFirstFile(LPCTSTR lpFileName, LPWIN32_FIND_DATA lpFindFileData)
{
	PFindData* aFindData = new PFindData;

	char anUpperName[256];
	FixFileName(lpFileName, anUpperName);
	aFindData->mFindCriteria = anUpperName;
	aFindData->mWHandle = INVALID_HANDLE_VALUE;

	if (PFindNext(aFindData, lpFindFileData))
		return (HANDLE) aFindData;

	aFindData->mWHandle = ::FindFirstFile(aFindData->mFindCriteria.c_str(), lpFindFileData);
	if (aFindData->mWHandle != INVALID_HANDLE_VALUE)
		return (HANDLE) aFindData;

	delete aFindData;
	return INVALID_HANDLE_VALUE;
}

BOOL PakInterface::FindNextFile(HANDLE hFindFile, LPWIN32_FIND_DATA lpFindFileData)
{
	PFindData* aFindData = (PFindData*) hFindFile;

	if (aFindData->mWHandle == INVALID_HANDLE_VALUE)
	{
		if (PFindNext(aFindData, lpFindFileData))
			return TRUE;

		aFindData->mWHandle = ::FindFirstFile(aFindData->mFindCriteria.c_str(), lpFindFileData);
		return (aFindData->mWHandle != INVALID_HANDLE_VALUE);			
	}
	
	return ::FindNextFile(aFindData->mWHandle, lpFindFileData);
}

BOOL PakInterface::FindClose(HANDLE hFindFile)
{
	PFindData* aFindData = (PFindData*) hFindFile;

	if (aFindData->mWHandle != INVALID_HANDLE_VALUE)
		::FindClose(aFindData->mWHandle);

	delete aFindData;
	return TRUE;
}
*/
