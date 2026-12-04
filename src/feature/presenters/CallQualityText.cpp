#include "feature/presenters/CallQualityText.h"

namespace pbr {

const char* CallPathQualityLabelKey(LivePathQuality q) {
  switch (q) {
    case LivePathQuality::Excellent:
    case LivePathQuality::Good:
      return "";
    case LivePathQuality::Fair:
      return "call.quality.fair";
    case LivePathQuality::Poor:
      return "call.quality.poor";
    case LivePathQuality::Reconnecting:
      return "call.status.reconnecting";
    case LivePathQuality::NoAudio:
      return "call.quality.no_audio";
    case LivePathQuality::NoMic:
      return ""; // the network is fine; the status line and the pill say the microphone is not open
  }
  return "";
}

const char* CallPathQualityDetailsLabelKey(LivePathQuality q) {
  switch (q) {
    case LivePathQuality::Excellent:
      return "call.quality.excellent";
    case LivePathQuality::Good:
      return "call.quality.good";
    case LivePathQuality::Fair:
      return "call.quality.fair";
    case LivePathQuality::Poor:
      return "call.quality.poor";
    case LivePathQuality::Reconnecting:
      return "call.status.reconnecting";
    case LivePathQuality::NoAudio:
      return "call.quality.no_audio";
    case LivePathQuality::NoMic:
      return "call.quality.no_mic";
  }
  return "call.quality.good";
}

const char* CallAudioAsymmetryHintKey(LiveAudioAsymmetry a) {
  switch (a) {
    case LiveAudioAsymmetry::None:
      return "";
    case LiveAudioAsymmetry::SendingOnly:
      return "call.quality.hint.connecting_voice"; // voice wording; callers pick the video one
    case LiveAudioAsymmetry::ReceivingOnly:
      return "call.quality.hint.receiving_only";
  }
  return "";
}

} // namespace pbr
