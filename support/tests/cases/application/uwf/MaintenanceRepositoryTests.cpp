// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QPair>
#include <QTest>
#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#include "application/commit/CommitTarget.h"
#include "application/commit/CommitWorkflow.h"
#include "application/commit/contracts/CommitTraversalSource.h"
#include "application/identity/contracts/ObjectIdentity.h"
#include "application/operations/contracts/OperationError.h"
#include "application/registry/RegistryBatchCommitter.h"
#include "application/staging/execution/FileStagingCommitter.h"
#include "application/uwf/UwfRequestPrecheck.h"
#include "application/uwf/adapters/UwfMaintenanceRepositoryFactory.h"
#include "application/uwf/adapters/UwfOverlayMaintenance.h"
#include "application/uwf/adapters/UwfReadState.h"
#include "domain/uwf/solvers/UwfFailureSolver.h"
#include "simulation/app/SimulatedUwf.h"
#include "simulation/uwf/FakeUwfBackend.h"
#include "support/app/FileTargetFixture.h"

namespace {
using namespace uwf;
using namespace uwf::app;

class Volume final : public UwfVolumeTarget {
 public:
  core::VolumeRecord state{"Volume{11111111-2222-3333-4444-555555555555}", "C:", true};
  mutable QStringList committed;
  WriteEffect receipt = WriteEffect::Confirmed;
  const core::VolumeRecord& volume() const override { return state; }
  std::vector<std::string> exclusions() const override { return {}; }
  WriteEffect commitFile(const std::string& path) const override {
    committed.append(QString::fromStdString(path));
    return receipt;
  }
  WriteEffect commitFileDeletion(const std::string&) const override { throw std::logic_error("unexpected deletion"); }
};
class Registry final : public UwfRegistryMaintenanceTarget {
 public:
  mutable int commits = 0;
  WriteEffect receipt = WriteEffect::Confirmed;
  std::uint32_t currentControlSet() const override { throw std::logic_error("unexpected control-set read"); }
  std::vector<std::string> exclusions() const override { return {}; }
  WriteEffect commit(const std::string&, const std::string&) const override {
    ++commits;
    return receipt;
  }
  WriteEffect commitDeletion(const std::string&, const std::optional<std::string>&) const override { throw std::logic_error("unexpected deletion"); }
};
class Repository final : public UwfMaintenanceRepository {
 public:
  std::shared_ptr<Volume> target = std::make_shared<Volume>();
  std::shared_ptr<Registry> keys = std::make_shared<Registry>();
  mutable int volumeReads = 0, registryReads = 0;
  CommitRequirement fileCommitRequirement(const std::string&) const override { return CommitRequirement::requiresUwfCommit(); }
  CommitRequirement registryCommitRequirement() const override { return CommitRequirement::requiresUwfCommit(); }
  AutomaticCommitDisposition automaticFileCommitDisposition(const std::string&) const override { return AutomaticCommitDisposition::CheckDurability; }
  CommitRequirement registryWriteRequirement() const override { return CommitRequirement::requiresUwfCommit(); }
  std::vector<std::shared_ptr<UwfVolumeTarget>> prepareVolumeTargets() const override {
    ++volumeReads;
    return {target};
  }
  std::shared_ptr<UwfRegistryMaintenanceTarget> prepareRegistryMaintenance() const override {
    ++registryReads;
    return keys;
  }
  std::vector<std::string> nextRegistryExclusions() const override { throw std::logic_error("unexpected exclusion configuration"); }
  void addNextRegistryExclusion(const std::string&) const override { throw std::logic_error("unexpected exclusion configuration"); }
  std::function<void()> preparePowerAction(PowerAction) const override { throw std::logic_error("unexpected power request"); }
};
class Files final : public CommitTraversalSource {
 public:
  std::shared_ptr<uwf::simulation::FakeUwfBackend> system;
  std::string volume = test::application::fixtureVolumeId;
  std::optional<CommitNode> inspect(const CommitNode& node) const override { return exists(node) ? std::optional{node} : std::nullopt; }
  bool exists(const CommitNode& node) const override {
    return !system || system->visibleFile(volume, toUwfFilePath(node.path.toStdString(), "C:")).has_value();
  }
  std::string driveLetterForPath(const QString&) const override { return "C:"; }
  FileCommitTarget resolveFileTarget(const QString& path) const override { return test::application::memoryFileTarget(path, volume); }
  QString enumerateChildren(const CommitNode&, std::stop_token, const CommitNodeVisitor&) const override { return {}; }
};

class ScanningFiles final : public CommitTraversalSource {
 public:
  const QString root = QStringLiteral("C:\\Scan");
  const QString branch = root + QStringLiteral("\\Nested");
  const QString leaf = root + QStringLiteral("\\one.bin");
  const QString nested = branch + QStringLiteral("\\two.bin");
  std::string volume = test::application::fixtureVolumeId;
  bool failBranch = false;
  bool empty = false;
  mutable int resolutions = 0;
  mutable std::map<QString, int> inspections;
  std::optional<CommitNode> inspect(const CommitNode& target) const override {
    ++inspections[target.path];
    auto node = target.fileTarget ? target : bindFileCommitTarget(*this, target);
    node.kind = node.path == root || node.path == branch ? CommitTargetKind::Folder : CommitTargetKind::File;
    return node;
  }
  bool exists(const CommitNode&) const override { return true; }
  std::string driveLetterForPath(const QString&) const override { return "C:"; }
  FileCommitTarget resolveFileTarget(const QString& path) const override {
    ++resolutions;
    return test::application::memoryFileTarget(path, volume);
  }
  QString enumerateChildren(const CommitNode& node, std::stop_token stop, const CommitNodeVisitor& discover) const override {
    const auto child = [&](const QString& path, const CommitTargetKind kind) {
      discover({kind, path, {}, {}, test::application::memoryFileTarget(path, node.fileTarget->volumeId)});
    };
    if (stop.stop_requested() || empty) return {};
    if (node.path == root) {
      child(branch, CommitTargetKind::Folder);
      child(leaf, CommitTargetKind::File);
    } else if (node.path == branch) {
      if (failBranch) return QStringLiteral("directory temporarily unavailable");
      child(nested, CommitTargetKind::File);
    }
    return {};
  }
};

// A controlled enumeration over the shared Fake's actual visible data. Changing
// the published spellings models the registry changing after preparation.
class RegistryValues final : public CommitTraversalSource {
 public:
  std::shared_ptr<uwf::simulation::FakeUwfBackend> system;
  QString key;
  QStringList names;
  QStringList subkeys;
  std::map<QString, QStringList, ObjectNameLess> valuesByKey;
  mutable int treeReads = 0;
  std::optional<CommitNode> inspect(const CommitNode& node) const override { return exists(node) ? std::optional{node} : std::nullopt; }
  bool exists(const CommitNode& node) const override {
    return node.kind == CommitTargetKind::RegistryKey ? system->visibleRegistryKey(node.path.toStdString())
                                                      : system->visibleRegistryValue(node.path.toStdString(), node.valueName.toStdString()).has_value();
  }
  std::string driveLetterForPath(const QString&) const override { return "C:"; }
  FileCommitTarget resolveFileTarget(const QString&) const override { throw std::logic_error("Registry source has no file identity"); }
  QString enumerateChildren(const CommitNode& node, std::stop_token stop, const CommitNodeVisitor& discover) const override {
    if (node.kind != CommitTargetKind::RegistryKey) return {};
    ++treeReads;
    const auto publishValues = [&](const QStringList& values) {
      for (const auto& name : values)
        if (!stop.stop_requested() && system->visibleRegistryValue(node.path.toStdString(), name.toStdString()))
          discover({CommitTargetKind::RegistryValue, node.path, name, {}});
    };
    if (equalObjectNames(node.path, key)) {
      for (const auto& subkey : subkeys)
        if (!stop.stop_requested() && system->visibleRegistryKey(subkey.toStdString())) discover({CommitTargetKind::RegistryKey, subkey, {}, {}});
      publishValues(names);
    } else if (const auto found = valuesByKey.find(node.path); found != valuesByKey.cend()) {
      publishValues(found->second);
    }
    return {};
  }
};

enum class MaintenanceMode { Ordinary, ReadOnlyMedia, Horm };
enum class MaintenanceOperation { FileWorkflow, RegistryWorkflow, RegistryBatch, RegistryDeletion };
enum class AdmissionOperation { PrepareFile, PrepareRegistry, RegistryWrite, CommitFile, DeleteFile, CommitRegistry, DeleteRegistry };

// An application adapter may consume published state, but must never turn a
// preparation or a commit into an implicit provider observation.
class StateOnlyUwf final : public compat::Uwf {
 public:
  mutable compat::UwfStateFacts published;
  mutable std::vector<compat::Request> writes;
  std::function<void()> afterWrite;
  compat::Capability probeImpl(const compat::Request&) const override { return {compat::Support::Supported, {}}; }
  compat::UwfStateSnapshot stateSnapshot() const override { return std::make_shared<const compat::UwfStateFacts>(published); }
  void updateState(compat::UwfStateFacts value) const override { published = std::move(value); }
  void synchronize(const std::function<void()>& work) const override { work(); }
  compat::Response refreshState(const compat::Context&) const override { throw std::logic_error("Unexpected provider refresh"); }
  compat::Response dispatch(const compat::Request& request, const compat::Context&) const override {
    if (!compat::isWrite(request)) throw std::logic_error("An application adapter issued an implicit provider observation");
    writes.push_back(request);
    if (afterWrite) afterWrite();
    return compat::Response::success(std::monostate{}, compat::Effect::Confirmed);
  }
};

template <class T>
concept HasRegistryCommit = requires(const T& target) { target.commit(std::string{}, std::string{}); };
template <class T>
concept HasRegistryExclusionEdit = requires(const T& target) { target.addNextRegistryExclusion(std::string{}); };
static_assert(HasRegistryCommit<UwfRegistryMaintenanceTarget> && !HasRegistryExclusionEdit<UwfRegistryMaintenanceTarget>);
static_assert(!HasRegistryCommit<UwfMaintenanceRepository> && HasRegistryExclusionEdit<UwfMaintenanceRepository>);

class MaintenanceRepositoryTests final : public QObject {
  Q_OBJECT
 private slots:
  void automaticRomPauseUsesTheCurrentProtectedTarget_data() {
    QTest::addColumn<int>("change");
    QTest::addColumn<AutomaticCommitDisposition>("disposition");
    QTest::addColumn<bool>("explicitBlocked");
    QTest::newRow("loaded-rom") << 0 << AutomaticCommitDisposition::SkipReadOnlyMedia << true;
    QTest::newRow("next-rom-only") << 1 << AutomaticCommitDisposition::CheckDurability << false;
    QTest::newRow("current-filter-off") << 2 << AutomaticCommitDisposition::AlreadyPersistent << false;
    QTest::newRow("current-unprotected") << 3 << AutomaticCommitDisposition::AlreadyPersistent << false;
    QTest::newRow("next-filter-off") << 4 << AutomaticCommitDisposition::SkipReadOnlyMedia << true;
    QTest::newRow("next-rom-off") << 5 << AutomaticCommitDisposition::SkipReadOnlyMedia << true;
    QTest::newRow("next-volume-absent") << 6 << AutomaticCommitDisposition::SkipReadOnlyMedia << true;
    QTest::newRow("filter-change-disposition") << 7 << AutomaticCommitDisposition::CheckDurability << false;
    QTest::newRow("horm-preparation-disposition") << 8 << AutomaticCommitDisposition::SkipHormTransition << false;
    QTest::newRow("full-commit-remains-rom") << 9 << AutomaticCommitDisposition::SkipFullCommit << true;
    QTest::newRow("full-commit-overrides-filter-change") << 10 << AutomaticCommitDisposition::SkipFullCommit << true;
    QTest::newRow("horm-still-rejected") << 11 << AutomaticCommitDisposition::SkipHormActive << true;
    QTest::newRow("current-volume-absent") << 12 << AutomaticCommitDisposition::AlreadyPersistent << false;
    QTest::newRow("horm-disabled-auto-paused-manual-allowed") << 13 << AutomaticCommitDisposition::SkipHormTransition << false;
  }
  void automaticRomPauseUsesTheCurrentProtectedTarget() {
    QFETCH(int, change);
    QFETCH(AutomaticCommitDisposition, disposition);
    QFETCH(bool, explicitBlocked);
    constexpr auto id = test::application::fixtureVolumeId;
    uwf::simulation::FakeUwfBackend::State initial;
    initial.current.filterEnabled = true;
    initial.current.overlayFlags = 0x80 | compat::flags::readOnlyMedia;
    initial.current.volumes.emplace(
        id, uwf::simulation::FakeUwfBackend::VolumeConfiguration{.volume = {id, "C:", true, false, false}, .fileExclusions = {}, .swapfileSize = 0});
    initial.runtime.host.systemVolumeId = id;
    initial.next = initial.current;
    switch (change) {
      case 1:
        initial.current.overlayFlags = 0x80;
        break;
      case 2:
        initial.current.filterEnabled = false;
        break;
      case 3:
        initial.current.volumes[id].volume.protectedVolume = false;
        break;
      case 4:
        initial.next.filterEnabled = false;
        break;
      case 5:
        initial.next.overlayFlags = 0;
        break;
      case 6:
        initial.next.volumes.clear();
        break;
      case 7:
        initial.runtime.horm.romDisposition = compat::disposition::filterChange;
        break;
      case 8:
        initial.runtime.horm.romDisposition = compat::disposition::horm;
        break;
      case 9:
        initial.runtime.horm.romDisposition = compat::disposition::fullCommit;
        break;
      case 10:
        initial.runtime.horm.romDisposition = compat::disposition::fullCommit | compat::disposition::filterChange;
        break;
      case 11:
        initial.runtime.horm.enabled = true;
        break;
      case 12:
        initial.current.volumes.clear();
        break;
      case 13:
        initial.runtime.horm.romDisposition = compat::disposition::filterChange | compat::disposition::horm;
        break;
      default:
        break;
    }
    const auto backend = std::make_shared<uwf::simulation::FakeUwfBackend>(initial);
    const auto system = uwf::simulation::makeSimulatedUwf(backend);
    backend->clearTrace();
    const auto repository = uwfMaintenanceRepository(system);
    QCOMPARE(repository->automaticFileCommitDisposition(id), disposition);
    if (explicitBlocked) {
      QVERIFY_THROWS_EXCEPTION(OperationError, (void)repository->fileCommitRequirement(id));
      QVERIFY_THROWS_EXCEPTION(OperationError, (void)repository->registryCommitRequirement());
      if (disposition == AutomaticCommitDisposition::SkipFullCommit)
        QCOMPARE(repository->registryWriteRequirement(), CommitRequirement::alreadyPersistent());
      else
        QVERIFY_THROWS_EXCEPTION(OperationError, (void)repository->registryWriteRequirement());
    } else {
      const auto requirement =
          disposition == AutomaticCommitDisposition::AlreadyPersistent ? CommitRequirement::alreadyPersistent() : CommitRequirement::requiresUwfCommit();
      QCOMPARE(repository->fileCommitRequirement(id), requirement);
      QCOMPARE(repository->registryCommitRequirement(), requirement);
    }
    QCOMPARE(backend->snapshot(), initial);
    QVERIFY(backend->trace().empty());
  }
  void automaticRomPauseDoesNotHideUnavailableAdmission_data() {
    QTest::addColumn<int>("missing");
    QTest::newRow("current-filter") << 0;
    QTest::newRow("current-membership") << 1;
    QTest::newRow("current-protection") << 2;
    QTest::newRow("current-flags") << 3;
    QTest::newRow("rom-disposition") << 4;
    QTest::newRow("refresh-failed") << 5;
  }
  void automaticRomPauseDoesNotHideUnavailableAdmission() {
    QFETCH(int, missing);
    const auto system = std::make_shared<StateOnlyUwf>();
    auto& state = system->published;
    constexpr auto id = test::application::fixtureVolumeId;
    state.current.filterEnabled = true;
    state.current.overlayType = 0u;
    state.current.overlayFlags = compat::ObservedBitFacts::known(compat::flags::readOnlyMedia);
    state.current.volumes.emplace()[id].protectedVolume = true;
    state.runtime.horm = false;
    state.runtime.fullCommit = false;
    state.runtime.romDisposition = compat::BitFacts::known(0);
    switch (missing) {
      case 0:
        state.current.filterEnabled.reset();
        break;
      case 1:
        state.current.volumes.reset();
        break;
      case 2:
        state.current.volumes.findMutable(id)->protectedVolume.reset();
        break;
      case 3:
        state.current.overlayFlags = {};
        break;
      case 4:
        state.runtime.romDisposition = {};
        break;
      case 5:
        state.refreshFailure = compat::Failure{compat::ErrorKind::Unavailable, compat::Effect::None, "unavailable", {}};
        break;
    }
    const auto repository = uwfMaintenanceRepository(system);
    QCOMPARE(repository->automaticFileCommitDisposition(id), AutomaticCommitDisposition::Unavailable);
    QVERIFY_THROWS_EXCEPTION(OperationError, (void)repository->fileCommitRequirement(id));
    QVERIFY(system->writes.empty());
  }
  void automaticStagingRechecksRomAtEachStage_data() {
    QTest::addColumn<int>("transition");
    QTest::addColumn<int>("filesToCommit");
    QTest::addColumn<int>("pausedEntriesAtPreparation");
    QTest::addColumn<int>("pausedFilesAtPreparation");
    QTest::newRow("rom-before-scan") << 0 << 0 << 1 << 0;
    QTest::newRow("rom-before-commit-preparation") << 1 << 0 << 1 << 1;
    QTest::newRow("rom-before-file-commit") << 2 << 1 << 0 << 0;
    QTest::newRow("rom-ended-after-scan") << 3 << 1 << 0 << 0;
  }
  void automaticStagingRechecksRomAtEachStage() {
    QFETCH(int, transition);
    QFETCH(int, filesToCommit);
    QFETCH(int, pausedEntriesAtPreparation);
    QFETCH(int, pausedFilesAtPreparation);
    constexpr auto id = test::application::fixtureVolumeId;
    constexpr auto path = "\\saved.bin";
    uwf::simulation::FakeUwfBackend::State initial;
    initial.current.filterEnabled = true;
    initial.current.volumes.emplace(
        id, uwf::simulation::FakeUwfBackend::VolumeConfiguration{.volume = {id, "C:", true, false, false}, .fileExclusions = {}, .swapfileSize = 0});
    initial.runtime.host.fileMaintenancePrefixes[id] = "C:";
    initial.next = initial.current;
    const auto backend = std::make_shared<uwf::simulation::FakeUwfBackend>(initial);
    const auto system = uwf::simulation::makeSimulatedUwf(backend);
    backend->seedFile(id, path, "base");
    backend->writeFile(id, path, "changed");
    const auto setRom = [&](const bool enabled) {
      auto state = backend->snapshot();
      state.current.overlayFlags = enabled ? compat::flags::readOnlyMedia : 0;
      backend->seed(std::move(state));
      QVERIFY(system->refreshState().succeeded());
    };
    if (transition == 0 || transition == 3) setRom(true);
    const auto repository = uwfMaintenanceRepository(system);
    auto files = std::make_shared<Files>();
    files->system = backend;
    FileStagingCommitter committer(repository, files);
    const QList<FileStagingEntry> entries{{FileStagingKind::File, QStringLiteral("C:\\saved.bin")}};
    auto plan = committer.plan(entries);
    if (transition == 1) setRom(true);
    if (transition == 3) setRom(false);
    auto operation = committer.revalidate(plan);
    if (transition == 2) setRom(true);
    // Preparation accounts for entire paused selections and any files already
    // discovered within them. A later ROM change is observed per file instead.
    QCOMPARE(operation.totalFiles(), static_cast<std::size_t>(filesToCommit));
    QCOMPARE(operation.result().pausedEntries, static_cast<std::size_t>(pausedEntriesAtPreparation));
    QCOMPARE(operation.result().pausedFiles, static_cast<std::size_t>(pausedFilesAtPreparation));
    QCOMPARE(operation.result().committedFiles, std::size_t{0});
    QCOMPARE(backend->readFile(id, path), std::optional<std::string>{"base"});
    const auto before = backend->snapshot();
    backend->clearTrace();
    while (!operation.finished()) (void)operation.advance();
    QVERIFY(operation.result().succeeded());
    const bool resumed = transition == 3;
    QCOMPARE(operation.result().committedFiles, resumed ? std::size_t{1} : std::size_t{0});
    QCOMPARE(operation.result().pausedEntries, static_cast<std::size_t>(pausedEntriesAtPreparation));
    QCOMPARE(operation.result().pausedFiles, transition == 1 || transition == 2 ? std::size_t{1} : std::size_t{0});
    QCOMPARE(backend->readFile(id, path), std::optional<std::string>{resumed ? "changed" : "base"});
    QCOMPARE(backend->visibleFile(id, path), std::optional<std::string>{"changed"});
    if (!resumed) {
      QCOMPARE(backend->snapshot().durable, before.durable);
      QCOMPARE(backend->snapshot().overlay, before.overlay);
      QVERIFY(backend->trace().empty());
    }
  }
  void automaticCommitPauseRequiresConfirmedRetention_data() {
    QTest::addColumn<int>("change");
    QTest::addColumn<bool>("paused");
    QTest::newRow("preserved") << 0 << true;
    QTest::newRow("current-filter-off") << 1 << false;
    QTest::newRow("next-filter-off") << 2 << false;
    QTest::newRow("ram") << 3 << false;
    QTest::newRow("nonpersistent-disk") << 4 << false;
    QTest::newRow("reset-clear") << 5 << false;
    QTest::newRow("reset-unknown") << 6 << false;
    QTest::newRow("next-unprotected") << 7 << false;
    QTest::newRow("next-absent") << 8 << false;
    QTest::newRow("next-unobserved") << 9 << false;
    QTest::newRow("next-protection-unknown") << 10 << false;
    QTest::newRow("current-unprotected") << 11 << false;
    QTest::newRow("current-membership-unknown") << 12 << false;
    QTest::newRow("reset-saved-selector") << 13 << false;
    QTest::newRow("refresh-failed") << 14 << false;
  }
  void automaticCommitPauseRequiresConfirmedRetention() {
    QFETCH(int, change);
    QFETCH(bool, paused);
    const auto system = std::make_shared<StateOnlyUwf>();
    auto& state = system->published;
    constexpr auto id = test::application::fixtureVolumeId;
    state.current.filterEnabled = true;
    state.current.overlayType = 1u;
    state.current.overlayFlags = compat::ObservedBitFacts::known(compat::flags::persistent);
    state.runtime.resetState.set(0u);
    state.runtime.horm = false;
    state.current.volumes.emplace()[id].protectedVolume = true;
    state.next = state.current;
    switch (change) {
      case 1:
        state.current.filterEnabled = false;
        break;
      case 2:
        state.next.filterEnabled = false;
        break;
      case 3:
        state.current.overlayType = 0u;
        break;
      case 4:
        state.current.overlayFlags = compat::ObservedBitFacts::known(0);
        break;
      case 5:
        state.runtime.resetState.set(1u);
        break;
      case 6:
        state.runtime.resetState.reset();
        break;
      case 7:
        state.next.volumes.findMutable(id)->protectedVolume = false;
        break;
      case 8:
        state.next.volumes.emplace();
        break;
      case 9:
        state.next.volumes.reset();
        break;
      case 10:
        state.next.volumes.findMutable(id)->protectedVolume.reset();
        break;
      case 11:
        state.current.volumes.findMutable(id)->protectedVolume = false;
        break;
      case 12:
        state.current.volumes.reset();
        break;
      case 13:
        state.runtime.resetState.set(255u);
        break;
      case 14:
        state.refreshFailure = compat::Failure{compat::ErrorKind::Unavailable, compat::Effect::None, "unavailable", {}};
        break;
      default:
        break;
    }
    const auto repository = uwfMaintenanceRepository(system);
    const auto disposition = repository->automaticFileCommitDisposition(id);
    QCOMPARE(automaticFileCommitPaused(disposition), paused);
    if (paused) QCOMPARE(disposition, AutomaticCommitDisposition::SkipRetainedOverlay);
    QVERIFY(system->writes.empty());
    if (paused) QCOMPARE(repository->fileCommitRequirement(id), CommitRequirement::requiresUwfCommit());
  }
  void automaticPauseIsPerVolumeAndDoesNotBlockExplicitCommits() {
    class VolumeFiles final : public CommitTraversalSource {
     public:
      mutable int enumerations = 0;
      std::optional<CommitNode> inspect(const CommitNode& target) const override { return target; }
      bool exists(const CommitNode&) const override { return true; }
      std::string driveLetterForPath(const QString& path) const override { return path.left(2).toStdString(); }
      FileCommitTarget resolveFileTarget(const QString& path) const override {
        return test::application::memoryFileTarget(path, path.startsWith(u'C') ? test::application::fixtureVolumeId : test::application::otherFixtureVolumeId);
      }
      QString enumerateChildren(const CommitNode& target, std::stop_token, const CommitNodeVisitor&) const override {
        if (target.kind != CommitTargetKind::Folder) return {};
        ++enumerations;
        throw std::logic_error("The paused directory must not be enumerated");
      }
    };
    const auto system = std::make_shared<StateOnlyUwf>();
    auto& state = system->published;
    state.current.filterEnabled = true;
    state.current.overlayType = 1u;
    state.current.overlayFlags = compat::ObservedBitFacts::known(compat::flags::persistent);
    state.current.volumes.emplace();
    state.runtime.resetState.set(0u);
    state.runtime.horm = false;
    for (const auto& [id, drive] : std::array{std::pair{test::application::fixtureVolumeId, "C:"}, std::pair{test::application::otherFixtureVolumeId, "D:"}}) {
      auto& volume = state.current.volumes.upsert(id);
      volume.protectedVolume = true;
      volume.bindByDriveLetter = false;
      volume.driveLetter = drive;
      volume.fileExclusions = std::vector<std::string>{};
    }
    state.next = state.current;
    state.next.volumes.findMutable(test::application::otherFixtureVolumeId)->protectedVolume = false;
    const auto repository = uwfMaintenanceRepository(system);
    const auto source = std::make_shared<VolumeFiles>();
    FileStagingCommitter committer(repository, source);
    auto stagingPlan = committer.plan({{FileStagingKind::Directory, QStringLiteral("C:\\Keep")}, {FileStagingKind::File, QStringLiteral("D:\\Save.bin")}});
    auto operation = committer.revalidate(stagingPlan);
    while (!operation.finished()) (void)operation.advance();
    QVERIFY(operation.result().succeeded());
    QCOMPARE(operation.result().pausedEntries, std::size_t{1});
    QCOMPARE(operation.result().committedFiles, std::size_t{1});
    QCOMPARE(source->enumerations, 0);
    QCOMPARE(system->writes.size(), std::size_t{1});
    QCOMPARE(std::get<compat::CommitFile>(system->writes.front()).volume, std::string(test::application::otherFixtureVolumeId));

    CommitRequest request;
    std::shared_ptr<CommitBackend> backend;
    CommitWorkflow workflow(repository, {[&](const auto& submitted, auto prepared) {
                              request = submitted;
                              backend = std::move(prepared);
                            }},
                            source);
    workflow.commitFilePath(QStringLiteral("C:\\Manual.bin"));
    QVERIFY(backend);
    const auto plan = backend->prepare(request, {}, {}, {});
    QCOMPARE(plan.targets().size(), qsizetype{1});
    QVERIFY(backend->execute(request.target, CommitOperation::Persist).succeeded);
    QCOMPARE(system->writes.size(), std::size_t{2});
    QCOMPARE(std::get<compat::CommitFile>(system->writes.back()).volume, std::string(test::application::fixtureVolumeId));
  }
  void fullTraversalRefreshesScopeWithoutRebindingTheSelectedVolume() {
    auto repository = std::make_shared<Repository>();
    auto source = std::make_shared<ScanningFiles>();
    source->empty = true;
    CommitRequest request;
    std::shared_ptr<CommitBackend> backend;
    CommitWorkflow workflow(repository, {[&](const auto& submitted, auto prepared) {
                              request = submitted;
                              backend = std::move(prepared);
                            }},
                            source);
    workflow.commitFilePath(source->root);
    const auto empty = backend->prepare(request, {}, {}, {});
    QVERIFY(empty.targets().isEmpty());
    QVERIFY(empty.request.target.fileTarget);
    QCOMPARE(empty.request.target.fileTarget->volumeId, std::string(test::application::fixtureVolumeId));
    source->empty = false;
    request.preparationIntent = CommitPreparationIntent::TraverseScope;
    const auto current = backend->prepare(request, empty, {}, {});
    QCOMPARE(current.targets().size(), qsizetype{2});
    QCOMPARE(current.request.preparationIntent, CommitPreparationIntent::TraverseScope);
    QCOMPARE(current.request.target.fileTarget, empty.request.target.fileTarget);
    QCOMPARE(source->inspections[source->root], 2);
    QVERIFY(repository->target->committed.isEmpty());
    source->volume = test::application::otherFixtureVolumeId;
    QVERIFY_THROWS_EXCEPTION(OperationError, static_cast<void>(backend->prepare(request, current, {}, {})));
    QVERIFY(repository->target->committed.isEmpty());
  }
  void sharedLayerComposesAnOverlayOptionOnce() {
    uwf::simulation::FakeUwfBackend::State initial;
    initial.next.overlayFlags = 0x80;
    auto backend = std::make_shared<uwf::simulation::FakeUwfBackend>(initial);
    const auto system = simulation::makeSimulatedUwf(backend);
    backend->clearTrace();
    backend->clearPrimitiveRequests();
    const auto result = system->execute(compat::SetOverlayOption{compat::OverlayOption::ReadOnlyMedia, true});
    QVERIFY(result.succeeded());
    QCOMPARE(result.effect, compat::Effect::Confirmed);
    QCOMPARE(backend->snapshot().next.overlayFlags, std::uint32_t{0x80 | compat::flags::readOnlyMedia});
    const auto primitives = backend->primitiveRequests();
    QCOMPARE(primitives.size(), std::size_t{1});
    QVERIFY(std::holds_alternative<compat::SetNumber>(primitives.front()));
    QCOMPARE(std::get<compat::SetNumber>(primitives.front()).property, compat::NumberProperty::OverlayFlags);
    QCOMPARE(backend->trace().size(), std::size_t{1});
  }
  void maintenanceActionsAcceptTheirReceiptWithoutObservingOrConfirmingTheHost() {
    const auto backend = std::make_shared<StateOnlyUwf>();
    int hostReads = 0;
    OverlayMaintenanceReadOnlyPorts ports;

    ports.hormVolumeProtection = [&](std::stop_token) {
      ++hostReads;
      return OverlayHormVolumeProtection{};
    };

    ports.hibernationCapabilities = [&](std::stop_token) {
      ++hostReads;
      return OverlayHibernationCapabilities{};
    };
    const auto actions = uwfOverlayMaintenance(backend, {}, std::move(ports));
    // The literal operation port acknowledges its commands without publishing
    // result fields. Missing display observations cannot invalidate that receipt.
    const auto fullCommit = actions->fullCommit();
    QVERIFY(fullCommit.succeeded());
    QCOMPARE(fullCommit.effect, WriteEffect::Confirmed);
    QVERIFY(!fullCommit.snapshot.runtime.fullCommit);
    QVERIFY(actions->setHorm(true).succeeded());
    QVERIFY(actions->createSwap(QString::fromLatin1(test::application::fixtureVolumeId)).succeeded());
    QVERIFY(actions->snapshot().has_value());
    QCOMPARE(hostReads, 0);
    QCOMPARE(backend->writes.size(), std::size_t{3});
    QVERIFY(std::holds_alternative<compat::SetBoolean>(backend->writes[0]));
    QVERIFY(std::holds_alternative<compat::SetBoolean>(backend->writes[1]));
    QVERIFY(std::holds_alternative<compat::CreateSwapfile>(backend->writes[2]));
  }
  void runtimeDispositionAdmissionUsesPublishedFactsAcrossAllMaintenanceEntries() {
    const auto raw = std::make_shared<StateOnlyUwf>();
    auto facts = raw->state();
    facts.administrator = true;
    facts.current.filterEnabled = true;
    facts.current.volumes.emplace();
    facts.current.overlayFlags = compat::ObservedBitFacts::known(4);
    facts.runtime.horm = false;
    facts.runtime.romDisposition = compat::BitFacts::known(3);
    facts.runtime.fullCommit = false;
    facts.systemVolumeId = test::application::fixtureVolumeId;
    auto& volume = facts.current.volumes.upsert(test::application::fixtureVolumeId);
    volume.protectedVolume = true;
    volume.driveLetter = "C:";
    volume.bindByDriveLetter = false;
    volume.fileExclusions = std::vector<std::string>{};
    facts.targets[test::application::fixtureVolumeId].physicalDriveLetters = std::vector<std::string>{"C:"};
    facts.current.registryExclusions = std::vector<std::string>{};
    raw->updateState(facts);
    const auto system = std::make_shared<PrecheckedUwf>(raw);
    system->updateState(raw->state());
    const auto repository = uwfMaintenanceRepository(system);
    QCOMPARE(repository->fileCommitRequirement(test::application::fixtureVolumeId), CommitRequirement::requiresUwfCommit());
    QCOMPARE(repository->registryCommitRequirement(), CommitRequirement::requiresUwfCommit());
    const std::array requests{compat::Request{compat::CommitFile{test::application::fixtureVolumeId, "\\Exact"}},
                              compat::Request{compat::CommitFileDeletion{test::application::fixtureVolumeId, "\\Exact"}},
                              compat::Request{compat::CommitRegistry{"HKLM\\Software\\Exact", std::string("Value")}},
                              compat::Request{compat::CommitRegistryDeletion{"HKLM\\Software\\Exact", std::string("Value")}}};
    for (const auto& request : requests) {
      facts.fileObservation = compat::FileTargetObservation{
          request, compat::normalizeVolumeId(test::application::fixtureVolumeId), {10, compat::FileMaintenanceKind::File, false}};
      auto& target = facts.targets[test::application::fixtureVolumeId];
      target.persistentFileViewReady = true;
      system->updateState(facts);
      QVERIFY(std::holds_alternative<compat::Continue>(compat::solveUwfRequest(request, facts).decision));
      const auto result = system->execute(request);
      QVERIFY2(result.succeeded(), result.failure ? result.failure->message.c_str() : "");
    }
    QCOMPARE(raw->writes.size(), std::size_t{4});
    facts.fileObservation->request = requests.front();
    facts.targets[test::application::fixtureVolumeId].persistentFileViewReady = false;
    system->updateState(facts);
    const auto denied = compat::solveUwfRequest(requests.front(), facts);
    QVERIFY(std::holds_alternative<compat::Reject>(denied.decision));
    QCOMPARE(std::get<compat::Reject>(denied.decision).rule, compat::RuleId::PersistentFileViewUnavailable);
    QCOMPARE(system->execute(requests.front()).failure->kind, compat::ErrorKind::Unavailable);
    facts.targets[test::application::fixtureVolumeId].persistentFileViewReady = true;
    facts.runtime.romDisposition = {compat::disposition::fullCommit, compat::disposition::fullCommit};
    facts.runtime.fullCommit.reset();
    system->updateState(facts);
    const auto maintenance = uwfOverlayMaintenance(system)->snapshot();
    QVERIFY(maintenance);
    QCOMPARE(maintenance->runtime.fullCommit, std::optional{true});
    QVERIFY(!maintenance->runtime.romDisposition);
    QCOMPARE(system->execute(requests.front()).failure->kind, compat::ErrorKind::AccessDenied);
    QVERIFY_THROWS_EXCEPTION(OperationError, static_cast<void>(repository->registryCommitRequirement()));
    QCOMPARE(raw->writes.size(), std::size_t{4});
  }
  void preparationAndCommitUseOnlyPublishedState_data() {
    QTest::addColumn<QString>("configured");
    QTest::addColumn<QString>("mounted");
    QTest::newRow("known-empty-configured-letter") << QString::fromLatin1("") << QStringLiteral("C:");
    QTest::newRow("unknown-configured-letter") << QString{} << QStringLiteral("C:");
    QTest::newRow("different-configured-letter") << QStringLiteral("D:") << QStringLiteral("C:");
    QTest::newRow("unknown-mount") << QStringLiteral("C:") << QString{};
    QTest::newRow("known-unmounted") << QStringLiteral("C:") << QString::fromLatin1("");
  }
  void preparationAndCommitUseOnlyPublishedState() {
    QFETCH(QString, configured);
    QFETCH(QString, mounted);
    const auto backend = std::make_shared<StateOnlyUwf>();
    auto& state = backend->published;
    state.current.filterEnabled = true;
    state.current.volumes.emplace();
    state.runtime.horm = false;
    state.current.overlayFlags = compat::ObservedBitFacts::known(0);
    state.systemVolumeId = test::application::fixtureVolumeId;
    state.runtime.currentControlSet = 2u;
    state.current.registryExclusions = std::vector<std::string>{};
    state.next.registryExclusions = std::vector<std::string>{"HKLM\\Software\\NextOnly"};
    auto& volume = state.current.volumes.upsert(test::application::fixtureVolumeId);
    volume.protectedVolume = true;
    volume.bindByDriveLetter = false;
    if (!configured.isNull()) volume.driveLetter = configured.toStdString();
    if (!mounted.isNull()) {
      state.targets[test::application::fixtureVolumeId].physicalDriveLetters =
          mounted.isEmpty() ? std::vector<std::string>{} : std::vector<std::string>{mounted.toStdString()};
    }
    volume.fileExclusions = std::vector<std::string>{};
    // Physical, unregistered volumes must not become maintenance targets.
    state.targets[compat::normalizeVolumeId("Volume{aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee}")].physicalDriveLetters = std::vector<std::string>{"Z:"};
    const auto repository = uwfMaintenanceRepository(backend);
    QCOMPARE(repository->fileCommitRequirement(test::application::fixtureVolumeId), CommitRequirement::requiresUwfCommit());
    QCOMPARE(repository->registryCommitRequirement(), CommitRequirement::requiresUwfCommit());
    const auto targets = repository->prepareVolumeTargets();
    QCOMPARE(targets.size(), std::size_t{1});
    QCOMPARE(targets.front()->volume().driveLetter, configured.toStdString());
    QCOMPARE(targets.front()->volume().physicalDriveLetter, mounted.isNull() ? std::nullopt : std::optional<std::string>{mounted.toStdString()});
    QVERIFY(targets.front()->exclusions().empty());
    const auto registry = repository->prepareRegistryMaintenance();
    QVERIFY(registry->exclusions().empty());
    QCOMPARE(registry->currentControlSet(), std::uint32_t{2});
    QCOMPARE(repository->nextRegistryExclusions(), std::vector<std::string>{"HKLM\\Software\\NextOnly"});
    QVERIFY(backend->writes.empty());
    const bool unmounted = !mounted.isNull() && mounted.isEmpty();
    if (unmounted) QVERIFY_THROWS_EXCEPTION(std::invalid_argument, (void)targets.front()->commitFile("C:\\Exact"));
    if (configured == QStringLiteral("D:")) QVERIFY_THROWS_EXCEPTION(std::invalid_argument, (void)targets.front()->commitFileDeletion("D:\\Gone"));
    QCOMPARE(targets.front()->commitFile(unmounted ? "\\Exact" : "C:\\Exact"), WriteEffect::Confirmed);
    QCOMPARE(targets.front()->commitFileDeletion(unmounted ? "\\Gone" : "C:\\Gone"), WriteEffect::Confirmed);
    QCOMPARE(registry->commit("HKLM\\Software\\Exact", "Value"), WriteEffect::Confirmed);
    QCOMPARE(registry->commitDeletion("HKLM\\Software\\Gone", std::nullopt), WriteEffect::Confirmed);
    QCOMPARE(backend->writes.size(), std::size_t{4});
    QVERIFY(std::holds_alternative<compat::CommitFile>(backend->writes[0]));
    QVERIFY(std::holds_alternative<compat::CommitFileDeletion>(backend->writes[1]));
    QVERIFY(std::holds_alternative<compat::CommitRegistry>(backend->writes[2]));
    QVERIFY(std::holds_alternative<compat::CommitRegistryDeletion>(backend->writes[3]));
  }
  void stagedCommitsUseFreshSnapshotHandlesWithoutProviderReads() {
    const auto raw = std::make_shared<StateOnlyUwf>();
    auto& facts = raw->published;
    const auto id = test::application::fixtureVolumeId;
    facts.current.filterEnabled = true;
    facts.current.volumes.emplace();
    facts.current.overlayFlags = compat::ObservedBitFacts::known(0);
    facts.runtime.horm = false;
    facts.systemVolumeId = id;
    facts.current.registryExclusions = std::vector<std::string>{};
    auto& volume = facts.current.volumes.upsert(id);
    volume.protectedVolume = true;
    volume.bindByDriveLetter = false;
    volume.driveLetter = "C:";
    volume.fileExclusions = std::vector<std::string>{};
    facts.targets[id].physicalDriveLetters = std::vector<std::string>{"C:"};
    // Unrelated lists belong to the same publication; per-file admission must
    // retain its handle rather than materializing those lists for every item.
    facts.next.registryExclusions = std::vector<std::string>(2048, "HKLM\\Software\\Unrelated");
    const auto system = std::make_shared<PrecheckedUwf>(raw);
    system->updateState(facts);
    const auto publication = system->stateSnapshot();
    const auto repository = uwfMaintenanceRepository(system);
    FileStagingCommitter committer(repository, std::make_shared<ScanningFiles>());
    auto stagingPlan = committer.plan({{FileStagingKind::Directory, "C:\\Scan"}});
    auto operation = committer.revalidate(stagingPlan);
    QCOMPARE(operation.totalFiles(), std::size_t{2});
    (void)operation.advance();
    QCOMPARE(operation.result().committedFiles, std::size_t{1});
    QCOMPARE(system->stateSnapshot().get(), publication.get());
    auto updated = system->state();
    updated.current.filterEnabled = false;
    system->updateState(std::move(updated));
    (void)operation.advance();
    QVERIFY(operation.finished());
    QCOMPARE(operation.result().committedFiles, std::size_t{1});
    QCOMPARE(operation.result().skippedFiles, std::size_t{1});
    QCOMPARE(raw->writes.size(), std::size_t{1});
    QCOMPARE(publication->current.filterEnabled, std::optional{true});
  }
  void registryBatchRechecksTheCurrentSnapshotBetweenValues() {
    const auto raw = std::make_shared<StateOnlyUwf>();
    auto& facts = raw->published;
    const auto id = test::application::fixtureVolumeId;
    facts.current.filterEnabled = true;
    facts.current.volumes.emplace();
    facts.current.overlayFlags = compat::ObservedBitFacts::known(0);
    facts.current.registryExclusions = std::vector<std::string>{};
    facts.runtime.horm = false;
    facts.systemVolumeId = id;
    facts.current.volumes.upsert(id).protectedVolume = true;
    const auto system = std::make_shared<PrecheckedUwf>(raw);
    system->updateState(facts);
    const auto original = system->stateSnapshot();
    raw->afterWrite = [&] {
      auto changed = system->state();
      changed.runtime.horm = true;
      system->updateState(std::move(changed));
    };
    const RegistryBatchCommitter committer(uwfMaintenanceRepository(system));
    const auto result = committer.commit({{"HKLM\\Software\\Exact", "first"}, {"HKLM\\Software\\Exact", "second"}});
    QCOMPARE(result.committed, std::size_t{1});
    QCOMPARE(result.failures.size(), std::size_t{1});
    QCOMPARE(raw->writes.size(), std::size_t{1});
    QCOMPARE(original->runtime.horm, std::optional{false});
    QCOMPARE(system->stateSnapshot()->runtime.horm, std::optional{true});
  }
  void missingPublishedStateIsNotKnownEmptyOrUnprotected() {
    const auto backend = std::make_shared<StateOnlyUwf>();
    const auto repository = uwfMaintenanceRepository(backend);
    QVERIFY_THROWS_EXCEPTION(OperationError, (void)repository->fileCommitRequirement(test::application::fixtureVolumeId));
    QVERIFY_THROWS_EXCEPTION(OperationError, (void)repository->prepareVolumeTargets());
    QVERIFY_THROWS_EXCEPTION(OperationError, (void)repository->prepareRegistryMaintenance()->exclusions());
    QVERIFY_THROWS_EXCEPTION(OperationError, (void)repository->nextRegistryExclusions());
    backend->published.current.filterEnabled = true;
    QVERIFY_THROWS_EXCEPTION(OperationError, (void)repository->fileCommitRequirement(test::application::fixtureVolumeId));
    backend->published.current.volumes.emplace();
    QCOMPARE(repository->fileCommitRequirement(test::application::fixtureVolumeId), CommitRequirement::alreadyPersistent());
    QVERIFY(repository->prepareVolumeTargets().empty());
    backend->published.current.registryExclusions = std::vector<std::string>{};
    QVERIFY(repository->prepareRegistryMaintenance()->exclusions().empty());
    QVERIFY(backend->writes.empty());
  }
  void workflowRejectsIdentityLossBeforeObservationOrExecution_data() {
    QTest::addColumn<int>("field");
    QTest::addColumn<bool>("deleting");
    QTest::addColumn<QString>("invalid");
    const std::array fields{"path", "value-name", "bound-relative-path"};
    const std::array invalid{QString(QChar(char16_t{0xd800})), QString(QChar(char16_t{0xdc00})), QString(u'X') + QChar::Null + u'Y'};
    for (std::size_t field = 0; field < fields.size(); ++field)
      for (const bool deleting : {false, true})
        for (std::size_t text = 0; text < invalid.size(); ++text)
          QTest::newRow(qUtf8Printable(QStringLiteral("%1/delete-%2/text-%3").arg(fields[field]).arg(deleting).arg(text)))
              << static_cast<int>(field) << deleting << invalid[text];
  }
  void workflowRejectsIdentityLossBeforeObservationOrExecution() {
    QFETCH(int, field);
    QFETCH(bool, deleting);
    QFETCH(QString, invalid);
    const auto repository = std::make_shared<Repository>();
    CommitRequest request;
    std::shared_ptr<CommitBackend> backend;
    CommitWorkflow workflow(repository, {[&](const auto& submitted, auto prepared) {
                              request = submitted;
                              backend = std::move(prepared);
                            }},
                            std::make_shared<Files>());
    const auto file = QStringLiteral("C:\\Exact") + (field == 0 ? invalid : QString{});
    if (field == 1) {
      const auto name = QStringLiteral("Exact") + invalid;
      if (deleting)
        workflow.commitRegistryDeletionKey(QStringLiteral("HKLM\\Software\\Exact"), name);
      else
        workflow.commitRegistryKey(QStringLiteral("HKLM\\Software\\Exact"), name);
    } else if (deleting) {
      workflow.commitFileDeletionPath(file);
    } else {
      workflow.commitFilePath(file);
    }
    QVERIFY(backend);
    if (field == 2) request.target.fileTarget = FileCommitTarget{test::application::fixtureVolumeId, QStringLiteral("\\Exact") + invalid};
    // The dialog may display the exact selection. Its worker must reject it
    // before preparing provider records, and execution must enforce the same
    // boundary even when given a target independently of preparation.
    QVERIFY_THROWS_EXCEPTION(OperationError, (void)backend->prepare(request, {}, {}, {}));
    QVERIFY_THROWS_EXCEPTION(OperationError, (void)backend->execute(request.target, request.operation));
    QCOMPARE(repository->registryReads, 0);
    QCOMPARE(repository->volumeReads, 0);
    QCOMPARE(repository->keys->commits, 0);
    QVERIFY(repository->target->committed.isEmpty());
  }
  void registryCapabilitiesFixTheirOwnSession() {
    const auto backend = std::make_shared<uwf::simulation::FakeUwfBackend>();
    const auto system = uwf::simulation::makeSimulatedUwf(backend);
    auto state = backend->snapshot();
    state.current.filterEnabled = true;
    state.runtime.host.systemVolumeId = test::application::fixtureVolumeId;
    state.current.volumes.emplace(test::application::fixtureVolumeId,
                                  uwf::simulation::FakeUwfBackend::VolumeConfiguration{
                                      .volume = {test::application::fixtureVolumeId, "C:", true, false, false}, .fileExclusions = {}, .swapfileSize = 0});
    state.current.registryExclusions = {"HKEY_LOCAL_MACHINE\\SOFTWARE\\CurrentOnly"};
    state.next.registryExclusions = {"HKEY_LOCAL_MACHINE\\SOFTWARE\\NextOnly"};
    backend->seed(state);
    QVERIFY(system->refreshState().succeeded());
    const auto repository = uwfMaintenanceRepository(system);
    const auto current = repository->prepareRegistryMaintenance();
    QCOMPARE(current->exclusions(), state.current.registryExclusions);
    QCOMPARE(repository->nextRegistryExclusions(), state.next.registryExclusions);
    const std::string addition = "HKEY_LOCAL_MACHINE\\SOFTWARE\\NewNext";
    repository->addNextRegistryExclusion(addition);
    QCOMPARE(current->exclusions(), state.current.registryExclusions);
    const auto configured = repository->nextRegistryExclusions();
    QVERIFY(std::ranges::find(configured, addition) != configured.end());
    backend->seedRegistryValue(addition, "", "before");
    backend->writeRegistryValue(addition, "", "after");
    QCOMPARE(backend->readRegistryValue(addition, ""), std::optional<std::string>{"before"});
    QCOMPARE(current->commit(addition, ""), WriteEffect::Confirmed);
    QCOMPARE(backend->readRegistryValue(addition, ""), std::optional<std::string>{"after"});
  }
  void configuredVolumesWithTheSameDriveKeepTheirIdentityAndRejectAStaleMapping() {
    constexpr auto first = test::application::fixtureVolumeId;
    constexpr auto second = test::application::otherFixtureVolumeId;
    uwf::simulation::FakeUwfBackend::State initial;
    initial.current.filterEnabled = true;
    for (const auto id : {first, second})
      initial.current.volumes.emplace(
          id, uwf::simulation::FakeUwfBackend::VolumeConfiguration{.volume = {id, "C:", true, false, false}, .fileExclusions = {}, .swapfileSize = 0});
    initial.runtime.host.fileMaintenancePrefixes = {{first, "C:"}, {second, "D:"}};
    initial.next = initial.current;
    const auto backend = std::make_shared<uwf::simulation::FakeUwfBackend>(initial);
    const auto system = uwf::simulation::makeSimulatedUwf(backend);
    for (const auto id : {first, second}) {
      backend->seedFile(id, "\\same.bin", std::string("base-") + id);
      backend->writeFile(id, "\\same.bin", std::string("changed-") + id);
    }
    const auto repository = uwfMaintenanceRepository(system);
    const auto targets = repository->prepareVolumeTargets();
    QCOMPARE(targets.size(), std::size_t{2});
    std::vector<std::string> identities;
    for (const auto& target : targets) {
      const auto id = compat::normalizeVolumeId(target->volume().volumeName);
      identities.push_back(id);
      QCOMPARE(repository->fileCommitRequirement(id), CommitRequirement::requiresUwfCommit());
      if (id == first) {
        QCOMPARE(target->commitFile("\\same.bin"), WriteEffect::Confirmed);
      } else {
        try {
          (void)target->commitFile("\\same.bin");
          QFAIL("A stale configured drive must not submit another physical target");
        } catch (const OperationError& error) {
          QCOMPARE(error.failureKind(), OperationFailureKind::Conflict);
          QCOMPARE(error.writeEffect(), WriteEffect::None);
        }
      }
    }
    std::ranges::sort(identities);
    auto expected = std::vector<std::string>{first, second};
    std::ranges::sort(expected);
    QCOMPARE(identities, expected);
    QCOMPARE(backend->readFile(first, "\\same.bin"), std::optional<std::string>{std::string("changed-") + first});
    QCOMPARE(backend->readFile(second, "\\same.bin"), std::optional<std::string>{std::string("base-") + second});
  }
  void successfulBatchCountersDoNotInventSubmittedWriteEffects() {
    for (const auto receipt : {WriteEffect::None, WriteEffect::Confirmed}) {
      const auto repository = std::make_shared<Repository>();
      repository->keys->receipt = receipt;
      const RegistryBatchCommitter registry(repository);
      const auto registryResult = registry.commit({{"HKLM\\SOFTWARE\\Test", "Value"}});
      QCOMPARE(registryResult.committed, std::size_t{1});
      QCOMPARE(registryResult.writeEffect(), receipt);
      repository->target->receipt = receipt;
      FileStagingCommitter staging(repository, std::make_shared<Files>());
      auto stagingPlan = staging.plan({{FileStagingKind::File, "C:\\receipt.bin"}});
      auto operation = staging.revalidate(stagingPlan);
      (void)operation.advance();
      QCOMPARE(operation.result().committedFiles, std::size_t{1});
      QCOMPARE(operation.result().writeEffect(), receipt);
    }
  }
  void workflowReusesEnumeratedIdentitiesAndRevalidatesBeforeExecution_data() {
    QTest::addColumn<bool>("directory");
    QTest::newRow("selected-file") << false;
    QTest::newRow("selected-directory") << true;
  }
  void workflowReusesEnumeratedIdentitiesAndRevalidatesBeforeExecution() {
    QFETCH(bool, directory);
    auto repository = std::make_shared<Repository>();
    auto source = std::make_shared<ScanningFiles>();
    CommitRequest request;
    std::shared_ptr<CommitBackend> prepared;
    CommitWorkflow workflow(repository, {[&](const auto& submitted, auto backend) {
                              request = submitted;
                              prepared = std::move(backend);
                            }},
                            source);
    workflow.commitFilePath(directory ? source->root : source->leaf);
    const auto plan = prepared->prepare(request, {}, {}, {});
    const auto targets = plan.targets();
    QCOMPARE(plan.progress().failed, qsizetype{0});
    QCOMPARE(targets.size(), directory ? qsizetype{2} : qsizetype{1});
    QCOMPARE(source->resolutions, 1);
    QCOMPARE(source->inspections.size(), directory ? std::size_t{4} : std::size_t{1});
    for (const auto& [path, count] : source->inspections) {
      Q_UNUSED(path);
      QCOMPARE(count, 1);
    }
    QCOMPARE(repository->volumeReads, 1);
    QVERIFY(repository->target->committed.isEmpty());
    for (const auto& target : targets) {
      QVERIFY(target.fileTarget);
      QCOMPARE(target.fileTarget->volumeId, std::string(test::application::fixtureVolumeId));
      QCOMPARE(target.fileTarget->relativePath, test::application::memoryFileTarget(target.path).relativePath);
    }

    const auto selected = targets.front();
    const auto result = prepared->execute(selected, CommitOperation::Persist);
    QVERIFY(result.succeeded);
    QCOMPARE(source->resolutions, 2);
    QCOMPARE(repository->target->committed, QStringList{selected.fileTarget->relativePath});
    source->volume = test::application::otherFixtureVolumeId;
    const auto rebound = prepared->execute(selected, CommitOperation::Persist);
    QVERIFY(!rebound.succeeded);
    QCOMPARE(rebound.failureKind, OperationFailureKind::Conflict);
    QCOMPARE(rebound.failureEffect, WriteEffect::None);
    QCOMPARE(source->resolutions, 3);
    QCOMPARE(repository->target->committed.size(), qsizetype{1});
  }
  void preparationRetryRevalidatesFailedBindingsWithoutRewalkingCompletedSiblings() {
    auto repository = std::make_shared<Repository>();
    auto source = std::make_shared<ScanningFiles>();
    source->failBranch = true;
    CommitRequest request;
    std::shared_ptr<CommitBackend> prepared;
    CommitWorkflow workflow(repository, {[&](const auto& submitted, auto backend) {
                              request = submitted;
                              prepared = std::move(backend);
                            }},
                            source);
    workflow.commitFilePath(source->root);
    auto plan = prepared->prepare(request, {}, {}, {});
    QCOMPARE(plan.progress().failed, qsizetype{1});
    QCOMPARE(source->resolutions, 1);
    source->failBranch = false;
    plan = prepared->prepare(request, std::move(plan), {}, {});
    QCOMPARE(plan.progress().failed, qsizetype{0});
    QCOMPARE(plan.targets().size(), qsizetype{2});
    QCOMPARE(source->resolutions, 3);  // Selected root and the failed directory get one new boundary check each.
    QCOMPARE(source->inspections[source->root], 1);
    QCOMPARE(source->inspections[source->branch], 2);
    QCOMPARE(source->inspections[source->leaf], 1);
    QCOMPARE(source->inspections[source->nested], 1);
  }
  void aReboundDriveCannotCommitAnotherGuidAtTheSameRelativePath() {
    auto repository = std::make_shared<Repository>();
    auto source = std::make_shared<Files>();
    CommitRequest request;
    std::shared_ptr<CommitBackend> prepared;
    CommitWorkflow workflow(repository, {[&](const auto& submitted, auto backend) {
                              request = submitted;
                              prepared = std::move(backend);
                            }},
                            source);
    workflow.commitFilePath(QStringLiteral("C:\\same.bin"));
    const auto plan = prepared->prepare(request, {}, {}, {});
    QCOMPARE(plan.targets().size(), 1);
    const auto selected = plan.targets().constFirst();
    QVERIFY(selected.fileTarget);
    QCOMPARE(selected.fileTarget->volumeId, std::string(test::application::fixtureVolumeId));
    QCOMPARE(selected.fileTarget->relativePath, QStringLiteral("\\same.bin"));
    source->volume = test::application::otherFixtureVolumeId;
    const auto result = prepared->execute(selected, CommitOperation::Persist);
    QVERIFY(!result.succeeded);
    QCOMPARE(result.failureKind, OperationFailureKind::Conflict);
    QCOMPARE(result.failureEffect, WriteEffect::None);
    QVERIFY(repository->target->committed.empty());
    QCOMPARE(repository->volumeReads, 1);
  }
  void unprotectedRomFileSkipsWithoutGlobalInventoryOrModeReads() {
    for (const bool horm : {false, true}) {
      constexpr auto selectedVolume = test::application::fixtureVolumeId;
      uwf::simulation::FakeUwfBackend::State initial;
      initial.current.filterEnabled = true;
      initial.current.overlayFlags = compat::flags::readOnlyMedia;
      initial.runtime.horm.enabled = horm;
      initial.current.volumes.emplace(selectedVolume, uwf::simulation::FakeUwfBackend::VolumeConfiguration{
                                                          .volume = {selectedVolume, "C:", false, false, false}, .fileExclusions = {}, .swapfileSize = 0});
      initial.current.volumes.emplace(
          test::application::otherFixtureVolumeId,
          uwf::simulation::FakeUwfBackend::VolumeConfiguration{
              .volume = {test::application::otherFixtureVolumeId, "D:", true, false, false}, .fileExclusions = {}, .swapfileSize = 0});
      initial.next = initial.current;
      const auto systemBackend = std::make_shared<uwf::simulation::FakeUwfBackend>(initial);
      const auto system = uwf::simulation::makeSimulatedUwf(systemBackend);
      systemBackend->clearTrace();
      const auto repository = uwfMaintenanceRepository(system);
      QCOMPARE(repository->fileCommitRequirement(selectedVolume), CommitRequirement::alreadyPersistent());
      CommitRequest request;
      std::shared_ptr<CommitBackend> prepared;
      CommitWorkflow workflow(repository, {[&](const auto& submitted, auto backend) {
                                request = submitted;
                                prepared = std::move(backend);
                              }},
                              std::make_shared<Files>());
      workflow.commitFilePath(QStringLiteral("C:\\already-persistent.bin"));
      const auto plan = prepared->prepare(request, {}, {}, {});
      QVERIFY(plan.targets().empty());
      QCOMPARE(plan.records.front().status, TraversalStatus::Skipped);
      workflow.commitFileDeletionPath(QStringLiteral("C:\\already-persistent.bin"));
      try {
        (void)prepared->prepare(request, {}, {}, {});
        QFAIL("UWF cannot delete an already persistent file target");
      } catch (const OperationError& error) {
        QCOMPARE(error.failureKind(), OperationFailureKind::Conflict);
        QCOMPARE(error.writeEffect(), WriteEffect::None);
      }
      for (const auto& entry : systemBackend->trace()) {
        QVERIFY(!compat::isWrite(entry.request));
        QVERIFY(!std::holds_alternative<compat::GetVolumes>(entry.request));
        QVERIFY(!std::holds_alternative<compat::GetNumber>(entry.request));
        if (const auto* boolean = std::get_if<compat::GetBoolean>(&entry.request)) QVERIFY(boolean->property != compat::BooleanProperty::HormEnabled);
        if (const auto* volume = std::get_if<compat::GetVolumeProperty>(&entry.request)) QCOMPARE(volume->volume, std::string(selectedVolume));
      }
    }
  }
  void defaultRegistryValueIntentDoesNotBecomeWholeKeyTraversal() {
    constexpr auto volume = test::application::fixtureVolumeId;
    const auto key = QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\DefaultIntent");
    const auto child = key + QStringLiteral("\\Child");
    uwf::simulation::FakeUwfBackend::State initial;
    initial.current.filterEnabled = true;
    initial.runtime.host.systemVolumeId = volume;
    initial.current.volumes.emplace(
        volume, uwf::simulation::FakeUwfBackend::VolumeConfiguration{.volume = {volume, "C:", true, false, false}, .fileExclusions = {}, .swapfileSize = 0});
    initial.next = initial.current;
    const auto systemBackend = std::make_shared<uwf::simulation::FakeUwfBackend>(initial);
    const auto system = uwf::simulation::makeSimulatedUwf(systemBackend);
    systemBackend->seedRegistryValue(key.toStdString(), "", "default-base");
    systemBackend->seedRegistryValue(key.toStdString(), "Named", "named-base");
    systemBackend->seedRegistryValue(child.toStdString(), "ChildValue", "child-base");
    systemBackend->writeRegistryValue(key.toStdString(), "", "default-target");
    systemBackend->writeRegistryValue(key.toStdString(), "Named", "named-overlay");
    systemBackend->writeRegistryValue(child.toStdString(), "ChildValue", "child-overlay");
    auto source = std::make_shared<RegistryValues>();
    source->system = systemBackend;
    source->key = key;
    source->names = {QString{}, QStringLiteral("Named")};
    source->subkeys = {child};
    source->valuesByKey[child] = {QStringLiteral("ChildValue")};
    CommitRequest request;
    std::shared_ptr<CommitBackend> prepared;
    CommitWorkflow workflow(uwfMaintenanceRepository(system), {[&](const auto& submitted, auto backend) {
                              request = submitted;
                              prepared = std::move(backend);
                            }},
                            source);
    workflow.commitRegistryKey(key, std::optional<QString>{QString{}});
    QCOMPARE(request.target.kind, CommitTargetKind::RegistryValue);
    QVERIFY(request.target.valueName.isEmpty());
    const auto plan = prepared->prepare(request, {}, {}, {});
    QCOMPARE(source->treeReads, 0);
    QCOMPARE(plan.targets().size(), 1);
    systemBackend->clearTrace();
    QVERIFY(prepared->execute(plan.targets().constFirst(), CommitOperation::Persist).succeeded);
    int commits = 0;
    for (const auto& entry : systemBackend->trace())
      if (const auto* commit = std::get_if<compat::CommitRegistry>(&entry.request)) {
        ++commits;
        QCOMPARE(commit->key, key.toStdString());
        QCOMPARE(commit->valueName, std::optional<std::string>{std::string{}});
      }
    QCOMPARE(commits, 1);
    workflow.commitRegistryDeletionKey(key, std::optional<QString>{QString{}});
    systemBackend->clearTrace();
    try {
      (void)prepared->prepare(request, {}, {}, {});
      QFAIL("A selected default value cannot become whole-key deletion");
    } catch (const OperationError& error) {
      QCOMPARE(error.failureKind(), OperationFailureKind::Unsupported);
      QCOMPARE(error.writeEffect(), WriteEffect::None);
    }
    for (const auto& entry : systemBackend->trace()) QVERIFY(!compat::isWrite(entry.request));
    systemBackend->simulateRestart();
    QCOMPARE(systemBackend->visibleRegistryValue(key.toStdString(), ""), std::optional<std::string>{"default-target"});
    QCOMPARE(systemBackend->visibleRegistryValue(key.toStdString(), "Named"), std::optional<std::string>{"named-base"});
    QCOMPARE(systemBackend->visibleRegistryValue(child.toStdString(), "ChildValue"), std::optional<std::string>{"child-base"});
  }
  void maintenanceAdmissionUsesLiveCurrentFacts_data() {
    QTest::addColumn<AdmissionOperation>("operation");
    QTest::addColumn<bool>("currentRom");
    QTest::addColumn<bool>("nextRom");
    QTest::addColumn<bool>("horm");
    QTest::addColumn<bool>("fullCommit");
    const std::array operations{
        std::pair{"prepare-file", AdmissionOperation::PrepareFile},      std::pair{"prepare-registry", AdmissionOperation::PrepareRegistry},
        std::pair{"registry-write", AdmissionOperation::RegistryWrite},  std::pair{"commit-file", AdmissionOperation::CommitFile},
        std::pair{"delete-file", AdmissionOperation::DeleteFile},        std::pair{"commit-registry", AdmissionOperation::CommitRegistry},
        std::pair{"delete-registry", AdmissionOperation::DeleteRegistry}};
    for (const auto& [name, operation] : operations)
      for (const bool currentRom : {false, true})
        for (const bool nextRom : {false, true})
          for (const bool horm : {false, true})
            for (const bool fullCommit : {false, true}) {
              if (fullCommit && (!currentRom || horm)) continue;
              const auto row = QStringLiteral("%1/current-rom-%2/next-rom-%3/horm-%4/full-%5")
                                   .arg(QString::fromLatin1(name))
                                   .arg(currentRom)
                                   .arg(nextRom)
                                   .arg(horm)
                                   .arg(fullCommit);
              QTest::newRow(qUtf8Printable(row)) << operation << currentRom << nextRom << horm << fullCommit;
            }
  }
  void maintenanceAdmissionUsesLiveCurrentFacts() {
    QFETCH(AdmissionOperation, operation);
    QFETCH(bool, currentRom);
    QFETCH(bool, nextRom);
    QFETCH(bool, horm);
    QFETCH(bool, fullCommit);
    constexpr auto volume = "11111111-2222-3333-4444-555555555555";
    constexpr auto path = "\\file.txt";
    constexpr auto key = "HKEY_LOCAL_MACHINE\\SOFTWARE\\LiveAdmission";
    uwf::simulation::FakeUwfBackend::State initial;
    initial.current.filterEnabled = true;
    initial.runtime.host.fileMaintenancePrefixes[volume] = "C:";
    initial.current.volumes.emplace(
        volume, uwf::simulation::FakeUwfBackend::VolumeConfiguration{.volume = {volume, "C:", true, false, false}, .fileExclusions = {}, .swapfileSize = 0});
    initial.runtime.host.systemVolumeId = volume;
    initial.next = initial.current;
    const auto backend = std::make_shared<uwf::simulation::FakeUwfBackend>(initial);
    const auto system = uwf::simulation::makeSimulatedUwf(backend);
    backend->seedFile(volume, path, "base");
    backend->writeFile(volume, path, "changed");
    backend->seedRegistryValue(key, "Setting", "base");
    backend->writeRegistryValue(key, "Setting", "changed");
    const auto repository = uwfMaintenanceRepository(system);
    QCOMPARE(repository->fileCommitRequirement(test::application::fixtureVolumeId), CommitRequirement::requiresUwfCommit());
    QCOMPARE(repository->registryCommitRequirement(), CommitRequirement::requiresUwfCommit());
    const auto fileTarget = repository->prepareVolumeTargets().front();
    const auto registryTarget = repository->prepareRegistryMaintenance();
    // Prepared targets must still enforce the application's persistence
    // requirement when Current facts change before execution.
    auto live = backend->snapshot();
    constexpr std::uint32_t opaqueFlag = 0x80;
    live.current.overlayFlags = opaqueFlag | (currentRom ? compat::flags::readOnlyMedia : 0);
    live.next.overlayFlags = opaqueFlag | (nextRom ? compat::flags::readOnlyMedia : 0);
    live.runtime.horm.enabled = horm;
    live.runtime.horm.romDisposition = fullCommit ? 4 : 0;
    backend->seed(live);
    QVERIFY(system->refreshState().succeeded());
    const auto publication = system->stateSnapshot();
    backend->clearTrace();
    const auto execute = [&] {
      switch (operation) {
        case AdmissionOperation::PrepareFile:
          QCOMPARE(repository->fileCommitRequirement(test::application::fixtureVolumeId), CommitRequirement::requiresUwfCommit());
          break;
        case AdmissionOperation::PrepareRegistry:
          QCOMPARE(repository->registryCommitRequirement(), CommitRequirement::requiresUwfCommit());
          break;
        case AdmissionOperation::RegistryWrite:
          QCOMPARE(repository->registryWriteRequirement(), fullCommit ? CommitRequirement::alreadyPersistent() : CommitRequirement::requiresUwfCommit());
          break;
        case AdmissionOperation::CommitFile:
          fileTarget->commitFile(path);
          break;
        case AdmissionOperation::DeleteFile:
          fileTarget->commitFileDeletion(path);
          break;
        case AdmissionOperation::CommitRegistry:
          registryTarget->commit(key, "Setting");
          break;
        case AdmissionOperation::DeleteRegistry:
          registryTarget->commitDeletion(key, std::string("Setting"));
          break;
      }
    };
    const bool allowedUnderFullCommit =
        !horm && fullCommit && (operation == AdmissionOperation::RegistryWrite || operation == AdmissionOperation::DeleteRegistry);
    if ((currentRom || horm) && !allowedUnderFullCommit) {
      QVERIFY_THROWS_EXCEPTION(OperationError, execute());
      QCOMPARE(backend->snapshot(), live);
      for (const auto& entry : backend->trace()) QVERIFY(!compat::isWrite(entry.request));
    } else {
      execute();
    }
    QCOMPARE(system->stateSnapshot().get(), publication.get());
    for (const auto& entry : backend->trace())
      if (const auto* read = std::get_if<compat::GetNumber>(&entry.request); read && read->property == compat::NumberProperty::OverlayFlags)
        QCOMPARE(read->session, compat::Session::Current);
  }
  void failedRefreshCannotCertifyExistingContentAsPersistent() {
    const auto raw = std::make_shared<simulation::FakeUwfBackend>();
    const auto system = simulation::makeSimulatedUwf(raw);
    const auto repository = uwfMaintenanceRepository(system);
    const RegistryBatchCommitter registry(repository);
    constexpr auto id = test::application::fixtureVolumeId;
    const std::vector<RegistryCommitTarget> targets{{"HKLM\\Software\\Example", "Value"}};
    raw->inject({.request = compat::GetBoolean{compat::BooleanProperty::FilterEnabled, compat::Session::Current},
                 .operation = {},
                 .kind = compat::ErrorKind::AccessDenied,
                 .message = "Current filter query denied",
                 .code = 5});
    QVERIFY(!system->refreshState().succeeded());
    QCOMPARE(system->state().current.filterEnabled, std::optional{false});
    raw->clearTrace();
    const auto expectUnavailable = [](const auto& attempt) {
      try {
        attempt();
        QFAIL("An old filter observation cannot establish persistence after a failed refresh");
      } catch (const OperationError& error) {
        QCOMPARE(error.failureKind(), OperationFailureKind::Unavailable);
        QCOMPARE(error.writeEffect(), WriteEffect::None);
        QCOMPARE(error.diagnostic().code, 5);
        QVERIFY(std::string_view(error.what()).find("Current filter query denied") != std::string_view::npos);
      }
    };
    expectUnavailable([&] { (void)repository->fileCommitRequirement(id); });
    expectUnavailable([&] { (void)repository->registryWriteRequirement(); });
    expectUnavailable([&] { (void)registry.commit(targets); });
    QVERIFY(raw->trace().empty());
    QVERIFY(system->refreshState().succeeded());
    QCOMPARE(repository->fileCommitRequirement(id), CommitRequirement::alreadyPersistent());
    QCOMPARE(repository->registryCommitRequirement(), CommitRequirement::alreadyPersistent());
    QCOMPARE(registry.commit(targets).committed, targets.size());
  }
  void registryWriteAdmissionKeepsTheGlobalRefreshBarrier() {
    constexpr auto systemVolume = test::application::fixtureVolumeId;
    auto system = std::make_shared<StateOnlyUwf>();
    auto& facts = system->published;
    facts.current.filterEnabled = true;
    facts.current.overlayFlags = compat::ObservedBitFacts::known(compat::flags::readOnlyMedia);
    facts.runtime.horm = false;
    facts.runtime.fullCommit = true;
    facts.runtime.romDisposition = compat::BitFacts::known(compat::disposition::fullCommit);
    facts.systemVolumeId = systemVolume;
    facts.current.volumes.emplace()[systemVolume].protectedVolume = true;
    const auto repository = uwfMaintenanceRepository(system);
    QCOMPARE(repository->registryWriteRequirement(), CommitRequirement::alreadyPersistent());
    for (const bool filter : {true, false}) {
      facts.current.filterEnabled = filter;
      facts.refreshFailure = compat::Failure{compat::ErrorKind::Unavailable, compat::Effect::None, "Core refresh failed", {}};
      try {
        (void)repository->registryWriteRequirement();
        QFAIL("A new host registry write must retain the global refresh barrier");
      } catch (const OperationError& error) {
        QCOMPARE(error.writeEffect(), WriteEffect::None);
      }
      facts.refreshFailure.reset();
      QCOMPARE(repository->registryWriteRequirement(), CommitRequirement::alreadyPersistent());
    }
    QVERIFY(system->writes.empty());
  }
  void registryWorkflowDistinguishesAlreadyPersistentWritesAndDeletions_data() {
    QTest::addColumn<MaintenanceMode>("mode");
    QTest::addColumn<bool>("deleting");
    QTest::addColumn<bool>("wholeKey");
    for (const auto& [name, mode] :
         {std::pair{"ordinary", MaintenanceMode::Ordinary}, std::pair{"rom", MaintenanceMode::ReadOnlyMedia}, std::pair{"horm", MaintenanceMode::Horm}})
      for (const bool deleting : {false, true})
        for (const bool whole : {false, true})
          QTest::newRow((std::string(name) + (deleting ? "/delete/" : "/persist/") + (whole ? "key" : "value")).c_str()) << mode << deleting << whole;
  }
  void registryWorkflowDistinguishesAlreadyPersistentWritesAndDeletions() {
    QFETCH(MaintenanceMode, mode);
    QFETCH(bool, deleting);
    QFETCH(bool, wholeKey);
    constexpr auto systemVolume = "11111111-2222-3333-4444-555555555555";
    constexpr auto dataVolume = "66666666-7777-8888-9999-aaaaaaaaaaaa";
    uwf::simulation::FakeUwfBackend::State initial;
    initial.current.filterEnabled = true;
    initial.runtime.host.systemVolumeId = systemVolume;
    initial.current.volumes.emplace(systemVolume, uwf::simulation::FakeUwfBackend::VolumeConfiguration{
                                                      .volume = {systemVolume, "C:", false, false, false}, .fileExclusions = {}, .swapfileSize = 0});
    initial.current.volumes.emplace(dataVolume, uwf::simulation::FakeUwfBackend::VolumeConfiguration{
                                                    .volume = {dataVolume, "D:", true, false, false}, .fileExclusions = {}, .swapfileSize = 0});
    if (mode != MaintenanceMode::Ordinary) initial.current.overlayFlags = compat::flags::readOnlyMedia;
    initial.runtime.horm.enabled = mode == MaintenanceMode::Horm;
    initial.next = initial.current;
    const auto systemBackend = std::make_shared<uwf::simulation::FakeUwfBackend>(initial);
    const auto system = uwf::simulation::makeSimulatedUwf(systemBackend);
    const auto key = QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\AlreadyPersistentWorkflow");
    const auto value = QStringLiteral("Setting");
    systemBackend->seedRegistryValue(key.toStdString(), value.toStdString(), "before");
    systemBackend->writeRegistryValue(key.toStdString(), value.toStdString(), "after");
    const auto source = std::make_shared<RegistryValues>();
    source->system = systemBackend;
    source->key = key;
    source->names = {value};
    CommitRequest request;
    std::shared_ptr<CommitBackend> prepared;
    CommitWorkflow workflow(uwfMaintenanceRepository(system), {[&](const auto& submitted, auto backend) {
                              request = submitted;
                              prepared = std::move(backend);
                            }},
                            source);
    if (deleting)
      workflow.commitRegistryDeletionKey(key, wholeKey ? std::nullopt : std::optional<QString>{value});
    else
      workflow.commitRegistryKey(key, wholeKey ? std::nullopt : std::optional<QString>{value});
    QVERIFY(prepared);
    const auto before = systemBackend->snapshot();
    systemBackend->clearTrace();
    if (deleting) {
      try {
        (void)prepared->prepare(request, {}, {}, {});
        QFAIL("An already persistent registry target must not pretend that UWF deleted it");
      } catch (const OperationError& error) {
        QCOMPARE(error.failureKind(), OperationFailureKind::Conflict);
        QCOMPARE(error.writeEffect(), WriteEffect::None);
        QVERIFY(QString::fromUtf8(error.what()).contains(QStringLiteral("already persistent")));
      }
    } else {
      const auto plan = prepared->prepare(request, {}, {}, {});
      QVERIFY(plan.targets().isEmpty());
      QCOMPARE(plan.records.size(), 1);
      QCOMPARE(plan.records.front().status, TraversalStatus::Skipped);
      QVERIFY(plan.records.front().error.contains(QStringLiteral("already persistent")));
    }
    QCOMPARE(systemBackend->snapshot(), before);
    const auto trace = systemBackend->trace();
    QVERIFY(std::ranges::none_of(trace, [](const auto& entry) {
      return compat::isWrite(entry.request) || std::holds_alternative<compat::GetRegistryExclusions>(entry.request) ||
             (std::get_if<compat::GetBoolean>(&entry.request) && std::get<compat::GetBoolean>(entry.request).property == compat::BooleanProperty::HormEnabled);
    }));
    systemBackend->simulateRestart();
    QCOMPARE(systemBackend->visibleRegistryValue(key.toStdString(), value.toStdString()), std::optional<std::string>{"after"});
  }
  void registryTraversalRetainsTargetsWhoseIdentityCannotBePreserved_data() {
    QTest::addColumn<bool>("selectParent");
    QTest::addColumn<bool>("deleting");
    for (const bool parent : {false, true})
      for (const bool deleting : {false, true})
        QTest::newRow(qPrintable(QStringLiteral("parent-%1-delete-%2").arg(parent).arg(deleting))) << parent << deleting;
  }
  void registryTraversalRetainsTargetsWhoseIdentityCannotBePreserved() {
    QFETCH(bool, selectParent);
    QFETCH(bool, deleting);
    const auto parent = QStringLiteral("HKEY_LOCAL_MACHINE\\SYSTEM");
    const auto unsafe = parent + QStringLiteral("\\CurrentControlSetExtra");
    const auto numbered = parent + QStringLiteral("\\ControlSet001Extra");
    uwf::simulation::FakeUwfBackend::State initial;
    initial.current.filterEnabled = true;
    constexpr auto systemVolume = "11111111-2222-3333-4444-555555555555";
    initial.runtime.host.systemVolumeId = systemVolume;
    initial.current.volumes.emplace(systemVolume, uwf::simulation::FakeUwfBackend::VolumeConfiguration{
                                                      .volume = {systemVolume, "C:", true, false, false}, .fileExclusions = {}, .swapfileSize = 0});
    initial.next = initial.current;
    const auto systemBackend = std::make_shared<uwf::simulation::FakeUwfBackend>(initial);
    const auto system = uwf::simulation::makeSimulatedUwf(systemBackend);
    systemBackend->clearTrace();
    for (const auto& key : {unsafe, numbered}) {
      systemBackend->seedRegistryValue(key.toStdString(), "Setting", "base");
      systemBackend->writeRegistryValue(key.toStdString(), "Setting", "changed");
    }
    systemBackend->seedRegistryValue(parent.toStdString(), "Allowed", "base");
    systemBackend->writeRegistryValue(parent.toStdString(), "Allowed", "changed");
    const auto before = systemBackend->snapshot();
    const auto source = std::make_shared<RegistryValues>();
    source->system = systemBackend;
    source->key = selectParent ? parent : unsafe;
    source->names = selectParent ? QStringList{QStringLiteral("Allowed")} : QStringList{QStringLiteral("Setting")};
    if (selectParent) {
      source->subkeys = {unsafe, numbered};
      source->valuesByKey[numbered] = {QStringLiteral("Setting")};
    }
    CommitRequest submitted;
    std::shared_ptr<CommitBackend> prepared;
    CommitWorkflow workflow(uwfMaintenanceRepository(system), {[&](const auto& request, auto backend) {
                              submitted = request;
                              prepared = std::move(backend);
                            }},
                            source);
    if (deleting)
      workflow.commitRegistryDeletionKey(source->key, {});
    else
      workflow.commitRegistryKey(source->key, {});
    QVERIFY(prepared);
    const auto plan = prepared->prepare(submitted, {}, {}, {});
    QCOMPARE(plan.progress().failed, 1);
    const auto failure = std::ranges::find_if(plan.records, [](const auto& record) { return record.status == TraversalStatus::Failed; });
    QVERIFY(failure != plan.records.cend());
    QCOMPARE(failure->node.path, unsafe);
    QVERIFY(!failure->error.isEmpty());
    const auto targets = plan.targets();
    QCOMPARE(targets.size(), selectParent ? 2 : 0);
    if (selectParent) {
      for (const auto& target : targets) {
        if (target.path == parent) {
          QCOMPARE(target.kind, CommitTargetKind::RegistryValue);
          QCOMPARE(target.valueName, QStringLiteral("Allowed"));
        } else {
          QCOMPARE(target.path, numbered);
          QCOMPARE(target.kind, deleting ? CommitTargetKind::RegistryKey : CommitTargetKind::RegistryValue);
          QCOMPARE(target.valueName, deleting ? QString{} : QStringLiteral("Setting"));
        }
        QVERIFY(prepared->execute(target, submitted.operation).succeeded);
      }
      QVERIFY(systemBackend->visibleRegistryKey(parent.toStdString()));
    } else {
      QCOMPARE(systemBackend->snapshot(), before);
    }
    QCOMPARE(systemBackend->readRegistryValue(unsafe.toStdString(), "Setting"), std::optional<std::string>{"base"});
    QCOMPARE(systemBackend->visibleRegistryValue(unsafe.toStdString(), "Setting"), std::optional<std::string>{"changed"});
    const auto numberedBase = !selectParent ? std::optional<std::string>{"base"} : deleting ? std::nullopt : std::optional<std::string>{"changed"};
    QCOMPARE(systemBackend->readRegistryValue(numbered.toStdString(), "Setting"), numberedBase);
    QCOMPARE(systemBackend->visibleRegistryValue(numbered.toStdString(), "Setting"),
             selectParent && deleting ? std::nullopt : std::optional<std::string>{"changed"});
    QCOMPARE(systemBackend->visibleRegistryKey(numbered.toStdString()), !selectParent || !deleting);
    for (const auto& entry : systemBackend->trace()) {
      if (const auto* operation = std::get_if<compat::CommitRegistry>(&entry.request)) {
        QVERIFY(operation->key == parent.toStdString() || operation->key == numbered.toStdString());
        QCOMPARE(operation->valueName, std::optional<std::string>{operation->key == parent.toStdString() ? "Allowed" : "Setting"});
      }
      if (const auto* operation = std::get_if<compat::CommitRegistryDeletion>(&entry.request)) {
        QVERIFY(operation->key == parent.toStdString() || operation->key == numbered.toStdString());
        QCOMPARE(operation->valueName, operation->key == parent.toStdString() ? std::optional<std::string>{"Allowed"} : std::nullopt);
      }
    }
  }
  void exclusionEffectsGovernRealCommitWorkflows_data() {
    QTest::addColumn<bool>("registry");
    QTest::addColumn<bool>("deleting");
    QTest::addColumn<MaintenanceMode>("mode");
    QTest::addColumn<QString>("pattern");
    QTest::addColumn<QString>("target");
    QTest::addColumn<bool>("managementSkips");
    QTest::addColumn<bool>("driverBypasses");
    for (const bool registry : {false, true}) {
      const auto root = registry ? QStringLiteral("HKLM\\SOFTWARE\\Coverage") : QStringLiteral("\\Coverage");
      const auto target = registry ? QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\Coverage\\Child") : QStringLiteral("\\Coverage\\Child.txt");
      for (const bool deleting : {false, true})
        for (const auto& [name, mode] : {std::pair{"ordinary", MaintenanceMode::Ordinary}, std::pair{"rom", MaintenanceMode::ReadOnlyMedia}}) {
          const auto row = QStringLiteral("registry-%1/delete-%2/%3/").arg(registry).arg(deleting).arg(QString::fromLatin1(name));
          for (const int tails : {0, 1, 2})
            QTest::newRow(qUtf8Printable(row + QStringLiteral("tails-%1").arg(tails)))
                << registry << deleting << mode << root + QString(tails, u'\\') << target << (tails < 2) << (tails == 0);
          const auto prefix = registry ? QStringLiteral("HKLM\\SOFTWARE\\") : QStringLiteral("\\");
          const auto actualPrefix = registry ? QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\") : QStringLiteral("\\");
          const auto suffix = registry ? QStringLiteral("\\Child") : QStringLiteral("\\Child.txt");
          QTest::newRow(qUtf8Printable(row + QStringLiteral("driver-only-unicode")))
              << registry << deleting << mode << prefix + QChar(0x00e4) << actualPrefix + QChar(0x00c4) + suffix << false << true;
          QTest::newRow(qUtf8Printable(row + QStringLiteral("no-exclusion"))) << registry << deleting << mode << QString{} << target << false << false;
          if (registry)
            QTest::newRow(qUtf8Printable(row + QStringLiteral("driver-only-current-control-set")))
                << registry << deleting << mode << QStringLiteral("HKLM\\SYSTEM\\CurrentControlSet\\Coverage")
                << QStringLiteral("HKEY_LOCAL_MACHINE\\SYSTEM\\ControlSet001\\Coverage\\Child") << false << true;
        }
    }
  }
  void exclusionEffectsGovernRealCommitWorkflows() {
    QFETCH(bool, registry);
    QFETCH(bool, deleting);
    QFETCH(MaintenanceMode, mode);
    QFETCH(QString, pattern);
    QFETCH(QString, target);
    QFETCH(bool, managementSkips);
    QFETCH(bool, driverBypasses);
    constexpr auto volume = "11111111-2222-3333-4444-555555555555";
    const auto key = target.toStdString();
    const auto relative = target.toStdString();
    uwf::simulation::FakeUwfBackend::State initial;
    initial.current.filterEnabled = true;
    initial.runtime.host.fileMaintenancePrefixes[volume] = "C:";
    initial.current.overlayFlags = mode == MaintenanceMode::ReadOnlyMedia ? compat::flags::readOnlyMedia : 0;
    initial.runtime.host.systemVolumeId = volume;
    const auto exclusions = pattern.isEmpty() ? std::vector<std::string>{} : std::vector{pattern.toStdString()};
    initial.current.volumes.emplace(
        volume, uwf::simulation::FakeUwfBackend::VolumeConfiguration{
                    .volume = {volume, "C:", true, false, false}, .fileExclusions = registry ? std::vector<std::string>{} : exclusions, .swapfileSize = 0});
    if (registry) initial.current.registryExclusions = exclusions;
    initial.next = initial.current;
    const auto systemBackend = std::make_shared<uwf::simulation::FakeUwfBackend>(initial);
    const auto system = uwf::simulation::makeSimulatedUwf(systemBackend);
    if (registry) {
      systemBackend->seedRegistryValue(key, "Setting", "base");
      systemBackend->writeRegistryValue(key, "Setting", "changed");
    } else {
      systemBackend->seedFile(volume, relative, "base");
      systemBackend->writeFile(volume, relative, "changed");
    }
    auto files = std::make_shared<Files>();
    files->system = systemBackend;
    files->volume = volume;
    auto values = std::make_shared<RegistryValues>();
    values->system = systemBackend;
    values->key = target;
    values->names = {QStringLiteral("Setting")};
    const std::shared_ptr<const CommitTraversalSource> source =
        registry ? std::static_pointer_cast<const CommitTraversalSource>(values) : std::static_pointer_cast<const CommitTraversalSource>(files);
    CommitRequest request;
    std::shared_ptr<CommitBackend> prepared;
    CommitWorkflow workflow(uwfMaintenanceRepository(system), {[&](const auto& submitted, auto backend) {
                              request = submitted;
                              prepared = std::move(backend);
                            }},
                            source);
    if (registry) {
      if (deleting)
        workflow.commitRegistryDeletionKey(target, QStringLiteral("Setting"));
      else
        workflow.commitRegistryKey(target, QStringLiteral("Setting"));
    } else {
      if (deleting)
        workflow.commitFileDeletionPath(QStringLiteral("C:") + target);
      else
        workflow.commitFilePath(QStringLiteral("C:") + target);
    }
    QVERIFY(prepared);
    systemBackend->clearTrace();
    const bool blockedByRom = mode == MaintenanceMode::ReadOnlyMedia;
    if (managementSkips || blockedByRom) {
      QVERIFY_THROWS_EXCEPTION(std::runtime_error, (void)prepared->prepare(request, {}, {}, {}));
    } else {
      const auto plan = prepared->prepare(request, {}, {}, {});
      QCOMPARE(plan.progress().failed, 0);
      const auto targets = plan.targets();
      QCOMPARE(targets.size(), 1);
      QVERIFY(prepared->execute(targets.constFirst(), request.operation).succeeded);
    }
    for (const auto& entry : systemBackend->trace()) {
      if (managementSkips || blockedByRom) QVERIFY(!compat::isWrite(entry.request));
      if (const auto* read = std::get_if<compat::GetNumber>(&entry.request); read && read->property == compat::NumberProperty::OverlayFlags)
        QCOMPARE(read->session, compat::Session::Current);
    }
    systemBackend->simulateRestart();
    const auto expected = blockedByRom      ? std::optional<std::string>{"base"}
                          : managementSkips ? std::optional<std::string>{driverBypasses ? "changed" : "base"}
                          : deleting        ? std::optional<std::string>{}
                                            : std::optional<std::string>{"changed"};
    QCOMPARE(registry ? systemBackend->visibleRegistryValue(key, "Setting") : systemBackend->visibleFile(volume, relative), expected);
  }
  void allCommitBatchesUseCurrentSessionAdmission_data() {
    QTest::addColumn<MaintenanceMode>("mode");
    QTest::addColumn<MaintenanceOperation>("operation");
    for (const auto& [modeName, mode] :
         {std::pair{"ordinary", MaintenanceMode::Ordinary}, std::pair{"rom", MaintenanceMode::ReadOnlyMedia}, std::pair{"horm", MaintenanceMode::Horm}})
      for (const auto& [operationName, operation] :
           {std::pair{"file-workflow", MaintenanceOperation::FileWorkflow}, std::pair{"registry-workflow", MaintenanceOperation::RegistryWorkflow},
            std::pair{"registry-batch", MaintenanceOperation::RegistryBatch}, std::pair{"registry-deletion", MaintenanceOperation::RegistryDeletion}})
        QTest::newRow((std::string(modeName) + '/' + operationName).c_str()) << mode << operation;
  }
  void allCommitBatchesUseCurrentSessionAdmission() {
    QFETCH(MaintenanceMode, mode);
    QFETCH(MaintenanceOperation, operation);
    const auto currentMode = mode;
    const auto action = operation;
    constexpr auto volume = "11111111-2222-3333-4444-555555555555";
    constexpr auto key = "HKEY_LOCAL_MACHINE\\Software\\MaintenanceTest";
    constexpr auto value = "setting";
    uwf::simulation::FakeUwfBackend::State state;
    state.current.filterEnabled = true;
    state.runtime.host.fileMaintenancePrefixes[volume] = "C:";
    state.runtime.host.systemVolumeId = volume;
    if (currentMode != MaintenanceMode::Ordinary) state.current.overlayFlags = compat::flags::readOnlyMedia;
    state.runtime.horm.enabled = currentMode == MaintenanceMode::Horm;
    uwf::simulation::FakeUwfBackend::VolumeConfiguration configured;
    configured.volume = {volume, "C:", true, false, false};
    state.current.volumes.emplace(volume, std::move(configured));
    state.next = state.current;
    const auto systemBackend = std::make_shared<uwf::simulation::FakeUwfBackend>(std::move(state));
    const auto system = uwf::simulation::makeSimulatedUwf(systemBackend);
    systemBackend->clearTrace();
    systemBackend->seedFile(volume, "\\file.txt", "base");
    systemBackend->writeFile(volume, "\\file.txt", "changed");
    systemBackend->seedRegistryValue(key, value, "base");
    systemBackend->writeRegistryValue(key, value, "changed");
    const auto before = systemBackend->snapshot();
    const auto repository = uwfMaintenanceRepository(system);
    const auto execute = [&] {
      if (action == MaintenanceOperation::FileWorkflow || action == MaintenanceOperation::RegistryWorkflow) {
        CommitRequest request;
        std::shared_ptr<CommitBackend> backend;
        CommitWorkflow workflow(repository, {[&](const auto& submitted, auto prepared) {
                                  request = submitted;
                                  backend = std::move(prepared);
                                }},
                                std::make_shared<Files>());
        if (action == MaintenanceOperation::FileWorkflow)
          workflow.commitFilePath(QStringLiteral("C:\\file.txt"));
        else
          workflow.commitRegistryKey(QString::fromUtf8(key), QString::fromUtf8(value));
        const auto plan = backend->prepare(request, {}, {}, {});
        if (plan.targets().size() != 1) throw std::logic_error("expected one ordinary commit target");
        if (!backend->execute(request.target, CommitOperation::Persist).succeeded) throw std::logic_error("ordinary commit failed");
      } else {
        RegistryBatchCommitter committer(repository);
        const std::vector<RegistryCommitTarget> targets{{key, value}};
        const auto result = action == MaintenanceOperation::RegistryBatch ? committer.commit(targets) : committer.persistDeletions(targets);
        if (!result.succeeded() || result.committed != 1) throw std::logic_error("ordinary registry batch failed");
      }
    };
    const bool allowed = currentMode == MaintenanceMode::Ordinary;
    if (!allowed) {
      QVERIFY_THROWS_EXCEPTION(OperationError, execute());
      const auto after = systemBackend->snapshot();
      QCOMPARE(after.durable, before.durable);
      QCOMPARE(after.overlay, before.overlay);
      for (const auto& entry : systemBackend->trace()) QVERIFY(!compat::isWrite(entry.request));
    } else {
      execute();
      if (action == MaintenanceOperation::FileWorkflow)
        QCOMPARE(systemBackend->readFile(volume, "\\file.txt"), std::optional<std::string>{"changed"});
      else if (action == MaintenanceOperation::RegistryDeletion)
        QVERIFY(!systemBackend->readRegistryValue(key, value));
      else
        QCOMPARE(systemBackend->readRegistryValue(key, value), std::optional<std::string>{"changed"});
    }
  }
  void commitAdmissionUsesPublishedFactsWithoutRequeryingGetters_data() {
    QTest::addColumn<bool>("registry");
    QTest::addColumn<bool>("readFlags");
    QTest::addColumn<compat::ErrorKind>("failureKind");
    for (const bool registry : {false, true})
      for (const bool readFlags : {false, true})
        for (const auto& [name, kind] : {std::pair{"unavailable", compat::ErrorKind::Unavailable}, std::pair{"unsupported", compat::ErrorKind::Unsupported}})
          QTest::newRow(qPrintable(QStringLiteral("registry-%1/flags-%2/%3").arg(registry).arg(readFlags).arg(QString::fromLatin1(name))))
              << registry << readFlags << kind;
  }
  void commitAdmissionUsesPublishedFactsWithoutRequeryingGetters() {
    QFETCH(bool, registry);
    QFETCH(bool, readFlags);
    QFETCH(compat::ErrorKind, failureKind);
    constexpr auto volume = "11111111-2222-3333-4444-555555555555";
    uwf::simulation::FakeUwfBackend::State initial;
    initial.current.filterEnabled = true;
    initial.runtime.host.systemVolumeId = volume;
    initial.current.volumes.emplace(
        volume, uwf::simulation::FakeUwfBackend::VolumeConfiguration{.volume = {volume, "C:", true, false, false}, .fileExclusions = {}, .swapfileSize = 0});
    initial.next = initial.current;
    const auto backend = std::make_shared<uwf::simulation::FakeUwfBackend>(initial);
    const auto system = uwf::simulation::makeSimulatedUwf(backend);
    backend->clearTrace();
    const compat::Request required = readFlags ? compat::Request{compat::GetNumber{compat::NumberProperty::OverlayFlags, compat::Session::Current}}
                                               : compat::Request{compat::GetBoolean{compat::BooleanProperty::HormEnabled}};
    backend->inject({.request = required,
                     .operation = {},
                     .timing = uwf::simulation::FakeUwfBackend::FaultTiming::Before,
                     .kind = failureKind,
                     .message = "Current prerequisite observation failed: original diagnostic"});
    const auto repository = uwfMaintenanceRepository(system);
    QCOMPARE(registry ? repository->registryCommitRequirement() : repository->fileCommitRequirement(test::application::fixtureVolumeId),
             CommitRequirement::requiresUwfCommit());
    QVERIFY(backend->trace().empty());
    QCOMPARE(backend->snapshot(), initial);
    for (const auto& entry : backend->trace()) QVERIFY(!compat::isWrite(entry.request));
  }
  void interactiveCommitKeepsThePreparedVolume() {
    auto repository = std::make_shared<Repository>();
    const auto original = repository->target;
    CommitRequest request;
    std::shared_ptr<CommitBackend> backend;
    CommitWorkflow workflow(repository, {[&](const auto& r, auto b) {
                              request = r;
                              backend = std::move(b);
                            }},
                            std::make_shared<Files>());
    workflow.commitFilePath(QStringLiteral("C:\\file.txt"));
    const auto plan = backend->prepare(request, {}, {}, {});
    QCOMPARE(plan.targets().size(), 1);
    repository->target = std::make_shared<Volume>();
    QVERIFY(backend->execute(request.target, CommitOperation::Persist).succeeded);
    QCOMPARE(original->committed.size(), 1);
    QVERIFY(repository->target->committed.isEmpty());
    QCOMPARE(repository->volumeReads, 1);
  }
  void registryDeletionRecognizesNewValuesByActualObjectIdentity_data() {
    QTest::addColumn<QString>("originalName");
    QTest::addColumn<QString>("currentName");
    QTest::addColumn<bool>("sameObject");
    QTest::newRow("ascii-alias") << QStringLiteral("Entry") << QStringLiteral("eNTRY") << true;
    QTest::newRow("unicode-alias") << QString(QChar(0x00c4)) << QString(QChar(0x00e4)) << true;
    QTest::newRow("new-greek-mu-is-not-micro-sign") << QString(QChar(0x00b5)) << QString(QChar(0x03bc)) << false;
  }
  void registryDeletionRecognizesNewValuesByActualObjectIdentity() {
    QFETCH(QString, originalName);
    QFETCH(QString, currentName);
    QFETCH(bool, sameObject);
    constexpr auto volume = "11111111-2222-3333-4444-555555555555";
    const auto key = QStringLiteral("HKEY_LOCAL_MACHINE\\Software\\IdentityTest");
    uwf::simulation::FakeUwfBackend::State state;
    state.current.filterEnabled = true;
    state.runtime.host.systemVolumeId = volume;
    state.current.volumes.emplace(
        volume, uwf::simulation::FakeUwfBackend::VolumeConfiguration{.volume = {volume, "C:", true, false, false}, .fileExclusions = {}, .swapfileSize = 0});
    state.next = state.current;
    const auto systemBackend = std::make_shared<uwf::simulation::FakeUwfBackend>(std::move(state));
    const auto system = uwf::simulation::makeSimulatedUwf(systemBackend);
    systemBackend->seedRegistryValue(key.toStdString(), originalName.toStdString(), "original");
    const auto source = std::make_shared<RegistryValues>();
    source->system = systemBackend;
    source->key = key;
    source->names = {originalName};
    const auto repository = uwfMaintenanceRepository(system);
    CommitRequest request;
    std::shared_ptr<CommitBackend> prepared;
    CommitWorkflow workflow(repository, {[&](const auto& submitted, auto backend) {
                              request = submitted;
                              prepared = std::move(backend);
                            }},
                            source);
    workflow.commitRegistryDeletionKey(key, {});
    const auto plan = prepared->prepare(request, {}, {}, {});
    QCOMPARE(plan.targets().size(), 1);
    QCOMPARE(plan.targets().constFirst().kind, CommitTargetKind::RegistryKey);

    systemBackend->writeRegistryValue(key.toStdString(), currentName.toStdString(), "arrived after preparation");
    source->names = sameObject ? QStringList{currentName} : QStringList{originalName, currentName};
    systemBackend->clearTrace();
    const auto result = prepared->execute(plan.targets().constFirst(), CommitOperation::DeleteAndPersist);
    QCOMPARE(result.succeeded, sameObject);
    QCOMPARE(systemBackend->visibleRegistryKey(key.toStdString()), !sameObject);
    const auto trace = systemBackend->trace();
    QCOMPARE(std::ranges::count_if(trace, [](const auto& entry) { return std::holds_alternative<compat::CommitRegistryDeletion>(entry.request); }),
             sameObject ? 1 : 0);
    if (!sameObject) {
      QVERIFY(result.failureDetail.contains(QStringLiteral("new values")));
      QCOMPARE(systemBackend->visibleRegistryValue(key.toStdString(), originalName.toStdString()), std::optional<std::string>{"original"});
      QCOMPARE(systemBackend->visibleRegistryValue(key.toStdString(), currentName.toStdString()), std::optional<std::string>{"arrived after preparation"});
    }
  }
  void registryWorkflowKeepsTheSelectedObject_data() {
    QTest::addColumn<QString>("suffix");
    QTest::addColumn<QString>("counterpart");
    QTest::addColumn<bool>("alias");
    QTest::addColumn<bool>("wholeKey");
    QTest::addColumn<bool>("deleting");
    const QList<QPair<QString, QString>> names{{QStringLiteral("Vendor "), QStringLiteral("Vendor")},
                                               {QStringLiteral("Parent\\..\\Leaf"), QStringLiteral("Leaf")},
                                               {QStringLiteral("Vendor"), QStringLiteral("Sibling")}};
    for (qsizetype index = 0; index < names.size(); ++index)
      for (const bool alias : {false, true})
        for (const bool whole : {false, true})
          for (const bool deleting : {false, true})
            QTest::newRow(qPrintable(QStringLiteral("name-%1-alias-%2-whole-%3-delete-%4").arg(index).arg(alias).arg(whole).arg(deleting)))
                << names.at(index).first << names.at(index).second << alias << whole << deleting;
  }
  void registryWorkflowKeepsTheSelectedObject() {
    QFETCH(QString, suffix);
    QFETCH(QString, counterpart);
    QFETCH(bool, alias);
    QFETCH(bool, wholeKey);
    QFETCH(bool, deleting);
    const auto root = QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\ObjectSelection\\");
    const auto selected = root + suffix;
    const auto sibling = root + counterpart;
    const auto value = QStringLiteral("Setting ");
    const auto input = alias ? QStringLiteral("hKlM") + selected.mid(QStringLiteral("HKEY_LOCAL_MACHINE").size()) : selected;
    uwf::simulation::FakeUwfBackend::State initial;
    initial.current.filterEnabled = true;
    constexpr auto systemVolume = "11111111-2222-3333-4444-555555555555";
    initial.runtime.host.systemVolumeId = systemVolume;
    initial.current.volumes.emplace(systemVolume, uwf::simulation::FakeUwfBackend::VolumeConfiguration{
                                                      .volume = {systemVolume, "C:", true, false, false}, .fileExclusions = {}, .swapfileSize = 0});
    initial.next = initial.current;
    const auto systemBackend = std::make_shared<uwf::simulation::FakeUwfBackend>(initial);
    const auto system = uwf::simulation::makeSimulatedUwf(systemBackend);
    systemBackend->seedRegistryValue(selected.toStdString(), value.toStdString(), "selected-base");
    systemBackend->seedRegistryValue(sibling.toStdString(), value.toStdString(), "sibling-base");
    systemBackend->writeRegistryValue(selected.toStdString(), value.toStdString(), "selected-change");
    const auto source = std::make_shared<RegistryValues>();
    source->system = systemBackend;
    source->key = selected;
    source->names = {value};
    CommitRequest submitted;
    std::shared_ptr<CommitBackend> backend;
    CommitWorkflow workflow(uwfMaintenanceRepository(system), {[&](const auto& request, auto prepared) {
                              submitted = request;
                              backend = std::move(prepared);
                            }},
                            source);
    const auto namedValue = wholeKey ? std::nullopt : std::optional<QString>{value};
    if (deleting)
      workflow.commitRegistryDeletionKey(input, namedValue);
    else
      workflow.commitRegistryKey(input, namedValue);
    QCOMPARE(submitted.target.path, selected);
    QCOMPARE(submitted.target.valueName, namedValue.value_or(QString{}));
    QVERIFY(backend);
    const auto plan = backend->prepare(submitted, {}, {}, {});
    QCOMPARE(plan.progress().failed, 0);
    const auto targets = plan.targets();
    QCOMPARE(targets.size(), 1);
    for (const auto& target : targets) {
      QCOMPARE(target.path, selected);
      const auto result = backend->execute(target, submitted.operation);
      QVERIFY(result.succeeded);
    }
    systemBackend->simulateRestart();
    QCOMPARE(systemBackend->visibleRegistryValue(selected.toStdString(), value.toStdString()),
             deleting ? std::optional<std::string>{} : std::optional<std::string>{"selected-change"});
    QCOMPARE(systemBackend->visibleRegistryValue(sibling.toStdString(), value.toStdString()), std::optional<std::string>{"sibling-base"});
    if (deleting && wholeKey) QVERIFY(!systemBackend->visibleRegistryKey(selected.toStdString()));
    QVERIFY(systemBackend->visibleRegistryKey(sibling.toStdString()));
  }
  void stagingPlanOwnsItsPreparedVolumeAcrossCommitterLifetime() {
    auto repository = std::make_shared<Repository>();
    const auto original = repository->target;
    auto operation = [&] {
      FileStagingCommitter committer(repository, std::make_shared<Files>());
      auto stagingPlan = committer.plan({{FileStagingKind::File, "C:\\file.txt"}});
      return committer.revalidate(stagingPlan);
    }();
    repository->target = std::make_shared<Volume>();
    (void)operation.advance();
    QCOMPARE(operation.result().committedFiles, std::size_t{1});
    QCOMPARE(original->committed.size(), 1);
    QVERIFY(repository->target->committed.isEmpty());
    QCOMPARE(repository->volumeReads, 1);
  }
  void registryBatchReadsOnceAndCommitsEveryValue() {
    auto repository = std::make_shared<Repository>();
    RegistryBatchCommitter committer(repository);
    const auto result = committer.commit({{"HKLM\\Software\\Test", "one"}, {"HKLM\\Software\\Test", "two"}});
    QCOMPARE(result.committed, std::size_t{2});
    QCOMPARE(repository->registryReads, 1);
    QCOMPARE(repository->keys->commits, 2);
  }
  void explicitCommitOperationChoosesTheVerificationPostcondition_data() {
    QTest::addColumn<bool>("deleting");
    QTest::addColumn<bool>("presentAfter");
    QTest::addColumn<bool>("expectedSuccess");
    QTest::newRow("persist-existing") << false << true << true;
    QTest::newRow("persist-absent") << false << false << true;
    QTest::newRow("delete-absent") << true << false << true;
    QTest::newRow("delete-still-existing") << true << true << false;
  }
  void explicitCommitOperationChoosesTheVerificationPostcondition() {
    QFETCH(bool, deleting);
    QFETCH(bool, presentAfter);
    QFETCH(bool, expectedSuccess);
    int calls = 0;
    int observations = 0;
    auto commit = [&](int) {
      ++calls;
      return WriteEffect::Uncertain;
    };
    auto exists = [&](int) { return ++observations == 1 || presentAfter; };
    const auto operation = deleting ? CommitOperation::DeleteAndPersist : CommitOperation::Persist;
    const auto result = executeCommitTarget(0, "target", operation, commit, exists);
    QCOMPARE(calls, 1);
    QCOMPARE(observations, 2);
    QCOMPARE(result.succeeded, expectedSuccess);
    QCOMPARE(result.existsAfter, std::optional<bool>{presentAfter});
    QCOMPARE(result.failureEffect, expectedSuccess ? WriteEffect::None : WriteEffect::Uncertain);
  }
  void deletionWithoutAnObserverIsRejectedBeforeMutation() {
    int calls = 0;
    auto commit = [&](int) {
      ++calls;
      return WriteEffect::Uncertain;
    };
    decltype(nullptr) noObserver = nullptr;
    QVERIFY_THROWS_EXCEPTION(std::invalid_argument, (void)executeCommitTarget(0, "target", CommitOperation::DeleteAndPersist, commit, noObserver));
    QCOMPARE(calls, 0);
  }
  void semanticFailureNeedsNoNativeCode() {
    auto commit = [](int) -> WriteEffect { throw OperationError(std::make_error_code(std::errc::no_such_file_or_directory), "missing"); };
    decltype(nullptr) probe = nullptr;
    const auto result = executeCommitTarget(0, "target", CommitOperation::Persist, commit, probe);
    QVERIFY(!result.succeeded);
    QCOMPARE(result.failureKind, OperationFailureKind::NotFound);
    QCOMPARE(result.diagnostic.code, 0);
    QCOMPARE(result.diagnostic.result, uint32_t{0});
  }
  void visibleAbsenceDoesNotSkipPersistentDeletion() {
    int calls = 0;
    auto commit = [&](int) {
      ++calls;
      return WriteEffect::Uncertain;
    };
    auto probe = [](int) { return false; };
    const auto result = executeCommitTarget(0, "target", CommitOperation::DeleteAndPersist, commit, probe);
    QVERIFY(result.succeeded);
    QCOMPARE(calls, 1);
  }
  void visibleAbsenceDoesNotConfirmUncertainDurableDeletion() {
    auto commit = [](int) -> WriteEffect { throw OperationError(std::make_error_code(std::errc::io_error), "unconfirmed", WriteEffect::Uncertain); };
    int reads = 0;
    auto probe = [&](int) { return ++reads == 1; };
    const auto result = executeCommitTarget(0, "target", CommitOperation::DeleteAndPersist, commit, probe);
    QVERIFY(!result.succeeded);
    QCOMPARE(result.failureEffect, WriteEffect::Uncertain);
    QVERIFY(result.existsAfter && !*result.existsAfter);
    QCOMPARE(result.failureDetail, QString::fromUtf8(OperationError(std::make_error_code(std::errc::io_error), "unconfirmed", WriteEffect::Uncertain).what()));
    QCOMPARE(reads, 2);
  }
  void notFoundPreservesItsWriteEffect_data() {
    QTest::addColumn<WriteEffect>("effect");
    QTest::newRow("not-dispatched") << WriteEffect::None;
    QTest::newRow("earlier-step-confirmed") << WriteEffect::Confirmed;
    QTest::newRow("partial-result-unknown") << WriteEffect::Uncertain;
  }
  void notFoundPreservesItsWriteEffect() {
    QFETCH(WriteEffect, effect);
    int attempts = 0;
    auto commit = [&](int) -> WriteEffect {
      ++attempts;
      throw OperationError(std::make_error_code(std::errc::no_such_file_or_directory), "missing", effect);
    };
    auto probe = [](int) { return false; };
    const auto result = executeCommitTarget(0, "target", CommitOperation::DeleteAndPersist, commit, probe);
    QCOMPARE(attempts, 1);
    QVERIFY(!result.succeeded);
    QCOMPARE(result.failureKind, OperationFailureKind::NotFound);
    QCOMPARE(result.failureEffect, effect);
    QCOMPARE(result.existedBefore, std::optional{false});
    QCOMPARE(result.existsAfter, std::optional{false});
  }
  void deletionVerificationFailurePreservesConfirmedWriteEffect_data() {
    QTest::addColumn<bool>("stillExists");
    QTest::addColumn<WriteEffect>("commitEffect");
    QTest::newRow("still-exists-confirmed") << true << WriteEffect::Confirmed;
    QTest::newRow("still-exists-uncertain") << true << WriteEffect::Uncertain;
    QTest::newRow("probe-failed-confirmed") << false << WriteEffect::Confirmed;
    QTest::newRow("probe-failed-uncertain") << false << WriteEffect::Uncertain;
  }
  void deletionVerificationFailurePreservesConfirmedWriteEffect() {
    QFETCH(bool, stillExists);
    QFETCH(WriteEffect, commitEffect);
    int observations = 0;
    auto commit = [&](int) -> WriteEffect { return commitEffect; };
    auto exists = [&](int) -> bool {
      if (++observations == 1) return true;
      if (stillExists) return true;
      throw std::runtime_error("post-deletion probe failed");
    };
    const auto result = executeCommitTarget(0, "target", CommitOperation::DeleteAndPersist, commit, exists);
    QVERIFY(!result.succeeded);
    QCOMPARE(result.failureEffect, commitEffect);
    QCOMPARE(result.existedBefore, std::optional{true});
    QCOMPARE(result.existsAfter, stillExists ? std::optional{true} : std::nullopt);
    if (stillExists) {
      QVERIFY(result.authoritativeFailure.contains(QStringLiteral("still exists")));
    } else if (commitEffect == WriteEffect::Confirmed) {
      QVERIFY(result.authoritativeFailure.contains(QStringLiteral("accepted the deletion request")));
      QVERIFY(result.authoritativeFailure.contains(QStringLiteral("post-deletion probe failed")));
    } else {
      QVERIFY(result.authoritativeFailure.contains(QStringLiteral("unknown")));
      QVERIFY(result.authoritativeFailure.contains(QStringLiteral("post-deletion probe failed")));
    }
  }
  void interactiveRegistryDeletionUsesDeletionRequirementUnderRomFullCommit() {
    constexpr auto id = test::application::fixtureVolumeId;
    const QString key = QStringLiteral("HKEY_LOCAL_MACHINE\\Software\\RomFullCommitDelete");
    auto system = std::make_shared<StateOnlyUwf>();
    system->published.current.filterEnabled = true;
    system->published.current.overlayFlags = compat::ObservedBitFacts::known(compat::flags::readOnlyMedia);
    auto& vol = system->published.current.volumes.emplace()[id];
    vol.protectedVolume = true;
    vol.driveLetter = "C:";
    system->published.systemVolumeId = id;
    system->published.runtime.horm = false;
    system->published.runtime.romDisposition = compat::BitFacts::known(compat::disposition::fullCommit);
    system->published.runtime.fullCommit = true;
    system->published.current.registryExclusions = std::vector<std::string>{};
    system->published.runtime.currentControlSet = 1u;

    const auto repository = uwfMaintenanceRepository(system);
    QVERIFY_THROWS_EXCEPTION(OperationError, (void)repository->registryCommitRequirement());
    QCOMPARE(repository->registryDeletionCommitRequirement(), CommitRequirement::requiresUwfCommit(false));

    auto backend = std::make_shared<uwf::simulation::FakeUwfBackend>();
    backend->writeRegistryValue(key.toStdString(), "Marker", "value");
    auto source = std::make_shared<RegistryValues>();
    source->system = backend;
    source->key = key;
    source->names = {QStringLiteral("Marker")};
    system->afterWrite = [&] { source->system = std::make_shared<uwf::simulation::FakeUwfBackend>(); };

    int interactions = 0;
    CommitWorkflow workflow(repository,
                            {[&](const CommitRequest& request, std::shared_ptr<CommitBackend> commitBackend) {
                              ++interactions;
                              QCOMPARE(request.operation, CommitOperation::DeleteAndPersist);
                              QVERIFY(commitBackend != nullptr);
                              const auto plan = commitBackend->prepare(request, {}, {}, {});
                              QVERIFY(!plan.canceled);
                              const auto targets = plan.targets();
                              QCOMPARE(targets.size(), 1);
                              const auto result = commitBackend->execute(targets.front(), request.operation);
                              QVERIFY(result.succeeded);
                            }},
                            source);
    workflow.commitRegistryDeletionKey(key, std::nullopt);
    QCOMPARE(interactions, 1);
    QCOMPARE(system->writes.size(), std::size_t{1});
    QVERIFY(std::holds_alternative<compat::CommitRegistryDeletion>(system->writes.front()));
  }
  void wmiOnlyUnsupportedOverlayFlagsDoesNotBlockCommitRequirements() {
    constexpr auto id = test::application::fixtureVolumeId;
    const auto system = std::make_shared<StateOnlyUwf>();
    auto& facts = system->published;
    facts.current.filterEnabled = true;
    auto& volumeFacts = facts.current.volumes.emplace()[id];
    volumeFacts.protectedVolume = true;
    volumeFacts.driveLetter = "C:";
    volumeFacts.bindByDriveLetter = false;
    volumeFacts.fileExclusions = std::vector<std::string>{"\\Excluded"};
    facts.systemVolumeId = id;
    facts.runtime.horm = false;
    facts.current.overlayFlags = compat::ObservedBitFacts::unsupported();
    const auto repository = uwfMaintenanceRepository(system);
    // When both FullCommit and ROM disposition are absent under unsupported OverlayFlags,
    // FullCommit cannot be ruled out: commit requirements and automation must fail closed.
    const auto expectStateNotRecoverable = [](const auto& call) {
      bool threw = false;
      try {
        call();
      } catch (const OperationError& error) {
        threw = error.code() == std::make_error_code(std::errc::state_not_recoverable);
      }
      QVERIFY(threw);
    };
    expectStateNotRecoverable([&] { (void)repository->fileCommitRequirement(id); });
    expectStateNotRecoverable([&] { (void)repository->registryCommitRequirement(); });
    expectStateNotRecoverable([&] { (void)repository->registryDeletionCommitRequirement(); });
    expectStateNotRecoverable([&] { (void)repository->registryWriteRequirement(); });
    QCOMPARE(repository->automaticFileCommitDisposition(id), AutomaticCommitDisposition::Unavailable);

    // Explicit FullCommit=false without ROM disposition unlocks explicit manual commits
    // (exclusionsBypassWrites=false: exclusions cannot certify direct writes), while automatic
    // commits stay Unavailable because HORM transition disposition is unobserved.
    facts.runtime.fullCommit = false;
    QCOMPARE(repository->fileCommitRequirement(id), CommitRequirement::requiresUwfCommit(false));
    QCOMPARE(repository->registryCommitRequirement(), CommitRequirement::requiresUwfCommit(false));
    QCOMPARE(repository->registryDeletionCommitRequirement(), CommitRequirement::requiresUwfCommit(false));
    QCOMPARE(repository->registryWriteRequirement(), CommitRequirement::requiresUwfCommit(false));
    QCOMPARE(repository->automaticFileCommitDisposition(id), AutomaticCommitDisposition::Unavailable);

    // Observed zero ROM disposition confirms both FullCommit and HORM transition are
    // inactive, unlocking CheckDurability while keeping exclusionsBypassWrites=false.
    facts.runtime.fullCommit.reset();
    facts.runtime.romDisposition = compat::BitFacts::known(0);
    QCOMPARE(repository->fileCommitRequirement(id), CommitRequirement::requiresUwfCommit(false));
    QCOMPARE(repository->registryCommitRequirement(), CommitRequirement::requiresUwfCommit(false));
    QCOMPARE(repository->registryDeletionCommitRequirement(), CommitRequirement::requiresUwfCommit(false));
    QCOMPARE(repository->registryWriteRequirement(), CommitRequirement::requiresUwfCommit(false));
    QCOMPARE(repository->automaticFileCommitDisposition(id), AutomaticCommitDisposition::CheckDurability);

    // Confirmed FullCommit disposition blocks historical file/registry commits with
    // permission_denied even when Current OverlayFlags is unsupported, while keeping
    // direct registry deletion available.
    const auto expectPermissionDenied = [](const auto& call) {
      bool threw = false;
      try {
        call();
      } catch (const OperationError& error) {
        threw = error.code() == std::make_error_code(std::errc::permission_denied);
      }
      QVERIFY(threw);
    };
    for (const bool viaBooleanFact : {false, true}) {
      facts.runtime.romDisposition = {};
      facts.runtime.fullCommit.reset();
      if (viaBooleanFact) {
        facts.runtime.fullCommit = true;
      } else {
        facts.runtime.romDisposition.knownMask = compat::disposition::fullCommit;
        facts.runtime.romDisposition.valueBits = compat::disposition::fullCommit;
      }
      expectPermissionDenied([&] { (void)repository->fileCommitRequirement(id); });
      expectPermissionDenied([&] { (void)repository->registryCommitRequirement(); });
      const auto volumeTarget = repository->prepareVolumeTargets().front();
      const auto registryTarget = repository->prepareRegistryMaintenance();
      expectPermissionDenied([&] { (void)volumeTarget->commitFile("\\Historical.txt"); });
      expectPermissionDenied([&] { (void)volumeTarget->commitFileDeletion("\\Historical.txt"); });
      expectPermissionDenied([&] { (void)volumeTarget->commitFileDeletion("\\Excluded\\item.txt"); });
      expectPermissionDenied([&] { (void)registryTarget->commit("HKEY_LOCAL_MACHINE\\SOFTWARE\\Historical", "Value"); });
      expectPermissionDenied([&] { (void)registryTarget->commitHistoricalDeletion("HKEY_LOCAL_MACHINE\\SOFTWARE\\Historical", "Value"); });
      QVERIFY(system->writes.empty());
      QCOMPARE(repository->registryDeletionCommitRequirement(), CommitRequirement::requiresUwfCommit(false));
      QCOMPARE(registryTarget->commitDeletion("HKEY_LOCAL_MACHINE\\SOFTWARE\\Explicit", "Value"), WriteEffect::Confirmed);
      QCOMPARE(system->writes.size(), std::size_t{1});
      system->writes.clear();
    }
    facts.runtime.romDisposition = {};
    facts.runtime.fullCommit.reset();

    facts.current.overlayFlags =
        compat::ObservedBitFacts::failed(compat::Failure{compat::ErrorKind::Unavailable, compat::Effect::None, "Transient read failure", {}});
    QVERIFY_THROWS_EXCEPTION(OperationError, (void)repository->fileCommitRequirement(id));
    QVERIFY_THROWS_EXCEPTION(OperationError, (void)repository->registryCommitRequirement());
    QVERIFY_THROWS_EXCEPTION(OperationError, (void)repository->prepareRegistryMaintenance()->commitDeletion("HKEY_LOCAL_MACHINE\\SOFTWARE\\Drifted", "Value"));
    QVERIFY(system->writes.empty());
  }
  void directCommitTargetsDelegateManagementExcludedWritesUnderRom() {
    constexpr auto volume = test::application::fixtureVolumeId;
    constexpr auto excludedKey = "HKEY_LOCAL_MACHINE\\SOFTWARE\\Excluded";
    uwf::simulation::FakeUwfBackend::State initial;
    initial.current.filterEnabled = true;
    initial.current.overlayFlags = compat::flags::readOnlyMedia;
    initial.runtime.host.systemVolumeId = volume;
    initial.runtime.host.fileMaintenancePrefixes[volume] = "C:";
    initial.current.volumes.emplace(
        volume, uwf::simulation::FakeUwfBackend::VolumeConfiguration{
                    .volume = {volume, "C:", true, false, false}, .fileExclusions = {"\\Excluded"}, .swapfileSize = 0});
    initial.current.registryExclusions = {excludedKey};
    initial.next = initial.current;
    const auto backend = std::make_shared<uwf::simulation::FakeUwfBackend>(initial);
    const auto system = uwf::simulation::makeSimulatedUwf(backend);
    backend->seedFile(volume, "\\Excluded\\item.txt", "base");
    backend->seedFile(volume, "\\Protected.txt", "base");
    backend->seedRegistryValue(excludedKey, "Value", "base");
    backend->seedRegistryValue("HKEY_LOCAL_MACHINE\\SOFTWARE\\Protected", "Value", "base");
    const auto repository = uwfMaintenanceRepository(system);
    const auto fileTarget = repository->prepareVolumeTargets().front();
    const auto registryTarget = repository->prepareRegistryMaintenance();
    backend->clearTrace();
    QCOMPARE(fileTarget->commitFile("\\Excluded\\item.txt"), WriteEffect::Confirmed);
    QCOMPARE(registryTarget->commit(excludedKey, "Value"), WriteEffect::Confirmed);
    backend->clearTrace();
    QVERIFY_THROWS_EXCEPTION(OperationError, (void)fileTarget->commitFile("\\Protected.txt"));
    QVERIFY_THROWS_EXCEPTION(OperationError, (void)registryTarget->commit("HKEY_LOCAL_MACHINE\\SOFTWARE\\Protected", "Value"));
    for (const auto& entry : backend->trace()) QVERIFY(!compat::isWrite(entry.request));
  }
  void registryCommitReverifiesHormAndRomUnderWriteLock() {
    constexpr auto volume = test::application::fixtureVolumeId;
    constexpr auto protectedKey = "HKEY_LOCAL_MACHINE\\SOFTWARE\\ModeChanged";
    constexpr auto excludedKey = "HKEY_LOCAL_MACHINE\\SOFTWARE\\Excluded";
    enum class DriftMode { Rom, Horm, RomFullCommit };
    for (const auto driftMode : {DriftMode::Rom, DriftMode::Horm, DriftMode::RomFullCommit}) {
      uwf::simulation::FakeUwfBackend::State initial;
      initial.current.filterEnabled = true;
      initial.runtime.host.systemVolumeId = volume;
      initial.current.volumes.emplace(volume, uwf::simulation::FakeUwfBackend::VolumeConfiguration{{volume, "C:", true, false, false}, {}, 0});
      initial.current.registryExclusions = {excludedKey};
      initial.next = initial.current;
      const auto backend = std::make_shared<uwf::simulation::FakeUwfBackend>(initial);
      const auto system = uwf::simulation::makeSimulatedUwf(backend);
      backend->seedRegistryValue(protectedKey, "Value", "base");
      backend->writeRegistryValue(protectedKey, "Value", "changed");
      backend->seedRegistryValue(excludedKey, "Value", "base");

      auto source = std::make_shared<RegistryValues>();
      source->system = backend;
      source->key = QString::fromLatin1(protectedKey);
      source->names = {QStringLiteral("Value")};
      const auto repository = uwfMaintenanceRepository(system);
      CommitRequest request;
      std::shared_ptr<CommitBackend> prepared;
      CommitWorkflow workflow(repository, {[&](const auto& submitted, auto commitBackend) {
                                request = submitted;
                                prepared = std::move(commitBackend);
                              }},
                              source);
      workflow.commitRegistryKey(QString::fromLatin1(protectedKey), QStringLiteral("Value"));
      QVERIFY(prepared);
      const auto plan = prepared->prepare(request, {}, {}, {});
      QCOMPARE(plan.targets().size(), 1);

      // Mode transitions to ROM, HORM, or ROM+FullCommit after review and before execution.
      auto drifted = backend->snapshot();
      drifted.current.overlayFlags = compat::flags::readOnlyMedia;
      if (driftMode == DriftMode::Horm) {
        drifted.runtime.horm.enabled = true;
      } else if (driftMode == DriftMode::RomFullCommit) {
        drifted.runtime.horm.romDisposition = compat::disposition::fullCommit;
      }
      backend->seed(std::move(drifted));
      QVERIFY(system->refreshState({}).succeeded());
      backend->clearTrace();

      const auto outcome = prepared->execute(plan.targets().constFirst(), request.operation);
      QVERIFY(!outcome.succeeded);
      QCOMPARE(outcome.failureEffect, WriteEffect::None);
      QVERIFY(std::ranges::none_of(backend->trace(), [](const auto& entry) { return compat::isWrite(entry.request); }));
      QCOMPARE(backend->readRegistryValue(protectedKey, "Value"), std::optional<std::string>{"base"});

      // Under HORM, even an excluded key is rejected before dispatch.
      if (driftMode == DriftMode::Horm) {
        const auto direct = repository->prepareRegistryMaintenance();
        backend->clearTrace();
        QVERIFY_THROWS_EXCEPTION(OperationError, (void)direct->commit(excludedKey, "Value"));
        QVERIFY(std::ranges::none_of(backend->trace(), [](const auto& entry) { return compat::isWrite(entry.request); }));
      }
    }
  }
  void registryExecuteReinspectsAndRejectsSymlinkOrDeletedTarget_data() {
    QTest::addColumn<bool>("replacedWithSymlink");
    QTest::addColumn<bool>("wholeKey");
    QTest::newRow("symlink-value") << true << false;
    QTest::newRow("symlink-key") << true << true;
    QTest::newRow("deleted-value") << false << false;
    QTest::newRow("deleted-key") << false << true;
  }
  void registryExecuteReinspectsAndRejectsSymlinkOrDeletedTarget() {
    QFETCH(bool, replacedWithSymlink);
    QFETCH(bool, wholeKey);
    // B2 regression: PreparedCommitBackend::execute must re-inspect registry targets
    // symmetrically with files so a key/value replaced by a symlink or deleted after
    // prepare() is rejected before dispatching any UWF commit.
    class MutableRegistrySource final : public CommitTraversalSource {
     public:
      QString key;
      QString valueName;
      bool deleted = false;
      bool symlink = false;
      std::optional<CommitNode> inspect(const CommitNode& target) const override {
        if (deleted) return std::nullopt;
        CommitNode observed = target;
        if (symlink) observed.skip = {CommitSkipReason::ReparsePoint, {}};
        return observed;
      }
      QString enumerateChildren(const CommitNode& target, std::stop_token, const CommitNodeVisitor& visit) const override {
        if (target.kind == CommitTargetKind::RegistryKey && !valueName.isEmpty())
          visit({CommitTargetKind::RegistryValue, key, valueName, {}});
        return {};
      }
      bool exists(const CommitNode&) const override { return !deleted; }
      std::string driveLetterForPath(const QString&) const override { return {}; }
      FileCommitTarget resolveFileTarget(const QString&) const override { throw std::logic_error("unexpected"); }
    };
    constexpr auto volume = test::application::fixtureVolumeId;
    const auto key = QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\ReinspectTarget");
    const auto value = QStringLiteral("Entry");
    uwf::simulation::FakeUwfBackend::State initial;
    initial.current.filterEnabled = true;
    initial.runtime.host.systemVolumeId = volume;
    initial.current.volumes.emplace(volume, uwf::simulation::FakeUwfBackend::VolumeConfiguration{{volume, "C:", true, false, false}, {}, 0});
    initial.next = initial.current;
    const auto backend = std::make_shared<uwf::simulation::FakeUwfBackend>(initial);
    const auto system = uwf::simulation::makeSimulatedUwf(backend);
    backend->seedRegistryValue(key.toStdString(), value.toStdString(), "before");
    backend->writeRegistryValue(key.toStdString(), value.toStdString(), "after");

    const auto source = std::make_shared<MutableRegistrySource>();
    source->key = key;
    source->valueName = value;
    CommitRequest request;
    std::shared_ptr<CommitBackend> prepared;
    CommitWorkflow workflow(uwfMaintenanceRepository(system), {[&](const auto& submitted, auto commitBackend) {
                              request = submitted;
                              prepared = std::move(commitBackend);
                            }},
                            source);
    workflow.commitRegistryKey(key, wholeKey ? std::nullopt : std::optional<QString>{value});
    QVERIFY(prepared);
    const auto plan = prepared->prepare(request, {}, {}, {});
    const auto targets = plan.targets();
    QCOMPARE(targets.size(), 1);

    backend->clearTrace();
    source->symlink = replacedWithSymlink;
    source->deleted = !replacedWithSymlink;
    const auto outcome = prepared->execute(targets.front(), request.operation);
    QVERIFY(!outcome.succeeded);
    QCOMPARE(outcome.failureEffect, WriteEffect::None);
    QVERIFY(std::ranges::none_of(backend->trace(), [](const auto& entry) { return compat::isWrite(entry.request); }));
  }
  void prepareVolumeTargetsSurvivesUnrelatedUnknownDriveLetterAndConfirmsPartialNextRetention() {
    constexpr auto primary = test::application::fixtureVolumeId;
    constexpr auto secondary = test::application::otherFixtureVolumeId;
    auto initial = uwf::simulation::FakeUwfBackend::State{};
    initial.current.filterEnabled = true;
    initial.current.overlayType = static_cast<std::uint32_t>(core::OverlayType::Disk);
    initial.current.overlayFlags = compat::flags::persistent;
    initial.runtime.reset.state = 0;
    initial.runtime.host.systemVolumeId = primary;
    initial.current.volumes.emplace(primary, uwf::simulation::FakeUwfBackend::VolumeConfiguration{{primary, "C:", true, false, false}, {}, 0});
    initial.current.volumes.emplace(secondary, uwf::simulation::FakeUwfBackend::VolumeConfiguration{{secondary, "D:", true, false, false}, {}, 0});
    initial.next = initial.current;
    const auto backend = std::make_shared<uwf::simulation::FakeUwfBackend>(initial);
    const auto system = uwf::simulation::makeSimulatedUwf(backend);
    auto facts = system->state();
    // Unrelated secondary volume has unknown configured & physical drive letter:
    // prepareVolumeTargets() must NOT fail for primary C:.
    facts.current.volumes.findMutable(secondary)->driveLetter.reset();
    facts.targets[secondary].physicalDriveLetters.reset();
    // Partial Next inventory omits primary: automaticFileCommitDisposition() must
    // confirm Next via GetVolume when preservesOverlayData() is true -> SkipRetainedOverlay.
    facts.next.volumes.setInventory(compat::VolumeInventory{{{secondary, "D:", true, false, false}}, false});
    system->updateState(std::move(facts));

    const auto repository = uwfMaintenanceRepository(system);
    const auto targets = repository->prepareVolumeTargets();
    QCOMPARE(targets.size(), std::size_t{2});
    QCOMPARE(repository->automaticFileCommitDisposition(primary), AutomaticCommitDisposition::SkipRetainedOverlay);
  }
};
}  // namespace
QTEST_APPLESS_MAIN(MaintenanceRepositoryTests)
#include "MaintenanceRepositoryTests.moc"
