// CallKit + PushKit: the phone's own call screen for incoming calls with the default PIN (P020; builds
// with PP_BROWSER_IOS_CALLKIT).
//
// A VoIP push (`type: call_wake`, sent by the relay for an urgent send to a phone that bound its
// VoIP token) puts "Incoming call" on the CallKit screen at once — iOS requires it for every VoIP
// push, whatever the app can do with it — and wakes the app to sync; the app then fills that call
// in with the first ring it finds (CallSystemUiBridge → ReportIncoming). A push too old to ring
// (its `sent_at`, P017) is reported and ended at once. Built with MRC: objects kept for the process
// are never released.

#include "foundation/platform/IosCallSystemUi.h"

#include "foundation/platform/CallKitDiagnostics.h"
#include "foundation/platform/CallPushAge.h"
#include "foundation/platform/CallSystemUi.h"
#include "core/base/Diag.h"
#include "core/types/IPushDeviceRegistrar.h"
#include "common/Logger.h"
#include "common/Utilities.h"
#include "core/runtime/BackgroundSyncScheduler.h"

#import <AVFoundation/AVFoundation.h>
#import <CallKit/CallKit.h>
#import <Foundation/Foundation.h>
#import <PushKit/PushKit.h>
#import <UIKit/UIKit.h>

#include <algorithm>
#include <chrono>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>

namespace pbr {
namespace {

/**
 * With the app unlocked, the push's call waits this long for its ring (counted from the push, or from the
 * unlock when that came later); answered, this long from the answer.
 */
constexpr double kPendingRingSec = 20;
constexpr double kPendingAnsweredSec = 45;
/**
 * Locked, no ring can be found (the invite is end-to-end encrypted): an unanswered call waits as long as
 * an invite lives, an answered one until the unlock. Never longer than kPendingMaxSec from the push.
 */
constexpr double kPendingLockedRingSec = 75;
constexpr double kPendingMaxSec = 180;

std::mutex g_voip_token_mu;
std::string g_voip_token;

NSString* ToNs(const std::string& s) {
  return [NSString stringWithUTF8String:s.c_str()];
}

std::string HexOf(NSData* data) {
  static const char* kHex = "0123456789abcdef";
  const auto* bytes = static_cast<const unsigned char*>(data.bytes);
  std::string hex;
  hex.reserve(data.length * 2);
  for (NSUInteger i = 0; i < data.length; ++i) {
    hex.push_back(kHex[(bytes[i] >> 4) & 0xF]);
    hex.push_back(kHex[bytes[i] & 0xF]);
  }
  return hex;
}

/** Words for the push's call before its caller is known (the bundle's Localizable.strings). */
NSString* UnknownCallerName() {
  return [[NSBundle mainBundle] localizedStringForKey:@"CALL_INCOMING_TITLE" value:@"Incoming call" table:nil];
}

void Note(const ShareWord what, const double wait_sec = -1) {
  DiagLine line("call.system");
  line.Add("what", what);
  if (wait_sec >= 0) {
    line.Add("ms", std::chrono::milliseconds(static_cast<int64_t>(wait_sec * 1000)));
  }
  line.Emit();
}

/** A push event; `age_ms` when the relay said when it sent the push (P017). */
void NotePush(const ShareWord what, const CallPushAge& age) {
  DiagLine line("call.system");
  line.Add("what", what);
  if (age.known) {
    line.Add("age_ms", age.age_ms);
  }
  line.Emit();
}

double UptimeSec() {
  return [NSProcessInfo processInfo].systemUptime;
}

/**
 * B233 diagnostics (written wherever the staging origin is compiled in, today every iOS build; CallKitDiagnosticsEnabled):
 * one line in the developer log with the process's monotonic clock in ms, and `since_ms` from an earlier reading when
 * there is one. Timestamps and flags of our own call provider only; the line leaves the device only through the user's
 * own "send logs".
 */
void CallKitDiag(const char* what, const double since_sec = -1, const char* reason = nullptr) {
  if (!CallKitDiagnosticsEnabled()) {
    return;
  }
  static logging::Logger log = logging::getLogger("Platform.CallKit");
  std::ostringstream line;
  line << "callkit " << what << " t_ms=" << static_cast<int64_t>(UptimeSec() * 1000);
  if (since_sec >= 0) {
    line << " since_ms=" << static_cast<int64_t>((UptimeSec() - since_sec) * 1000);
  }
  if (reason != nullptr) {
    line << " reason=" << reason;
  }
  log.info << line.str();
}

/** The push's `sent_at` (the relay's send time, Unix ms) when it is a JSON number; else none (an older relay). */
std::optional<double> SentAtOf(NSDictionary* payload) {
  id raw = payload[@"sent_at"];
  if (raw == nil || ![raw isKindOfClass:[NSNumber class]]) {
    return std::nullopt;
  }
  // A JSON true / false arrives as an NSNumber too: not a time.
  if (CFGetTypeID((__bridge CFTypeRef)raw) == CFBooleanGetTypeID()) {
    return std::nullopt;
  }
  return [(NSNumber*)raw doubleValue]; // JudgeCallPushAge checks it is finite and plausible
}

/** The call screen's template icon (the app's mark, monochrome with alpha) from the bundle; nil when missing. */
NSData* CallKitIconData() {
  NSString* path = [[NSBundle mainBundle] pathForResource:@"CallKitIcon" ofType:@"png"];
  return path != nil ? [NSData dataWithContentsOfFile:path] : nil;
}

/** Main thread only (CallKit's and PushKit's delegate queue, and the app's UI thread). */
class IosCallSystemUi final : public ICallSystemUi {
public:
  void Start(id<CXProviderDelegate> delegate) {
    CXProviderConfiguration* config = [[CXProviderConfiguration alloc] init];
    config.supportsVideo = YES;
    config.maximumCallGroups = 1;
    config.maximumCallsPerCallGroup = 1;
    config.supportedHandleTypes = [NSSet setWithObject:@(CXHandleTypeGeneric)];
    // Calls stay out of the phone's recents (and its iCloud call history).
    config.includesCallsInRecents = NO;
    if (NSData* icon = CallKitIconData(); icon != nil) {
      config.iconTemplateImageData = icon; // the app's mark on the call screen's button to open the app
    }
    provider_ = [[CXProvider alloc] initWithConfiguration:config];
    [provider_ setDelegate:delegate queue:nil];
  }

