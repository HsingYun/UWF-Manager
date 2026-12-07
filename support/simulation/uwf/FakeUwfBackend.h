// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "domain/uwf/contracts/Backend.h"
#include "domain/uwf/model/OverlayType.h"

namespace uwf::simulation {

// Simulated UWF semantics for tests and previews, without host filesystem or registry I/O.
// Data objects use Windows ordinal Unicode identity; management exclusion lists use ASCII case-insensitive comparison.
class FakeUwfBackend final : public compat::Backend {
 public:
  enum class Storage { Durable, Overlay };
  // Checkpoints follow execution stage order: After* records completed work; Before*/During* may reject the next step.
  enum class FaultTiming {
    Before,
    AfterDestinationEof,
    AfterFileDataChunk,
    AfterFileData,
    AfterFileEa,
    AfterFileAds,
    AfterFileTime,
    AfterFileSecurity,
    AfterFileAccessAdjusted,
    AfterVisibleDeletion,
    BeforePersistentDeletion,
    AfterPersistentDeletion,
    DuringDeleteCompensation,
    DuringDeletePermissionsRestore,
    AfterUwfNotification,
    BeforeOsPowerRequest,
    AfterEffect
  };
  enum class PersistentView { Unknown, NotReady, Ready };
  enum class RegistryHive { Unknown, Uncached, Ready };
  enum class SafetyObservation { Unknown, Rejected, Satisfied };
  struct FullCommitFilterOutcome {
    bool copyFails = false;
    // Explicit witnesses of completed copies on a failing filter. Other
    // addresses retain their old base, unless marked indeterminate below.
    std::set<std::string> completedFilePaths;
    std::set<std::string> indeterminateFilePaths;
    bool registryCopyCompleted = false;
    bool operator==(const FullCommitFilterOutcome&) const = default;
  };
  enum class SavedModeProfile { CapturedDll, Unsupported };
  enum class ServicingStatus : std::uint32_t { NotStarted = 0, Started = 1, Completed = 2, Failed = 3 };
  struct Profile {
    // Runtime reset accepts 0/1 on an available control device.
    // The absent-device branch ignores the resolved value and performs Next-type-dependent static setup.
    // The SavedMode wrapper accepts 1/2 while its static writer accepts 0/1; preserve both validation boundaries.
    SavedModeProfile savedMode = SavedModeProfile::CapturedDll;
  };
  struct VolumeConfiguration {
    compat::Volume volume;
    // Original management spelling; do not normalize trailing separators.
    std::vector<std::string> fileExclusions;
    std::uint32_t swapfileSize = 0;  // Raw host marker, not a physical file length.
    bool operator==(const VolumeConfiguration&) const = default;
  };
  struct Configuration {
    bool filterEnabled = false;
    bool servicingEnabled = false;
    bool persistDomainSecretKey = false;
    bool persistTscal = false;
    std::uint32_t overlayType = static_cast<std::uint32_t>(core::OverlayType::RAM);
    std::uint32_t maximumOverlaySize = 1024;
    std::uint32_t warningThreshold = 512;
    std::uint32_t criticalThreshold = 768;
    std::uint32_t overlayFlags = 0;
    std::uint32_t resetPersistentStateSavedMode = 0;
    std::map<std::string, VolumeConfiguration> volumes;
    // Original management spelling; hive aliases identify separate entries.
    std::vector<std::string> registryExclusions;
    bool operator==(const Configuration&) const = default;
  };
  struct Runtime {
    struct HormRom {
      bool enabled = false;
      std::uint32_t romDisposition = 0;
      bool hiberfileExists = true;
      SafetyObservation fixedVolumeSafety = SafetyObservation::Satisfied;
      SafetyObservation finalSafety = SafetyObservation::Satisfied;
      // Per-filter observations override this default to model mixed or partial outcomes.
      bool fullCommitCopyFails = false;
      std::map<std::string, FullCommitFilterOutcome> fullCommitFilters;
      bool operator==(const HormRom&) const = default;
    };
    struct PersistentReset {
      // Public control-device cache and filter/header rollback state are distinct.
      std::uint32_t state = 0;
      std::uint32_t rollbackState = 0;
      // Simulates a failed persistent-header write: the runtime reset request
      // still acknowledges success while retaining its previous observable state.
      bool headerWriteFails = false;
      bool operator==(const PersistentReset&) const = default;
    };
    struct CommitViews {
      // Readiness is independent of mode flags; defaults model an available simulated environment.
      PersistentView defaultFileView = PersistentView::Ready;
      std::map<std::string, PersistentView> fileViews;
      RegistryHive registryHive = RegistryHive::Uncached;
      // Pagefile exclusion validation checks aggregate PagingFiles configuration, not the target path.
      // Rejected/Unknown do not imply a pagefile-name blacklist.
      SafetyObservation pagingFilesValidation = SafetyObservation::Satisfied;
      bool operator==(const CommitViews&) const = default;
    };
    struct Servicing {
      // The servicing transition uses its own runtime status and saved Next
      // filter state; neither is implied by the static ServicingEnabled flag.
      ServicingStatus status = ServicingStatus::NotStarted;
      std::optional<bool> savedFilterEnabled;
      bool observationAvailable = true;
      bool operator==(const Servicing&) const = default;
    };
    struct Host {
      bool administrator = true;
      bool shutdownPending = false;
      // Power privilege is independent of administrator membership; nullopt means unreadable.
      std::optional<bool> shutdownPrivilegeAvailable = true;
      // Override device presence independently; otherwise it follows the simulated filter state.
      std::optional<bool> controlDevicePresent;
      bool controlDeviceObservationAvailable = true;
      // Unlisted volumes use an eligible fixed-media default; clearing it makes their eligibility unknown.
      std::optional<compat::VolumeAdmission> defaultVolumeEligibility = compat::VolumeAdmission{true, true};
      std::map<std::string, compat::VolumeAdmission> physicalVolumes;
      std::map<std::string, std::string> fileMaintenancePrefixes;
      // Explicit environment facts; never inferred from the host or a C: label.
      std::uint32_t currentControlSet = 1;
      std::optional<std::string> systemVolumeId;
      std::optional<std::string> windowsDirectory;
      bool operator==(const Host&) const = default;
    };
    struct Diagnostics {
      std::optional<compat::OverlayUsage> usageOverride;
      // Extent reports are independent of content/dirtiness; an empty vector is an explicit empty report.
      std::map<std::string, std::vector<compat::OverlayFile>> candidateReports;
      // Unseeded reports use cluster coverage, not content length; nullopt/0 supplies no usable cluster size.
      std::optional<std::uint32_t> clusterSizeBytes = 4096;
      bool operator==(const Diagnostics&) const = default;
    };
    HormRom horm;
    PersistentReset reset;
    CommitViews commits;
    Servicing servicing;
    Host host;
    Diagnostics diagnostics;
    bool operator==(const Runtime&) const = default;
  };
  struct FileAddress {
    std::string volume;
    std::string path;
    bool operator==(const FileAddress&) const = default;
  };
  struct RegistryAddress {
    std::string key;
    std::string valueName;
    bool operator==(const RegistryAddress&) const = default;
  };
  struct FileAddressLess {
    bool operator()(const FileAddress& left, const FileAddress& right) const;
  };
  struct RegistryAddressLess {
    bool operator()(const RegistryAddress& left, const RegistryAddress& right) const;
  };
  struct RegistryKeyLess {
    bool operator()(const std::string& left, const std::string& right) const;
  };
  struct RegistryContents {
    std::set<std::string, RegistryKeyLess> subkeys;
    std::map<std::string, std::string, RegistryKeyLess> values;
  };
  struct Data {
    std::map<FileAddress, std::string, FileAddressLess> files;
    std::map<RegistryAddress, std::string, RegistryAddressLess> registry;
    std::set<FileAddress, FileAddressLess> directories;
    std::set<std::string, RegistryKeyLess> registryKeys;
    bool operator==(const Data&) const = default;
  };
  struct OverlayData {
    // nullopt is a deletion, rather than an absent overlay entry.
    std::map<FileAddress, std::optional<std::string>, FileAddressLess> files;
    std::map<RegistryAddress, std::optional<std::string>, RegistryAddressLess> registry;
    std::map<FileAddress, bool, FileAddressLess> directories;
    std::map<std::string, bool, RegistryKeyLess> registryKeys;
    bool operator==(const OverlayData&) const = default;
  };
  struct State {
    Configuration current;
    Configuration next;
    std::optional<Configuration> capturedSettings = Configuration{};
    Runtime runtime;
    Data durable;
    OverlayData overlay;
    struct PartialFile {
      // nullopt means a cluster-copy failure does not establish even EOF.
      std::optional<std::size_t> length;
      std::string completedPrefix;
      bool operator==(const PartialFile&) const = default;
    };
    // readFile rejects exact-content reads while a persistent suffix remains indeterminate.
    std::map<FileAddress, PartialFile, FileAddressLess> partialPersistentFiles;
    std::map<FileAddress, std::vector<FaultTiming>, FileAddressLess> fileCommitStages;
    struct DeletionProgress {
      bool visibleDeleted = false;
      bool persistentDeleted = false;
      bool compensationAttempted = false;
      bool compensationSucceeded = false;
      bool permissionsRestoreAttempted = false;
      bool permissionsRestoreSucceeded = false;
      bool operator==(const DeletionProgress&) const = default;
    };
    std::map<FileAddress, DeletionProgress, FileAddressLess> fileDeletions;
    std::vector<compat::PowerAction> powerRequests;
    std::uint32_t windowsUpdates = 0;
    compat::WindowsUpdateOutcome windowsUpdateOutcome = compat::WindowsUpdateOutcome::Completed;
    std::uint32_t restarts = 0;
    bool operator==(const State&) const = default;
  };
  struct Fault {
    std::optional<compat::Request> request;
    std::string operation;
    FaultTiming timing = FaultTiming::Before;
    compat::ErrorKind kind = compat::ErrorKind::Failed;
    std::string message = "Injected UWF failure";
    std::int64_t code = 0;
  };
  struct TraceEntry {
    compat::Request request;
    compat::Response response;
    bool capturedPrimitive = false;
  };
  struct StageEntry {
    compat::Request request;
    FaultTiming stage;
  };

