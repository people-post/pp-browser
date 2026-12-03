#pragma once

/**
 * Transitional pp-browser bridge: pp-cpp-common owns namespace `pp`. App/base/
 * feature code remains in `pbr`. Include this header explicitly in TUs that
 * still rely on unqualified Roe/Object/Module/etc. inside namespace pbr.
 *
 * pp-cpp-core v1 moved its types to namespace pp::core. The using-directive keeps
 * unqualified names working inside namespace pbr until a module moves (CS006).
 * Do not use `using namespace ::pp` here — that does not create `pbr::Name`.
 */

#include "common/BinaryPack.hpp"
#include "common/CivilTime.h"
#include "common/Error.h"
#include "common/Logger.h"
#include "common/Module.h"
#include "common/ResultOrError.hpp"
#include "common/SequencedTaskRunner.h"
#include "common/Serialize.hpp"
#include "common/Utilities.h"
#include "common/Value.h"
#include "common/WorkerPool.h"
#include "common/io/Json.h"
#include "common/AtomicFileWrite.h"
#include "common/CodedFailure.h"
#include "common/SettledWait.h"
#include "common/ValueJson.h"
#include "common/metrics/MetricsRegistry.h"

#include <cstdint>
#include <functional>

// pp-cpp-common's runtime (common/runtime/), declared only: a TU that uses one includes its header,
// and the names below make `AppRuntime` etc. resolve inside pbr without every TU including the runtime.
namespace pp {
class AppRuntime;
struct AppRuntimeConfig;
enum class CoordinatorPriority;
class CoordinatorThread;
class OwnerExecutor;
template <typename Event>
class OwnerOutbox;
struct OwnerStepReady;
class OwnerSteps;
class OwnerTasks;
class OwnerThread;
enum class OwnerThreadId : uint8_t;
enum class OwnerThreadMode : uint8_t;
struct OwnerThreadSpec;
class RuntimeOwnerExecutor;
class ThreadRuntime;
struct ThreadRuntimeConfig;
class WorkerDispatch;
template <typename Event>
OwnerOutbox<Event> MakeOwnerOutbox(OwnerTasks& tasks, std::function<void(Event&)> handle);
} // namespace pp