  /** A custom PIN rings by alert (P019): the background has no key there. */
  bool Available() const override { return provider_ != nil && IPushDeviceRegistrar::VoipPushWanted(); }
  void SetCallbacks(Callbacks callbacks) override { callbacks_ = std::move(callbacks); }
  bool HasPendingPushCall() const override { return pending_ != nil; }
  void SetPendingChangedHandler(std::function<void()> fn) override { pending_changed_ = std::move(fn); }

  void EndPendingPushCall() override {
    if (pending_ == nil) {
      return;
    }
    [provider_ reportCallWithUUID:pending_ endedAtDate:nil reason:CXCallEndedReasonAnsweredElsewhere];
    ClearPending();
  }

  void NotifyMessagingReady() override {
    app_ready_ = true;
    if (pending_ != nil) {
      RearmPending();
    }
  }

  void ReportIncoming(const std::string& call_id, const std::string& caller_name, const bool video,
                      const bool /*full_screen*/) override {
    CXCallUpdate* update = Update(caller_name, video);
    if (auto it = calls_.find(call_id); it != calls_.end()) {
      [provider_ reportCallWithUUID:it->second updated:update];
      return;
    }
    if (pending_ != nil) {
      // The push's call is this ring: it takes the caller's name (and pending_'s retain).
      NSUUID* uuid = pending_;
      pending_ = nil;
      pending_answered_ = false;
      ++pending_generation_;
      calls_[call_id] = uuid;
      NotifyPendingChanged();
      [provider_ reportCallWithUUID:uuid updated:update];
      return;
    }
    NSUUID* uuid = [[NSUUID alloc] init];
    calls_[call_id] = uuid;
    const std::string reported = call_id;
    [provider_ reportNewIncomingCallWithUUID:uuid
                                      update:update
                                  completion:^(NSError* error) {
                                    if (error != nil) {
                                      // Do Not Disturb, a blocked number, a call already up…
                                      NSLog(@"CallKit: incoming call not shown: %@", error);
                                      Forget(reported);
                                    }
                                  }];
  }

