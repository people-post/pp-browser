#include "lib/live/LiveErrorCode.h"

namespace pbr {

const char* LiveErrorCodeName(const LiveErrorCode code) {
  switch (code) {
    case LiveErrorCode::AwayTooLong:
      return "away_too_long";
    case LiveErrorCode::ShutOut:
      return "shut_out";
  }
  return "unknown";
}

} // namespace pbr