  class System;
  using SystemHandle = std::shared_ptr<System>;
  [[nodiscard]] static SystemHandle createSystem();
  [[nodiscard]] static SystemHandle createSystem(State state);

  explicit FakeUwfBackend(std::string name = "FakeUWF");
  explicit FakeUwfBackend(State state, std::string name = "FakeUWF");
  FakeUwfBackend(State state, std::string name, Profile profile);
  FakeUwfBackend(SystemHandle system, std::string name);
  FakeUwfBackend(SystemHandle system, std::string name, Profile profile);
  [[nodiscard]] std::string name() const override;
  // Contract tests inspect the low-level primitive status before conversion to a public backend receipt.
  [[nodiscard]] compat::Response executeCapturedPrimitiveForTest(const compat::Request& request, const compat::Context& context = {}) const;

  void seed(State state);
  [[nodiscard]] State snapshot() const;
  // The observer borrows the simulated environment under the machine lock and must not re-enter this machine.
  void observeEnvironment(const std::function<void(const Runtime&, bool currentFilterEnabled, bool hasCapturedSettings)>& observe) const;
  void simulateRestart();

  void seedFile(std::string volume, std::string path, std::string contents, Storage storage = Storage::Durable);
  void seedDirectory(std::string volume, std::string path, Storage storage = Storage::Durable);
  void seedRegistryKey(std::string key, Storage storage = Storage::Durable);
  void seedRegistryValue(std::string key, std::string valueName, std::string contents, Storage storage = Storage::Durable);
  void writeFile(std::string volume, std::string path, std::string contents);
  void deleteFile(std::string volume, std::string path);
  // Ordinary host key creation, including recreation after a visible deletion.
  // Unlike seedRegistryKey, this follows the current protection/exclusion law.
  void createRegistryKey(std::string key);
  void writeRegistryValue(std::string key, std::string valueName, std::string contents);
  void deleteRegistryValue(std::string key, std::string valueName);
  void deleteRegistryKey(std::string key);
  [[nodiscard]] std::optional<std::string> readFile(std::string volume, std::string path, Storage storage = Storage::Durable) const;
  [[nodiscard]] std::optional<std::string> readRegistryValue(std::string key, std::string valueName, Storage storage = Storage::Durable) const;
  [[nodiscard]] std::optional<std::string> visibleFile(std::string volume, std::string path) const;
  [[nodiscard]] bool visibleDirectory(std::string volume, std::string path) const;
  [[nodiscard]] bool visibleRegistryKey(std::string key) const;
  [[nodiscard]] RegistryContents visibleRegistryContents(std::string key) const;
  [[nodiscard]] std::optional<std::string> visibleRegistryValue(std::string key, std::string valueName) const;