  void ReportEnded(const std::string& call_id) override {
    auto it = calls_.find(call_id);
    if (it == calls_.end()) {
      return;
    }
    [provider_ reportCallWithUUID:it->second endedAtDate:nil reason:CXCallEndedReasonRemoteEnded];
    Forget(call_id);
  }

  // --- the push ------------------------------------------------------------------------------

  /** The app is open, unlocked and on screen: it rings a call itself (the push's call need not stay up). */
  bool AppRingsItself() const {
    return app_ready_ && [UIApplication sharedApplication].applicationState == UIApplicationStateActive;
  }

  /**
   * A VoIP push: "Incoming call" on the CallKit screen now (iOS requires a call for every VoIP push), then wake the
   * app. The first ring found fills the push's call in.
   * With the app open and unlocked it rings the call itself (the invite also comes over the live link): the push's
   * call is reported, as iOS requires, and ended at once, so the system screen does not cover the app's own ring.
   * A push too old to ring (`age`, P017: iOS held it on the phone while the caller gave up) is reported and ended at
   * once as unanswered: no pending call, no ring; the app still syncs (the caller's history of the call).
   */
  void OnCallPush(const CallPushAge& age, void (^completion)(void)) {
    NSUUID* uuid = [[NSUUID alloc] init];
    const bool stale = age.stale;
    const bool app_rings = !stale && AppRingsItself();
    const bool busy = app_rings || pending_ != nil || !calls_.empty();
    if (stale) {
      NotePush("push_stale", age);
    } else if (app_rings) {
      NotePush("push_in_app", age);
    } else if (app_ready_) {
      NotePush("push", age);
    } else {
      NotePush("push_locked", age);
    }
    const double reported_at = UptimeSec();
    CallKitDiag(stale ? "push_call_reported_stale" : (app_rings ? "shadow_call_reported" : "push_call_reported"));
    [provider_ reportNewIncomingCallWithUUID:uuid
                                      update:Update({}, false)
                                  completion:^(NSError* error) {
                                    if (error != nil) {
                                      NSLog(@"CallKit: push call not shown: %@", error);
                                      if (pending_ != nil && [pending_ isEqual:uuid]) {
                                        ClearPending();
                                      }
                                    }
                                    if ((stale || busy) && error == nil) {
                                      // Too old to ring, the app rings the call itself, or a call is
                                      // already on the screen (an earlier push, the ring itself): this
                                      // push's call goes at once.
                                      CXCallEndedReason reason = CXCallEndedReasonFailed;
                                      if (stale) {
                                        reason = CXCallEndedReasonUnanswered;
                                      } else if (app_rings) {
                                        reason = CXCallEndedReasonAnsweredElsewhere;
                                      }
                                      [provider_ reportCallWithUUID:uuid endedAtDate:nil reason:reason];
                                      CallKitDiag("shadow_call_ended", reported_at,
                                                  stale ? "unanswered" : (app_rings ? "answered_elsewhere" : "failed"));
                                    }
                                    [uuid release];
                                    if (completion) {
                                      completion();
                                    }
                                  }];
    if (!stale && !busy) {
      pending_ = [uuid retain];
      pending_since_ = UptimeSec();
      pending_answered_ = false;
      RearmPending();
      NotifyPendingChanged();
    }
    BackgroundSyncScheduler::Instance().RequestUrgentWakeSync();
  }

  // --- CXProviderDelegate ----------------------------------------------------------------------

  void OnReset() {
    for (auto& entry : calls_) {
      [entry.second release];
    }
    calls_.clear();
    ClearPending();
  }

  void OnAnswer(CXAnswerCallAction* action) {
    ConfigureAudioSession();
    if (pending_ != nil && [action.callUUID isEqual:pending_]) {
      pending_answered_ = true;
      RearmPending();
      Call(callbacks_.answer, std::string()); // empty: the push's call, its ring not known yet
    } else if (const std::string call_id = IdOf(action.callUUID); !call_id.empty()) {
      Call(callbacks_.answer, call_id);
    }
    [action fulfill];
  }

  void OnEnd(CXEndCallAction* action) {
    if (pending_ != nil && [action.callUUID isEqual:pending_]) {
      ClearPending(); // gone first (its choices with it), then the decline: kept for the ring
      Call(callbacks_.end, std::string());
    } else if (const std::string call_id = IdOf(action.callUUID); !call_id.empty()) {
      Forget(call_id);
      Call(callbacks_.end, call_id);
    }
    [action fulfill];
  }

