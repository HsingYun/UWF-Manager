// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QScopeGuard>
#include <QTest>
#include <algorithm>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <stdexcept>
#include <utility>

#include "application/configuration/contracts/ConfigurationPlan.h"
#include "application/overlay/contracts/MaintenanceValidation.h"
#include "application/uwf/UwfRequestPrecheck.h"
#include "application/uwf/adapters/UwfOverlayMaintenance.h"
#include "domain/uwf/solvers/UwfFailureSolver.h"
#include "support/app/WorkerGate.h"

namespace {
using namespace uwf;
constexpr char firstVolume[] = "11111111-1111-1111-1111-111111111111";
constexpr char secondVolume[] = "22222222-2222-2222-2222-222222222222";

// Literal maintenance observations, independent of the UWF simulator.
class MaintenanceUwf final : public compat::Uwf {
 public:
  mutable bool filter = true;
  mutable bool horm = false;
  mutable bool commit = false;
  mutable std::uint32_t currentType = 0, nextType = 0, size = 4096, currentFlags = 4, nextFlags = 4;
  mutable std::map<std::string, std::uint32_t> currentHosts{{firstVolume, 1}, {secondVolume, 0}};
  mutable std::map<std::string, std::uint32_t> nextHosts{{firstVolume, 1}, {secondVolume, 0}};
  mutable std::map<std::string, bool> nextProtection{{firstVolume, true}, {secondVolume, false}};
  mutable compat::UwfStateFacts published;
  mutable int reads = 0;
  mutable std::vector<std::string> probes;
  mutable int writes = 0;
  mutable compat::CreateSwapfile swapRequest{};
  mutable int hormWrites = 0;
  mutable int sessionDepth = 0;
  mutable int sessions = 0;
  mutable int refreshes = 0;
  std::function<compat::Response()> onRefresh;
  bool requireSession = false;
  bool flagsUnsupported = false;
  bool hormUnknown = false;
  bool commitNoState = false;
  bool commitFailAfterState = false;
  bool disableOnly = false;
  bool acknowledgeBulk = true;
  bool publishBulk = true;
  bool protectAllSupported = true;
  bool nextVolumesUnknown = false;
  bool nextMarkerUnknown = false;
  MaintenanceUwf() {
    published.runtime.hiberFile = true;
    published.runtime.hormVolumesProtected = true;
    published.runtime.romDisposition = compat::BitFacts::known(0);
    published.systemVolumeId = firstVolume;
    published.runtime.protectScope = std::vector<std::string>{firstVolume, secondVolume};
  }
  compat::UwfStateSnapshot stateSnapshot() const override {
    using namespace compat;
    auto facts = published;
    facts.current.filterEnabled = filter;
    facts.runtime.horm = hormUnknown ? std::nullopt : std::optional<bool>{horm};
    facts.runtime.fullCommit = commit;
    facts.current.overlayType = currentType;
    facts.next.overlayType = nextType;
    facts.next.maximumOverlaySize = size;
    facts.current.overlayFlags = flagsUnsupported ? ObservedBitFacts::unsupported() : ObservedBitFacts::known(currentFlags);
    facts.next.overlayFlags = flagsUnsupported ? ObservedBitFacts::unsupported() : ObservedBitFacts::known(nextFlags);
    if (!facts.current.volumes) facts.current.volumes.emplace();
    for (const auto& [id, marker] : currentHosts) {
      auto& volume = facts.current.volumes.upsert(id);
      volume.protectedVolume = id == firstVolume;
      volume.driveLetter = id == firstVolume ? "C:" : "D:";
      volume.swapfileMarker = marker;
    }
    if (nextVolumesUnknown) {
      facts.next.volumes.reset();
    } else {
      if (!facts.next.volumes) facts.next.volumes.emplace();
      for (const auto& [id, marker] : nextHosts) {
        auto& volume = facts.next.volumes.upsert(id);
        volume.protectedVolume = nextProtection.at(id);
        volume.driveLetter = id == firstVolume ? "C:" : "D:";
        volume.swapfileMarker = id == secondVolume && nextMarkerUnknown ? std::nullopt : std::optional<std::uint32_t>{marker};
      }
    }
    return std::make_shared<const compat::UwfStateFacts>(std::move(facts));
  }
  void updateState(compat::UwfStateFacts facts) const override {
    if (requireSession && sessionDepth == 0) throw std::logic_error("Observation publication escaped its synchronized session");
    published = std::move(facts);
  }
  void synchronize(const std::function<void()>& work) const override {
    ++sessions;
    ++sessionDepth;
    try {
      work();
    } catch (...) {
      --sessionDepth;
      throw;
    }
    --sessionDepth;
  }
  compat::Response refreshState(const compat::Context&) const override {
    ++refreshes;
    return onRefresh ? onRefresh() : compat::Response::success();
  }
  compat::Capability probeImpl(const compat::Request& request) const override {
    probes.push_back(compat::operationName(request));
    if (std::holds_alternative<compat::ProtectAll>(request) && !protectAllSupported)
      return {compat::Support::Unsupported, "The protect operation is unavailable"};
    if (const auto* value = std::get_if<compat::SetBoolean>(&request);
        disableOnly && value && value->property == compat::BooleanProperty::HormEnabled && value->value)
      return {compat::Support::Unsupported, "Only HORM disable is available"};
    return {compat::Support::Supported, {}};
  }
  compat::Response dispatch(const compat::Request& request, const compat::Context&) const override {
    using namespace compat;
    if (requireSession && sessionDepth == 0) throw std::logic_error("A maintenance observation escaped its synchronized session");
    if (std::holds_alternative<ProtectAll>(request) || std::holds_alternative<UnprotectAll>(request)) {
      ++writes;
      const bool desired = std::holds_alternative<ProtectAll>(request);
      auto result = Response::success(AllVolumeProtectionResult{});
      auto& batch = std::get<AllVolumeProtectionResult>(result.value);
      for (auto& [volume, value] : nextProtection) {
        AllVolumeProtectionItemResult receipt;
        receipt.volume = volume;
        receipt.before = value;
        if (value != desired && !acknowledgeBulk) {
          receipt.effect = Effect::Uncertain;
          result.failure = receipt.failure = Failure{ErrorKind::Failed, Effect::Uncertain, "Volume write outcome is unavailable", {}};
        } else {
          receipt.effect = value == desired ? Effect::None : Effect::Confirmed;
          receipt.confirmedProtection = desired;
        }
        result.effect = combineEffects(result.effect, receipt.effect);
        batch.items.push_back(std::move(receipt));
        if (publishBulk) value = desired;
      }
      return result;
    }
    if (!isWrite(request)) ++reads;
    if (const auto* value = std::get_if<GetBoolean>(&request)) {
      if (value->property == BooleanProperty::FilterEnabled) return Response::success(filter);
      if (value->property == BooleanProperty::OverlayCommit) return Response::success(commit);
      if (value->property == BooleanProperty::HormEnabled)
        return hormUnknown ? Response::fail(ErrorKind::Unavailable, "HORM read unavailable") : Response::success(horm);
    }
    if (const auto* value = std::get_if<GetNumber>(&request)) {
      if (value->property == NumberProperty::OverlayType) return Response::success(value->session == Session::Current ? currentType : nextType);
      if (value->property == NumberProperty::MaximumOverlaySize) return Response::success(size);
      if (value->property == NumberProperty::OverlayFlags)
        return flagsUnsupported ? Response::fail(ErrorKind::Unsupported, "No public Flags getter")
                                : Response::success(value->session == Session::Current ? currentFlags : nextFlags);
    }
    if (const auto* value = std::get_if<GetVolumes>(&request)) {
      if (value->session == Session::Next && nextVolumesUnknown) return Response::fail(ErrorKind::Unavailable, "Next volume list could not be read");
      return Response::success(VolumeInventory{
          {{firstVolume, "C:", value->session == Session::Current ? true : nextProtection.at(firstVolume), false, {}},
           {secondVolume, "D:", value->session == Session::Current ? false : nextProtection.at(secondVolume), false, {}}},
          true});
    }
    if (const auto* value = std::get_if<GetSwapfileSize>(&request)) {
      if (value->session == Session::Next && value->volume == secondVolume && nextMarkerUnknown)
        return Response::fail(ErrorKind::Unavailable, "Next storage marker could not be read");
      return Response::success((value->session == Session::Current ? currentHosts : nextHosts).at(value->volume));
    }
    if (const auto* value = std::get_if<SetBoolean>(&request)) {
      ++writes;
      if (value->property == BooleanProperty::HormEnabled) {
        ++hormWrites;
        horm = value->value;
      } else if (value->property == BooleanProperty::OverlayCommit) {
        if (!commitNoState) commit = true;
        if (commitFailAfterState) return Response::fail(ErrorKind::AccessDenied, "Write failed after dispatch", Effect::Uncertain);
      }
      return Response::success(std::monostate{}, Effect::Confirmed);
    }
    if (const auto* value = std::get_if<CreateSwapfile>(&request)) {
      ++writes;
      swapRequest = *value;
      for (auto& [id, marker] : nextHosts) marker = id == value->volume ? 1 : 0;
      nextType = 1;
      return Response::success(std::monostate{}, Effect::Confirmed);
    }
    return Response::fail(ErrorKind::Unsupported, "Unexpected maintenance request");
  }
};
class MaintenanceVolumes final : public app::VolumeRepository {
 public:
  std::string system = "S:";
  bool fail = false;
  std::vector<core::VolumeInfo> values{{"F:", compat::volumePath(firstVolume), "NTFS", "Candidate", 1ULL << 40, 1ULL << 39, core::VolumeSupport::Supported},
                                       {"S:", compat::volumePath(secondVolume), "NTFS", "System", 1ULL << 40, 1ULL << 39, core::VolumeSupport::Supported}};
  std::vector<core::VolumeInfo> read(std::stop_token) const override {
    if (fail) throw std::runtime_error("Physical volume inventory unavailable");
    return values;
  }
  std::string driveForPath(const std::string&) const override { return {}; }
  std::vector<std::string> mountedLetters(const std::string& volume) const override {
    for (const auto& value : values)
      if (compat::parseVolumeId(value.volumeName) == compat::parseVolumeId(volume)) return {value.driveLetter};
    return {};
  }
  std::vector<std::string> mountedPaths(const std::string& volume) const override {
    std::vector<std::string> paths;
    for (const auto& letter : mountedLetters(volume)) paths.push_back(letter + '\\');
    return paths;
  }
  std::string systemDrive() const override { return system; }
};
app::OverlayMaintenanceReadOnlyPorts readyReadOnlyPorts() {
  return {.hormVolumeProtection = [](std::stop_token) { return app::OverlayHormVolumeProtection{true, {}, {}}; },
          .hibernationCapabilities = [](std::stop_token) { return app::OverlayHibernationCapabilities{true, true, app::HibernationFileType::Full}; }};
}
class OverlayMaintenanceTests final : public QObject {
  Q_OBJECT
 private slots:
  void anUnconfirmedCompletionCannotBeRepairedByMatchingDisplayState() {
    auto system = std::make_shared<MaintenanceUwf>();
    system->acknowledgeBulk = false;
    const auto actions = app::uwfOverlayMaintenance(system, {}, readyReadOnlyPorts());
    const auto result = actions->setAllVolumesProtected(true);
    QVERIFY(result.failure.has_value());
    QVERIFY(!result.succeeded());
    QCOMPARE(result.effect, app::WriteEffect::Uncertain);
    QCOMPARE(result.snapshot.bulkProtection.protectAll.satisfied, std::optional<bool>{true});
    QCOMPARE(result.allVolumeItems.size(), std::size_t{2});
    QVERIFY(result.allVolumeItems.back().failure);
    QVERIFY(!result.allVolumeItems.back().confirmedProtection);
    QCOMPARE(system->reads, 0);
    QCOMPARE(system->writes, 1);
  }
  void snapshotDoesNotEnterTheExecutionSessionOrProbeCapabilities() {
    auto system = std::make_shared<MaintenanceUwf>();
    system->requireSession = true;
    const auto actions = app::uwfOverlayMaintenance(system, std::make_shared<MaintenanceVolumes>(), readyReadOnlyPorts());
    const auto observed = actions->snapshot();
    QVERIFY(observed);
    QCOMPARE(observed->policy.next.overlayType.observedValue(), std::optional<std::int64_t>{0});
    QCOMPARE(system->sessions, 0);
    QCOMPARE(system->reads, 0);
    QVERIFY(system->probes.empty());
  }
  void publishedConfigurationAndEligibilityAdvanceWithoutReadingHostDetailsAgain() {
    auto system = std::make_shared<MaintenanceUwf>();
    const auto actions = app::uwfOverlayMaintenance(system, std::make_shared<MaintenanceVolumes>(), readyReadOnlyPorts());
    const auto first = actions->observe();
    QCOMPARE(system->reads, 0);
    const auto probes = system->probes;
    const auto sessions = system->sessions;
    const auto refreshes = system->refreshes;
    system->nextType = 1;
    system->nextFlags = 1;
    system->nextHosts = {{firstVolume, 0}, {secondVolume, 1}};
    system->published.targets[firstVolume].volumeEligibility = compat::VolumeAdmission{true, false};
    system->published.targets[secondVolume].volumeEligibility = compat::VolumeAdmission{true, true};
    const auto observed = actions->snapshot();
    QVERIFY(observed);
    QCOMPARE(observed->policy.next.overlayType.observedValue(), std::optional<std::int64_t>{1});
    QCOMPARE(observed->policy.next.flags.valuePtr()->raw, std::uint32_t{1});
    QCOMPARE(observed->storage.next.volumeId, std::optional<QString>{QString::fromStdString(secondVolume)});
    QVERIFY(observed->storage.volumes.has_value() && first.storage.volumes.has_value());
    QVERIFY(!(*observed->storage.volumes)[0].eligible);
    QVERIFY((*observed->storage.volumes)[1].eligible);
    QCOMPARE((*observed->storage.volumes)[0].label, (*first.storage.volumes)[0].label);
    QCOMPARE((*observed->storage.volumes)[0].freeBytes, (*first.storage.volumes)[0].freeBytes);
    QCOMPARE(system->probes, probes);
    QCOMPARE(system->reads, 0);
    QCOMPARE(system->sessions, sessions);
    QCOMPARE(system->refreshes, refreshes);
  }
  void anIncompleteHostObservationCannotBlockOrPartiallyReplaceThePublishedView() {
    using namespace std::chrono_literals;
    auto system = std::make_shared<MaintenanceUwf>();
    auto gate = std::make_shared<test::WorkerGate>();
    bool delay = false;
    auto ports = readyReadOnlyPorts();
    ports.hibernationCapabilities = [gate, &delay](const std::stop_token stop) {
      if (delay) gate->wait(stop);
      return app::OverlayHibernationCapabilities{true, true, delay ? app::HibernationFileType::Reduced : app::HibernationFileType::Full};
    };
    const auto actions = app::uwfOverlayMaintenance(system, {}, std::move(ports));
    QVERIFY(actions->observe().horm.hibernationAvailable == true);
    delay = true;
    auto observation = std::async(std::launch::async, [actions] { return actions->observe(); });
    const auto release = qScopeGuard([gate] { gate->release(); });
    QTRY_COMPARE(gate->started.load(), 1);
    auto projection = std::async(std::launch::async, [actions] { return actions->snapshot(); });
    const auto ready = projection.wait_for(200ms);
    // Release before an assertion exits: futures must not hide a blocking read.
    gate->release();
    QCOMPARE(ready, std::future_status::ready);
    const auto during = projection.get();
    QVERIFY(during && during->horm.hibernationAvailable == true);
    const auto after = observation.get();
    QCOMPARE(after.horm.hibernationAvailable, std::optional<bool>{false});
    QCOMPARE(actions->snapshot()->horm.hibernationAvailable, std::optional<bool>{false});
    QCOMPARE(system->reads, 0);
    QCOMPARE(system->sessions, 0);
  }
  void hostHibernationCapabilitiesRemainUsableWhenTheFileObservationIsUnknown() {
    auto system = std::make_shared<MaintenanceUwf>();
    system->published.runtime.hiberFile = {};
    auto ports = readyReadOnlyPorts();
    for (const bool supportsS4 : {true, false}) {
      ports.hibernationCapabilities = [supportsS4](std::stop_token) {
        return app::OverlayHibernationCapabilities{supportsS4, true, app::HibernationFileType::Full};
      };
      const auto actions = app::uwfOverlayMaintenance(system, {}, ports);
      QCOMPARE(actions->observe().horm.hibernationAvailable, std::optional{supportsS4});
      QCOMPARE(actions->snapshot()->horm.hibernationAvailable, std::optional{supportsS4});
    }
  }
  void globalRefreshFailuresRemainVisibleInThePureProjection() {
    auto system = std::make_shared<MaintenanceUwf>();
    system->published.refreshFailure = compat::Failure{compat::ErrorKind::Unavailable, compat::Effect::None, "Global threshold read failed", {}};
    const auto actions = app::uwfOverlayMaintenance(system);
    const auto observed = actions->snapshot();
    QVERIFY(observed->readError.contains(QStringLiteral("Global threshold read failed")));
    QCOMPARE(observed->policy.current.filterEnabled.observedValue(), std::optional<bool>{true});
    QCOMPARE(system->reads, 0);
    QVERIFY(system->probes.empty());
    system->published.refreshFailure.reset();
    QVERIFY(actions->snapshot()->readError.isEmpty());
  }
  void explicitReadsRefreshSharedStateOnceBeforeHostDetails_data() {
    QTest::addColumn<bool>("initialFailure");
    QTest::addColumn<bool>("recover");
    QTest::newRow("healthy-state-is-refreshed") << false << true;
    QTest::newRow("global-refresh-recovers") << true << true;
    QTest::newRow("global-refresh-still-fails") << true << false;
  }
  void explicitReadsRefreshSharedStateOnceBeforeHostDetails() {
    QFETCH(bool, initialFailure);
    QFETCH(bool, recover);
    auto system = std::make_shared<MaintenanceUwf>();
    if (initialFailure) system->published.refreshFailure = compat::Failure{compat::ErrorKind::Unavailable, compat::Effect::None, "Global read failed", {}};
    system->onRefresh = [system, recover] {
      if (!recover) return compat::Response::fail(compat::ErrorKind::Unavailable, "Global read failed");
      system->published.refreshFailure.reset();
      return compat::Response::success();
    };
    int hostReads = 0;
    auto ports = readyReadOnlyPorts();
    ports.hibernationCapabilities = [&](std::stop_token) {
      ++hostReads;
      return app::OverlayHibernationCapabilities{true, true, app::HibernationFileType::Full};
    };
    const auto actions = app::uwfOverlayMaintenance(system, {}, std::move(ports));
    const auto observed = actions->observe();
    QCOMPARE(system->refreshes, 1);
    QCOMPARE(hostReads, recover ? 1 : 0);
    QCOMPARE(observed.readError.isEmpty(), recover);
    if (recover) {
      const std::vector<std::string> commands{"SetOverlayCommit", "SetHormEnabled", "CreateSwapfile", "ProtectAll", "UnprotectAll"};
      QVERIFY(std::ranges::is_permutation(system->probes, commands));
    } else {
      QVERIFY(system->probes.empty());
    }
    QCOMPARE(system->reads, 0);
    system->onRefresh = {};
  }
  void failedPhysicalReadDoesNotClearTheGlobalBarrier() {
    auto system = std::make_shared<MaintenanceUwf>();
    const auto volumes = std::make_shared<MaintenanceVolumes>();
    system->published.refreshFailure = compat::Failure{compat::ErrorKind::Unavailable, compat::Effect::None, "Global read failed", {}};
    system->onRefresh = [state = system.get()] {
      state->published.refreshFailure.reset();
      return compat::Response::success();
    };
    const auto actions = app::uwfOverlayMaintenance(system, volumes, readyReadOnlyPorts());
    volumes->fail = true;
    QVERIFY_THROWS_EXCEPTION(std::runtime_error, (void)actions->observe());
    QCOMPARE(system->refreshes, 0);
    QVERIFY(system->published.refreshFailure);
    volumes->fail = false;
    const auto recovered = actions->observe();
    QCOMPARE(system->refreshes, 1);
    QVERIFY(!system->published.refreshFailure);
    QVERIFY(recovered.storage.volumes.has_value());
    QVERIFY(recovered.readError.isEmpty());
  }
  void aDisabledCurrentFilterDoesNotReadActiveControlPrerequisites() {
    auto system = std::make_shared<MaintenanceUwf>();
    system->filter = false;
    system->published.runtime.romDisposition = {};
    system->published.runtime.hormVolumesProtected = {};
    int activeReads = 0;
    auto ports = readyReadOnlyPorts();

    ports.hormVolumeProtection = [&](std::stop_token) {
      ++activeReads;
      return app::OverlayHormVolumeProtection{};
    };
    const auto observed = app::uwfOverlayMaintenance(system, {}, std::move(ports))->observe();
    QCOMPARE(activeReads, 0);
    QVERIFY(observed.readError.isEmpty());
    QVERIFY(observed.horm.allVolumesProtectedError.isEmpty());
    QCOMPARE(system->reads, 0);
  }
  void aPublishedHibernationFileChangeUpdatesTheCachedCapabilities() {
    const auto system = std::make_shared<MaintenanceUwf>();
    const auto actions = app::uwfOverlayMaintenance(system, {}, readyReadOnlyPorts());
    QVERIFY(actions->observe().horm.hibernationCapabilities->hiberFilePresent);
    auto state = system->state();
    state.runtime.hiberFile = false;
    system->updateState(std::move(state));
    const auto observed = actions->snapshot();
    QVERIFY(observed->horm.hibernationCapabilities.has_value());
    QVERIFY(!observed->horm.hibernationCapabilities->hiberFilePresent);
    QCOMPARE(observed->horm.hibernationAvailable, std::optional<bool>{false});
  }
  void failedHostDetailsDoNotOverwriteRefreshedSharedFacts() {
    auto system = std::make_shared<MaintenanceUwf>();
    system->requireSession = true;
    system->published.runtime.hiberFile = true;
    system->published.runtime.hormVolumesProtected = true;
    system->published.runtime.romDisposition = compat::BitFacts::known(3);
    system->published.systemVolumeId = firstVolume;
    auto ports = readyReadOnlyPorts();
    ports.hibernationCapabilities = [](std::stop_token) -> app::OverlayHibernationCapabilities { throw std::runtime_error("Host read failed"); };

    ports.hormVolumeProtection = [](std::stop_token) -> app::OverlayHormVolumeProtection { throw std::runtime_error("Host read failed"); };

    const auto actions = app::uwfOverlayMaintenance(system, {}, std::move(ports));
    const auto observed = actions->observe();
    QCOMPARE(system->refreshes, 1);
    QCOMPARE(system->sessions, 0);
    QCOMPARE(system->sessionDepth, 0);
    QVERIFY(!observed.horm.hibernationError.isEmpty());
    const auto state = system->state();
    QCOMPARE(state.runtime.hiberFile, std::optional<bool>{true});
    QCOMPARE(state.runtime.hormVolumesProtected, std::optional<bool>{true});
    QCOMPARE(state.runtime.romDisposition.valueBits, std::uint32_t{3});
    QCOMPARE(state.systemVolumeId, std::optional<std::string>{firstVolume});
    const auto projected = actions->snapshot();
    QVERIFY(projected.has_value());
    QCOMPARE(projected->runtime.romDisposition, std::optional<std::uint32_t>{3});
    // Partial (3-bit) romDisposition must NOT project as complete idle 0 because
    // maintenance eligibility checks require opaque bits to be observed as well.
    system->published.runtime.romDisposition = compat::BitFacts{0x7u, 0u};
    const auto partialProjected = actions->snapshot();
    QVERIFY(partialProjected.has_value());
    QCOMPARE(partialProjected->runtime.romDisposition, std::nullopt);
    QCOMPARE(system->sessions, 0);
    QCOMPARE(system->reads, 0);
    QCOMPARE(system->sessionDepth, 0);
  }
  void bulkProtectionDirectionsRemainIndependentAndKeepTheirReceipts() {
    auto system = std::make_shared<MaintenanceUwf>();
    const auto actions = app::uwfOverlayMaintenance(system, {}, readyReadOnlyPorts());
    const auto mixed = actions->observe();
    QCOMPARE(mixed.bulkProtection.protectAll.satisfied, std::optional<bool>{false});
    QCOMPARE(mixed.bulkProtection.unprotectAll.satisfied, std::optional<bool>{false});
    QVERIFY(mixed.bulkProtection.unprotectAll.targetVolumes.has_value());
    QCOMPARE(*mixed.bulkProtection.unprotectAll.targetVolumes, (std::vector<QString>{QString::fromLatin1(firstVolume), QString::fromLatin1(secondVolume)}));
    const auto snapshot = system->stateSnapshot();
    const auto* scope = compat::knownProtectScope(snapshot->runtime);
    QVERIFY(scope != nullptr);
    QCOMPARE(*scope, std::vector<std::string>({firstVolume, secondVolume}));
    const auto reads = system->reads;
    system->publishBulk = false;
    const auto acknowledged = actions->setAllVolumesProtected(false);
    QVERIFY(acknowledged.succeeded());
    QVERIFY(!acknowledged.failure.has_value());
    QCOMPARE(acknowledged.effect, app::WriteEffect::Confirmed);
    QCOMPARE(acknowledged.allVolumeItems.size(), std::size_t{2});
    QCOMPARE(acknowledged.snapshot.bulkProtection.unprotectAll.satisfied, std::optional<bool>{false});
    system->publishBulk = true;
    const auto unprotected = actions->setAllVolumesProtected(false);
    QVERIFY(unprotected.succeeded());
    QCOMPARE(unprotected.snapshot.bulkProtection.unprotectAll.satisfied, std::optional<bool>{true});
    QCOMPARE(unprotected.snapshot.bulkProtection.protectAll.satisfied, std::optional<bool>{false});
    QCOMPARE(unprotected.allVolumeItems[0].volumeId, QString::fromStdString(firstVolume));
    QCOMPARE(system->reads, reads);
    QCOMPARE(system->writes, 2);
  }
  void incompleteUnprotectScopeNeverExposesItsPartialInventoryForExport() {
    auto system = std::make_shared<MaintenanceUwf>();
    system->nextVolumesUnknown = true;
    const auto observed = app::uwfOverlayMaintenance(system, {}, readyReadOnlyPorts())->observe();
    QVERIFY(!observed.bulkProtection.unprotectAll.targetVolumes.has_value());
    QVERIFY(!observed.bulkProtection.unprotectAll.satisfied.has_value());
    QCOMPARE(system->writes, 0);
  }
  void aPhysicalScopeFailureDoesNotBlockTheIndependentUnprotectObservation() {
    auto system = std::make_shared<MaintenanceUwf>();
    system->published.runtime.protectScope = std::monostate{};
    system->nextProtection = {{firstVolume, false}, {secondVolume, false}};
    system->protectAllSupported = false;
    const auto observed = app::uwfOverlayMaintenance(system, {}, readyReadOnlyPorts())->observe();
    QCOMPARE(observed.capabilities.protectAll.support, app::OverlayMaintenanceSupport::Unsupported);
    QCOMPARE(observed.capabilities.unprotectAll.support, app::OverlayMaintenanceSupport::Supported);
    QVERIFY(!observed.bulkProtection.protectAll.satisfied.has_value());
    QCOMPARE(observed.bulkProtection.unprotectAll.satisfied, std::optional<bool>{true});
    QVERIFY(!observed.bulkProtection.protectAll.targetVolumes.has_value());
    QVERIFY(observed.bulkProtection.unprotectAll.targetVolumes.has_value());
    QVERIFY(observed.readError.isEmpty());
    QCOMPARE(system->writes, 0);
  }
  void unknownReadsStayUnknownAndHostsRemainSessionScoped() {
    auto system = std::make_shared<MaintenanceUwf>();
    system->flagsUnsupported = true;
    system->hormUnknown = true;
    system->nextHosts = {{firstVolume, 0}, {secondVolume, 1}};
    const auto snapshot = app::uwfOverlayMaintenance(system)->observe();
    QVERIFY(!snapshot.runtime.hormEnabled.has_value());
    QVERIFY(!snapshot.policy.current.flags.valuePtr());
    QVERIFY(snapshot.capabilities.horm.canAttempt());
    QVERIFY(snapshot.storage.volumes.has_value());
    QCOMPARE(snapshot.storage.volumes->size(), std::size_t{2});
    QCOMPARE((*snapshot.storage.volumes)[0].currentMarker, std::optional<std::uint32_t>{1});
    QCOMPARE((*snapshot.storage.volumes)[0].nextMarker, std::optional<std::uint32_t>{0});
    QCOMPARE(system->writes, 0);
  }
  void fullCommitKeepsTheProviderReceiptWithoutReadback() {
    auto system = std::make_shared<MaintenanceUwf>();
    system->commitNoState = true;
    const auto result = app::uwfOverlayMaintenance(system)->fullCommit();
    QVERIFY(result.succeeded());
    QVERIFY(!result.failure.has_value());
    QCOMPARE(result.snapshot.runtime.fullCommit, std::optional<bool>{false});
    QCOMPARE(result.effect, app::WriteEffect::Confirmed);
    QCOMPARE(system->writes, 1);
    QCOMPARE(system->reads, 0);
  }
  void matchingReadbackNeverErasesWriteFailure() {
    auto system = std::make_shared<MaintenanceUwf>();
    system->commitFailAfterState = true;
    const auto result = app::uwfOverlayMaintenance(system)->fullCommit();
    QVERIFY(!result.succeeded());
    QCOMPARE(result.snapshot.runtime.fullCommit, std::optional<bool>{true});
    QVERIFY(result.failure.has_value());
    QCOMPARE(result.failure->operation.kind, app::OperationFailureKind::AccessDenied);
    QCOMPARE(result.effect, app::WriteEffect::Uncertain);
    QCOMPARE(system->reads, 0);
  }
  void swapUsesOnlyTheSelectedGuidWithoutRefresh() {
    auto system = std::make_shared<MaintenanceUwf>();
    system->filter = false;
    system->published.targets[secondVolume].physicalDriveLetters = std::vector<std::string>{"E:"};
    auto actions = app::uwfOverlayMaintenance(system, std::make_shared<MaintenanceVolumes>());
    const auto result = actions->createSwap(QString::fromStdString(secondVolume));
    QVERIFY(result.succeeded());
    QCOMPARE(system->swapRequest, compat::CreateSwapfile{secondVolume});
    QCOMPARE(result.snapshot.policy.next.overlayType.observedValue(), std::optional<std::int64_t>{1});
    QVERIFY(!result.snapshot.storage.volumes.has_value());
    QCOMPARE(result.snapshot.storage.next.origin, app::OverlayStorageOrigin::ConfiguredMarker);
    QCOMPARE(result.snapshot.storage.next.volumeId, std::optional<QString>{QString::fromStdString(secondVolume)});
    QCOMPARE(result.snapshot.storage.next.driveLetter, QStringLiteral("E:"));
    QCOMPARE(result.snapshot.storage.current.origin, app::OverlayStorageOrigin::NotUsed);
    const auto state = system->state();
    QCOMPARE(state.next.volumes.find(firstVolume)->swapfileMarker, std::optional<std::uint32_t>{0});
    QCOMPARE(state.next.volumes.find(secondVolume)->swapfileMarker, std::optional<std::uint32_t>{1});
    QCOMPARE(state.current.volumes.find(firstVolume)->swapfileMarker, std::optional<std::uint32_t>{1});
    QCOMPARE(system->writes, 1);
    QCOMPARE(system->reads, 0);
  }
  void completeHormOperationDoesNotRequirePublicFlags() {
    auto system = std::make_shared<MaintenanceUwf>();
    system->flagsUnsupported = true;
    auto actions = app::uwfOverlayMaintenance(system, {}, readyReadOnlyPorts());
    QVERIFY(actions->setHorm(true).succeeded());
    QVERIFY(system->horm);
    // Disable does not inherit enable prerequisites.
    system->filter = false;
    system->currentType = 1;
    system->currentFlags = 0;
    QVERIFY(actions->setHorm(false).succeeded());
    QVERIFY(!system->horm);
    QCOMPARE(system->hormWrites, 2);
  }
  void matchingMaintenanceStateConfirmsCompletionOnlyWhileWritesAreAdmissible_data() {
    QTest::addColumn<bool>("solverEnabled");
    QTest::newRow("solver-on") << true;
    QTest::newRow("solver-off") << false;
  }
  void matchingMaintenanceStateConfirmsCompletionOnlyWhileWritesAreAdmissible() {
    QFETCH(bool, solverEnabled);
    auto transport = std::make_shared<MaintenanceUwf>();
    transport->commit = true;
    transport->published.administrator = true;
    transport->published.runtime.romDisposition = compat::BitFacts::known(compat::disposition::fullCommit);
    auto system = std::make_shared<app::PrecheckedUwf>(
        transport, solverEnabled ? &compat::inferUwfRequestFailure : nullptr,
        [](const auto&, auto&, const auto&) { return compat::Response::fail(compat::ErrorKind::Unavailable, "Global refresh failed"); });
    system->updateState(transport->state());
    const auto actions = app::uwfOverlayMaintenance(system);
    for (const auto& result : {actions->fullCommit(), actions->setHorm(false)}) {
      QVERIFY(result.succeeded());
      QVERIFY(!result.failure.has_value());
      QCOMPARE(result.effect, app::WriteEffect::None);
    }

    QVERIFY(system->refreshState().failure);
    for (const auto& result : {actions->fullCommit(), actions->setHorm(false)}) {
      QVERIFY(result.failure);
      QCOMPARE(result.failure->operation.kind, app::OperationFailureKind::Unavailable);
      QVERIFY(!result.succeeded());
      QCOMPARE(result.effect, app::WriteEffect::None);
    }
    QCOMPARE(transport->writes, 0);
  }
  void matchingHormStateStillRequiresAdministratorAccess() {
    auto transport = std::make_shared<MaintenanceUwf>();
    transport->published.administrator = false;
    auto system = std::make_shared<app::PrecheckedUwf>(transport);
    system->updateState(transport->state());
    const auto result = app::uwfOverlayMaintenance(system)->setHorm(false);
    QVERIFY(result.failure);
    QCOMPARE(result.failure->operation.kind, app::OperationFailureKind::AccessDenied);
    QVERIFY(!result.succeeded());
    QCOMPARE(result.effect, app::WriteEffect::None);
    QCOMPARE(transport->writes, 0);
  }
  void activeHormUsesDisableCapabilityAndCancellationDoesNotWrite() {
    auto system = std::make_shared<MaintenanceUwf>();
    system->horm = true;
    system->disableOnly = true;
    auto actions = app::uwfOverlayMaintenance(system);
    QVERIFY(actions->observe().capabilities.horm.canAttempt());
    std::stop_source source;
    source.request_stop();
    const auto result = actions->setHorm(false, source.get_token());
    QVERIFY(!result.succeeded());
    QCOMPARE(result.effect, app::WriteEffect::None);
    QCOMPARE(system->writes, 0);
    QVERIFY(system->horm);
  }
  void missingHostPortsStayUnknownInsteadOfUsingConfigurationAsPrerequisites() {
    auto system = std::make_shared<MaintenanceUwf>();
    system->published.runtime.hormVolumesProtected = {};
    system->published.runtime.romDisposition = {};
    const auto snapshot = app::uwfOverlayMaintenance(system)->observe();
    QVERIFY(!snapshot.horm.hibernationAvailable.has_value());
    QVERIFY(!snapshot.horm.allVolumesProtected.has_value());
    QVERIFY(!snapshot.runtime.romDisposition.has_value());
    QVERIFY(!snapshot.horm.hibernationError.isEmpty());
    QVERIFY(!snapshot.horm.allVolumesProtectedError.isEmpty());
    QVERIFY(snapshot.horm.blockedVolumes.empty());
    QCOMPARE(system->writes, 0);
  }
  void hostFactsAndBlockingNamesAreIndependentReadOnlyObservations() {
    auto system = std::make_shared<MaintenanceUwf>();
    system->published.runtime.hormVolumesProtected = false;
    system->published.runtime.romDisposition = compat::BitFacts::known(0x80000003);
    auto ports = readyReadOnlyPorts();
    int fileReads = 0, volumeReads = 0;
    ports.hibernationCapabilities = [&](std::stop_token) {
      ++fileReads;
      return app::OverlayHibernationCapabilities{true, true, app::HibernationFileType::Full};
    };
    ports.hormVolumeProtection = [&](std::stop_token) {
      ++volumeReads;
      return app::OverlayHormVolumeProtection{
          false, {{QString::fromStdString(firstVolume), QStringLiteral("Z:\\MountedData")}, {QString::fromStdString(secondVolume), QStringLiteral("V:")}}, {}};
    };

    const auto snapshot = app::uwfOverlayMaintenance(system, {}, std::move(ports))->observe();
    QCOMPARE(snapshot.horm.hibernationAvailable, std::optional<bool>{true});
    QCOMPARE(snapshot.horm.allVolumesProtected, std::optional<bool>{false});
    QCOMPARE(snapshot.runtime.romDisposition, std::optional<std::uint32_t>{0x80000003});
    QCOMPARE(snapshot.horm.blockedVolumes, (std::vector<app::OverlayHormBlockedVolume>{{QString::fromStdString(firstVolume), QStringLiteral("Z:\\MountedData")},
                                                                                  {QString::fromStdString(secondVolume), QStringLiteral("V:")}}));
    QCOMPARE(fileReads, 1);
    QCOMPARE(volumeReads, 1);
    QCOMPARE(system->writes, 0);
    // The configured D: row is unprotected, but the independent runtime check
    // can establish that all volumes which actually need protection are safe.
    system->published.runtime.hormVolumesProtected = true;
    const auto safe = app::uwfOverlayMaintenance(system, {}, readyReadOnlyPorts())->observe();
    QCOMPARE(safe.horm.allVolumesProtected, std::optional<bool>{true});
    QVERIFY(safe.horm.blockedVolumes.empty());
  }
  void prerequisiteReadErrorsRemainSeparateAndDoNotTurnIntoFalse() {
    auto system = std::make_shared<MaintenanceUwf>();
    system->published.runtime.hormVolumesProtected = {};
    system->published.runtime.romDisposition = {};
    auto ports = readyReadOnlyPorts();
    ports.hibernationCapabilities = [](std::stop_token) -> app::OverlayHibernationCapabilities {
      throw std::runtime_error("Hibernation-capability query failed");
    };
    ports.hormVolumeProtection = [](std::stop_token) -> app::OverlayHormVolumeProtection { throw std::runtime_error("Runtime volume query failed"); };

    const auto snapshot = app::uwfOverlayMaintenance(system, {}, std::move(ports))->observe();
    QVERIFY(!snapshot.horm.hibernationAvailable.has_value());
    QVERIFY(!snapshot.horm.allVolumesProtected.has_value());
    QVERIFY(!snapshot.runtime.romDisposition.has_value());
    QCOMPARE(snapshot.horm.hibernationError, QStringLiteral("Hibernation-capability query failed"));
    QCOMPARE(snapshot.horm.allVolumesProtectedError, QStringLiteral("Runtime volume query failed"));
    // Optional host facts must not turn unrelated operations or HORM disable
    // into a failed general refresh. Their own rows retain precise errors.
    QVERIFY(snapshot.readError.isEmpty());
    QCOMPARE(system->writes, 0);
  }
  void blockedVolumeIdentitiesRemainStructuredWhenNamesAreMissing() {
    auto system = std::make_shared<MaintenanceUwf>();
    system->published.runtime.hormVolumesProtected = false;
    auto ports = readyReadOnlyPorts();
    ports.hormVolumeProtection = [](std::stop_token) {
      app::OverlayHormVolumeProtection result{false, {}, {}};
      result.blockedVolumes = {{QString::fromStdString(compat::volumePath(firstVolume)), QStringLiteral("D:")},
                               {QString::fromStdString(secondVolume), QStringLiteral("F:")},
                               {QStringLiteral("Volume{AAAAAAAA-BBBB-CCCC-DDDD-EEEEEEEEEEEE}"), {}}};
      return result;
    };
    const auto snapshot = app::uwfOverlayMaintenance(system, {}, std::move(ports))->observe();
    QCOMPARE(snapshot.horm.allVolumesProtected, std::optional<bool>{false});
    QCOMPARE(snapshot.horm.blockedVolumes.size(), std::size_t{3});
    QCOMPARE(snapshot.horm.blockedVolumes[0].volumeId, QString::fromStdString(firstVolume));
    QCOMPARE(snapshot.horm.blockedVolumes[0].name, QStringLiteral("D:"));
    QCOMPARE(snapshot.horm.blockedVolumes[1].volumeId, QString::fromStdString(secondVolume));
    QCOMPARE(snapshot.horm.blockedVolumes[1].name, QStringLiteral("F:"));
    QCOMPARE(snapshot.horm.blockedVolumes[2].volumeId, QStringLiteral("aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee"));
    QVERIFY(snapshot.horm.blockedVolumes[2].name.isEmpty());
    QVERIFY(snapshot.horm.allVolumesProtectedError.isEmpty());
    QCOMPARE(system->writes, 0);
  }
  void blockedVolumeObservationsEnforceIdentityAndProtectionConsistency_data() {
    QTest::addColumn<bool>("allProtected");
    QTest::addColumn<bool>("validIdentity");
    for (const bool allProtected : {false, true})
      for (const bool validIdentity : {false, true})
        QTest::newRow(qPrintable(QStringLiteral("protected-%1/valid-identity-%2").arg(allProtected).arg(validIdentity))) << allProtected << validIdentity;
  }
  void blockedVolumeObservationsEnforceIdentityAndProtectionConsistency() {
    QFETCH(bool, allProtected);
    QFETCH(bool, validIdentity);
    auto system = std::make_shared<MaintenanceUwf>();
    system->published.runtime.hormVolumesProtected = false;
    auto ports = readyReadOnlyPorts();
    ports.hormVolumeProtection = [=](std::stop_token) {
      return app::OverlayHormVolumeProtection{
          allProtected, {{validIdentity ? QString::fromStdString(firstVolume) : QStringLiteral("D:\\Mounted{cache}"), QStringLiteral("Display name")}}, {}};
    };
    const auto snapshot = app::uwfOverlayMaintenance(system, {}, std::move(ports))->observe();
    const bool accepted = !allProtected && validIdentity;
    QCOMPARE(snapshot.horm.allVolumesProtected, std::optional<bool>{false});
    QCOMPARE(snapshot.horm.allVolumesProtectedError.isEmpty(), accepted);
    QCOMPARE(snapshot.horm.blockedVolumes.size(), accepted ? std::size_t{1} : std::size_t{0});
    if (accepted) QCOMPARE(snapshot.horm.blockedVolumes.front().volumeId, QString::fromStdString(firstVolume));
    QCOMPARE(system->writes, 0);
  }
  void aHibernationFileAloneCannotProveHibernateIsAvailable() {
    auto system = std::make_shared<MaintenanceUwf>();
    auto ports = readyReadOnlyPorts();
    ports.hibernationCapabilities = {};

    const auto unknown = app::uwfOverlayMaintenance(system, {}, ports)->observe();
    QVERIFY(!unknown.horm.hibernationAvailable.has_value());
    QVERIFY(!unknown.horm.hibernationCapabilities.has_value());
    QVERIFY(!unknown.horm.hibernationError.isEmpty());
    for (const auto capabilities : {app::OverlayHibernationCapabilities{false, true, app::HibernationFileType::Full},
                                    app::OverlayHibernationCapabilities{true, false, app::HibernationFileType::Full},
                                    app::OverlayHibernationCapabilities{true, true, app::HibernationFileType::Reduced},
                                    app::OverlayHibernationCapabilities{true, true, app::HibernationFileType::None}}) {
      ports.hibernationCapabilities = [capabilities](std::stop_token) { return capabilities; };
      system->published.runtime.hiberFile = capabilities.hiberFilePresent;
      const auto unavailable = app::uwfOverlayMaintenance(system, {}, ports)->observe();
      QCOMPARE(unavailable.horm.hibernationAvailable, std::optional<bool>{false});
      QVERIFY(unavailable.horm.hibernationCapabilities.has_value());
      QVERIFY(unavailable.horm.hibernationError.isEmpty());
    }
    QCOMPARE(system->writes, 0);
  }
  void hormCommandsDoNotRefreshTheirHostObservationPorts() {
    auto system = std::make_shared<MaintenanceUwf>();
    auto ports = readyReadOnlyPorts();
    int hostReads = 0;

    ports.hormVolumeProtection = [&](std::stop_token) {
      ++hostReads;
      return app::OverlayHormVolumeProtection{};
    };

    ports.hibernationCapabilities = [&](std::stop_token) {
      ++hostReads;
      return app::OverlayHibernationCapabilities{};
    };
    const auto result = app::uwfOverlayMaintenance(system, {}, std::move(ports))->setHorm(true);
    QVERIFY(result.succeeded());
    QCOMPARE(result.effect, app::WriteEffect::Confirmed);
    QCOMPARE(system->hormWrites, 1);
    QCOMPARE(system->reads, 0);
    QCOMPARE(hostReads, 0);
  }
  void disableDoesNotInheritFailedEnablePrerequisiteReads() {
    auto system = std::make_shared<MaintenanceUwf>();
    system->horm = true;
    auto ports = readyReadOnlyPorts();

    ports.hibernationCapabilities = [](std::stop_token) -> app::OverlayHibernationCapabilities { throw std::runtime_error("No power-capability observation"); };
    ports.hormVolumeProtection = [](std::stop_token) -> app::OverlayHormVolumeProtection { throw std::runtime_error("No volume observation"); };

    const auto result = app::uwfOverlayMaintenance(system, {}, std::move(ports))->setHorm(false);
    QVERIFY(result.succeeded());
    QCOMPARE(result.snapshot.runtime.hormEnabled, std::optional<bool>{false});
    QVERIFY(!result.snapshot.horm.hibernationAvailable.has_value());
    QCOMPARE(system->hormWrites, 1);
  }
  void failedExplicitHostRefreshDoesNotCauseAnotherReadDuringWrite() {
    auto system = std::make_shared<MaintenanceUwf>();
    auto ports = readyReadOnlyPorts();
    int hostReads = 0;
    ports.hibernationCapabilities = [&](std::stop_token) -> app::OverlayHibernationCapabilities {
      if (++hostReads == 1) return {true, true, app::HibernationFileType::Full};
      throw std::runtime_error("Hibernation capability observation failed");
    };
    const auto actions = app::uwfOverlayMaintenance(system, {}, std::move(ports));
    QVERIFY(actions->observe().horm.hibernationAvailable == true);
    const auto observed = actions->observe();
    QVERIFY(observed.horm.hibernationError.contains(QStringLiteral("Hibernation capability observation failed")));
    QVERIFY(!observed.horm.hibernationAvailable.has_value());
    QCOMPARE(hostReads, 2);
    QCOMPARE(system->state().runtime.romDisposition.valueBits, std::uint32_t{0});
    const auto reads = system->reads;
    const auto result = actions->setHorm(true);
    QVERIFY(result.succeeded());
    QCOMPARE(result.effect, app::WriteEffect::Confirmed);
    QCOMPARE(system->hormWrites, 1);
    QCOMPARE(system->reads, reads);
    QCOMPARE(hostReads, 2);
  }
  void storageDefaultUsesTheObservedSystemDriveInsteadOfTheFirstCandidate() {
    auto system = std::make_shared<MaintenanceUwf>();
    system->currentType = system->nextType = 1;
    system->currentHosts = system->nextHosts = {{firstVolume, 0}, {secondVolume, 0}};
    system->published.systemVolumeId = secondVolume;
    auto volumes = std::make_shared<MaintenanceVolumes>();
    auto ports = readyReadOnlyPorts();

    const auto snapshot = app::uwfOverlayMaintenance(system, volumes, std::move(ports))->observe();
    QCOMPARE(snapshot.storage.volumes->front().driveLetter, QStringLiteral("F:"));
    QCOMPARE(snapshot.storage.systemDrive, QStringLiteral("S:"));
    QCOMPARE(snapshot.storage.current.origin, app::OverlayStorageOrigin::SystemDriveDefault);
    QCOMPARE(snapshot.storage.next.origin, app::OverlayStorageOrigin::SystemDriveDefault);
    QCOMPARE(snapshot.storage.current.volumeId, std::optional<QString>{QString::fromStdString(secondVolume)});
    QCOMPARE(snapshot.storage.next.driveLetter, QStringLiteral("S:"));
    QCOMPARE(system->writes, 0);
  }
  void configuredHostAndRamStateStayDistinctFromTheDefault() {
    auto system = std::make_shared<MaintenanceUwf>();
    system->currentType = 0;
    system->nextType = 1;
    system->nextHosts = {{firstVolume, 7}, {secondVolume, 0}};
    auto volumes = std::make_shared<MaintenanceVolumes>();
    auto ports = readyReadOnlyPorts();

    const auto snapshot = app::uwfOverlayMaintenance(system, volumes, std::move(ports))->observe();
    QCOMPARE(snapshot.storage.current.origin, app::OverlayStorageOrigin::NotUsed);
    QVERIFY(!snapshot.storage.current.volumeId.has_value());
    QCOMPARE(snapshot.storage.next.origin, app::OverlayStorageOrigin::ConfiguredMarker);
    QCOMPARE(snapshot.storage.next.driveLetter, QStringLiteral("F:"));
    QCOMPARE(snapshot.storage.next.volumeId, std::optional<QString>{QString::fromStdString(firstVolume)});
    QCOMPARE(system->writes, 0);
  }
  void incompleteStorageReadsNeverBecomeAnAssumedDefault() {
    for (const bool listFailure : {false, true}) {
      auto system = std::make_shared<MaintenanceUwf>();
      system->currentType = system->nextType = 1;
      system->currentHosts = system->nextHosts = {{firstVolume, 0}, {secondVolume, 0}};
      system->nextVolumesUnknown = listFailure;
      system->nextMarkerUnknown = !listFailure;
      // A readable earlier host must not escape when a later marker is unknown.
      if (!listFailure) system->nextHosts.at(firstVolume) = 1;
      const auto snapshot = app::uwfOverlayMaintenance(system, std::make_shared<MaintenanceVolumes>(), readyReadOnlyPorts())->observe();
      QCOMPARE(snapshot.storage.next.origin, app::OverlayStorageOrigin::Unknown);
      QCOMPARE(snapshot.storage.next.issue, listFailure ? app::OverlayStorageIssue::ObservationUnavailable : app::OverlayStorageIssue::MarkerUnavailable);
      QVERIFY(!snapshot.storage.next.diagnostics.isEmpty());
      QVERIFY(!snapshot.storage.next.volumeId.has_value());
      QCOMPARE(system->writes, 0);
    }
  }
  void storageLocationFailuresKeepTheirMeaningSeparateFromDiagnostics() {
    for (const auto issue :
         {app::OverlayStorageIssue::OverlayTypeUnknown, app::OverlayStorageIssue::MultipleHosts, app::OverlayStorageIssue::SystemDriveUnavailable}) {
      auto system = std::make_shared<MaintenanceUwf>();
      if (issue == app::OverlayStorageIssue::SystemDriveUnavailable) system->published.systemVolumeId = {};
      system->nextType = issue == app::OverlayStorageIssue::OverlayTypeUnknown ? 2U : 1U;
      system->nextHosts = issue == app::OverlayStorageIssue::MultipleHosts ? std::map<std::string, std::uint32_t>{{firstVolume, 1}, {secondVolume, 1}}
                                                                           : std::map<std::string, std::uint32_t>{{firstVolume, 0}, {secondVolume, 0}};
      auto volumes = std::make_shared<MaintenanceVolumes>();
      volumes->system.clear();
      auto ports = readyReadOnlyPorts();

      const auto snapshot = app::uwfOverlayMaintenance(system, volumes, std::move(ports))->observe();
      QCOMPARE(snapshot.storage.next.origin, app::OverlayStorageOrigin::Unknown);
      QCOMPARE(snapshot.storage.next.issue, issue);
      QVERIFY(snapshot.storage.next.diagnostics.isEmpty());
      QCOMPARE(system->writes, 0);
    }
  }
  void configuredHostsMissingFromPhysicalInventoryAreDisplayOnly_data() {
    QTest::addColumn<bool>("identityLookupFailed");
    QTest::newRow("unmounted") << false;
    QTest::newRow("identity-unavailable") << true;
  }
  void configuredHostsMissingFromPhysicalInventoryAreDisplayOnly() {
    QFETCH(bool, identityLookupFailed);
    auto system = std::make_shared<MaintenanceUwf>();
    system->nextType = 1;
    system->nextHosts = {{firstVolume, 0}, {secondVolume, 1}};
    const auto compatibilityOnly = app::uwfOverlayMaintenance(system)->observe();
    QVERIFY(compatibilityOnly.storage.volumes.has_value());
    QVERIFY((*compatibilityOnly.storage.volumes)[1].eligible);
    QCOMPARE((*compatibilityOnly.storage.volumes)[1].driveLetter, QStringLiteral("D:"));
    QVERIFY(!(*compatibilityOnly.storage.volumes)[1].freeBytes);
    auto volumes = std::make_shared<MaintenanceVolumes>();
    volumes->values[0].freeBytes = 0;
    if (identityLookupFailed) {
      volumes->values[1].volumeName.clear();
      volumes->values[1].identityReadFailed = true;
    } else {
      volumes->values.resize(1);
    }
    const auto snapshot = app::uwfOverlayMaintenance(system, volumes, readyReadOnlyPorts())->observe();
    QVERIFY(snapshot.storage.volumes.has_value());
    QCOMPARE(snapshot.storage.volumes->size(), std::size_t{2});
    QVERIFY((*snapshot.storage.volumes)[0].eligible);
    QCOMPARE((*snapshot.storage.volumes)[0].driveLetter, QStringLiteral("F:"));
    QCOMPARE((*snapshot.storage.volumes)[0].freeBytes, std::optional<std::uint64_t>{0});
    QVERIFY(!(*snapshot.storage.volumes)[1].eligible);
    QVERIFY((*snapshot.storage.volumes)[1].driveLetter.isEmpty());
    QVERIFY(!(*snapshot.storage.volumes)[1].freeBytes);
    QCOMPARE(snapshot.storage.next.origin, app::OverlayStorageOrigin::ConfiguredMarker);
    QCOMPARE(snapshot.storage.next.volumeId, std::optional<QString>{QString::fromStdString(secondVolume)});
    QVERIFY(snapshot.storage.next.driveLetter.isEmpty());
    QCOMPARE(system->writes, 0);
  }
  void failedObserveClearsStaleHostDetailsAndKnownMissingHiberFileReportsUnavailable() {
    auto system = std::make_shared<MaintenanceUwf>();
    const auto actions = app::uwfOverlayMaintenance(system, {}, readyReadOnlyPorts());
    QCOMPARE(actions->observe().horm.hibernationAvailable, std::optional<bool>{true});
    QCOMPARE(actions->snapshot()->horm.hibernationAvailable, std::optional<bool>{true});

    system->onRefresh = [system] {
      system->published.refreshFailure = compat::Failure{compat::ErrorKind::Unavailable, compat::Effect::None, "Global refresh failed", {}};
      return compat::Response::fail(compat::ErrorKind::Unavailable, "Global refresh failed");
    };
    const auto failed = actions->observe();
    QVERIFY(!failed.readError.isEmpty());
    QVERIFY(!failed.horm.hibernationCapabilities.has_value());
    QVERIFY(!failed.horm.hibernationAvailable.has_value());
    const auto projectedAfterFailure = actions->snapshot();
    QVERIFY(projectedAfterFailure.has_value());
    QVERIFY(!projectedAfterFailure->horm.hibernationCapabilities.has_value());
    QVERIFY(!projectedAfterFailure->horm.hibernationAvailable.has_value());

    system->onRefresh = {};
    system->published.refreshFailure.reset();
    system->published.runtime.hiberFile = false;
    const auto withoutPort = app::uwfOverlayMaintenance(system);
    const auto observedMissing = withoutPort->observe();
    QVERIFY(!observedMissing.horm.hibernationCapabilities.has_value());
    QVERIFY(!observedMissing.horm.hibernationError.isEmpty());
    QCOMPARE(observedMissing.horm.hibernationAvailable, std::optional<bool>{false});
    QCOMPARE(withoutPort->snapshot()->horm.hibernationAvailable, std::optional<bool>{false});

    system->published.runtime.hiberFile = true;
    QVERIFY(!withoutPort->snapshot()->horm.hibernationAvailable.has_value());
  }
  void fullCommitValidationRejectsConflictingRomDispositionBits() {
    app::ConfigurationPlan plan;
    plan.snapshot.uwfAvailable = true;
    plan.snapshot.current.filter.enabled = true;
    plan.snapshot.runtime.currentOverlayFlags = core::ObservedOverlayFlags::observed(core::OverlayFlags::ReadOnlyMedia);
    plan.maintenance.fullCommit = true;

    plan.snapshot.runtime.romDisposition = compat::disposition::horm;
    try {
      app::validateOverlayMaintenancePlan(plan);
      QFAIL("Expected MaintenanceValidationError for HORM disposition");
    } catch (const app::MaintenanceValidationError& error) {
      QCOMPARE(error.issue(), app::MaintenanceValidationIssue(app::MaintenancePlanIssue::FullCommitRequiresHormDisabled));
    }

    plan.snapshot.runtime.romDisposition = compat::disposition::filterChange;
    try {
      app::validateOverlayMaintenancePlan(plan);
      QFAIL("Expected MaintenanceValidationError for filterChange disposition");
    } catch (const app::MaintenanceValidationError& error) {
      QCOMPARE(error.issue(), app::MaintenanceValidationIssue(app::MaintenancePlanIssue::FullCommitFilterChange));
    }

    plan.snapshot.runtime.romDisposition = compat::disposition::fullCommit;
    app::validateOverlayMaintenancePlan(plan);
  }
  void swapfileVolumesDeduplicateByCanonicalGuid() {
    auto system = std::make_shared<MaintenanceUwf>();
    system->nextType = 1;
    auto volumes = std::make_shared<MaintenanceVolumes>();
    // Add an alias mount for firstVolume with uppercase GUID formatting.
    auto alias = volumes->values.front();
    alias.driveLetter = "E:";
    alias.volumeName = "\\\\?\\Volume{11111111-1111-1111-1111-111111111111}\\";
    std::ranges::transform(alias.volumeName, alias.volumeName.begin(), [](const unsigned char ch) { return static_cast<char>(std::toupper(ch)); });
    volumes->values.push_back(std::move(alias));
    const auto snapshot = app::uwfOverlayMaintenance(system, volumes, readyReadOnlyPorts())->observe();
    QVERIFY(snapshot.storage.volumes.has_value());
    QCOMPARE(snapshot.storage.volumes->size(), std::size_t{2});
    QCOMPARE((*snapshot.storage.volumes)[0].id, QString::fromLatin1(firstVolume));
    QCOMPARE((*snapshot.storage.volumes)[1].id, QString::fromLatin1(secondVolume));
  }
  void registeredCurrentVolumeWithUnreadableSwapfileMarkerStaysUnknown() {
    auto system = std::make_shared<MaintenanceUwf>();
    system->nextType = 1;
    system->currentHosts.clear();
    system->published.current.volumes.emplace()[firstVolume].swapfileMarker = std::nullopt;
    const auto volumes = std::make_shared<MaintenanceVolumes>();
    const auto actions = app::uwfOverlayMaintenance(system, volumes, readyReadOnlyPorts());
    (void)actions->observe();
    // Directly publish unknown swapfileMarker on the registered Current volume while secondVolume is absent from Current.
    auto state = system->state();
    state.current.volumes.emplace()[firstVolume].swapfileMarker = std::nullopt;
    system->updateState(std::move(state));
    const auto projected = actions->snapshot();
    QVERIFY(projected.has_value());
    QVERIFY(projected->storage.volumes.has_value());
    QCOMPARE(projected->storage.volumes->size(), std::size_t{2});
    QCOMPARE((*projected->storage.volumes)[0].id, QString::fromLatin1(firstVolume));
    QVERIFY(!(*projected->storage.volumes)[0].currentMarker.has_value());
    QCOMPARE((*projected->storage.volumes)[1].id, QString::fromLatin1(secondVolume));
    QCOMPARE((*projected->storage.volumes)[1].currentMarker, std::optional<std::uint32_t>{0});
  }
  void hormAndFilterChangeConflictRejectsWithoutMaintenanceObservation() {
    app::ConfigurationPlan plan;
    plan.snapshot.uwfAvailable = true;
    plan.snapshot.next.filter.enabled = true;
    plan.changes.setFilterEnabled = false;
    plan.maintenance.hormEnabled = true;
    try {
      app::validateOverlayMaintenancePlan(plan);
      QFAIL("Expected MaintenanceValidationError for HORM + filter change conflict");
    } catch (const app::MaintenanceValidationError& error) {
      QCOMPARE(error.issue(), app::MaintenanceValidationIssue(app::MaintenancePlanIssue::HormAndFilterChangeConflict));
    }
  }
};
}  // namespace
QTEST_APPLESS_MAIN(OverlayMaintenanceTests)
#include "OverlayMaintenanceTests.moc"
