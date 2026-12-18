#ifdef PSP_PLATFORM

#include "PspServices.h"

#include <pspkernel.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

static char sAppDir[256] = "";
static char sSaveDir[256] = "";
static bool sAssetsAvailable = false;

static void PspMakeDir(const char* path)
{
	#include <pspiofilemgr.h>
	char aClean[300];
	snprintf(aClean, sizeof(aClean), "%s", path);
	size_t aLen = strlen(aClean);
	while (aLen > 1 && aClean[aLen - 1] == '/')
		aClean[--aLen] = '\0';
	sceIoMkdir(aClean, 0777);
}

static void PspSetDir(const char* dir)
{
	size_t aLen = strlen(dir);
	while (aLen > 1 && dir[aLen - 1] == '/')
		--aLen;

	snprintf(sAppDir, sizeof(sAppDir), "%.*s/", (int)aLen, dir);
}

static bool PspDirHasPak(const char* dir)
{
	char aPath[300];
	snprintf(aPath, sizeof(aPath), "%s/main.pak", dir);

	FILE* aFile = fopen(aPath, "rb");
	if (aFile == NULL)
		return false;

	fclose(aFile);
	return true;
}

bool PspInitPaths(const char* theArgv0)
{
	char aArgvDir[256] = "";
	char aCwd[256] = "";

	if (theArgv0 != NULL && strchr(theArgv0, ':') != NULL)
	{
		snprintf(aArgvDir, sizeof(aArgvDir), "%s", theArgv0);
		char* aSlash = strrchr(aArgvDir, '/');
		if (aSlash != NULL)
			*aSlash = '\0';
		else
			aArgvDir[0] = '\0';
	}

	if (getcwd(aCwd, sizeof(aCwd)) == NULL)
		aCwd[0] = '\0';

	// Candidatos en orden de confianza. En hardware el lanzador de la XMB a
	// veces no pasa argv y deja cwd en la raiz de la Memory Stick, asi que se
	// prueban las carpetas habituales hasta encontrar una con main.pak.
	const char* aCandidates[10];
	int aCount = 0;
	if (aArgvDir[0] != '\0')
		aCandidates[aCount++] = aArgvDir;
	if (aCwd[0] != '\0')
		aCandidates[aCount++] = aCwd;
	aCandidates[aCount++] = "ms0:/PSP/GAME/pvz-psp-test";
	aCandidates[aCount++] = "ms0:/PSP/GAME/PvZ";
	aCandidates[aCount++] = "ms0:/PSP/GAME/PvZPSP";
	aCandidates[aCount++] = "ms0:/PSP/GAME/PVZ";
	aCandidates[aCount++] = "ms0:/PSP/GAME/PlantsVsZombies";
	aCandidates[aCount++] = "ms0:/PSP/GAME/Zombies";

	const char* aChosen = NULL;
	for (int i = 0; i < aCount; ++i)
	{
		if (PspDirHasPak(aCandidates[i]))
		{
			aChosen = aCandidates[i];
			break;
		}
	}

	// Si ninguno tiene el pak, quedarse con cwd, que en PPSSPP/hardware suele
	// ser la carpeta del EBOOT. Nunca usar un argv[0] tipo "umd0:" como
	// carpeta: no es una ruta real y terminaba creando "umd0:" relativo.
	if (aChosen == NULL)
	{
		if (aCwd[0] != '\0')
			aChosen = aCwd;
		else
			aChosen = "ms0:/PSP/GAME/pvz-psp-test";
	}

	PspSetDir(aChosen);
	chdir(sAppDir);

	PspMakeDir(sAppDir);
	snprintf(sSaveDir, sizeof(sSaveDir), "%ssavedata/", sAppDir);
	PspMakeDir(sSaveDir);
	char aUserDataDir[300];
	snprintf(aUserDataDir, sizeof(aUserDataDir), "%suserdata", sSaveDir);
	PspMakeDir(aUserDataDir);

	FILE* aPak = fopen("main.pak", "rb");
	sAssetsAvailable = (aPak != NULL);
	if (aPak != NULL)
		fclose(aPak);

	return sAssetsAvailable;
}

const char* PspGetAppDir(void)
{
	return sAppDir;
}

const char* PspGetSaveDir(void)
{
	return sSaveDir;
}

bool PspAssetsAvailable(void)
{
	return sAssetsAvailable;
}

#endif // PSP_PLATFORM