  void OnAudioSession(const bool active) {
    if (callbacks_.audio_session) {
      callbacks_.audio_session(active);
    }
  }

  void OnSetMuted(CXSetMutedCallAction* action) {
    if (const std::string call_id = IdOf(action.callUUID); !call_id.empty() && callbacks_.set_muted) {
      callbacks_.set_muted(call_id, action.muted ? true : false);
    }
    [action fulfill];
  }

private:
  static CXCallUpdate* Update(const std::string& caller_name, const bool video) {
    CXCallUpdate* update = [[[CXCallUpdate alloc] init] autorelease];
    // No identity in the system's call records: a generic handle, the name only on screen.
    update.remoteHandle = [[[CXHandle alloc] initWithType:CXHandleTypeGeneric value:@"pp"] autorelease];
    update.localizedCallerName = caller_name.empty() ? UnknownCallerName() : ToNs(caller_name);
    update.hasVideo = video ? YES : NO;
    update.supportsHolding = NO;
    update.supportsGrouping = NO;
    update.supportsUngrouping = NO;
    update.supportsDTMF = NO;
    return update;
  }

  /** CallKit activates the session after an answer: it must already be a voice call's. */
  static void ConfigureAudioSession() {
    AVAudioSession* session = [AVAudioSession sharedInstance];
    NSError* error = nil;
    [session setCategory:AVAudioSessionCategoryPlayAndRecord
                    mode:AVAudioSessionModeVoiceChat
                 options:AVAudioSessionCategoryOptionAllowBluetoothA2DP
                   error:&error];
    if (error != nil) {
      NSLog(@"CallKit: audio session: %@", error);
    }
  }

  static void Call(const std::function<void(const std::string&)>& fn, const std::string& call_id) {
    if (fn) {
      fn(call_id);
    }
  }

  std::string IdOf(NSUUID* uuid) const {
    for (const auto& entry : calls_) {
      if ([entry.second isEqual:uuid]) {
        return entry.first;
      }
    }
    return {};
  }

  void Forget(const std::string& call_id) {
    if (auto it = calls_.find(call_id); it != calls_.end()) {
      [it->second release];
      calls_.erase(it);
    }
  }

  void ClearPending() {
    const bool had = pending_ != nil;
    [pending_ release];
    pending_ = nil;
    pending_answered_ = false;
    ++pending_generation_;
    if (had) {
      NotifyPendingChanged();
      if (callbacks_.pending_gone) {
        callbacks_.pending_gone();
      }
    }
  }

  void NotifyPendingChanged() {
    if (pending_changed_) {
      pending_changed_();
    }
  }

  /**
   * (Re)starts the push's call's countdown from now; it goes (failed) if its ring has not shown by then.
   * Called when the push arrives, on an answer and when the app comes up: each moves the deadline.
   */
  void RearmPending() {
    const double age = UptimeSec() - pending_since_;
    double wait = kPendingMaxSec - age;
    if (app_ready_) {
      wait = std::min(wait, pending_answered_ ? kPendingAnsweredSec : kPendingRingSec);
    } else if (!pending_answered_) {
      wait = std::min(wait, kPendingLockedRingSec - age);
    }
    wait = std::max(wait, 0.0);
    Note("timer_armed", wait);
    const uint64_t generation = ++pending_generation_;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, static_cast<int64_t>(wait * NSEC_PER_SEC)),
                   dispatch_get_main_queue(), ^{
                     if (generation != pending_generation_ || pending_ == nil) {
                       return;
                     }
                     Note("timer_fired");
                     NSLog(@"CallKit: the push's call found no ring");
                     [provider_ reportCallWithUUID:pending_ endedAtDate:nil reason:CXCallEndedReasonFailed];
                     ClearPending();
                   });
  }

  CXProvider* provider_ = nil;
  Callbacks callbacks_;
  /** Calls on the CallKit screen, by call id (retained). */
  std::unordered_map<std::string, NSUUID*> calls_;
  /** The push's call, its ring not found yet (retained); nil: none. */
  NSUUID* pending_ = nil;
  bool pending_answered_ = false;
  /** UptimeSec() of the push. */
  double pending_since_ = 0;
  /** Messaging is up: rings can be found (never reset; the vault stays unlocked). */
  bool app_ready_ = false;
  std::function<void()> pending_changed_;
  uint64_t pending_generation_ = 0;
};

