#pragma once

#include "common/thread/ILiveSessionConversation.h"

#include <functional>
#include <optional>
#include <set>
#include <string>
#include "common/PbrCompat.h"

namespace pbr {

/**
 * A live session's conversation for tests, in place of the catalog and the rosters: the pair's thread is "dm:" + the
 * peer; a group's thread, its members and its standings are what the test answers.
 */
class FakeLiveSessionConversation final : public ILiveSessionConversation {
public:
  /** A group's thread here; unset or none: none. */
  std::function<std::optional<std::string>(const std::string& group_id)> group_thread;
  /** Who is in a group now; unset: no roster held. */
  std::function<std::optional<std::set<std::string>>(const std::string& group_id)> group_members;
  /**
   * Where an account stands in a group's session; unset: anyone stands as a member who may do everything (an owner's
   * standing), so nobody is a guest — for tests about something else.
   */
  std::function<std::optional<SessionGroupStanding>(const std::string& group_id, const std::string& account)> standing;

  Roe<std::optional<std::string>> ThreadFor(const std::string& peer,
                                            const std::optional<std::string>& group_id) override;
  std::optional<std::set<std::string>> GroupMembers(const std::string& group_id) const override;
  std::optional<SessionGroupStanding> StandingIn(const std::string& group_id,
                                                 const std::string& account) const override;
};

} // namespace pbr
