# `feature/calls/` — call session module

**Intent:** call **session** orchestration (ring / accept / topology / media bridge).

See [F004](../../../../projects/feature-layer-reorg/DECISIONS.md#f004--calls-home-nested-band-first-then-top-level)
and [F007](../../../../projects/feature-layer-reorg/DECISIONS.md#f007--vocabulary--end-state-feature-names).

Built as `pp_feature_calls`. Calls and conversations do not include each other: `feature/product`
(`CallsParticipant`) owns the `CallStack` and runs it as a `SessionParticipant` of the profile session (`ProductStack`), at the points the hub reports to it. Delivery goes
through `CallDeliveryPorts`, the conversation a call belongs to through the conversation's `ILiveSessionConversation`
(`CallStackDeps::conversation`); inbound control, its display and the live-call hints through the `call`
system-control family (`CallControlFamily.*`) bound in the hub's `SystemControlRegistry`.
