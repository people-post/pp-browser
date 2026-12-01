#pragma once

#include "feature/conversation/IGroupMembershipMessaging.h"
#include "feature/conversations/MeshDeliveryOrchestrator.h"

#include "common/PbrCompat.h"

namespace pbr {

/**
 * The conversation's membership workflows reach messaging's sends and inbox through this (CR029 move 3, step 3b):
 * each call goes to the delivery orchestrator as it did. The hub makes one with each orchestrator and drops it with
 * the workflows, before the orchestrator goes.
 */
class HubGroupMembershipMessaging final : public IGroupMembershipMessaging {
public:
  explicit HubGroupMembershipMessaging(MeshDeliveryOrchestrator& mesh) : mesh_(mesh) {}

  Roe<ThreadMessage> SendUserMessage(const std::string& thread_id, const std::string& text,
                                     const SendRelayOptions& options) override {
    return mesh_.SendUserMessage(thread_id, text, options);
  }
  Roe<void> SendControl(const std::string& peer_identity, const ThreadMessage& control, const bool urgent,
                        const bool with_card) override {
    return mesh_.SendControl(peer_identity, control, urgent, with_card);
  }
  void SendControlToMany(std::vector<ControlSend> sends, ControlSendsDone done, const WorkerLane lane) override {
    mesh_.SendControlToMany(std::move(sends), std::move(done), lane);
  }
  Roe<void> NotifyOwnDevices(const ThreadMessage& control) override { return mesh_.NotifyOwnDevices(control); }
  OwnCards& OwnAccountCards() override { return mesh_.OwnAccountCards(); }
  GroupCardLookup GroupChangeCards() override { return mesh_.GroupChangeCards(); }
  void SurfaceGroupDissolved(const std::string& thread_id) override { mesh_.SurfaceGroupDissolved(thread_id); }

private:
  MeshDeliveryOrchestrator& mesh_;
};

} // namespace pbr
