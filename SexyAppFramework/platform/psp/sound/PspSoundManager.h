#pragma once

#ifdef PSP_PLATFORM

// Real sound for the PSP build. Sound effects (.ogg via stb_vorbis, .wav PCM)
// are decoded at load time into mono s16 PCM at their source rate; a dedicated
// thread software-mixes up to MAX_CHANNELS voices (volume/pan/pitch, looping)
// into a 44100 Hz stereo stream fed to sceAudio. Streamed music (.ogg) runs
// through the same mixer, decoded incrementally from a RAM copy of the file.

#include "sound/SoundManager.h"
#include "sound/SoundInstance.h"
#include <list>
#include <string>
#include <stdio.h>

namespace Sexy
{

class PspSoundManager;

class PspSoundInstance : public SoundInstance
{
public:
	PspSoundManager*	mManager;
	int					mSfxID;
	int					mVoice;			// -1 when not playing
	double				mBaseVolume;
	double				mVolume;
	int					mBasePan;
	int					mPan;
	double				mPitchRatio;
	bool				mReleased;
	bool				mAutoRelease;

	PspSoundInstance(PspSoundManager* theManager, int theSfxID);

	bool				VoiceAlive();
	void				PushToVoice();

	virtual void		Release();
	virtual void		SetBaseVolume(double theBaseVolume);
	virtual void		SetBasePan(int theBasePan);
	virtual void		AdjustPitch(double theNumSteps);
	virtual void		SetVolume(double theVolume);
	virtual void		SetPan(int thePosition);
	virtual bool		Play(bool looping, bool autoRelease);
	virtual void		Stop();
	virtual bool		IsPlaying();
	virtual bool		IsReleased();
	virtual double		GetVolume();
};

class PspSoundManager : public SoundManager
{
public:
	bool				mInitialized;
	double				mMasterVolume;
	std::list<PspSoundInstance*> mInstances;

	PspSoundManager();
	virtual ~PspSoundManager();

	void				ReapDeadInstances();
	void				Lock();
	void				Unlock();

	virtual bool		Initialized();
	virtual bool		LoadSound(unsigned int theSfxID, const std::string& theFilename);
	bool				EnsureSampleLoaded(unsigned int theSfxID);
	virtual int			LoadSound(const std::string& theFilename);
	virtual void		ReleaseSound(unsigned int theSfxID);
	virtual void		SetVolume(double theVolume);
	virtual bool		SetBaseVolume(unsigned int theSfxID, double theBaseVolume);
	virtual bool		SetBasePan(unsigned int theSfxID, int theBasePan);
	virtual SoundInstance* GetSoundInstance(unsigned int theSfxID);
	virtual void		ReleaseSounds();
	virtual void		ReleaseChannels();
	virtual double		GetMasterVolume();
	virtual void		SetMasterVolume(double theVolume);
	virtual void		Flush();
	virtual void		SetCooperativeWindow(HWND theHWnd);
	virtual void		StopAllSounds();
	virtual int			GetFreeSoundId();
	virtual int			GetNumSounds();
	virtual void		PurgeSounds();
	virtual void		PreloadSound(unsigned int theSfxID);
};

// ---------------------------------------------------------------------------
// Streamed music (OGG). Takes ownership of theOggData (malloc'd); frees it on
// stop or on failure. Call from the main/loading thread only.
// ---------------------------------------------------------------------------
bool PspMusicPlay(void* theOggData, int theSize, bool theLoop);
bool PspMusicPlayMp3File(FILE* theFile, int theSize, bool theLoop, const char* theFilePath = NULL);
void PspMusicStop();
void PspAudioOnSuspend();
void PspAudioOnResume();
void PspSoundShutdownHardware();
void PspMusicSetPaused(bool thePaused);
bool PspMusicIsPlaying();
void PspMusicSetVolume(double theVolume);
void PspMusicSetMasterVolume(double theVolume);

// Diagnostics for the metrics line: decoded-SFX cache size and evictions.
unsigned int PspSoundPcmBytes();
unsigned int PspSoundPcmEvictions();

}

#endif // PSP_PLATFORM
