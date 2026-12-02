#pragma once

#include "lib/delivery/HttpRelayTransport.h"
#include "lib/delivery/RelayMailboxClient.h"

#include <memory>
#include <string>
#include "common/PbrCompat.h"

namespace pbr {

/** The relay's mailbox calls over HTTPS: a RelayMailboxClient on an HttpRelayTransport. */
class HttpRelayClient : public RelayMailboxClient {
public:
  /** `public_only`: as HttpRelayTransport's. */
  explicit HttpRelayClient(std::string base_url, bool public_only = false)
      : RelayMailboxClient(std::make_shared<HttpRelayTransport>(std::move(base_url), public_only)) {}
};

} // namespace pbr