// Declared only, so `pbr::Name` is this type and not a second incomplete type.
// A TU that uses one includes its header (core/<module>/…).
namespace pp::core {
namespace Err {}
namespace os {}
namespace profile_network {}
namespace sockets {}
namespace test {}
struct AadFields;
struct AccountCard;
struct AccountCardDevice;
struct AccountCardFloor;
struct AccountCardReply;
struct AccountCardRequest;
class AccountKeyResolver;
struct AccountLockerState;
class AccountStateCodec;
struct AccountStateExtras;
struct AccountStateGrant;
struct AccountStateGroup;
struct AccountStateGroupMember;
struct AccountStateRelay;
struct AccountStateRelays;
struct AddIdentityCheck;
struct AmpRelay;
struct AppError;
class AppLifecycle;
enum class AppLifecycleState;
class AppPaths;
struct AvatarGlyph;
enum class BackendEnv;
enum class BackendNetwork;
struct BackendTable;
class BackgroundActivity;
class BackgroundSyncScheduler;
class BiometricUnlock;
struct BlobPresignResult;
enum class BlobPurpose;
struct BlobQuotaRecoveryPlan;
enum class BlobStatus;
struct BriefGuestLlmMintResult;
struct BriefLlmKeyRenewal;
struct BriefLlmKeyStore;
enum class BuildKind;
class ByteRateLimiter;
enum class CardRelayCheck;
struct CardServeContext;
struct ClientCompatCacheEntry;
struct ClientCompatDocument;
struct ClientCompatRange;
struct ClientCompatResolution;
struct ClientCompatSupport;
enum class CompatCheck;
enum class CompatUiAction;
struct CompiledOrigins;
struct Contact;
class ContactClock;
struct ContactClockEntry;
struct ContactLocal;
struct ContactRelayList;
struct ContactRemote;
class ContactsStore;
struct ContextBudget;
class CrashBreadcrumbs;
class CrashDump;
struct CrashIdentity;
struct CrashRecord;
class CrashRecordSource;
struct CrashReportEnvelope;
enum class CryptoChannel : uint8_t;
struct CurrentMemoryMb;
struct CustomServices;
class DataKeyVault;
enum class DeliveryMode : uint8_t;
struct DerivedNodeIdentitySeeds;
class DesktopPathProvider;
struct DeviceNameEntry;
class DiagLine;
struct DirectoryAnswer;
class DirectoryCardSink;
struct DirectoryConfig;
struct DirectoryRowKeyFields;
struct DirectoryRowKeys;
class DirectoryShadowCache;
class EncryptedPayload;
enum class ErrorCategory : int32_t;
class FailoverDirectoryClient;
class FileCipher;
class FileCrashRecordSource;
class FixedRelayAudience;
struct GraceClock;
class GraceUnlock;
struct HeldRelayCertificate;
class HttpBlobClient;
class HttpClient;
class HttpClientCompatClient;
class HttpDirectoryClient;
struct HttpFileDownload;
class HttpLockerClient;
class HttpPushDeviceClient;
class HttpRegistrationClient;
class HttpRelayTransport;
struct HttpResponse;
struct HttpTimeout;
class HybridKem;
struct HybridKemKeyPair;
class IAccountSigningAccess;
class IBlobClient;
class IClientCompatClient;
class IContactBook;
class IContactTrustAccess;
class IDekConsumer;
class ILocalAccount;
class ILockerClient;
class IPathProvider;
class IPeerCardStore;
class IPeerKemKeyResolver;
class IPeerSigningKeyResolver;
class IPushDeviceClient;
class IPushDeviceRegistrar;
class IRegistrationClient;
class IRelayAudience;
class IRelayTransport;
class ISecureBlobStore;
class IdentityStore;
struct ImageHeaderInfo;
enum class ImageKind;
class InMemoryPeerCardStore;
class InMemoryPeerCards;
struct KeyCard;
class LastGoodRelayStore;
struct LinkBundle;
class LinkDeviceCoordinator;
class LinkDeviceExchange;
enum class LinkError : int32_t;
enum class LinkIntent : uint8_t;
class LinkOffer;
class LinkOfferKeys;
struct LlmTokenRenewal;
struct LocalIdentity;
struct LockerKeys;
enum class LockerPutRefusal;
struct LockerPutRefused;
struct LockerRecord;
struct LockerSnapshot;
class LogFile;
struct LogFileInfo;
struct LogRetention;
struct MailboxStreamHistoryFields;
struct MeshConfig;
class MeshNodeReputation;
enum class MeshRole;
class MessageCipher;
class MetricsLine;
class MockBlobClient;
class MockClientCompatClient;
class MockDirectoryClient;
class MockRegistrationClient;
struct NetworkChange;
struct NetworkState;
enum class NetworkTransport;
struct ObservedNode;
struct OperatorSet;
struct OperatorSetChange;
struct OperatorSignature;
struct OperatorSigner;
struct OrgBackendClients;
struct OrgRelayIdentity;
struct OsProcessStats;
struct OurRelayEntry;
struct OurRelaysList;
class OurRelaysStore;
struct OwnCardAnswers;
enum class OwnCardRecovery;
class OwnCards;
struct OwnDeviceList;
struct ParsedRelayOrigin;
class PeerAccountBook;
struct PeerCardFloor;
struct PeerCardRecord;
class PeerCards;
struct PeerDisplayLabel;
struct PeerKemKeyRecord;
class PeerKemKeyResolver;
class PeerKemKeyStore;
enum class PeerLabelTrust;
struct PeerSigningKeyRecord;
class PeerSigningKeyResolver;
class PeerSigningKeyStore;
struct PeopleDiscoveryBuildOptions;
struct PeopleDiscoveryContactView;
struct PeopleDiscoveryLabels;
enum class PeopleLookupFailure;
struct PinKdfParams;
class PinKeyDeriver;
enum class PinOutcome;
class PinResolver;
class Platform;
enum class PlatformKind;
struct PreparedProfileIcon;
struct ProfileEntry;
struct ProfileIconCacheMeta;
struct ProfileIdentityView;
struct ProfileManifestRead;
enum class ProfileManifestState;
class ProfileRegistry;
class ProfileSecretsEngine;
class ProfileUnlockGate;
struct ProfileUnlockPorts;
struct ProfileUnlockUiPorts;
struct ProviderAuthority;
struct ProviderReceipt;
struct ProviderReceiptCheck;
struct ProviderReceiptRevoke;
struct ProviderReceiptSigner;
struct ProviderReceiptTerms;
enum class ProviderReceiptVerdict : uint8_t;
enum class PublicKeyScope : uint8_t;
struct PublicOnlySocketTestExemption;
struct PushDeviceRegistration;
struct ReceiptRequester;
struct RecoveryKeys;
struct RegistrationJob;
struct RegistrationLossBackoff;
struct RegistrationPublishOpts;
struct RegistrationResult;
struct RegistrationStartResult;
enum class RegistrationStatus;
struct RelayAddress;
struct RelayAnswer;
enum class RelayApiOp : uint8_t;
struct RelayBlobRecord;
struct RelayCertificate;
struct RelayCertificateBody;
struct RelayCertificateCheck;
enum class RelayCertificateOffer : uint8_t;
enum class RelayCertificateVerdict : uint8_t;
struct RelayFileCompleteResult;
struct RelayFileListResult;
struct RelayFilePartResult;
struct RelayFileRecord;
struct RelayFileStartResult;
struct RelayFileUpload;
struct RelayFileUsage;
struct RelayGrant;
class RelayId;
struct RelayIdentity;
struct RelayInboxCursors;
struct RelayInboxReread;
struct RelayInvite;
struct RelayLink;
enum class RelayListProblem;
enum class RelayMismatch : uint8_t;
struct RelayOffer;
enum class RelayOfferPeriod : uint8_t;
enum class RelayOfferWho : uint8_t;
enum class RelayOriginProblem;
struct RelayPin;
class RelayPinStore;
class RelayPins;
struct RelayPinsFile;
class RelayRegistrationClient;
struct RelayRegistrationRecord;
class RelayRegistrationsWorkflow;
struct RelaySetContext;
class RemoteSwitches;
struct RunLogArchive;
class RunLogBundle;
struct RunLogPick;
struct RunLogSelection;
class SchemaVersion;
class ScopedCompiledOriginsForTest;
class ScopedRelayClientHeaderForTest;
class ScopedSendContentSha256ForTest;
class SealedDek;
class SecretText;
enum class SecureBlobAccess;
struct SecureBlobLookup;
struct SemverCore;
struct ServiceEndpointConfig;
class ShareWord;
class ShareableLine;
class SignedBlobReader;
class SignedBytesWriter;
struct SignedReceipt;
struct SignedReceiveSteps;
struct SignedRelayCommand;
enum class SignedVerdict : uint8_t;
struct SignedVersions;
class StartupPhase;
struct StoredAccountRow;
class SwitchableDirectoryClient;
enum class TrustLevel;
enum class TypedBlobStatus : uint8_t;
struct TypedRead;
} // namespace pp::core

