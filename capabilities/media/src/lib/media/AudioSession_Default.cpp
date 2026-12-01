#include "lib/media/AudioSession.h"

namespace pbr {
namespace AudioSession {

void ActivateForVoip() {}
void Deactivate() {}

void CancelPendingDeactivate() {}
void SetSystemManaged(bool /*managed*/) {}
void NotifySystemActivation(bool /*active*/) {}
void NotifyHostCallAudioFocus(int /*focus_change*/) {}
void NotifyHostResumed() {}

void ActivateForVoicePlayback() {}
void ActivateForVoiceRecording() {}
void ReleaseVoice() {}

bool SupportsSpeakerToggle() {
  return false;
}

bool IsSpeakerphoneOn() {
  return false;
}

std::string RouteStateForLog() {
  return {};
}

void SetSpeakerphoneOn(bool /*on*/) {}

void ForgetSpeakerChoice() {}

bool SpeakerToggleNeedsDeviceReopen() {
  return false;
}

void NotifyVoiceProcessingStarted(double /*sample_rate*/, int /*channels*/, int /*bypass*/, int /*agc*/) {}
bool MicNotOpenHintApplies() {
  return false;
}

void NoteToneStreamClosed(const char* /*holder*/, int64_t /*since_stop_ms*/) {}

int OpusEncoderComplexity() {
  return 8;
}

int CaptureOpenAttemptCount() {
  return 1;
}

int CaptureOpenRetryDelayMs(int /*attempt_index*/) {
  return 0;
}

int CaptureReopenSettleDelayMs() {
  return 0;
}

void ApplyCaptureAudioHints() {}
void ClearCaptureAudioHints() {}

} // namespace AudioSession
} // namespace pbr
