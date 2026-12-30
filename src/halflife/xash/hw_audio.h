/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_HW_AUDIO_H
#define HLP_HW_AUDIO_H
/* Include after sound.h. All entry points run on the game thread. */
void HLP_HWAudioInit(void);
void HLP_HWAudioShutdown(void);
void HLP_HWAudioUpdate(void);
void HLP_HWAudioStop(channel_t *channel);
void HLP_HWAudioSetSound(channel_t *ch, sfx_t *sfx);
/* A sound has started or changed since the last S_UpdateChannels (tools/unused_work_overlay.py). */
extern int hlp_sound_news;
int HLP_HWAudioNext(int start);
void HLP_HWAudioReset(void);
void HLP_HWAudioForget(const wavdata_t *wave);
void HLP_HWAudioReclaim(void);
int HLP_HWAudioPins(const wavdata_t *wave);
void HLP_HWAudioActivate(qboolean active);
int HLP_HWAudioOwns(const channel_t *channel);
int HLP_HWAudioDry(void);
int HLP_HWAudioStreamSilent(void);
int HLP_HWAudioSilentChannels(void);
void HLP_AudioClearSilence(int begin,int end);
void HLP_AudioMarkMixed(void);
void HLP_HWAudioStats(unsigned *voices, unsigned *software);
#endif
