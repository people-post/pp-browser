#pragma once

#include "common/thread/ThreadRecordTypes.h"
#include "common/Value.h"

#include <string>

namespace pbr {

std::string ThreadKindToString(ThreadKind kind);
ThreadKind ThreadKindFromString(const std::string& value);

pp::common::Object ThreadToJson(const Thread& thread);
Thread ThreadFromJson(const pp::common::Object& json);

} // namespace pbr