namespace pbr {
using namespace ::pp::core;

// `using namespace` does not make `pbr::Name`. These do, until a module moves (CS006).
namespace Err = ::pp::core::Err;
namespace os {
using namespace ::pp::core::os;
}
namespace profile_network = ::pp::core::profile_network;
namespace sockets = ::pp::core::sockets;
namespace test = ::pp::core::test;
using ::pp::core::AppError;
using ::pp::core::AppLifecycle;
using ::pp::core::AppPaths;
using ::pp::core::BackendEnv;
using ::pp::core::BackendTable;
using ::pp::core::BackgroundSyncScheduler;
using ::pp::core::BuildKind;
using ::pp::core::CompiledOrigins;
using ::pp::core::ContextBudget;
using ::pp::core::CrashDump;
using ::pp::core::CustomServices;
using ::pp::core::DirectoryConfig;
using ::pp::core::ErrorCategory;
using ::pp::core::HttpClient;
using ::pp::core::HttpRegistrationClient;
using ::pp::core::HttpResponse;
using ::pp::core::IPushDeviceRegistrar;
using ::pp::core::LogFile;
using ::pp::core::MeshRole;
using ::pp::core::MetricsLine;
using ::pp::core::NetworkState;
using ::pp::core::NetworkTransport;
using ::pp::core::PeopleDiscoveryBuildOptions;
using ::pp::core::Platform;
using ::pp::core::PlatformKind;
using ::pp::core::ProfileIdentityView;
using ::pp::core::ProfileRegistry;
using ::pp::core::RelayId;
using ::pp::core::RelayRegistrationRecord;
using ::pp::core::ScopedCompiledOriginsForTest;
using ::pp::core::SecureBlobLookup;
using ::pp::core::ServiceEndpointConfig;
using ::pp::core::SignedRelayCommand;
using ::pp::core::StartupPhase;
using ::pp::core::SwitchableDirectoryClient;
using ::pp::core::TrustLevel;

using ::pp::binaryPack;
using ::pp::binaryUnpack;
using ::pp::Error;
using ::pp::InputArchive;
using ::pp::Module;
using ::pp::OutputArchive;
using ::pp::ResultOrError;
using ::pp::Roe;
using ::pp::RoeErrorBase;
using ::pp::SequencedTaskRunner;
using ::pp::WireLenBytes;
using ::pp::WireLenUtf8;
using ::pp::WorkerLane;
using ::pp::WorkerPool;

using ::pp::common::Array;
using ::pp::common::ArrayPtr;
using ::pp::common::asArray;
using ::pp::common::asNonNegInt;
using ::pp::common::asObject;
using ::pp::common::asString;
using ::pp::common::isArrayValue;
using ::pp::common::isBoolValue;
using ::pp::common::isNullValue;
using ::pp::common::isObjectValue;
using ::pp::common::isStringValue;
using ::pp::common::makeArray;
using ::pp::common::Null;
using ::pp::common::Object;
using ::pp::common::ObjectPtr;
using ::pp::common::Value;
using ::pp::common::valueEqual;

// JSON helpers (pp-cpp-common ValueJson).
using ::pp::common::ArrayValue;
using ::pp::common::DeepMergeObject;
using ::pp::common::DumpJson;
using ::pp::common::ObjectArray;
using ::pp::common::ObjectBool;
using ::pp::common::ObjectChild;
using ::pp::common::ObjectInt64;
using ::pp::common::ObjectNonNegInt;
using ::pp::common::ObjectString;
using ::pp::common::ObjectValue;
using ::pp::common::ParseObject;
using ::pp::common::ParseValue;
using ::pp::common::TryParseObject;

using ::pp::AtomicFileWrite;
using ::pp::CodedFailure;
using ::pp::CodedRoe;
using ::pp::SettledWait;
namespace detail {
using ::pp::detail::AppendFrom;
} // namespace detail

using ::pp::FixedLabelCounts;
using ::pp::MetricCounter;
using ::pp::MetricGauge;
using ::pp::MetricHistogram;
using ::pp::MetricLabelKey;
using ::pp::MetricLabels;
using ::pp::MetricsRegistry;
using ::pp::ScopedMetricsCollector;

// Runtime (pp-cpp-common common/runtime/; pp-browser's owners: feature/product/ProductOwners.h).
using ::pp::AppRuntime;
using ::pp::AppRuntimeConfig;
using ::pp::CoordinatorPriority;
using ::pp::CoordinatorThread;
using ::pp::MakeOwnerOutbox;
using ::pp::OwnerExecutor;
using ::pp::OwnerOutbox;
using ::pp::OwnerStepReady;
using ::pp::OwnerSteps;
using ::pp::OwnerTasks;
using ::pp::OwnerThread;
using ::pp::OwnerThreadId;
using ::pp::OwnerThreadMode;
using ::pp::RuntimeOwnerExecutor;
using ::pp::ThreadRuntime;
using ::pp::ThreadRuntimeConfig;
using ::pp::WorkerDispatch;

namespace logging = ::pp::logging;
namespace util = ::pp::util;
namespace civil_time = ::pp::civil_time;
namespace json_io = ::pp::common::io;

} // namespace pbr
