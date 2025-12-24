// Emacs style mode select   -*- C++ -*-
//-----------------------------------------------------------------------------
//
// SRB2 Dreamcast (KallistiOS) AICA ADPCM backend
//
// This file is intended to replace the SDL/software-mixer i_sound.c when
// targeting _arch_dreamcast. It implements sound effects playback via the
// KOS AICA SFX API (Yamaha ADPCM .wav files) and leaves MIDI/CD backends as
// no-ops.
//
// Notes:
// - SFX are loaded on-demand from: <prefix>/sfx/<sfxname>.wav
// - The prefix is "/pc" for dcload (BBA) runs and "/cd" for CDI.
//   (We use the same probe as the Dreamcast music streaming code in s_sound.c.)
// - Digital music streaming is handled in s_sound.c for Dreamcast; this file
//   only provides stubs for the generic I_* music APIs.
//
//-----------------------------------------------------------------------------

#include "../i_sound.h"

#include "../doomdef.h"
#include "../m_argv.h"

#ifdef _arch_dreamcast
#include <dc/sound/sound.h>
#include <dc/sound/sfxmgr.h>
#include <kos/fs.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#endif

// These are declared extern in various parts of SRB2.
UINT8 sound_started     = 0;
UINT8 music_started     = 0;
UINT8 midimusic_started = 0;
UINT8 digmusic_started  = 0;
//UINT8 cdaudio_started   = 0;

#ifdef _arch_dreamcast
// Defined elsewhere (e.g. d_main.c / doomstat.c).
extern boolean nosound;

// Implemented in sounds.c (added for Dreamcast ADPCM).
extern void S_ResetAdpcmState(void);

// Implemented in s_sound.c Dreamcast streaming block.
extern void DC_StopStream(void);

// Master volume for SFX in 0..255.
static int dc_sfx_master_vol255 = 255;

static int dc_clamp_int(int v, int lo, int hi) {
	if (v < lo) return lo;
	if (v > hi) return hi;
	return v;
}

// Keep this in sync with the probe in s_sound.c.
static const char *DC_StoragePrefix(void)
{
	static char prefix[4] = {0};

	if (prefix[0])
		return prefix;

	// If the core data file exists on /pc, assume dcload. Otherwise assume /cd.
	int fd = fs_open("/pc/srb2.srb", O_RDONLY);
	if (fd >= 0)
	{
		fs_close(fd);
		strcpy(prefix, "/pc");
	}
	else
	{
		strcpy(prefix, "/cd");
	}

	return prefix;
}

static void dc_build_sfx_path(char *out, size_t out_sz, const char *sfxname)
{
	// Files are expected to be Yamaha ADPCM on Dreamcast.
	// Example: /pc/sfx/itemup.wav
	snprintf(out, out_sz, "%s/sfx/%s.wav", DC_StoragePrefix(), sfxname);
}

#endif // _arch_dreamcast

// --------------------------------------------------------------------------
// SFX load/unload
// --------------------------------------------------------------------------

void *I_GetSfx(sfxinfo_t *sfx)
{
#ifdef _arch_dreamcast
	if (!sfx || !sfx->name || !sfx->name[0])
		return NULL;

	// Already loaded into AICA RAM?
	if (sfx->sfx_handle != SFXHND_INVALID)
		return (void *)sfx; // unique non-NULL token for SRB2's cache logic

	// Resolve and load.
	char path[sizeof(sfx->adpcm_path)];
	dc_build_sfx_path(path, sizeof(path), sfx->name);

	sfxhnd_t h = snd_sfx_load(path);
	if (h == SFXHND_INVALID)
		return NULL;

	sfx->sfx_handle = h;
	sfx->adpcm = true;

	// Cache resolved path for debugging.
	strncpy(sfx->adpcm_path, path, sizeof(sfx->adpcm_path) - 1);
	sfx->adpcm_path[sizeof(sfx->adpcm_path) - 1] = '\0';

	// We don't use CPU-side sample data; keep length 0.
	sfx->length = 0;

	return (void *)sfx;
#else
	(void)sfx;
	return NULL;
#endif
}

void I_FreeSfx(sfxinfo_t *sfx)
{
#ifdef _arch_dreamcast
	if (!sfx)
		return;

	if (sfx->sfx_handle != SFXHND_INVALID)
	{
		snd_sfx_unload(sfx->sfx_handle);
		sfx->sfx_handle = SFXHND_INVALID;
	}

	sfx->adpcm = false;
	sfx->adpcm_path[0] = '\0';

	// Clear the cache token used by SRB2 to decide if it's loaded.
	sfx->data = NULL;
	sfx->length = 0;
#else
	(void)sfx;
#endif
}

// --------------------------------------------------------------------------
// Sound startup/shutdown
// --------------------------------------------------------------------------