IosCallSystemUi& Ui() {
  static IosCallSystemUi ui;
  return ui;
}

} // namespace
} // namespace pbr

@interface PpCallKitDelegate : NSObject <CXProviderDelegate, PKPushRegistryDelegate>
@end

@implementation PpCallKitDelegate

- (void)providerDidReset:(CXProvider*)provider {
  (void)provider;
  pbr::Ui().OnReset();
}

- (void)provider:(CXProvider*)provider performAnswerCallAction:(CXAnswerCallAction*)action {
  (void)provider;
  pbr::Ui().OnAnswer(action);
}

- (void)provider:(CXProvider*)provider performEndCallAction:(CXEndCallAction*)action {
  (void)provider;
  pbr::Ui().OnEnd(action);
}

- (void)provider:(CXProvider*)provider performSetMutedCallAction:(CXSetMutedCallAction*)action {
  (void)provider;
  pbr::Ui().OnSetMuted(action);
}

- (void)provider:(CXProvider*)provider performSetHeldCallAction:(CXSetHeldCallAction*)action {
  (void)provider;
  [action fail];
}

- (void)provider:(CXProvider*)provider didActivateAudioSession:(AVAudioSession*)audioSession {
  (void)provider;
  (void)audioSession;
  NSLog(@"CallKit: audio session activated");
  pbr::CallKitDiag("audio_session_activated");
  pbr::Ui().OnAudioSession(true);
}

- (void)provider:(CXProvider*)provider didDeactivateAudioSession:(AVAudioSession*)audioSession {
  (void)provider;
  (void)audioSession;
  NSLog(@"CallKit: audio session deactivated");
  pbr::CallKitDiag("audio_session_deactivated");
  pbr::Ui().OnAudioSession(false);
}

- (void)pushRegistry:(PKPushRegistry*)registry
    didUpdatePushCredentials:(PKPushCredentials*)credentials
                     forType:(PKPushType)type {
  (void)registry;
  if (![type isEqualToString:PKPushTypeVoIP] || credentials.token.length == 0) {
    return;
  }
  const std::string token = pbr::HexOf(credentials.token);
  {
    std::lock_guard lock(pbr::g_voip_token_mu);
    pbr::g_voip_token = token;
  }
  pbr::IPushDeviceRegistrar::NotifyTokenChanged(token); // registers it with the relay
}

- (void)pushRegistry:(PKPushRegistry*)registry didInvalidatePushTokenForType:(PKPushType)type {
  (void)registry;
  if ([type isEqualToString:PKPushTypeVoIP]) {
    std::lock_guard lock(pbr::g_voip_token_mu);
    pbr::g_voip_token.clear();
  }
}

- (void)pushRegistry:(PKPushRegistry*)registry
    didReceiveIncomingPushWithPayload:(PKPushPayload*)payload
                              forType:(PKPushType)type
                withCompletionHandler:(void (^)(void))completion {
  (void)registry;
  if (![type isEqualToString:PKPushTypeVoIP]) {
    completion();
    return;
  }
  NSDictionary* dict = payload.dictionaryPayload;
  pbr::Ui().OnCallPush(pbr::JudgeCallPushAge(pbr::SentAtOf(dict), pbr::util::NowUnixMs()), completion);
}

@end

namespace pbr {

void InstallIosCallSystemUi() {
  static bool installed = false;
  if (installed) {
    return;
  }
  installed = true;
  PpCallKitDelegate* delegate = [[PpCallKitDelegate alloc] init]; // kept for the process
  Ui().Start(delegate);
  ICallSystemUi::SetInstance(&Ui());
  PKPushRegistry* registry = [[PKPushRegistry alloc] initWithQueue:dispatch_get_main_queue()];
  registry.delegate = delegate;
  registry.desiredPushTypes = [NSSet setWithObject:PKPushTypeVoIP];
}

std::string IosCachedVoipToken() {
  std::lock_guard lock(g_voip_token_mu);
  return g_voip_token;
}

} // namespace pbr
