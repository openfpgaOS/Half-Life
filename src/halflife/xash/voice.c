/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Pocket has no microphone or network voice backend. */
#include "voice.h"
voice_state_t voice;
CVAR_DEFINE_AUTO(voice_loopback, "0", FCVAR_READ_ONLY, "Voice capture is unavailable on Pocket");
static CVAR_DEFINE_AUTO(voice_enable, "0", FCVAR_READ_ONLY, "Voice capture is unavailable on Pocket");
void Voice_RegisterCvars(void)
{
    Cvar_RegisterVariable(&voice_enable); Cvar_RegisterVariable(&voice_loopback);
    extern void HLP_StorageRegisterCvars(void); HLP_StorageRegisterCvars(); /* storage.c: sv_pocket_savechunk */
}
qboolean Voice_Init(const char *codec, int quality, qboolean preinit)
{ (void)codec; (void)quality; (void)preinit; return false; }
void CL_AddVoiceToDatagram(void) {}
void Voice_Idle(double dt) { (void)dt; }
qboolean Voice_IsRecording(void) { return false; }
void Voice_RecordStop(void) {}
void Voice_RecordStart(void) {}
void Voice_Disconnect(void) {}
void Voice_AddIncomingData(int entity, const byte *data, uint size, uint frames)
{ (void)entity; (void)data; (void)size; (void)frames; }
void Voice_StopChannel(int entity) { (void)entity; }
void Voice_LoopbackAck(void) {}
voice_audio_info_t Voice_GetAudioInfo(void) { voice_audio_info_t info = {0}; return info; }
qboolean VoiceCapture_Init(void) { return false; }
void VoiceCapture_Shutdown(void) {}
qboolean VoiceCapture_Activate(qboolean active) { (void)active; return false; }
qboolean VoiceCapture_Lock(qboolean lock) { (void)lock; return false; }