void I_StartupSound(void)
{
#ifdef _arch_dreamcast
	if (sound_started)
		return;

	// Ensure Dreamcast runtime state is initialised (handles must start INVALID).
	S_ResetAdpcmState();

	if (M_CheckParm("-nosound"))
	{
		nosound = true;
		sound_started = 0;
		return;
	}

	// Bring up the AICA driver.
	snd_init();

	// Default to full volume.
	dc_sfx_master_vol255 = 255;

	sound_started = 1;
#else
	sound_started = 0;
#endif
}

void I_ShutdownSound(void)
{
#ifdef _arch_dreamcast
	if (!sound_started)
		return;

	// Stop digital music streaming if active.
	DC_StopStream();

	// Stop and unload all SFX from AICA RAM.
	snd_sfx_stop_all();
	snd_sfx_unload_all();

	// Shut down the sound driver.
	snd_shutdown();

	sound_started = 0;
#else
	sound_started = 0;
#endif
}

// --------------------------------------------------------------------------
// SFX playback
// --------------------------------------------------------------------------

INT32 I_StartSound(sfxenum_t id, INT32 vol, INT32 sep, INT32 pitch, INT32 priority)
{
#ifdef _arch_dreamcast
	(void)pitch;
	(void)priority;

	if (!sound_started || nosound)
		return -1;

	if ((INT32)id < 0)
		return -1;

	// Sound Effects Table
	sfxinfo_t *sfx = &S_sfx[id];

	// Load on-demand.
	if (!sfx->data)
		sfx->data = I_GetSfx(sfx);

	if (!sfx->data || sfx->sfx_handle == SFXHND_INVALID)
		return -1;

	// SRB2 typically passes vol in 0..127. KOS expects 0..255.
	int v = (int)vol;
	v = dc_clamp_int(v, 0, 255);
	if (v <= 127)
		v = (v * 255) / 127;

	// Apply master volume.
	v = (v * dc_sfx_master_vol255) / 255;

	// SRB2 sep is 0..255 (left..right)
	int pan = dc_clamp_int((int)sep, 0, 255);

	// Returns an AICA voice/channel id (INT32).
	return (INT32)snd_sfx_play(sfx->sfx_handle, v, pan);
#else
	(void)id; (void)vol; (void)sep; (void)pitch; (void)priority;
	return -1;
#endif
}

void I_StopSound(INT32 handle)
{
#ifdef _arch_dreamcast
	if (handle < 0)
		return;
	snd_sfx_stop((int)handle);
#else
	(void)handle;
#endif
}

INT32 I_SoundIsPlaying(INT32 handle)
{
#ifdef _arch_dreamcast
	if (handle < 0)
		return 0;
	return snd_is_playing((unsigned int)handle) ? 1 : 0;
#else
	(void)handle;
	return 0;
#endif
}

void I_UpdateSoundParams(INT32 handle, INT32 vol, INT32 sep, INT32 pitch)
{
#ifdef _arch_dreamcast
	// FIXME
	(void)handle;
	(void)vol;
	(void)sep;
	(void)pitch;
#else
	(void)handle; (void)vol; (void)sep; (void)pitch;
#endif
}

void I_SetSfxVolume(INT32 volume)
{
#ifdef _arch_dreamcast
	// SRB2 cvars often use 0..31. Some paths may pass 0..255.
	int v = (int)volume;
	if (v <= 31)
		v = (v * 255) / 31;

	dc_sfx_master_vol255 = dc_clamp_int(v, 0, 255);
#else
	(void)volume;
#endif
}

// --------------------------------------------------------------------------
// Music APIs (stubs; Dreamcast streaming is handled in s_sound.c)
// --------------------------------------------------------------------------

void I_InitMusic(void)              { music_started = 1; }
void I_ShutdownMusic(void)          { music_started = 0; }

void I_InitMIDIMusic(void)          { midimusic_started = 0; }
void I_ShutdownMIDIMusic(void)      { midimusic_started = 0; }

INT32 I_RegisterSong(void *data, size_t len) { (void)data; (void)len; return 0; }
void  I_UnRegisterSong(INT32 handle)         { (void)handle; }

boolean I_PlaySong(INT32 handle, INT32 looping)
{
	(void)handle;
	(void)looping;
	return false;
}

void I_StopSong(INT32 handle)       { (void)handle; }
void I_PauseSong(INT32 handle)      { (void)handle; }
void I_ResumeSong(INT32 handle)     { (void)handle; }
void I_SetMusicVolume(INT32 volume) { (void)volume; }
void I_SetMIDIMusicVolume(INT32 volume) { (void)volume; }

// Digital music (not used on Dreamcast; s_sound.c handles streaming).
void I_InitDigMusic(void)                     { digmusic_started = 1; }
void I_ShutdownDigMusic(void)                 { digmusic_started = 0; }
boolean I_StartDigSong(const char *n, INT32 l) { (void)n; (void)l; return false; }
void I_StopDigSong(void)                      { }
void I_SetDigMusicVolume(INT32 v)             { (void)v; }
boolean I_SetSongSpeed(float s)               { (void)s; return false; }