// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QTest>
#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "application/uwf/UwfRequestPrecheck.h"
#include "domain/uwf/solvers/UwfFailureSolver.h"
#include "simulation/app/SimulatedUwf.h"
#include "simulation/uwf/FakeUwfBackend.h"
#include "support/uwf/CapturedSolverOracle.h"

namespace {
using namespace uwf;
using namespace compat;
using Fake = uwf::simulation::FakeUwfBackend;
namespace oracle = test::solver_oracle;

constexpr auto path = "\\selected";
constexpr auto excluded = "\\excluded";
enum class Scene {
  FullOff,
  FullDispositionConflict,
  FullCopy,
  FullCopyFailure,
  SwapMissingOn,
  ServicingCompleted,
  HormNoOp,
  FileNoCopy,
  DiagnosticCandidates,
  MissingDeletion,
  DefaultRegistryCommit,
  InvalidDefaultDeletion,
  FalseProtection,
  NextFilter,
  FilterInvalidType,
  FilterSameInvalidType,
  ServicingRestoreFailed,
  ServicingIdleDisableWithoutControl,
  ServicingStartedEnableWithoutControl,
  ServicingStartedEnableKeepingNextFilter,
  ServicingFailedDisableWithoutControl,
  FullCommitRegistryDeletion
};
struct Case {
  const char* id;
  Scene scene;
  bool solverReject;
  bool backendSuccess;
};
constexpr std::array<Case, 22> cases{{{"full-off", Scene::FullOff, true, false},
                                      {"full-disposition3", Scene::FullDispositionConflict, true, false},
                                      {"full-successful-copies", Scene::FullCopy, false, true},
                                      {"full-copy-errors-do-not-change-receipt", Scene::FullCopyFailure, false, true},
                                      {"swap-missing-target-late-offline-check", Scene::SwapMissingOn, true, false},
                                      {"servicing-completed-late-failure", Scene::ServicingCompleted, true, false},
                                      {"horm-same-enabled-without-device", Scene::HormNoOp, true, false},
                                      {"file-excluded-no-copy-with-unready-view", Scene::FileNoCopy, false, true},
                                      {"diagnostic-metadata-candidates", Scene::DiagnosticCandidates, false, true},
                                      {"delete-missing-visible-target", Scene::MissingDeletion, false, false},
                                      {"commit-default-registry-value", Scene::DefaultRegistryCommit, false, true},
                                      {"default-registry-deletion-not-expressible", Scene::InvalidDefaultDeletion, true, false},
                                      {"read-false-is-not-absence", Scene::FalseProtection, false, true},
                                      {"read-next-not-current", Scene::NextFilter, false, true},
                                      {"filter-invalid-next-type-after-disposition", Scene::FilterInvalidType, false, false},
                                      {"filter-matching-next-skips-invalid-type", Scene::FilterSameInvalidType, false, true},
                                      {"servicing-receipt-keeps-failed-runtime-status", Scene::ServicingRestoreFailed, false, true},
                                      {"servicing-idle-disable-without-control", Scene::ServicingIdleDisableWithoutControl, false, true},
                                      {"servicing-started-enable-without-control", Scene::ServicingStartedEnableWithoutControl, false, true},
                                      {"servicing-started-enable-keeps-next-filter", Scene::ServicingStartedEnableKeepingNextFilter, false, true},
                                      {"servicing-failed-disable-saved-false-without-control", Scene::ServicingFailedDisableWithoutControl, false, true},
                                      {"full-commit-registry-deletion", Scene::FullCommitRegistryDeletion, false, true}}};
Fake::State initial(bool enabled = false, std::uint32_t flags = 0) {
  Fake::State state;
  state.current.filterEnabled = enabled;
  state.current.overlayFlags = flags;
  state.current.volumes.emplace(oracle::volume,
                                Fake::VolumeConfiguration{.volume = {oracle::volume, "C:", true, false, false}, .fileExclusions = {}, .swapfileSize = 0});
  state.next = state.current;
  state.capturedSettings = state.next;
  state.runtime.host.systemVolumeId = oracle::volume;
  state.runtime.host.fileMaintenancePrefixes[oracle::volume] = "C:";
  return state;
}
struct Fixture {
  std::shared_ptr<Fake> backend;
  Request request;
  UwfStateFacts facts;
};
Fixture fixture(Scene scene) {
  auto state = initial();
  Request request = GetBoolean{BooleanProperty::FilterEnabled};
  UwfStateFacts facts;
  const auto active = [&](std::uint32_t flags = 0) {
    state = initial(true, flags);
    facts.current.filterEnabled = true;
    facts.current.overlayFlags = ObservedBitFacts::known(flags);
    facts.runtime.controlDevicePresent = true;
    facts.runtime.horm = false;
    auto& vol = facts.current.volumes.emplace()[oracle::volume];
    vol.protectedVolume = true;
    vol.driveLetter = "C:";
    facts.targets[oracle::volume].physicalDriveLetters = std::vector<std::string>{"C:"};
  };
  switch (scene) {
    case Scene::FullOff:
      state = initial(false, 4);
      state.next.filterEnabled = true;
      request = SetBoolean{BooleanProperty::OverlayCommit, true};
      facts.current.filterEnabled = false;
      break;
    case Scene::FullDispositionConflict:
      active(4);
      state.runtime.horm.romDisposition = 3;
      request = SetBoolean{BooleanProperty::OverlayCommit, true};
      facts.runtime.romDisposition = BitFacts::known(3);
      break;
    case Scene::FullCopy:
    case Scene::FullCopyFailure:
      active(4);
      state.runtime.horm.fullCommitCopyFails = scene == Scene::FullCopyFailure;
      request = SetBoolean{BooleanProperty::OverlayCommit, true};
      facts.runtime.romDisposition = BitFacts::known(0);
      break;
    case Scene::SwapMissingOn:
      active();
      request = CreateSwapfile{oracle::otherVolume};
      facts.next.volumes.emplace();
      break;
    case Scene::ServicingCompleted:
      state = initial();
      state.runtime.servicing.status = Fake::ServicingStatus::Completed;
      request = SetBoolean{BooleanProperty::ServicingEnabled, true};
      facts.runtime.servicingStatus = 2;
      break;
    case Scene::HormNoOp:
      state = initial(false, 4);
      state.runtime.horm.enabled = true;
      state.runtime.host.controlDevicePresent = false;
      request = SetBoolean{BooleanProperty::HormEnabled, true};
      facts.runtime.horm = true;
      facts.current.filterEnabled = false;
      facts.runtime.controlDevicePresent = false;
      break;
    case Scene::FileNoCopy:
      active();
      state.current.volumes.at(oracle::volume).fileExclusions = {excluded};
      state.runtime.commits.defaultFileView = Fake::PersistentView::NotReady;
      request = CommitFile{oracle::volume, excluded};
      facts.targets[oracle::volume].persistentFileViewReady = false;
      facts.current.volumes.findMutable(oracle::volume)->fileExclusions = std::vector<std::string>{excluded};
      break;
    case Scene::DiagnosticCandidates:
      active();
      state.runtime.diagnostics.candidateReports[oracle::volume] = {{"\\clean", 8192}, {"\\invisible", 4096}};
      request = GetOverlayFiles{oracle::volume};
      break;
    case Scene::MissingDeletion:
      active();
      request = CommitFileDeletion{oracle::volume, path};
      facts.fileObservation = FileTargetObservation{request, oracle::volume, {11, FileMaintenanceKind::Missing, false}};
      break;
    case Scene::DefaultRegistryCommit:
      active();
      request = CommitRegistry{oracle::key, std::string{}};
      facts.systemVolumeId = oracle::volume;
      break;
    case Scene::InvalidDefaultDeletion:
      request = CommitRegistryDeletion{oracle::key, std::string{}};
      break;
    case Scene::FalseProtection:
      active();
      state.current.volumes.at(oracle::volume).volume.protectedVolume = false;
      request = GetVolumeProperty{volumePath(oracle::volume), VolumeProperty::Protected, Session::Current};
      facts.current.volumes.findMutable(oracle::volume)->protectedVolume = false;
      break;
    case Scene::NextFilter:
      state = initial(false);
      state.next.filterEnabled = true;
      request = GetBoolean{BooleanProperty::FilterEnabled, Session::Next};
      facts.current.filterEnabled = false;
      facts.next.filterEnabled = true;
      break;
    case Scene::FilterInvalidType:
      active(4);
      state.next.overlayType = 2;
      request = SetBoolean{BooleanProperty::FilterEnabled, false};
      facts.next.filterEnabled = true;
      facts.next.overlayType = 2;
      facts.administrator = true;
      break;
    case Scene::ServicingRestoreFailed:
      active();
      state.runtime.host.controlDevicePresent = false;
      state.runtime.servicing.status = Fake::ServicingStatus::Started;
      state.runtime.servicing.savedFilterEnabled = true;
      state.next.servicingEnabled = true;
      state.next.filterEnabled = true;
      request = SetBoolean{BooleanProperty::ServicingEnabled, false};
      facts.runtime.controlDevicePresent = std::nullopt;
      facts.runtime.servicingStatus = 1;
      facts.runtime.savedServicingFilter = SavedFilterState::Enabled;
      facts.next.filterEnabled = true;
      facts.next.overlayType = 0;
      break;
    case Scene::ServicingIdleDisableWithoutControl:
      active();
      state.runtime.host.controlDevicePresent = false;
      state.runtime.servicing.status = Fake::ServicingStatus::NotStarted;
      state.runtime.servicing.savedFilterEnabled = std::nullopt;
      state.next.servicingEnabled = true;
      state.next.filterEnabled = true;
      request = SetBoolean{BooleanProperty::ServicingEnabled, false};
      facts.administrator = true;
      facts.runtime.controlDevicePresent = false;
      facts.runtime.servicingStatus = 0;
      facts.runtime.savedServicingFilter = SavedFilterState::Absent;
      facts.next.filterEnabled = true;
      facts.next.overlayType = 0;
      break;
    case Scene::ServicingStartedEnableWithoutControl:
    case Scene::ServicingStartedEnableKeepingNextFilter: {
      active();
      const bool nextFilter = scene == Scene::ServicingStartedEnableKeepingNextFilter;
      state.runtime.host.controlDevicePresent = nextFilter;
      state.runtime.servicing.status = Fake::ServicingStatus::Started;
      state.runtime.servicing.savedFilterEnabled = !nextFilter;
      state.next.servicingEnabled = false;
      state.next.filterEnabled = nextFilter;
      request = SetBoolean{BooleanProperty::ServicingEnabled, true};
      facts.administrator = true;
      facts.runtime.controlDevicePresent = nextFilter;
      facts.runtime.servicingStatus = 1;
      facts.runtime.savedServicingFilter = savedFilterStateFrom(!nextFilter);
      facts.next.filterEnabled = nextFilter;
      facts.next.overlayType = 0;
      break;
    }
    case Scene::ServicingFailedDisableWithoutControl:
      active();
      state.runtime.host.controlDevicePresent = false;
      state.runtime.servicing.status = Fake::ServicingStatus::Failed;
      state.runtime.servicing.savedFilterEnabled = false;
      state.next.servicingEnabled = true;
      state.next.filterEnabled = false;
      request = SetBoolean{BooleanProperty::ServicingEnabled, false};
      facts.administrator = true;
      facts.runtime.controlDevicePresent = false;
      facts.runtime.servicingStatus = 3;
      facts.runtime.savedServicingFilter = SavedFilterState::Disabled;
      facts.next.filterEnabled = false;
      facts.next.overlayType = 0;
      break;
    case Scene::FilterSameInvalidType:
      active(4);
      state.next.overlayType = 2;
      state.runtime.horm.romDisposition = 2;
      request = SetBoolean{BooleanProperty::FilterEnabled, true};
      facts.next.filterEnabled = true;
      facts.next.overlayType = 2;
      facts.runtime.romDisposition = BitFacts::known(2);
      facts.administrator = true;
      break;
    case Scene::FullCommitRegistryDeletion:
      active(4);
      state.runtime.horm.romDisposition = disposition::fullCommit;
      request = CommitRegistryDeletion{oracle::key, std::string{"value"}};
      facts.systemVolumeId = oracle::volume;
      facts.runtime.romDisposition = BitFacts::known(disposition::fullCommit);
      facts.runtime.fullCommit = true;
      break;
  }
  auto backend = std::make_shared<Fake>(state, "IndependentBackend");
  if (scene == Scene::FullCopy || scene == Scene::FullCopyFailure) {
    backend->seedFile(oracle::volume, path, "before");
    backend->writeFile(oracle::volume, path, "after");
  }
  if (scene == Scene::FileNoCopy) {
    backend->seedFile(oracle::volume, excluded, "before");
    backend->writeFile(oracle::volume, excluded, "after");
  }
  if (scene == Scene::DiagnosticCandidates) backend->seedFile(oracle::volume, "\\clean", "unchanged");
  if (scene == Scene::DefaultRegistryCommit) {
    backend->seedRegistryValue(oracle::key, "", "before");
    backend->writeRegistryValue(oracle::key, "", "after");
  }
  if (scene == Scene::FullCommitRegistryDeletion) backend->seedRegistryValue(oracle::key, "value", "before");
  return {backend, std::move(request), std::move(facts)};
}
Value expectedValue(Scene scene) {
  if (scene == Scene::FalseProtection) return false;
  if (scene == Scene::NextFilter) return true;
  if (scene == Scene::DiagnosticCandidates) return std::vector<OverlayFile>{{"\\clean", 8192}, {"\\invisible", 4096}};
  return std::monostate{};
}
void compareSuccessfulEffects(Scene scene, const Fake& backend) {
  if (scene == Scene::FullCopy) {
    QCOMPARE(backend.snapshot().runtime.horm.romDisposition, std::uint32_t{4});
    QCOMPARE(backend.readFile(oracle::volume, path), std::optional<std::string>{"after"});
  }
  if (scene == Scene::FullCopyFailure) {
    QCOMPARE(backend.snapshot().runtime.horm.romDisposition, std::uint32_t{4});
    QCOMPARE(backend.readFile(oracle::volume, path), std::optional<std::string>{"before"});
  }
  if (scene == Scene::FileNoCopy) QCOMPARE(backend.readFile(oracle::volume, excluded), std::optional<std::string>{"after"});
  if (scene == Scene::DefaultRegistryCommit) QCOMPARE(backend.readRegistryValue(oracle::key, ""), std::optional<std::string>{"after"});
  if (scene == Scene::ServicingStartedEnableKeepingNextFilter) {
    const auto state = backend.snapshot();
    QVERIFY(state.next.servicingEnabled && state.next.filterEnabled);
    QCOMPARE(state.runtime.servicing.status, Fake::ServicingStatus::Started);
    QCOMPARE(state.runtime.servicing.savedFilterEnabled, std::optional<bool>{false});
  }
  if (scene == Scene::ServicingIdleDisableWithoutControl || scene == Scene::ServicingStartedEnableWithoutControl ||
      scene == Scene::ServicingFailedDisableWithoutControl) {
    const auto after = backend.snapshot();
    QVERIFY(after.current.filterEnabled);
    QCOMPARE(after.runtime.host.controlDevicePresent, std::optional<bool>{false});
    QCOMPARE(after.next.servicingEnabled, scene == Scene::ServicingStartedEnableWithoutControl);
    QCOMPARE(after.next.filterEnabled, scene == Scene::ServicingIdleDisableWithoutControl);
    if (scene == Scene::ServicingIdleDisableWithoutControl) {
      QCOMPARE(after.runtime.servicing.status, Fake::ServicingStatus::NotStarted);
      QVERIFY(!after.runtime.servicing.savedFilterEnabled);
    } else if (scene == Scene::ServicingStartedEnableWithoutControl) {
      QCOMPARE(after.runtime.servicing.status, Fake::ServicingStatus::Started);
      QCOMPARE(after.runtime.servicing.savedFilterEnabled, std::optional<bool>{true});
    } else {
      QCOMPARE(after.runtime.servicing.status, Fake::ServicingStatus::Completed);
      QCOMPARE(after.runtime.servicing.savedFilterEnabled, std::optional<bool>{false});
    }
  }
}

class LiteralReadPort final : public UwfTransport {
 public:
  std::vector<std::pair<Request, Response>> replies;
  mutable std::vector<Request> calls;
  std::function<void(const Request&)> before;
  Capability probeImpl(const Request&) const override { return {Support::Supported, {}}; }
  Response dispatch(const Request& request, const Context& = {}) const override {
    calls.push_back(request);
    if (before) before(request);
    const auto found = std::ranges::find_if(replies, [&](const auto& entry) { return entry.first == request; });
    return found == replies.end() ? Response::fail(ErrorKind::Unsupported, "No literal observation supplied") : found->second;
  }
};
}  // namespace
class UwfPrecheckDifferentialTests final : public QObject {
  Q_OBJECT
 private slots:
  void solverUsesOnlyThePublishedFileTarget_data() {
    QTest::addColumn<int>("scene");
    QTest::addColumn<bool>("reject");
    for (const auto& [name, scene, reject] :
         std::array{std::tuple{"missing", 0, true}, std::tuple{"reserved", 1, true}, std::tuple{"directory", 2, true}, std::tuple{"long-full-target", 3, true},
                    std::tuple{"nonempty-deletion", 4, true}, std::tuple{"ordinary-file", 5, false}, std::tuple{"unavailable-mapping", 6, false},
                    std::tuple{"malformed-kind", 7, true}, std::tuple{"unobserved-target", 8, false}})
      QTest::newRow(name) << scene << reject;
  }
  void solverUsesOnlyThePublishedFileTarget() {
    QFETCH(int, scene);
    QFETCH(bool, reject);
    auto source = std::make_shared<LiteralReadPort>();
    const std::string selectedPath = scene == 1 ? "\\pagefile.sys" : scene == 3 ? "\\" + std::string(250, 'a') : "\\selected";
    const Request request = scene == 4 ? Request{CommitFileDeletion{oracle::volume, selectedPath}} : Request{CommitFile{oracle::volume, selectedPath}};
    UwfStateFacts published;
    published.current.filterEnabled = true;
    published.current.overlayFlags = ObservedBitFacts::known(0);
    published.runtime.horm = false;
    auto& vol = published.current.volumes.emplace()[oracle::volume];
    vol.protectedVolume = true;
    vol.driveLetter = "C:";
    published.targets[oracle::volume].physicalDriveLetters = std::vector<std::string>{"C:"};
    if (scene != 6 && scene != 8)
      published.fileObservation = FileTargetObservation{request, oracle::volume,
                                                        {scene == 3 ? std::size_t{260} : std::size_t{11},
                                                         scene == 0   ? FileMaintenanceKind::Missing
                                                         : scene == 2 ? FileMaintenanceKind::EmptyDirectory
                                                         : scene == 4 ? FileMaintenanceKind::NonemptyDirectory
                                                         : scene == 7 ? static_cast<FileMaintenanceKind>(99)
                                                                      : FileMaintenanceKind::File,
                                                         scene == 1}};
    source->replies = {{request, Response::success(std::monostate{}, Effect::Confirmed)}};
    const app::PrecheckedUwf checked(source, &compat::inferUwfRequestFailure);
    checked.updateState(std::move(published));
    const auto response = checked.execute(request);
    QCOMPARE(response.succeeded(), !reject);
    QCOMPARE(source->calls.size(), reject ? std::size_t{0} : std::size_t{1});
    if (reject) {
      QCOMPARE(response.effect, Effect::None);
      QVERIFY(response.failure);
      if (scene == 7) {
        QCOMPARE(response.failure->kind, ErrorKind::Protocol);
      } else {
        QVERIFY(!response.failure->diagnostics.empty());
        QCOMPARE(response.failure->diagnostics.front().backend, std::string{"UwfAdmission"});
      }
    } else {
      QCOMPARE(source->calls.front(), request);
    }
  }
  void ordinaryFileErrorsPrecedeCommitRestrictions_data() {
    QTest::addColumn<std::string>("targetPath");
    QTest::addColumn<FileMaintenanceKind>("kind");
    QTest::addColumn<ErrorKind>("error");
    QTest::newRow("missing") << std::string("\\missing") << FileMaintenanceKind::Missing << ErrorKind::NotFound;
    QTest::newRow("directory") << std::string("\\dir") << FileMaintenanceKind::EmptyDirectory << ErrorKind::InvalidArgument;
    QTest::newRow("length-before-existence") << ("\\" + std::string(257, 'x')) << FileMaintenanceKind::Missing << ErrorKind::InvalidArgument;
  }
  void ordinaryFileErrorsPrecedeCommitRestrictions() {
    QFETCH(std::string, targetPath);
    QFETCH(FileMaintenanceKind, kind);
    QFETCH(ErrorKind, error);
    const Request request = CommitFile{oracle::volume, targetPath};
    UwfStateFacts facts;
    facts.current.filterEnabled = true;
    auto& volume = facts.current.volumes.emplace()[oracle::volume];
    volume.protectedVolume = true;
    volume.driveLetter = "C:";
    volume.fileExclusions = std::vector<std::string>{};
    facts.targets[oracle::volume].physicalDriveLetters = std::vector<std::string>{"C:"};
    facts.fileObservation = FileTargetObservation{request, oracle::volume, {2 + targetPath.size(), kind, false}};
    facts.targets[oracle::volume].persistentFileViewReady = false;
    facts.runtime.horm = false;
    facts.runtime.romDisposition = BitFacts::known(0);
    auto transport = std::make_shared<LiteralReadPort>();
    for (const bool rom : {false, true}) {
      facts.current.overlayFlags = ObservedBitFacts::known(rom ? flags::readOnlyMedia : 0u);
      for (const bool solver : {false, true}) {
        app::PrecheckedUwf checked(transport, solver ? &compat::inferUwfRequestFailure : nullptr);
        checked.updateState(facts);
        const auto response = checked.execute(request);
        QVERIFY(response.failure);
        QCOMPARE(response.failure->kind, error);
        QCOMPARE(response.effect, Effect::None);
        QVERIFY(transport->calls.empty());
      }
    }
  }
  void sharedStateAccessDoesNotExecuteProvider() {
    auto source = std::make_shared<LiteralReadPort>();
    UwfStateFacts initial;
    initial.current.filterEnabled = false;
    initial.runtime.horm = true;
    initial.runtime.warningThreshold = 777;
    const app::PrecheckedUwf checked(source, &compat::inferUwfRequestFailure);
    checked.updateState(initial);
    const auto first = checked.stateSnapshot();
    initial.runtime.warningThreshold = 888;
    checked.updateState(initial);
    QCOMPARE(first->runtime.warningThreshold, std::optional<std::uint32_t>{777});
    const auto published = checked.state();
    QCOMPARE(published.current.filterEnabled, std::optional{false});
    QCOMPARE(published.runtime.horm, std::optional{true});
    QCOMPARE(published.runtime.warningThreshold, std::optional<std::uint32_t>{888});
    QVERIFY(source->calls.empty());
  }
  void optionalSolverUsesIndependentContractCases_data() {
    QTest::addColumn<int>("index");
    for (std::size_t i = 0; i < cases.size(); ++i) QTest::newRow(cases[i].id) << static_cast<int>(i);
  }
  void optionalSolverUsesIndependentContractCases() {
    QFETCH(int, index);
    const auto vector = cases.at(static_cast<std::size_t>(index));
    auto bare = fixture(vector.scene);
    auto gated = fixture(vector.scene);
    const auto beforeGated = gated.backend->snapshot();
    app::PrecheckedUwf withoutInference(bare.backend, nullptr);
    withoutInference.updateState(bare.facts);
    app::PrecheckedUwf system(gated.backend, &compat::inferUwfRequestFailure);
    system.updateState(gated.facts);
    const auto bareResult = withoutInference.execute(bare.request);
    const auto gatedResult = system.execute(gated.request);
    if (vector.scene == Scene::FilterInvalidType) {
      QCOMPARE(bareResult.effect, Effect::Uncertain);
      QCOMPARE(gated.backend->snapshot().runtime.horm.romDisposition, disposition::filterChange);
      QCOMPARE(bare.backend->snapshot().runtime.horm.romDisposition, disposition::filterChange);
    }
    const bool refreshFails = vector.scene == Scene::ServicingRestoreFailed || vector.scene == Scene::ServicingIdleDisableWithoutControl ||
                              vector.scene == Scene::ServicingStartedEnableWithoutControl || vector.scene == Scene::ServicingFailedDisableWithoutControl;
    if (refreshFails) {
      const auto verifyAcknowledgedWrite = [&](const Fixture& fixture, const app::PrecheckedUwf& facade, const Response& response) {
        // These servicing setter receipts succeed even when Current is active
        // without its control device. Observing that unhealthy runtime must fail
        // the public refresh without changing the write receipt.
        const auto trace = fixture.backend->trace();
        const auto write = std::ranges::find_if(trace, [&](const auto& entry) { return entry.request == fixture.request; });
        QVERIFY(write != trace.end());
        QCOMPARE(write->response.succeeded(), vector.backendSuccess);
        QCOMPARE(write->response.effect, Effect::Confirmed);
        QCOMPARE(std::ranges::count(trace, fixture.request, &Fake::TraceEntry::request), std::ptrdiff_t{1});
        const Request fullCommit = GetBoolean{BooleanProperty::OverlayCommit};
        const auto observation = std::ranges::find(trace, fullCommit, &Fake::TraceEntry::request);
        QVERIFY(observation != trace.end());
        QVERIFY(observation->response.failure);
        QCOMPARE(observation->response.failure->kind, ErrorKind::Failed);
        QCOMPARE(observation->response.failure->message, std::string{"The UWF volume control device is unavailable"});
        QCOMPARE(observation->response.failure->diagnostics.size(), std::size_t{1});
        QCOMPARE(observation->response.failure->diagnostics.front().code, static_cast<std::int32_t>(0x8000ffffu));
        QCOMPARE(std::ranges::count(trace, fullCommit, &Fake::TraceEntry::request), std::ptrdiff_t{1});
        QVERIFY(response.failure);
        QCOMPARE(response.failure->kind, observation->response.failure->kind);
        QCOMPARE(response.failure->diagnostics.size(), std::size_t{1});
        QCOMPARE(response.failure->diagnostics.front().code, observation->response.failure->diagnostics.front().code);
        QCOMPARE(response.failure->diagnostics.front().detail, observation->response.failure->diagnostics.front().detail);
        QCOMPARE(response.effect, Effect::Confirmed);
        QVERIFY(response.failure->message.find("write completed") != std::string::npos);
        const auto published = facade.state();
        QVERIFY(published.refreshFailure);
        QCOMPARE(published.refreshFailure->kind, observation->response.failure->kind);
        QCOMPARE(published.refreshFailure->message, observation->response.failure->message);
      };
      verifyAcknowledgedWrite(bare, withoutInference, bareResult);
      verifyAcknowledgedWrite(gated, system, gatedResult);
    }
    QCOMPARE(bareResult.succeeded(), vector.backendSuccess && !refreshFails);
    if (vector.solverReject) {
      QVERIFY(gatedResult.failure);
      QCOMPARE(gatedResult.effect, Effect::None);
      QVERIFY(gated.backend->trace().empty());
      QVERIFY(gated.backend->primitiveRequests().empty());
      QCOMPARE(gated.backend->snapshot(), beforeGated);
      QVERIFY(bareResult.failure);
      QCOMPARE(bareResult.failure->kind, gatedResult.failure->kind);
      QCOMPARE(bareResult.failure->message, gatedResult.failure->message);
      QCOMPARE(bareResult.failure->readCompletion, gatedResult.failure->readCompletion);
      QCOMPARE(bareResult.effect, gatedResult.effect);
      QCOMPARE(bare.backend->snapshot(), beforeGated);
      QVERIFY(bare.backend->primitiveRequests().empty());
    } else {
      QCOMPARE(gatedResult.succeeded(), vector.backendSuccess && !refreshFails);
      QCOMPARE(gatedResult.effect, bareResult.effect);
      QCOMPARE(gatedResult.failure.has_value(), bareResult.failure.has_value());
      if (gatedResult.failure) {
        QCOMPARE(gatedResult.failure->kind, bareResult.failure->kind);
        QCOMPARE(gatedResult.failure->effect, bareResult.failure->effect);
        QCOMPARE(gatedResult.failure->message, bareResult.failure->message);
        QCOMPARE(gatedResult.failure->diagnostics.size(), bareResult.failure->diagnostics.size());
        for (std::size_t diagnostic = 0; diagnostic < gatedResult.failure->diagnostics.size(); ++diagnostic) {
          const auto& actual = gatedResult.failure->diagnostics[diagnostic];
          const auto& expected = bareResult.failure->diagnostics[diagnostic];
          QCOMPARE(actual.backend, expected.backend);
          QCOMPARE(actual.operation, expected.operation);
          QCOMPARE(actual.code, expected.code);
          QCOMPARE(actual.detail, expected.detail);
        }
      }
      if (vector.backendSuccess) {
        QVERIFY(gatedResult.value == expectedValue(vector.scene));
        QVERIFY(bareResult.value == expectedValue(vector.scene));
        compareSuccessfulEffects(vector.scene, *bare.backend);
        compareSuccessfulEffects(vector.scene, *gated.backend);
      }
      QCOMPARE(gated.backend->snapshot(), bare.backend->snapshot());
    }
    if (isWrite(gated.request)) {
      const auto verifyTrace = [&](const Fake& backend, const Response& response) {
        const auto primitives = backend.primitiveRequests();
        std::vector<Request> writes;
        std::vector<Request> reads;
        bool refreshing = false;
        for (const auto& request : primitives) {
          if (isWrite(request)) {
            QVERIFY2(!refreshing, "The original write must not be replayed during or after state refresh");
            writes.push_back(request);
          } else {
            refreshing = true;
            reads.push_back(request);
          }
        }
        QCOMPARE(writes, response.effect == Effect::None ? std::vector<Request>{} : std::vector<Request>{gated.request});
        const auto* boolean = std::get_if<SetBoolean>(&gated.request);
        const bool observedWorkflow =
            boolean && (boolean->property == BooleanProperty::ServicingEnabled || boolean->property == BooleanProperty::OverlayCommit);
        const bool dataCommit = std::holds_alternative<CommitFile>(gated.request) || std::holds_alternative<CommitFileDeletion>(gated.request) ||
                                std::holds_alternative<CommitRegistry>(gated.request) || std::holds_alternative<CommitRegistryDeletion>(gated.request);
        const bool needsRefresh =
            (observedWorkflow && response.succeeded() && !writes.empty()) || (!dataCommit && response.failure && response.effect != Effect::None);
        if (!needsRefresh) {
          QVERIFY2(reads.empty(), "Ordinary successful writes and side-effect-free rejections must not query other capabilities");
        } else {
          // One explicit global refresh follows the original receipt. Repeated
          // checkpoints would reveal another refresh or per-field confirmation.
          for (const auto& checkpoint : std::vector<Request>{
                   GetBoolean{BooleanProperty::FilterEnabled, Session::Current}, GetBoolean{BooleanProperty::FilterEnabled, Session::Next},
                   GetBoolean{BooleanProperty::ShutdownPending}, GetNumber{NumberProperty::WarningThreshold}, GetNumber{NumberProperty::CriticalThreshold}})
            QCOMPARE(std::ranges::count(reads, checkpoint), std::ptrdiff_t{1});
          for (const auto& read : reads) QCOMPARE(std::ranges::count(reads, read), std::ptrdiff_t{1});
        }
      };
      verifyTrace(*gated.backend, gatedResult);
      verifyTrace(*bare.backend, bareResult);
    }
    if (vector.scene == Scene::ServicingRestoreFailed) {
      QCOMPARE(bareResult.effect, Effect::Confirmed);
      QCOMPARE(gatedResult.effect, Effect::Confirmed);
      QCOMPARE(gated.backend->snapshot().runtime.servicing.status, Fake::ServicingStatus::Failed);
    }
    if (vector.scene == Scene::FilterSameInvalidType) {
      QCOMPARE(bareResult.effect, Effect::None);
      QCOMPARE(gated.backend->snapshot(), beforeGated);
    }
  }
  void unavailableFactsNeverTriggerAProviderLookup() {
    auto source = std::make_shared<LiteralReadPort>();
    const Request request = GetBoolean{BooleanProperty::FilterEnabled};
    source->replies = {{request, Response::success(false)}};
    const app::PrecheckedUwf checked(source, &compat::inferUwfRequestFailure);
    const auto response = checked.execute(request);
    QVERIFY(response.succeeded());
    QCOMPARE(std::get<bool>(response.value), false);
    QCOMPARE(source->calls, std::vector<Request>{request});
  }
  void cancellationNeverSubmitsTheTarget() {
    auto source = std::make_shared<LiteralReadPort>();
    const app::PrecheckedUwf checked(source, &compat::inferUwfRequestFailure);
    std::stop_source stop;
    stop.request_stop();
    const auto result = checked.execute(GetBoolean{BooleanProperty::FilterEnabled}, {stop.get_token()});
    QVERIFY(result.failure);
    QCOMPARE(result.failure->kind, ErrorKind::Canceled);
    QCOMPARE(result.effect, Effect::None);
    QVERIFY(source->calls.empty());
  }
  void contextFactsOverrideThePublishedSnapshotWithoutRefreshing() {
    auto source = std::make_shared<LiteralReadPort>();
    const Request request = CommitFile{oracle::volume, path};
    UwfStateFacts published;
    published.current.filterEnabled = false;
    published.current.volumes.emplace()[oracle::volume].driveLetter = "C:";
    published.targets[oracle::volume].physicalDriveLetters = std::vector<std::string>{"C:"};
    published.fileObservation = FileTargetObservation{request, oracle::volume, {11, FileMaintenanceKind::Missing, false}};
    source->replies = {{request, Response::success()}};
    auto prepared = published;
    prepared.fileObservation->target.kind = FileMaintenanceKind::File;
    int refreshes = 0;
    const app::PrecheckedUwf checked(source, &compat::inferUwfRequestFailure, [&](const UwfTransport&, UwfStateFacts&, const Context&) {
      ++refreshes;
      return Response::success();
    });
    checked.updateState(std::move(published));
    const auto response = checked.execute(request, {{}, &prepared});
    QVERIFY(response.succeeded());
    QCOMPARE(source->calls, std::vector<Request>{request});
    QCOMPARE(refreshes, 0);
    QCOMPARE(checked.state().fileObservation->target.kind, FileMaintenanceKind::Missing);

    const auto withoutOverride = checked.execute(request);
    QVERIFY(withoutOverride.failure);
    QCOMPARE(withoutOverride.failure->kind, ErrorKind::NotFound);
    QCOMPARE(withoutOverride.effect, Effect::None);
    QCOMPARE(source->calls, std::vector<Request>{request});
    QCOMPARE(refreshes, 0);
  }
  void bothSolverModesReportTheFirstKnownHormBlocker() {
    const Request request = SetBoolean{BooleanProperty::HormEnabled, true};
    UwfStateFacts state;
    state.runtime.horm = false;
    state.runtime.hiberFile = false;
    state.current.filterEnabled = false;
    state.current.overlayFlags = ObservedBitFacts::known(0);
    for (bool control : {false, true}) {
      state.runtime.controlDevicePresent = control;
      for (bool solver : {false, true}) {
        auto transport = std::make_shared<LiteralReadPort>();
        app::PrecheckedUwf system(transport, solver ? &compat::inferUwfRequestFailure : nullptr);
        system.updateState(state);
        const auto response = system.execute(request);
        QVERIFY(response.failure);
        QCOMPARE(response.failure->kind, control ? ErrorKind::Conflict : ErrorKind::Unavailable);
        QCOMPARE(response.failure->diagnostics.front().operation, control ? "HormEnableNeedsHiberFile" : "ControlDeviceRequired");
        QCOMPARE(response.effect, Effect::None);
        QVERIFY(transport->calls.empty());
      }
    }
  }
  void invalidServicingResetIsRejectedBeforeStatusSelection() {
    UwfStateFacts state;
    state.next.overlayType = 99;
    state.runtime.controlDevicePresent = false;
    for (const bool solver : {false, true}) {
      auto transport = std::make_shared<LiteralReadPort>();
      app::PrecheckedUwf system(transport, solver ? &compat::inferUwfRequestFailure : nullptr);
      for (const auto status :
           {std::optional<std::uint32_t>{}, std::optional<std::uint32_t>{servicingStatus::notStarted},
            std::optional<std::uint32_t>{servicingStatus::completed}}) {
        state.runtime.servicingStatus = status;
        system.updateState(state);
        for (const bool enable : {false, true}) {
          const auto response = system.execute(SetBoolean{BooleanProperty::ServicingEnabled, enable});
          QVERIFY(response.failure);
          QCOMPARE(response.failure->kind, ErrorKind::Protocol);
          QCOMPARE(response.failure->diagnostics.front().operation, "InvalidStoredOverlayType");
          QCOMPARE(response.effect, Effect::None);
          QVERIFY(response.attempts.empty());
          QVERIFY(transport->calls.empty());
        }
      }
    }
  }
  void volumeAbsencePrecedesUnavailableReadCapability_data() {
    QTest::addColumn<bool>("solver");
    QTest::addColumn<bool>("absenceKnown");
    QTest::newRow("solver-on-known-absent") << true << true;
    QTest::newRow("solver-off-known-absent") << false << true;
    QTest::newRow("solver-on-unobserved") << true << false;
    QTest::newRow("solver-off-unobserved") << false << false;
  }
  void volumeAbsencePrecedesUnavailableReadCapability() {
    QFETCH(bool, solver);
    QFETCH(bool, absenceKnown);
    const auto fake = std::make_shared<Fake>(initial());
    app::PrecheckedUwf system(fake, solver ? &compat::inferUwfRequestFailure : nullptr);
    UwfStateFacts facts;
    if (absenceKnown) facts.current.volumes.emplace();
    system.updateState(facts);
    const std::array<Request, 2> reads{GetVolumeProperty{oracle::otherVolume, VolumeProperty::Protected}, GetFileExclusions{oracle::otherVolume}};
    for (const auto& request : reads) {
      fake->setCapability(request, {Support::Unavailable, "The provider is unavailable"});
      fake->clearTrace();
      const auto response = system.execute(request);
      QVERIFY(response.failure);
      QCOMPARE(response.failure->kind, absenceKnown ? ErrorKind::NotFound : ErrorKind::Unavailable);
      QCOMPARE(response.effect, Effect::None);
      QCOMPARE(fake->trace().size(), absenceKnown ? std::size_t{0} : std::size_t{1});
    }
  }
  void swapfileInfersFailureOnlyForRequiredRegistration_data() {
    QTest::addColumn<bool>("membershipKnown");
    QTest::addColumn<bool>("registered");
    QTest::addColumn<bool>("eligible");
    QTest::newRow("missing-ineligible-fixed-volume") << true << false << false;
    QTest::newRow("missing-eligible-fixed-volume") << true << false << true;
    QTest::newRow("registered-ineligible-for-new-registration") << true << true << false;
    QTest::newRow("registered-eligible-fixed-volume") << true << true << true;
    QTest::newRow("unobserved-membership-ineligible-fixed-volume") << false << false << false;
  }
  void swapfileInfersFailureOnlyForRequiredRegistration() {
    QFETCH(bool, membershipKnown);
    QFETCH(bool, registered);
    QFETCH(bool, eligible);
    const std::string id = oracle::otherVolume;
    const Request request = CreateSwapfile{id};
    auto initialState = initial();
    if (registered) initialState.next.volumes[id].volume = {id, "D:", false, false, false};
    initialState.runtime.host.physicalVolumes[id] = {true, eligible};
    const bool registrationRejected = membershipKnown && !registered && !eligible;
    for (const bool solver : {false, true}) {
      const auto fake = std::make_shared<Fake>(initialState);
      if (registrationRejected) fake->setCapability(AddVolume{id, {}}, {Support::Unavailable, "Registration transport unavailable"});
      auto facts = simulation::makeSimulatedUwf(fake)->state();
      fake->clearPrimitiveRequests();
      if (!membershipKnown) facts.next.volumes.reset();
      QVERIFY(!requestAdmissionFailure(request, facts));
      const auto proof = inferUwfRequestFailure(request, facts);
      QCOMPARE(proof.has_value(), registrationRejected);
      if (proof) QCOMPARE(proof->rule, RuleId::IneligibleVolume);
      app::PrecheckedUwf system(fake, solver ? &compat::inferUwfRequestFailure : nullptr);
      system.updateState(facts);
      const auto response = system.execute(request);
      if (registrationRejected || !membershipKnown) {
        QVERIFY(response.failure);
        QCOMPARE(response.failure->kind, registrationRejected ? ErrorKind::Conflict : ErrorKind::Unavailable);
        QCOMPARE(response.effect, Effect::None);
        QVERIFY(fake->primitiveRequests().empty());
        QVERIFY(fake->snapshot().next == initialState.next);
      } else {
        QVERIFY2(response.succeeded(), response.failure ? response.failure->message.c_str() : "");
        QCOMPARE(response.effect, Effect::Confirmed);
        std::vector<Request> expected;
        if (!registered) expected.emplace_back(AddVolume{id, {}});
        expected.push_back(request);
        auto dispatched = fake->primitiveRequests();
        std::erase_if(dispatched, [](const Request& entry) { return !isWrite(entry); });
        QCOMPARE(dispatched, expected);
        QCOMPARE(fake->snapshot().next.volumes.at(id).swapfileSize, 1u);
      }
    }
  }
  void rejectedOverlaySetterPrecedesUnavailableCapability() {
    auto fake = std::make_shared<Fake>(initial(true));
    const Request request = SetOverlayOption{OverlayOption::Persistent, true};
    fake->setCapability(SetNumber{NumberProperty::OverlayFlags, flags::persistent}, {Support::Unavailable, "The provider is unavailable"});
    app::PrecheckedUwf withSolver(fake, &compat::inferUwfRequestFailure);
    app::PrecheckedUwf withoutSolver(fake);
    const auto facts = simulation::makeSimulatedUwf(fake)->state();
    fake->clearPrimitiveRequests();
    withSolver.updateState(facts);
    withoutSolver.updateState(facts);
    for (const Uwf* system : {&withSolver, &withoutSolver}) {
      const auto response = system->execute(request);
      QVERIFY(response.failure);
      QCOMPARE(response.failure->kind, ErrorKind::AccessDenied);
      QCOMPARE(response.effect, Effect::None);
      QVERIFY(response.attempts.empty());
    }
    QVERIFY(fake->primitiveRequests().empty());
  }
  void probeDoesNotObserveOrSolve() {
    auto backend = std::make_shared<Fake>(initial());
    const Request request = GetBoolean{BooleanProperty::FilterEnabled};
    backend->setCapability(request, {Support::Unavailable, "literal fixture capability"});
    int observations = 0;
    app::PrecheckedUwf system(backend, &compat::inferUwfRequestFailure, [&](const UwfTransport&, UwfStateFacts&, const Context&) {
      ++observations;
      return Response::success();
    });
    const auto capability = system.probe(request);
    QCOMPARE(capability.support, Support::Unavailable);
    QCOMPARE(observations, 0);
    QVERIFY(backend->trace().empty());
  }
};
QTEST_APPLESS_MAIN(UwfPrecheckDifferentialTests)
#include "UwfPrecheckDifferentialTests.moc"
