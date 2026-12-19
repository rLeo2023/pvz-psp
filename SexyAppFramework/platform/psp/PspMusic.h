#include <stdio.h>
#pragma once

#ifdef PSP_PLATFORM

// Real streamed-music backend. The implementation lives in
// platform/psp/sound/PspSoundManager.cpp and shares the sceAudio software mixer
// with the sound effects, so music and SFX are summed into one output stream.
// Signatures match what Lawn/System/Music.cpp expects.
namespace Sexy
{
	bool PspMusicPlay(void* theOggData, int theSize, bool theLoop);
	bool PspMusicPlayMp3File(FILE* theFile, int theSize, bool theLoop, const char* theFilePath = NULL);
	void PspMusicStop();
	void PspAudioOnSuspend();
	void PspAudioOnResume();
	void PspSoundShutdownHardware();
	void PspMusicSetPaused(bool thePaused);
	bool PspMusicIsPlaying();
	void PspMusicSetVolume(double theVolume);
}

#endif // PSP_PLATFORM
