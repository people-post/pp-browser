#pragma once

#include "core/people/ContactTypes.h"
#include "common/chat/MessageRecordTypes.h"

namespace pbr {

DirectChatTarget DirectChatTargetFromContact(const Contact& contact, ThreadChannel channel);

} // namespace pbr
