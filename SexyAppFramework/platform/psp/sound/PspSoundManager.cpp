#ifdef PSP_PLATFORM

#include "PspSoundManager.h"
#include "PspConfig.h"
#include "paklib/PakInterface.h"
#include "misc/SexyLog.h"
#include "../../../sound/SDL-Mixer-X/src/codecs/stb_vorbis/stb_vorbis.h"

#include <pspaudio.h>
#include <pspmp3.h>
#include <psputility.h>
#include <pspkernel.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>

extern bool PspIsSlimMemory();

namespace Sexy
{

#define PSP_OUT_RATE      44100
#define PSP_OUT_FRAMES    1024
#define PSP_MUS_BUF       4096
#define PSP_VOL_SCALE     4096

struct PspSampleInternal
{
	short*	mPCM;			// mono s16, at mRate
	int		mNumSamples;
	int		mRate;
	unsigned int mLastUse;	// LRU stamp for the PCM cache cap
	PspSampleInternal() : mPCM(0), mNumSamples(0), mRate(22050), mLastUse(0) {}
};

struct PspVoiceInternal
{
	volatile int		mActive;
	const short*		mData;
	int					mNumSamples;
	unsigned int		mPosInt;	// integer sample index (32-bit MIPS native)
	unsigned int		mPosFrac;	// 0..65535 fractional part
	unsigned int		mStep;		// 16.16 sourceRate/outputRate
	volatile int		mVolL;		// 0..4096
	volatile int		mVolR;
	int					mLooping;
};

static PspSampleInternal sSamples[MAX_SOURCE_SOUNDS];
static std::string sFileNames[MAX_SOURCE_SOUNDS];
static double sBaseVolumes[MAX_SOURCE_SOUNDS];
static int sBasePans[MAX_SOURCE_SOUNDS];
static PspVoiceInternal sVoices[MAX_CHANNELS];

// Decoded-SFX cache accounting. Every sample is mono s16, so the byte cost is
// simply mNumSamples * 2. The cap keeps the heap from filling with one-shot
// sounds that were played once; evicted samples transparently re-decode on the
// next play. Keep this well under the ~1.5 MB a full level's SFX can reach.
#define PSP_PCM_CACHE_LIMIT_FAT  (512 * 1024)
#define PSP_PCM_CACHE_LIMIT_SLIM (2 * 1024 * 1024)
static inline size_t PspPcmCacheLimit()
{
	return ::PspIsSlimMemory() ? (size_t)PSP_PCM_CACHE_LIMIT_SLIM : (size_t)PSP_PCM_CACHE_LIMIT_FAT;
}
static size_t sPcmBytes = 0;
static unsigned int sUseCounter = 0;
static unsigned int sPcmEvictions = 0;

static int sChannel = -1;
static SceUID sThread = -1;
static volatile int sThreadRunning = 0;
static volatile int sAudioStarted = 0;
static SceUID sLock = -1;
static volatile int sMasterVol = PSP_VOL_SCALE;

// Streamed music state (owned by the mixer thread once playing).
static stb_vorbis* sMusVorbis = NULL;
static unsigned char* sMusData = NULL;
static int sMusDataSize = 0;
static int sMusChannels = 2;
static unsigned int sMusStep = 65536;
static short* sMusRing = NULL;
static int sMusRingFrames = 0;
static unsigned int sMusPosInt = 0;
static unsigned int sMusPosFrac = 0;
static volatile int sMusPlaying = 0;
static volatile int sMusPaused = 0;
static int sMusLoop = 0;
static volatile int sMusVol = PSP_VOL_SCALE;

// Hardware Media Engine MP3 state (lazy-initialized only when an .mp3 track is played).
static bool sMp3CodecInitAttempted = false;
static bool sMp3CodecReady = false;
static SceInt32 sMp3Handle = -1;
static bool sMusIsMp3 = false;
static FILE* sMusFile = NULL;
static int sMusFilePos = -1;
static char sMusFilePath[300] = "";
static volatile int sAudioSuspended = 0;
static unsigned char sMp3InBuf[32 * 1024] __attribute__((aligned(64)));
static unsigned char sMp3PcmBuf[16 * 1024] __attribute__((aligned(64)));

static bool EnsureMp3CodecLoaded()
{
	if (sMp3CodecInitAttempted)
		return sMp3CodecReady;
	sMp3CodecInitAttempted = true;

	int r1 = sceUtilityLoadModule(PSP_MODULE_AV_AVCODEC);
	int r2 = sceUtilityLoadModule(PSP_MODULE_AV_MP3);
	int r3 = sceMp3InitResource();
	if (r3 < 0)
	{
		SexyLogForcePrintf("[PSP] audio: sceMp3InitResource failed (av=%08x mp3=%08x res=%08x)\n", r1, r2, r3);
		return false;
	}
	sMp3CodecReady = true;
	SexyLogForcePrintf("[PSP] audio: Media Engine MP3 hardware codec ready\n");
	return true;
}

static bool Mp3FeedStream()
{
	if (sMp3Handle < 0 || (sMusData == NULL && sMusFile == NULL))
		return false;
	SceUChar8* dst = NULL;
	SceInt32 toWrite = 0;
	SceInt32 srcPos = 0;
	if (sceMp3GetInfoToAddStreamData(sMp3Handle, &dst, &toWrite, &srcPos) < 0)
		return false;
	if (toWrite <= 0 || dst == NULL)
		return true;
	int avail = sMusDataSize - (int)srcPos;
	if (avail <= 0)
	{
		sceMp3NotifyAddStreamData(sMp3Handle, 0);
		return false;
	}
	int n = (avail < (int)toWrite) ? avail : (int)toWrite;
	if (sMusFile != NULL)
	{
		if (sMusFilePos != (int)srcPos)
		{
			if (fseek(sMusFile, (long)srcPos, SEEK_SET) != 0)
			{
				sceMp3NotifyAddStreamData(sMp3Handle, 0);
				return false;
			}
			sMusFilePos = (int)srcPos;
		}
		int got = (int)fread(dst, 1, (size_t)n, sMusFile);
		if (got <= 0)
		{
			sceMp3NotifyAddStreamData(sMp3Handle, 0);
			return false;
		}
		sMusFilePos += got;
		sceMp3NotifyAddStreamData(sMp3Handle, got);
		return true;
	}
	memcpy(dst, sMusData + srcPos, (size_t)n);
	sceMp3NotifyAddStreamData(sMp3Handle, n);
	return true;
}

static int FindMp3StreamStart(const unsigned char* data, int size)
{
	if (size >= 10 && data[0] == 'I' && data[1] == 'D' && data[2] == '3')
	{
		int tagSize = ((data[6] & 0x7F) << 21) | ((data[7] & 0x7F) << 14) |
		              ((data[8] & 0x7F) << 7) | (data[9] & 0x7F);
		int off = 10 + tagSize;
		if (off < size)
			return off;
	}
	return 0;
}

static unsigned int PspStepForRate(int theRate)
{
	if (theRate <= 0)
		theRate = PSP_OUT_RATE;
	return (unsigned int)(((unsigned long long)theRate << 16) / PSP_OUT_RATE);
}

static void AudioLock()
{
	if (sLock >= 0)
		sceKernelWaitSema(sLock, 1, NULL);
}

static void AudioUnlock()
{
	if (sLock >= 0)
		sceKernelSignalSema(sLock, 1);
}

// ---------------------------------------------------------------------------
// Decode
// ---------------------------------------------------------------------------
static bool DecodeOgg(const unsigned char* theData, int theSize, PspSampleInternal& theOut)
{
	int aChannels = 0, aRate = 0;
	short* aPCM = NULL;
	int aFrames = stb_vorbis_decode_memory(theData, theSize, &aChannels, &aRate, &aPCM);
	if (aFrames <= 0 || aPCM == NULL)
	{
		if (aPCM)
			free(aPCM);
		return false;
	}

	short* aMono = (short*)malloc(sizeof(short) * aFrames);
	if (aMono == NULL)
	{
		free(aPCM);
		return false;
	}
	for (int i = 0; i < aFrames; ++i)
	{
		int v = (aChannels >= 2) ? (((int)aPCM[i * 2] + (int)aPCM[i * 2 + 1]) >> 1) : aPCM[i];
		aMono[i] = (short)v;
	}
	free(aPCM);

	theOut.mPCM = aMono;
	theOut.mNumSamples = aFrames;
	theOut.mRate = aRate > 0 ? aRate : PSP_OUT_RATE;
	return true;
}

static unsigned int Rd32(const unsigned char* p)
{
	return (unsigned int)p[0] | ((unsigned int)p[1] << 8) | ((unsigned int)p[2] << 16) | ((unsigned int)p[3] << 24);
}

static unsigned int Rd16(const unsigned char* p)
{
	return (unsigned int)p[0] | ((unsigned int)p[1] << 8);
}

static bool DecodeWav(const unsigned char* d, int size, PspSampleInternal& theOut)
{
	if (size < 44 || memcmp(d, "RIFF", 4) != 0 || memcmp(d + 8, "WAVE", 4) != 0)
		return false;

	int aChannels = 1, aRate = 22050, aBits = 16;
	const unsigned char* aData = NULL;
	int aDataSize = 0;

	int pos = 12;
	while (pos + 8 <= size)
	{
		const unsigned char* id = d + pos;
		unsigned int csize = Rd32(d + pos + 4);
		const unsigned char* body = d + pos + 8;
		if (memcmp(id, "fmt ", 4) == 0 && pos + 24 <= size)
		{
			aChannels = (int)Rd16(body + 2);
			aRate = (int)Rd32(body + 4);
			aBits = (int)Rd16(body + 14);
		}
		else if (memcmp(id, "data", 4) == 0)
		{
			aData = body;
			aDataSize = (int)csize;
			if (pos + 8 + aDataSize > size)
				aDataSize = size - (pos + 8);
			break;
		}
		pos += 8 + (int)csize + (int)(csize & 1);
	}

	if (aData == NULL || aChannels <= 0 || (aBits != 8 && aBits != 16))
		return false;

	const int aBytesPer = aBits / 8;
	const int aFrames = aDataSize / (aBytesPer * aChannels);
	if (aFrames <= 0)
		return false;

	short* aMono = (short*)malloc(sizeof(short) * aFrames);
	if (aMono == NULL)
		return false;

	for (int i = 0; i < aFrames; ++i)
	{
		int acc = 0;
		for (int c = 0; c < aChannels; ++c)
		{
			const unsigned char* p = aData + (size_t)(i * aChannels + c) * aBytesPer;
			acc += (aBits == 8) ? (((int)p[0] - 128) << 8) : (short)(p[0] | (p[1] << 8));
		}
		aMono[i] = (short)(acc / aChannels);
	}

	theOut.mPCM = aMono;
	theOut.mNumSamples = aFrames;
	theOut.mRate = aRate > 0 ? aRate : PSP_OUT_RATE;
	return true;
}

static bool DecodeSample(const unsigned char* theData, int theSize, PspSampleInternal& theOut)
{
	if (theSize >= 4 && memcmp(theData, "OggS", 4) == 0)
		return DecodeOgg(theData, theSize, theOut);
	return DecodeWav(theData, theSize, theOut);
}

// ---------------------------------------------------------------------------
// Mixer
// ---------------------------------------------------------------------------
static int MusicRefill()
{
	if (sMusIsMp3)
	{
		if (sMp3Handle < 0)
			return 0;
		if (sceMp3CheckStreamDataNeeded(sMp3Handle) > 0)
			Mp3FeedStream();
		SceShort16* aPcmOut = NULL;
		SceInt32 aBytes = sceMp3Decode(sMp3Handle, &aPcmOut);
		if (aBytes <= 0 && sMusLoop)
		{
			sceMp3ResetPlayPosition(sMp3Handle);
			Mp3FeedStream();
			aBytes = sceMp3Decode(sMp3Handle, &aPcmOut);
		}
		if (aBytes <= 0 || aPcmOut == NULL)
		{
			sMusRingFrames = 0;
			sMusPlaying = 0;
			return 0;
		}
		sMusRing = (short*)aPcmOut;
		sMusRingFrames = (int)(aBytes / (2 * sMusChannels));
		return sMusRingFrames;
	}

	if (sMusVorbis == NULL || sMusRing == NULL)
		return 0;

	int n = stb_vorbis_get_samples_short_interleaved(sMusVorbis, sMusChannels, sMusRing, PSP_MUS_BUF * sMusChannels);
	if (n <= 0 && sMusLoop)
	{
		stb_vorbis_seek_start(sMusVorbis);
		n = stb_vorbis_get_samples_short_interleaved(sMusVorbis, sMusChannels, sMusRing, PSP_MUS_BUF * sMusChannels);
	}
	if (n <= 0)
	{
		sMusRingFrames = 0;
		sMusPlaying = 0;
		return 0;
	}
	sMusRingFrames = n;
	return n;
}

static inline int SoftLimitSample(int x)
{
	// Headroom -2.5 dB (0.75x) + division-free soft-knee above +/-24576
	x = (x * 3) >> 2;
	if (__builtin_expect((unsigned int)(x + 24576) <= 49152u, 1))
		return x;
	if (x > 24576)
	{
		int e = x - 24576;
		x = (e <= 8192) ? (24576 + (e >> 1)) : (28672 + ((e - 8192) >> 2));
		return (x > 32767) ? 32767 : x;
	}
	int e = -x - 24576;
	x = (e <= 8192) ? (24576 + (e >> 1)) : (28672 + ((e - 8192) >> 2));
	return (x > 32768) ? -32768 : -x;
}

static void MixVoice(PspVoiceInternal& v, int* __restrict accL, int* __restrict accR, int theFrames)
{
	const int aVolL = (v.mVolL * sMasterVol) >> 12;
	const int aVolR = (v.mVolR * sMasterVol) >> 12;
	const short* __restrict aData = v.mData;
	const unsigned int aNum = (unsigned int)v.mNumSamples;
	if (aNum == 0 || aData == NULL)
	{
		v.mActive = 0;
		return;
	}

	unsigned int posInt = v.mPosInt;
	unsigned int posFrac = v.mPosFrac;
	const unsigned int step = v.mStep;
	const int looping = v.mLooping;

	// Fast path 1: 44100 Hz 1:1 (no fractional resampling)
	if (step == 65536u && posFrac == 0u)
	{
		int i = 0;
		while (i < theFrames)
		{
			if (!v.mActive) return;
			if (posInt >= aNum)
			{
				if (looping) posInt %= aNum;
				else { v.mActive = 0; return; }
			}
			int avail = (int)(aNum - posInt);
			int chunk = theFrames - i;
			if (chunk > avail) chunk = avail;
			for (int k = 0; k < chunk; ++k)
			{
				int s = aData[posInt++];
				accL[i] += (s * aVolL) >> 12;
				accR[i] += (s * aVolR) >> 12;
				++i;
			}
		}
		v.mPosInt = posInt;
		return;
	}

	// Fast path 2: 22050 Hz 1:2 (majority of PvZ SFX — halves sample fetches & multiplies)
	if (step == 32768u && (posFrac & 0x7FFFu) == 0u)
	{
		int i = 0;
		if (posFrac == 32768u && i < theFrames)
		{
			if (posInt >= aNum)
			{
				if (looping) posInt %= aNum;
				else { v.mActive = 0; return; }
			}
			int s = aData[posInt++];
			accL[i] += (s * aVolL) >> 12;
			accR[i] += (s * aVolR) >> 12;
			posFrac = 0u;
			++i;
		}
		while (i + 1 < theFrames)
		{
			if (!v.mActive) return;
			if (posInt >= aNum)
			{
				if (looping) posInt %= aNum;
				else { v.mActive = 0; return; }
			}
			int avail = (int)(aNum - posInt);
			int pairs = (theFrames - i) >> 1;
			if (pairs > avail) pairs = avail;
			for (int k = 0; k < pairs; ++k)
			{
				int s = aData[posInt++];
				int sl = (s * aVolL) >> 12;
				int sr = (s * aVolR) >> 12;
				accL[i]     += sl; accR[i]     += sr;
				accL[i + 1] += sl; accR[i + 1] += sr;
				i += 2;
			}
		}
		if (i < theFrames)
		{
			if (posInt >= aNum)
			{
				if (looping) posInt %= aNum;
				else { v.mActive = 0; return; }
			}
			int s = aData[posInt];
			accL[i] += (s * aVolL) >> 12;
			accR[i] += (s * aVolR) >> 12;
			posFrac = 32768u;
		}
		v.mPosInt = posInt;
		v.mPosFrac = posFrac;
		return;
	}

	// General 32-bit fixed-point resampling (pitched SFX)
	const unsigned int stepInt = step >> 16;
	const unsigned int stepFrac = step & 0xFFFFu;
	for (int i = 0; i < theFrames; ++i)
	{
		if (!v.mActive)
			return;
		while (posInt >= aNum)
		{
			if (looping)
				posInt -= aNum;
			else
			{
				v.mActive = 0;
				return;
			}
		}
		const int s = aData[posInt];
		accL[i] += (s * aVolL) >> 12;
		accR[i] += (s * aVolR) >> 12;
		posFrac += stepFrac;
		posInt += stepInt + (posFrac >> 16);
		posFrac &= 0xFFFFu;
	}
	v.mPosInt = posInt;
	v.mPosFrac = posFrac;
}

static int PspAudioThread(SceSize, void*)
{
	static int accL[PSP_OUT_FRAMES];
	static int accR[PSP_OUT_FRAMES];
	static short outBuf[2][PSP_OUT_FRAMES * 2] __attribute__((aligned(64)));
	int curBuf = 0;

	int aIteration = 0;
	SexyLogForcePrintf("[PSP] audio: mixer thread running\n");
	while (sThreadRunning)
	{
		if (sAudioSuspended)
		{
			sceKernelDelayThread(15000);
			continue;
		}

		memset(accL, 0, sizeof(accL));
		memset(accR, 0, sizeof(accR));

		for (int v = 0; v < MAX_CHANNELS; ++v)
		{
			if (sVoices[v].mActive)
				MixVoice(sVoices[v], accL, accR, PSP_OUT_FRAMES);
		}

		if (sMusPlaying)
		{
			AudioLock();
			if (sMusPlaying && !sMusPaused)
			{
				const int aVol = (sMusVol * sMasterVol) >> 12;
				// Fast path: 44100 Hz stereo music (1:1, no per-sample resampling)
				if (sMusStep == 65536u && sMusChannels >= 2)
				{
					int i = 0;
					while (i < PSP_OUT_FRAMES)
					{
						if ((int)sMusPosInt >= sMusRingFrames)
						{
							sMusPosInt = 0;
							if (!MusicRefill())
								break;
						}
						int avail = sMusRingFrames - (int)sMusPosInt;
						int chunk = PSP_OUT_FRAMES - i;
						if (chunk > avail) chunk = avail;
						const short* __restrict src = sMusRing + (sMusPosInt * 2);
						for (int k = 0; k < chunk; ++k)
						{
							accL[i] += (src[0] * aVol) >> 12;
							accR[i] += (src[1] * aVol) >> 12;
							src += 2;
							++i;
						}
						sMusPosInt += (unsigned int)chunk;
					}
				}
				else
				{
					const unsigned int stepInt = sMusStep >> 16;
					const unsigned int stepFrac = sMusStep & 0xFFFFu;
					for (int i = 0; i < PSP_OUT_FRAMES; ++i)
					{
						while ((int)sMusPosInt >= sMusRingFrames)
						{
							sMusPosInt -= (unsigned int)sMusRingFrames;
							if (!MusicRefill())
								break;
						}
						if (sMusRingFrames <= 0)
							break;

						int idx = (int)sMusPosInt;
						if (idx >= sMusRingFrames)
							idx = sMusRingFrames - 1;

						int l, r;
						if (sMusChannels >= 2)
						{
							l = sMusRing[idx * 2];
							r = sMusRing[idx * 2 + 1];
						}
						else
							l = r = sMusRing[idx];

						accL[i] += (l * aVol) >> 12;
						accR[i] += (r * aVol) >> 12;
						sMusPosFrac += stepFrac;
						sMusPosInt += stepInt + (sMusPosFrac >> 16);
						sMusPosFrac &= 0xFFFFu;
					}
				}
			}
			AudioUnlock();
		}

		short* __restrict out = outBuf[curBuf];
		for (int i = 0; i < PSP_OUT_FRAMES; ++i)
		{
			out[i * 2]     = (short)SoftLimitSample(accL[i]);
			out[i * 2 + 1] = (short)SoftLimitSample(accR[i]);
		}

		sceAudioOutputBlocking(sChannel, PSP_AUDIO_VOLUME_MAX, out);
		curBuf ^= 1;

		++aIteration;
#if PSP_TRACE_VERBOSE
		if (aIteration == 1 || (aIteration % 256) == 0)
		{
			int aVoices = 0;
			for (int v = 0; v < MAX_CHANNELS; ++v)
				if (sVoices[v].mActive)
					aVoices++;
			SexyLogForcePrintf("[PSP] audio: mixer iter=%d mus=%d ring=%d voices=%d\n",
				aIteration, (int)sMusPlaying, sMusRingFrames, aVoices);
		}
#endif
	}
	return 0;
}

// Audio hardware and the mixer thread are brought up on first use, not while
// the app initializes. Doing kernel audio calls during Init was taking the game
// down before it could even log; deferring keeps Init untouched and, if reserve
// fails, confines it to a silent no-op.
static void EnsureAudioStarted()
{
	if (sAudioStarted)
		return;

	if (sChannel < 0)
		sChannel = sceAudioChReserve(PSP_AUDIO_NEXT_CHANNEL, PSP_OUT_FRAMES, PSP_AUDIO_FORMAT_STEREO);
	if (sChannel < 0)
	{
		SexyLogForcePrintf("[PSP] audio: sceAudioChReserve failed (%d)\n", sChannel);
		return;
	}

	sThreadRunning = 1;
	// 128 KiB stack: the mixer thread runs the stb_vorbis decode for streamed
	// music, and stb_vorbis needs far more than a small stack.
	sThread = sceKernelCreateThread("pspAudioMix", PspAudioThread, 0x12, 0x20000,
		THREAD_ATTR_USER | THREAD_ATTR_VFPU, NULL);
	if (sThread < 0)
	{
		sThreadRunning = 0;
		sceAudioChRelease(sChannel);
		sChannel = -1;
		SexyLogForcePrintf("[PSP] audio: mixer thread create failed (%d)\n", (int)sThread);
		return;
	}
	sceKernelStartThread(sThread, 0, NULL);

	SexyLogForcePrintf("[PSP] audio: ch=%d thread=%d ok\n", sChannel, (int)sThread);
	sAudioStarted = 1;
}

// ---------------------------------------------------------------------------
// Instance
// ---------------------------------------------------------------------------
PspSoundInstance::PspSoundInstance(PspSoundManager* theManager, int theSfxID)
	: mManager(theManager), mSfxID(theSfxID), mVoice(-1), mBaseVolume(1.0), mVolume(1.0),
	  mBasePan(0), mPan(0), mPitchRatio(1.0), mReleased(false), mAutoRelease(false)
{
}

bool PspSoundInstance::VoiceAlive()
{
	if (mVoice < 0)
		return false;
	return sVoices[mVoice].mActive != 0;
}

void PspSoundInstance::PushToVoice()
{
	if (mVoice < 0)
		return;

	double v = mBaseVolume * mVolume;
	if (v < 0.0) v = 0.0;
	if (v > 1.0) v = 1.0;

	int p = mBasePan + mPan;
	if (p < -100) p = -100;
	if (p > 100) p = 100;
	const double lg = (p <= 0) ? 1.0 : (100 - p) / 100.0;
	const double rg = (p >= 0) ? 1.0 : (100 + p) / 100.0;

	sVoices[mVoice].mVolL = (int)(PSP_VOL_SCALE * v * lg);
	sVoices[mVoice].mVolR = (int)(PSP_VOL_SCALE * v * rg);
}

void PspSoundInstance::Release()
{
	Stop();
	mReleased = true;
}

void PspSoundInstance::SetBaseVolume(double theBaseVolume)
{
	mBaseVolume = theBaseVolume;
	PushToVoice();
}

void PspSoundInstance::SetBasePan(int theBasePan)
{
	mBasePan = theBasePan;
	PushToVoice();
}

void PspSoundInstance::AdjustPitch(double theNumSteps)
{
	mPitchRatio += theNumSteps * 0.05;
	if (mPitchRatio < 0.25) mPitchRatio = 0.25;
	if (mPitchRatio > 4.0) mPitchRatio = 4.0;
	if (mVoice >= 0)
	{
		const PspSampleInternal& aSample = sSamples[mSfxID];
		sVoices[mVoice].mStep = (unsigned int)(PspStepForRate(aSample.mRate) * mPitchRatio);
	}
}

void PspSoundInstance::SetVolume(double theVolume)
{
	mVolume = theVolume;
	PushToVoice();
}

void PspSoundInstance::SetPan(int thePosition)
{
	mPan = thePosition;
	PushToVoice();
}

bool PspSoundInstance::Play(bool looping, bool autoRelease)
{
	Stop();
	mAutoRelease = autoRelease;

	EnsureAudioStarted();
	if (!sAudioStarted)
		return false;

	if (mSfxID < 0 || mSfxID >= MAX_SOURCE_SOUNDS)
		return false;
	PspSampleInternal& aSample = sSamples[mSfxID];
	aSample.mLastUse = ++sUseCounter;
	if (aSample.mPCM == NULL || aSample.mNumSamples <= 0)
		return false;

	int aVoice = -1;
	for (int i = 0; i < MAX_CHANNELS; ++i)
	{
		if (!sVoices[i].mActive)
		{
			aVoice = i;
			break;
		}
	}
	if (aVoice < 0)
		return false; // all channels busy, like a hardware voice limit

	PspVoiceInternal& v = sVoices[aVoice];
	v.mData = aSample.mPCM;
	v.mNumSamples = aSample.mNumSamples;
	v.mPosInt = 0;
	v.mPosFrac = 0;
	v.mStep = (unsigned int)(PspStepForRate(aSample.mRate) * mPitchRatio);
	v.mLooping = looping ? 1 : 0;
	v.mVolL = 0;
	v.mVolR = 0;
	mVoice = aVoice;
	PushToVoice();
	v.mActive = 1; // set last: the mixer reads the fields above
	return true;
}

void PspSoundInstance::Stop()
{
	if (mVoice >= 0)
	{
		sVoices[mVoice].mActive = 0;
		mVoice = -1;
	}
}

bool PspSoundInstance::IsPlaying()
{
	if (mVoice < 0)
		return false;
	if (sVoices[mVoice].mActive)
		return true;
	mVoice = -1;
	return false;
}

bool PspSoundInstance::IsReleased()
{
	return mReleased;
}

double PspSoundInstance::GetVolume()
{
	return mVolume;
}

// ---------------------------------------------------------------------------
// Manager
// ---------------------------------------------------------------------------
PspSoundManager::PspSoundManager()
	: mInitialized(false), mMasterVolume(1.0)
{
	sMasterVol = PSP_VOL_SCALE;

	for (int i = 0; i < MAX_SOURCE_SOUNDS; ++i)
	{
		sBaseVolumes[i] = 1.0;
		sBasePans[i] = 0;
	}

	sLock = sceKernelCreateSema("pspAudioLock", 0, 1, 1, NULL);
	SexyLogForcePrintf("[PSP] audio: manager created, sema=%d\n", (int)sLock);

	memset(sVoices, 0, sizeof(sVoices));

	// sceAudio and the mixer thread come up on first Play/music (see
	// EnsureAudioStarted); doing them here crashed Init.
}

PspSoundManager::~PspSoundManager()
{
	sThreadRunning = 0;
	if (sThread >= 0)
	{
		SceUInt aTimeout = 500000; // 500 ms max para no colgar al salir
		if (sceKernelWaitThreadEnd(sThread, &aTimeout) < 0)
			sceKernelTerminateDeleteThread(sThread);
		else
			sceKernelDeleteThread(sThread);
		sThread = -1;
	}
	if (sChannel >= 0)
	{
		sceAudioChRelease(sChannel);
		sChannel = -1;
	}
	ReleaseSounds();
	PspSoundShutdownHardware();
	if (sLock >= 0)
	{
		sceKernelDeleteSema(sLock);
		sLock = -1;
	}
	sAudioStarted = 0;
}

void PspSoundManager::Lock() { AudioLock(); }
void PspSoundManager::Unlock() { AudioUnlock(); }

void PspSoundManager::ReapDeadInstances()
{
	std::list<PspSoundInstance*>::iterator anItr = mInstances.begin();
	while (anItr != mInstances.end())
	{
		PspSoundInstance* anInstance = *anItr;
		if (anInstance->mAutoRelease && !anInstance->VoiceAlive())
			anInstance->mReleased = true;

		if (anInstance->mReleased)
		{
			delete anInstance;
			anItr = mInstances.erase(anItr);
		}
		else
			++anItr;
	}
}

bool PspSoundManager::Initialized()
{
	// Claim readiness so the engine still loads and routes sounds; the actual
	// audio bring-up happens on first use and degrades to silence if it fails.
	return true;
}

// The resources name sounds without an extension ("sounds/buttonclick") while
// the pak holds .ogg, so probe like the PS2 backend does.
static bool PspDecodeSoundFile(const std::string& theBaseName, PspSampleInternal& theOut)
{
	static const char* kFormats[] = { ".ogg", ".wav" };
	for (int f = 0; f < 2; f++)
	{
		std::string aFilename = theBaseName + kFormats[f];
		PFILE* aFile = p_fopen(aFilename.c_str(), "rb");
		if (aFile == NULL)
			continue;

		p_fseek(aFile, 0, SEEK_END);
		int aSize = p_ftell(aFile);
		p_fseek(aFile, 0, SEEK_SET);
		if (aSize <= 0)
		{
			p_fclose(aFile);
			continue;
		}

		unsigned char* aData = (unsigned char*)malloc(aSize);
		if (aData == NULL)
		{
			p_fclose(aFile);
			continue;
		}
		int aRead = (int)p_fread(aData, 1, aSize, aFile);
		p_fclose(aFile);
		if (aRead != aSize)
		{
			free(aData);
			continue;
		}

		bool aOk = DecodeSample(aData, aSize, theOut);
		free(aData);
		if (aOk)
			return true;
	}
	return false;
}

bool PspSoundManager::LoadSound(unsigned int theSfxID, const std::string& theFilename)
{
	if (theSfxID >= MAX_SOURCE_SOUNDS)
		return false;

	// Only remember the name; the PCM is decoded on the first play. Decoding all
	// ~160 sounds up front (about a second of 22 kHz mono each) does not fit this
	// heap, and the pak is a Memory Stick read away when a sound first fires.
	ReleaseSound(theSfxID);
	sFileNames[theSfxID] = theFilename;
	return true;
}

// Drops least-recently-used decoded samples until the PCM cache is back under
// the cap. Samples a voice is currently reading are never chosen. Eviction is
// transparent: the file name is kept, so the next Play re-decodes it.
static void PspPcmCacheTrim()
{
	const size_t aCacheLimit = PspPcmCacheLimit();
	while (sPcmBytes > aCacheLimit)
	{
		int aVictim = -1;
		unsigned int aOldest = 0xFFFFFFFFu;
		for (int i = 0; i < MAX_SOURCE_SOUNDS; ++i)
		{
			if (sSamples[i].mPCM == NULL)
				continue;
			bool aInUse = false;
			for (int v = 0; v < MAX_CHANNELS; ++v)
			{
				if (sVoices[v].mActive && sVoices[v].mData == sSamples[i].mPCM)
				{
					aInUse = true;
					break;
				}
			}
			if (aInUse)
				continue;
			if (sSamples[i].mLastUse < aOldest)
			{
				aOldest = sSamples[i].mLastUse;
				aVictim = i;
			}
		}
		if (aVictim < 0)
			return;

		sPcmBytes -= (size_t)sSamples[aVictim].mNumSamples * sizeof(short);
		free(sSamples[aVictim].mPCM);
		sSamples[aVictim].mPCM = NULL;
		sSamples[aVictim].mNumSamples = 0;
		++sPcmEvictions;
	}
}

bool PspSoundManager::EnsureSampleLoaded(unsigned int theSfxID)
{
	if (theSfxID >= MAX_SOURCE_SOUNDS)
		return false;
	if (sSamples[theSfxID].mPCM != NULL)
		return true;
	if (sFileNames[theSfxID].empty())
		return false;

	const uint32_t aStartUs = sceKernelGetSystemTimeLow();
	bool aOk = PspDecodeSoundFile(sFileNames[theSfxID], sSamples[theSfxID]);
	const int aMs = (int)((sceKernelGetSystemTimeLow() - aStartUs) / 1000);
	if (aOk)
	{
		sPcmBytes += (size_t)sSamples[theSfxID].mNumSamples * sizeof(short);
		sSamples[theSfxID].mLastUse = ++sUseCounter;
#if PSP_TRACE_VERBOSE
		SexyLogForcePrintf("[PSP] audio: loaded '%s' (%d samples @%dHz, %dms)\n",
			sFileNames[theSfxID].c_str(), sSamples[theSfxID].mNumSamples,
			sSamples[theSfxID].mRate, aMs);
#else
		(void)aMs;
#endif
		PspPcmCacheTrim();
		return true;
	}

	// Missing or undecodable: stay silent for this id and never retry it.
	SexyLogForcePrintf("[PSP] audio: load FAILED '%s' (%dms)\n", sFileNames[theSfxID].c_str(), aMs);
	sFileNames[theSfxID].clear();
	return false;
}

int PspSoundManager::LoadSound(const std::string& theFilename)
{
	int anID = GetFreeSoundId();
	if (anID < 0)
		return -1;
	if (!LoadSound((unsigned int)anID, theFilename))
		return -1;
	return anID;
}

void PspSoundManager::ReleaseSound(unsigned int theSfxID)
{
	if (theSfxID >= MAX_SOURCE_SOUNDS)
		return;

	// Stop any voice still reading this sample before freeing its PCM.
	for (std::list<PspSoundInstance*>::iterator anItr = mInstances.begin(); anItr != mInstances.end(); ++anItr)
	{
		if ((*anItr)->mSfxID == (int)theSfxID)
			(*anItr)->Stop();
	}
	bool aStoppedVoice = false;
	for (int i = 0; i < MAX_CHANNELS; ++i)
	{
		if (sVoices[i].mActive && sVoices[i].mData == sSamples[theSfxID].mPCM)
		{
			sVoices[i].mActive = 0;
			aStoppedVoice = true;
		}
	}
	if (aStoppedVoice && sThreadRunning)
		sceKernelDelayThread(30000);

	if (sSamples[theSfxID].mPCM)
	{
		sPcmBytes -= (size_t)sSamples[theSfxID].mNumSamples * sizeof(short);
		free(sSamples[theSfxID].mPCM);
	}
	sSamples[theSfxID].mPCM = NULL;
	sSamples[theSfxID].mNumSamples = 0;
	sFileNames[theSfxID].clear();
}

void PspSoundManager::SetVolume(double theVolume)
{
	SetMasterVolume(theVolume);
}

bool PspSoundManager::SetBaseVolume(unsigned int theSfxID, double theBaseVolume)
{
	if (theSfxID >= MAX_SOURCE_SOUNDS)
		return false;
	sBaseVolumes[theSfxID] = theBaseVolume;
	for (std::list<PspSoundInstance*>::iterator anItr = mInstances.begin(); anItr != mInstances.end(); ++anItr)
	{
		if ((*anItr)->mSfxID == (int)theSfxID)
			(*anItr)->SetBaseVolume(theBaseVolume);
	}
	return true;
}

bool PspSoundManager::SetBasePan(unsigned int theSfxID, int theBasePan)
{
	if (theSfxID >= MAX_SOURCE_SOUNDS)
		return false;
	sBasePans[theSfxID] = theBasePan;
	for (std::list<PspSoundInstance*>::iterator anItr = mInstances.begin(); anItr != mInstances.end(); ++anItr)
	{
		if ((*anItr)->mSfxID == (int)theSfxID)
			(*anItr)->SetBasePan(theBasePan);
	}
	return true;
}

SoundInstance* PspSoundManager::GetSoundInstance(unsigned int theSfxID)
{
	if (theSfxID >= MAX_SOURCE_SOUNDS || !EnsureSampleLoaded(theSfxID))
		return NULL;

	PspSoundInstance* anInstance = new PspSoundInstance(this, (int)theSfxID);
	anInstance->SetBaseVolume(sBaseVolumes[theSfxID]);
	anInstance->SetBasePan(sBasePans[theSfxID]);
	mInstances.push_back(anInstance);
	return anInstance;
}

void PspSoundManager::ReleaseSounds()
{
	StopAllSounds();
	for (int i = 0; i < MAX_SOURCE_SOUNDS; ++i)
	{
		if (sSamples[i].mPCM)
			free(sSamples[i].mPCM);
		sSamples[i].mPCM = NULL;
		sSamples[i].mNumSamples = 0;
		sFileNames[i].clear();
	}
	sPcmBytes = 0;
	PspMusicStop();
}

void PspSoundManager::ReleaseChannels()
{
	StopAllSounds();
}

double PspSoundManager::GetMasterVolume()
{
	return mMasterVolume;
}

void PspSoundManager::SetMasterVolume(double theVolume)
{
	mMasterVolume = theVolume;
	sMasterVol = (int)(PSP_VOL_SCALE * (theVolume < 0 ? 0 : (theVolume > 1 ? 1 : theVolume)));
}

void PspSoundManager::Flush()
{
	ReapDeadInstances();
}

void PspSoundManager::SetCooperativeWindow(HWND theHWnd)
{
	(void)theHWnd;
}

void PspSoundManager::StopAllSounds()
{
	for (int i = 0; i < MAX_CHANNELS; ++i)
		sVoices[i].mActive = 0;
	for (std::list<PspSoundInstance*>::iterator anItr = mInstances.begin(); anItr != mInstances.end(); ++anItr)
		(*anItr)->mVoice = -1;
}

int PspSoundManager::GetFreeSoundId()
{
	for (int i = 0; i < MAX_SOURCE_SOUNDS; ++i)
	{
		if (sFileNames[i].empty() && sSamples[i].mPCM == NULL)
			return i;
	}
	return -1;
}

int PspSoundManager::GetNumSounds()
{
	int aCount = 0;
	for (int i = 0; i < MAX_SOURCE_SOUNDS; ++i)
	{
		if (!sFileNames[i].empty())
			++aCount;
	}
	return aCount;
}

void PspSoundManager::PurgeSounds()
{
	// Called at the board transition. Hand the level's decoded samples back so
	// the menu's own (large) images have room to decode; they are re-decoded at
	// the next level's intro through PreloadSound. This heap runs within a few
	// hundred KB of the wall, and holding ~1.5 MB of level SFX into the menu was
	// enough to make a big background fail to decode and draw black.
	StopAllSounds();

	// The mixer reads a voice's PCM without the audio lock, so let it notice the
	// stopped voices before their buffers go away (one 1024-frame chunk ~23ms).
	sceKernelDelayThread(40000);

	for (int i = 0; i < MAX_SOURCE_SOUNDS; ++i)
	{
		if (sSamples[i].mPCM != NULL)
		{
			free(sSamples[i].mPCM);
			sSamples[i].mPCM = NULL;
			sSamples[i].mNumSamples = 0;
		}
	}
	sPcmBytes = 0;
}

void PspSoundManager::PreloadSound(unsigned int theSfxID)
{
	// Decode ahead of time, e.g. during the level-intro pan (CutScene::PreloadResources),
	// instead of on the first mid-gameplay play.
	EnsureSampleLoaded(theSfxID);
}

// ---------------------------------------------------------------------------
// Music
// ---------------------------------------------------------------------------
bool PspMusicPlay(void* theOggData, int theSize, bool theLoop)
{
	PspMusicStop();
	SexyLogForcePrintf("[PSP] audio: music play size=%d loop=%d\n", theSize, theLoop ? 1 : 0);

	EnsureAudioStarted();
	if (!sAudioStarted)
	{
		free(theOggData);
		return false;
	}

	if (theOggData == NULL || theSize <= 0)
		return false;

	const unsigned char* aBytes = (const unsigned char*)theOggData;
	const bool aIsOgg = (theSize >= 4 && memcmp(aBytes, "OggS", 4) == 0);

	// Hardware Media Engine MP3 path (offloads music decoding off Allegrex CPU)
	if (!aIsOgg && EnsureMp3CodecLoaded())
	{
		int aStart = FindMp3StreamStart(aBytes, theSize);
		SceMp3InitArg aArg;
		memset(&aArg, 0, sizeof(aArg));
		aArg.mp3StreamStart = aStart;
		aArg.mp3StreamEnd = theSize;
		aArg.mp3Buf = sMp3InBuf;
		aArg.mp3BufSize = sizeof(sMp3InBuf);
		aArg.pcmBuf = sMp3PcmBuf;
		aArg.pcmBufSize = sizeof(sMp3PcmBuf);

		SceInt32 aHandle = sceMp3ReserveMp3Handle(&aArg);
		if (aHandle >= 0)
		{
			AudioLock();
			sMusData = (unsigned char*)theOggData;
			sMusDataSize = theSize;
			sMp3Handle = aHandle;
			sMusIsMp3 = true;

			Mp3FeedStream();
			if (sceMp3Init(aHandle) >= 0)
			{
				sceMp3SetLoopNum(aHandle, theLoop ? -1 : 0);
				int aRate = sceMp3GetSamplingRate(aHandle);
				int aCh = sceMp3GetMp3ChannelNum(aHandle);
				if (aRate <= 0) aRate = PSP_OUT_RATE;
				sMusChannels = (aCh >= 2) ? 2 : 1;
				sMusStep = PspStepForRate(aRate);
				sMusRing = NULL;
				sMusRingFrames = 0;
				sMusPosInt = 0;
				sMusPosFrac = 0;
				sMusLoop = theLoop ? 1 : 0;
				sMusVol = PSP_VOL_SCALE;
				sMusPaused = 0;
				sMusPlaying = 1;
				AudioUnlock();
				SexyLogForcePrintf("[PSP] audio: ME MP3 opened %dHz ch=%d\n", aRate, sMusChannels);
				return true;
			}
			sceMp3ReleaseMp3Handle(aHandle);
			sMp3Handle = -1;
			sMusIsMp3 = false;
			sMusData = NULL;
			sMusDataSize = 0;
			AudioUnlock();
		}
		free(theOggData);
		return false;
	}

	int anError = 0;
	stb_vorbis* aVorbis = stb_vorbis_open_memory(aBytes, theSize, &anError, NULL);
	if (aVorbis == NULL)
	{
		free(theOggData);
		return false;
	}

	const stb_vorbis_info anInfo = stb_vorbis_get_info(aVorbis);
	SexyLogForcePrintf("[PSP] audio: music opened %dHz ch=%d\n",
		(int)anInfo.sample_rate, (int)anInfo.channels);

	AudioLock();
	sMusVorbis = aVorbis;
	sMusData = (unsigned char*)theOggData;
	sMusDataSize = theSize;
	sMusIsMp3 = false;
	sMusChannels = (anInfo.channels >= 2) ? 2 : 1;
	sMusStep = PspStepForRate((int)anInfo.sample_rate);
	sMusRing = (short*)malloc(sizeof(short) * PSP_MUS_BUF * sMusChannels);
	sMusPosInt = 0;
	sMusPosFrac = 0;
	sMusRingFrames = 0;
	sMusLoop = theLoop ? 1 : 0;
	sMusVol = PSP_VOL_SCALE;
	sMusPaused = 0;
	if (sMusRing == NULL)
	{
		stb_vorbis_close(sMusVorbis);
		sMusVorbis = NULL;
		free(sMusData);
		sMusData = NULL;
		sMusDataSize = 0;
		AudioUnlock();
		return false;
	}
	sMusPlaying = 1;
	AudioUnlock();
	return true;
}

bool PspMusicPlayMp3File(FILE* theFile, int theSize, bool theLoop, const char* theFilePath)
{
	PspMusicStop();
	SexyLogForcePrintf("[PSP] audio: music stream file size=%d loop=%d\n", theSize, theLoop ? 1 : 0);

	EnsureAudioStarted();
	if (!sAudioStarted || theFile == NULL || theSize <= 0 || !EnsureMp3CodecLoaded())
	{
		if (theFile) fclose(theFile);
		return false;
	}

	unsigned char aHdr[10];
	int aStart = 0;
	fseek(theFile, 0, SEEK_SET);
	if (fread(aHdr, 1, sizeof(aHdr), theFile) == sizeof(aHdr))
		aStart = FindMp3StreamStart(aHdr, theSize);

	SceMp3InitArg aArg;
	memset(&aArg, 0, sizeof(aArg));
	aArg.mp3StreamStart = aStart;
	aArg.mp3StreamEnd = theSize;
	aArg.mp3Buf = sMp3InBuf;
	aArg.mp3BufSize = sizeof(sMp3InBuf);
	aArg.pcmBuf = sMp3PcmBuf;
	aArg.pcmBufSize = sizeof(sMp3PcmBuf);

	SceInt32 aHandle = sceMp3ReserveMp3Handle(&aArg);
	if (aHandle >= 0)
	{
		AudioLock();
		sMusFile = theFile;
		sMusFilePos = -1;
		if (theFilePath != NULL && theFilePath[0] != '\0')
			snprintf(sMusFilePath, sizeof(sMusFilePath), "%s", theFilePath);
		else
			sMusFilePath[0] = '\0';
		sMusData = NULL;
		sMusDataSize = theSize;
		sMp3Handle = aHandle;
		sMusIsMp3 = true;

		Mp3FeedStream();
		if (sceMp3Init(aHandle) >= 0)
		{
			sceMp3SetLoopNum(aHandle, theLoop ? -1 : 0);
			int aRate = sceMp3GetSamplingRate(aHandle);
			int aCh = sceMp3GetMp3ChannelNum(aHandle);
			if (aRate <= 0) aRate = PSP_OUT_RATE;
			sMusChannels = (aCh >= 2) ? 2 : 1;
			sMusStep = PspStepForRate(aRate);
			sMusRing = NULL;
			sMusRingFrames = 0;
			sMusPosInt = 0;
			sMusPosFrac = 0;
			sMusLoop = theLoop ? 1 : 0;
			sMusVol = PSP_VOL_SCALE;
			sMusPaused = 0;
			sMusPlaying = 1;
			AudioUnlock();
			SexyLogForcePrintf("[PSP] audio: ME MP3 streaming %dHz ch=%d\n", aRate, sMusChannels);
			return true;
		}
		sceMp3ReleaseMp3Handle(aHandle);
		sMp3Handle = -1;
		sMusIsMp3 = false;
		sMusFile = NULL;
		sMusFilePos = -1;
		sMusDataSize = 0;
		AudioUnlock();
	}
	fclose(theFile);
	return false;
}

void PspMusicStop()
{
	AudioLock();
	sMusPlaying = 0;
	if (sMusIsMp3)
	{
		if (sMp3Handle >= 0)
		{
			sceMp3ReleaseMp3Handle(sMp3Handle);
			sMp3Handle = -1;
		}
		sMusIsMp3 = false;
		sMusRing = NULL; // pointed into sMp3PcmBuf
	}
	else if (sMusRing)
	{
		free(sMusRing);
		sMusRing = NULL;
	}
	if (sMusVorbis)
	{
		stb_vorbis_close(sMusVorbis);
		sMusVorbis = NULL;
	}
	if (sMusFile)
	{
		fclose(sMusFile);
		sMusFile = NULL;
	}
	sMusFilePos = -1;
	sMusFilePath[0] = '\0';
	if (sMusData)
	{
		free(sMusData);
		sMusData = NULL;
	}
	sMusDataSize = 0;
	sMusRingFrames = 0;
	sMusPosInt = 0;
	sMusPosFrac = 0;
	AudioUnlock();
}

void PspAudioOnSuspend()
{
	sAudioSuspended = 1;
}

void PspAudioOnResume()
{
	AudioLock();
	if (sMusIsMp3 && sMusFile != NULL && sMusFilePath[0] != '\0')
	{
		// Tras suspension/Sleep en PSP real, los FILE* de ms0: quedan invalidos.
		// Reabrimos el MP3 y reseteamos la posicion del decodificador ME.
		fclose(sMusFile);
		sMusFile = NULL;
		sMusFilePos = -1;

		FILE* aReopened = fopen(sMusFilePath, "rb");
		if (aReopened != NULL)
		{
			sMusFile = aReopened;
			bool aOk = false;
			if (sMp3Handle >= 0 && sceMp3ResetPlayPosition(sMp3Handle) >= 0)
			{
				Mp3FeedStream();
				aOk = true;
			}
			if (!aOk)
			{
				// Si el Media Engine perdio estado durante Sleep, re-inicializar handle.
				if (sMp3Handle >= 0)
				{
					sceMp3ReleaseMp3Handle(sMp3Handle);
					sMp3Handle = -1;
				}
				unsigned char aHdr[10];
				int aStart = 0;
				fseek(sMusFile, 0, SEEK_SET);
				if (fread(aHdr, 1, sizeof(aHdr), sMusFile) == sizeof(aHdr))
					aStart = FindMp3StreamStart(aHdr, sMusDataSize);
				sMusFilePos = -1;
				SceMp3InitArg aArg;
				memset(&aArg, 0, sizeof(aArg));
				aArg.mp3StreamStart = aStart;
				aArg.mp3StreamEnd = sMusDataSize;
				aArg.mp3Buf = sMp3InBuf;
				aArg.mp3BufSize = sizeof(sMp3InBuf);
				aArg.pcmBuf = sMp3PcmBuf;
				aArg.pcmBufSize = sizeof(sMp3PcmBuf);
				SceInt32 aHandle = sceMp3ReserveMp3Handle(&aArg);
				if (aHandle >= 0)
				{
					sMp3Handle = aHandle;
					Mp3FeedStream();
					if (sceMp3Init(aHandle) >= 0)
					{
						sceMp3SetLoopNum(aHandle, sMusLoop ? -1 : 0);
						aOk = true;
					}
					else
					{
						sceMp3ReleaseMp3Handle(aHandle);
						sMp3Handle = -1;
					}
				}
			}
			if (!aOk)
			{
				sMusPlaying = 0;
				sMusIsMp3 = false;
				sMusRing = NULL;
			}
			sMusRingFrames = 0;
			sMusPosInt = 0;
			sMusPosFrac = 0;
		}
		else
		{
			// Si la Memory Stick no pudo reabrir el archivo, detener sin colgar.
			sMusPlaying = 0;
			if (sMp3Handle >= 0)
			{
				sceMp3ReleaseMp3Handle(sMp3Handle);
				sMp3Handle = -1;
			}
			sMusIsMp3 = false;
			sMusRing = NULL;
			sMusRingFrames = 0;
		}
	}
	AudioUnlock();
	sAudioSuspended = 0;
}

void PspSoundShutdownHardware()
{
	PspMusicStop();
	if (sMp3CodecReady)
	{
		sceMp3TermResource();
		sMp3CodecReady = false;
	}
	if (sMp3CodecInitAttempted)
	{
		sceUtilityUnloadModule(PSP_MODULE_AV_MP3);
		sceUtilityUnloadModule(PSP_MODULE_AV_AVCODEC);
		sMp3CodecInitAttempted = false;
	}
}

void PspMusicSetPaused(bool thePaused)
{
	sMusPaused = thePaused ? 1 : 0;
}

bool PspMusicIsPlaying()
{
	return sMusPlaying != 0;
}

void PspMusicSetVolume(double theVolume)
{
	if (theVolume < 0.0) theVolume = 0.0;
	if (theVolume > 1.0) theVolume = 1.0;
	sMusVol = (int)(PSP_VOL_SCALE * theVolume);
}

void PspMusicSetMasterVolume(double theVolume)
{
	if (theVolume < 0.0) theVolume = 0.0;
	if (theVolume > 1.0) theVolume = 1.0;
	sMasterVol = (int)(PSP_VOL_SCALE * theVolume);
}

unsigned int PspSoundPcmBytes()
{
	return (unsigned int)sPcmBytes;
}

unsigned int PspSoundPcmEvictions()
{
	return sPcmEvictions;
}

}

#endif // PSP_PLATFORM