  // Exact-request overrides precede operation-name overrides; neither bypasses shared command constraints.
  void setCapability(compat::Request request, compat::Capability capability);
  void setOperationCapability(std::string operation, compat::Capability capability);
  void clearCapabilityOverrides();
  // Faults are consumed once, at the requested phase of a matching call.
  void inject(Fault fault);
  void setTraceEnabled(bool enabled);
  [[nodiscard]] bool traceEnabled() const;
  [[nodiscard]] std::vector<TraceEntry> trace() const;
  void clearTrace();
  // trace() records backend calls. primitiveRequests() records entry to the worker after dispatch.
  [[nodiscard]] std::vector<compat::Request> primitiveRequests() const;
  void clearPrimitiveRequests();
  [[nodiscard]] std::vector<StageEntry> stages() const;

 private:
  [[nodiscard]] compat::Capability probeImpl(const compat::Request& request) const override;
  [[nodiscard]] compat::Response dispatch(const compat::Request& request, const compat::Context& context) const override;
  enum class ReceiptSurface { Portable, Captured };
  [[nodiscard]] compat::Response executePrimitive(const compat::Request& request, const compat::Context& context, ReceiptSurface surface) const;
  [[nodiscard]] compat::Capability capability(const compat::Request& request) const;
  [[nodiscard]] std::optional<compat::Capability> capabilityOverride(const compat::Request& request) const;
  [[nodiscard]] std::optional<Fault> takeFault(const compat::Request& request, FaultTiming timing) const;
  std::string m_name;
  Profile m_profile;
  SystemHandle m_system;
  std::vector<std::pair<compat::Request, compat::Capability>> m_capabilities;
  std::map<std::string, compat::Capability> m_operationCapabilities;
  mutable std::vector<Fault> m_faults;
  bool m_traceEnabled = true;
  mutable std::vector<TraceEntry> m_trace;
  mutable std::vector<compat::Request> m_primitiveRequests;
  mutable std::vector<StageEntry> m_stages;
};
}  // namespace uwf::simulation
