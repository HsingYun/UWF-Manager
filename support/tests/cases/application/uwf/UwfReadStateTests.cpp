// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QTest>
#include <algorithm>
#include <stdexcept>
#include <utility>

#include "application/configuration/exclusions/ExclusionEditor.h"
#include "application/diagnostics/DiagnosticReportService.h"
#include "application/operations/contracts/OperationError.h"
#include "application/uwf/UwfRequestPrecheck.h"
#include "application/uwf/UwfStateRefresh.h"
#include "application/uwf/UwfStateUpdates.h"
#include "application/uwf/adapters/UwfReadState.h"
#include "domain/uwf/model/OverlayType.h"
#include "domain/uwf/policies/VolumePolicy.h"
#include "foundation/text/StringUtil.h"
#include "infrastructure/uwf/routing/FallbackUwf.h"
#include "simulation/app/SimulatedUwf.h"
#include "simulation/uwf/FakeUwfBackend.h"

namespace {
using namespace uwf;
using Fake = uwf::simulation::FakeUwfBackend;
using Session = compat::Session;
constexpr auto cVolumeId = "11111111-2222-3333-4444-555555555555";
constexpr auto dVolumeId = "22222222-2222-3333-4444-555555555555";
constexpr auto mountedVolumeId = "44444444-2222-3333-4444-555555555555";
constexpr auto staleVolumeId = "55555555-2222-3333-4444-555555555555";
constexpr auto healthyVolumeId = "66666666-2222-3333-4444-555555555555";
constexpr auto configuredVolumeId = "77777777-2222-3333-4444-555555555555";
constexpr auto retiredVolumeId = "88888888-2222-3333-4444-555555555555";

Fake::VolumeConfiguration volume(std::string id, std::string drive, const bool protectedVolume = false, const bool bindByLetter = false,
                                 std::vector<std::string> exclusions = {}) {
  return {.volume = {std::move(id), std::move(drive), protectedVolume, bindByLetter, false}, .fileExclusions = std::move(exclusions)};
}
Fake::State conflicting(const std::string& stale = staleVolumeId) {
  Fake::State state;
  state.current.volumes.emplace(mountedVolumeId, volume(mountedVolumeId, "C:"));
  state.current.volumes.emplace(stale, volume(stale, "C:"));
  state.current.volumes.emplace(healthyVolumeId, volume(healthyVolumeId, "D:"));
  state.next = state.current;
  return state;
}

class UwfReadStateTests final : public QObject {
  Q_OBJECT
 private slots:
  void overlayReadersUseThePublicationTheyInspectedForDispatch() {
    class OverlayReadPort final : public compat::Uwf {
     public:
      compat::UwfStateSnapshot published;
      mutable int snapshotReads = 0;
      mutable bool usedPublication = false;
      compat::UwfStateSnapshot stateSnapshot() const override {
        ++snapshotReads;
        return published;
      }
      compat::Response dispatch(const compat::Request& request, const compat::Context& context) const override {
        usedPublication = context.facts == published.get();
        if (std::holds_alternative<compat::GetOverlayUsage>(request)) return compat::Response::success(compat::OverlayUsage{8, 120});
        if (std::holds_alternative<compat::GetOverlayFiles>(request)) return compat::Response::success(std::vector<compat::OverlayFile>{{"\\data.txt", 12}});
        throw std::logic_error("Unexpected overlay request");
      }
      compat::Capability probeImpl(const compat::Request&) const override { throw std::logic_error("Unexpected probe"); }
      void updateState(compat::UwfStateFacts) const override { throw std::logic_error("Unexpected state update"); }
      void synchronize(const std::function<void()>&) const override { throw std::logic_error("Unexpected transaction"); }
      compat::Response refreshState(const compat::Context&) const override { throw std::logic_error("Unexpected refresh"); }
    };
    Fake::State initial;
    initial.current.filterEnabled = true;
    initial.current.volumes.emplace(cVolumeId, volume(cVolumeId, "C:", true));
    const auto port = std::make_shared<OverlayReadPort>();
    port->published = simulation::makeSimulatedUwf(std::make_shared<Fake>(initial))->stateSnapshot();
    const auto usage = app::uwfOverlayUsageReader(port)->read();
    QVERIFY(std::holds_alternative<app::OverlayUsageEnabled>(usage));
    QVERIFY(port->usedPublication);
    QCOMPARE(port->snapshotReads, 1);
    const auto files = app::loadUwfOverlayFiles(*port, QString::fromLatin1(cVolumeId), {});
    QCOMPARE(files.size(), 1);
    QVERIFY(port->usedPublication);
    QCOMPARE(port->snapshotReads, 2);
  }
  void publishedSnapshotKeepsSessionDataAndResolvesPhysicalTopology() {
    auto initial = conflicting();
    initial.current.filterEnabled = true;
    initial.current.maximumOverlaySize = 2048;
    initial.current.warningThreshold = 400;
    initial.current.criticalThreshold = 700;
    initial.next = initial.current;
    initial.next.filterEnabled = false;
    initial.next.overlayType = static_cast<std::uint32_t>(core::OverlayType::Disk);
    initial.next.maximumOverlaySize = 4096;
    initial.next.volumes.at(mountedVolumeId).fileExclusions = {"\\NextOnly"};
    const auto backend = std::make_shared<Fake>(initial);
    const auto system = simulation::makeSimulatedUwf(backend);
    backend->clearTrace();
    auto facts = system->state();
    facts.targets[mountedVolumeId].physicalDriveLetters = std::vector<std::string>{"C:"};
    facts.targets[staleVolumeId].physicalDriveLetters = std::vector<std::string>{};
    facts.targets[healthyVolumeId].physicalDriveLetters = std::vector<std::string>{"D:"};
    const auto snapshot = app::publishedUwfSnapshot(facts, app::UwfCapability::Available, true, {25, 2023});
    QVERIFY(snapshot.uwfAvailable);
    QVERIFY(snapshot.elevated);
    QVERIFY(snapshot.current.filter.enabled);
    QVERIFY(!snapshot.next.filter.enabled);
    QCOMPARE(snapshot.current.overlay.maximumSizeMb, std::uint32_t{2048});
    QCOMPARE(snapshot.next.overlay.type, core::OverlayType::Disk);
    QCOMPARE(snapshot.next.overlay.maximumSizeMb, std::uint32_t{4096});
    QCOMPARE(snapshot.runtime.currentConsumptionMb, std::uint32_t{25});
    QCOMPARE(snapshot.runtime.availableSpaceMb, std::uint32_t{2023});
    const auto resampled = app::publishedUwfSnapshot(facts, app::UwfCapability::Available, true, {30, 2018});
    QCOMPARE(resampled.runtime.currentConsumptionMb, std::uint32_t{30});
    QCOMPARE(resampled.runtime.availableSpaceMb, std::uint32_t{2018});
    QCOMPARE(snapshot.current.overlay.warningThresholdMb, std::uint32_t{400});
    QCOMPARE(snapshot.next.overlay.criticalThresholdMb, std::uint32_t{700});
    QCOMPARE(snapshot.current.volumes.size(), std::size_t{3});
    QCOMPARE(snapshot.next.volumes.size(), std::size_t{3});
    QCOMPARE(snapshot.next.fileExclusions.at("Volume{" + std::string(mountedVolumeId) + '}'), std::vector<std::string>{"\\NextOnly"});
    QVERIFY(backend->trace().empty());
    facts.runtime.warningThreshold = {};
    QVERIFY_THROWS_EXCEPTION(app::OperationError, (void)app::publishedUwfSnapshot(facts, app::UwfCapability::Available, true, {25, 2023}));
    QVERIFY(!app::publishedUwfSnapshot(facts, app::UwfCapability::Unavailable, true, {}).uwfAvailable);
  }
  void physicalMountPublicationPreservesDistinctUwfDriveMetadata() {
    compat::UwfStateFacts state;
    state.current.volumes.emplace()[cVolumeId].driveLetter = "";
    state.next.volumes.emplace()[cVolumeId].driveLetter = "D:";
    core::VolumeInfo physical;
    physical.volumeName = compat::volumePath(cVolumeId);
    physical.driveLetter = "C:";
    app::publishUwfPhysicalState(state, {physical});
    QCOMPARE(state.current.volumes.find(cVolumeId)->driveLetter, std::optional<std::string>{""});
    QCOMPARE(state.next.volumes.find(cVolumeId)->driveLetter, std::optional<std::string>{"D:"});
    QCOMPARE(compat::resolvedPhysicalDriveLetter(state, cVolumeId, *state.current.volumes.find(cVolumeId)->driveLetter), std::optional<std::string>{"C:"});
    QCOMPARE(compat::resolvedPhysicalDriveLetter(state, cVolumeId, *state.next.volumes.find(cVolumeId)->driveLetter), std::optional<std::string>{"C:"});
    physical.driveLetter.clear();
    app::publishUwfPhysicalState(state, {physical});
    QCOMPARE(compat::resolvedPhysicalDriveLetter(state, cVolumeId, *state.next.volumes.find(cVolumeId)->driveLetter), std::optional<std::string>{""});
    QCOMPARE(state.next.volumes.find(cVolumeId)->driveLetter, std::optional<std::string>{"D:"});
  }
  void savedLettersCannotSubstituteForUnobservedPhysicalAddresses() {
    const core::VolumeInfo unidentifiedPhysical{.driveLetter = "C:", .volumeName = {}, .fileSystem = {}, .label = {}};
    for (const auto binding : {core::VolumeBinding::DriveLetter, core::VolumeBinding::VolumeId})
      for (const auto& actual : {std::optional<std::string>{}, std::optional<std::string>{std::string{}}}) {
        core::SessionSnapshot snapshot;
        snapshot.volumes = {{"Volume{" + std::string(cVolumeId) + '}', "C:", true, binding, actual}};
        const auto* expected = &snapshot.volumes.front();
        QVERIFY(core::volumeMountDriveLetter(*expected).empty());
        QVERIFY(!core::findVolumeConfiguration(snapshot, "C:"));
        QVERIFY(!core::findVolumeConfiguration(snapshot, unidentifiedPhysical));
        QCOMPARE(core::findVolumeConfiguration(snapshot, cVolumeId), expected);
      }
  }
  void incompleteIdentityLookupKeepsUnmatchedMountsUnknown() {
    compat::UwfStateFacts state;
    state.current.volumes.emplace()[dVolumeId];
    state.next.volumes.emplace()[dVolumeId];
    state.targets[dVolumeId].physicalDriveLetters = std::vector<std::string>{"D:"};
    core::VolumeInfo healthy;
    healthy.driveLetter = "C:";
    healthy.volumeName = compat::volumePath(cVolumeId);
    core::VolumeInfo unresolved;
    unresolved.driveLetter = "D:";
    auto malformed = unresolved;
    malformed.volumeName = "Volume{invalid}";
    unresolved.identityReadFailed = true;
    for (const auto& unknown : {unresolved, malformed}) {
      app::publishUwfPhysicalState(state, {healthy, unknown});
      QCOMPARE(compat::resolvedPhysicalDriveLetter(state, cVolumeId), std::optional<std::string>{"C:"});
      QVERIFY(!state.targets.at(dVolumeId).physicalDriveLetters.has_value());
    }
    unresolved.identityReadFailed = false;  // Lookup confirmed an ordinary unmapped drive.
    app::publishUwfPhysicalState(state, {healthy, unresolved});
    QCOMPARE(compat::resolvedPhysicalDriveLetter(state, dVolumeId), std::optional<std::string>{""});
  }
  void activeDriverAdmissionCannotBeOverwrittenByPhysicalMediaFacts() {
    compat::UwfStateFacts state;
    state.current.filterEnabled = true;
    core::VolumeInfo physical;
    physical.volumeName = compat::volumePath(cVolumeId);
    physical.physical = {true, true};
    app::publishUwfPhysicalState(state, {physical});
    QVERIFY(!state.targets[cVolumeId].volumeEligibility.has_value());
    state.targets[cVolumeId].volumeEligibility = compat::VolumeAdmission{true, false};
    app::publishUwfPhysicalState(state, {physical});
    QVERIFY(!state.targets[cVolumeId].volumeEligibility->protectionEligible);
    state.current.filterEnabled = false;
    app::publishUwfPhysicalState(state, {physical});
    QVERIFY(state.targets[cVolumeId].volumeEligibility->protectionEligible);
  }
  void aliasesSelectTheConfiguredLetterForEachSessionRegardlessOfEnumerationOrder() {
    compat::UwfStateFacts state;
    state.current.filterEnabled = true;
    state.current.volumes.emplace()[cVolumeId].driveLetter = "C:";
    state.next.volumes.emplace()[cVolumeId].driveLetter = "D:";
    core::VolumeInfo first;
    first.volumeName = compat::volumePath(cVolumeId);
    first.driveLetter = "C:";
    auto second = first;
    second.driveLetter = "D:";
    for (const auto& aliases : {std::vector{first, second}, std::vector{second, first}}) {
      app::publishUwfPhysicalState(state, aliases);
      QCOMPARE(compat::resolvedPhysicalDriveLetter(state, cVolumeId, *state.current.volumes.find(cVolumeId)->driveLetter), std::optional<std::string>{"C:"});
      QCOMPARE(compat::resolvedPhysicalDriveLetter(state, cVolumeId, *state.next.volumes.find(cVolumeId)->driveLetter), std::optional<std::string>{"D:"});
    }
  }
  void startupCapabilityDoesNotConfuseAnEntryPointWithAStateRead_data() {
    QTest::addColumn<compat::Support>("support");
    QTest::newRow("supported") << compat::Support::Supported;
    QTest::newRow("unknown") << compat::Support::Unknown;
    QTest::newRow("temporarily-unavailable") << compat::Support::Unavailable;
    QTest::newRow("unsupported") << compat::Support::Unsupported;
  }
  void startupCapabilityDoesNotConfuseAnEntryPointWithAStateRead() {
    QFETCH(compat::Support, support);
    const auto backend = std::make_shared<Fake>();
    const auto system = simulation::makeSimulatedUwf(backend);
    backend->clearTrace();
    backend->setCapability(compat::GetBoolean{compat::BooleanProperty::FilterEnabled}, {support, "Fixture capability"});
    QCOMPARE(app::resolveUwfCapability(*system, true), support == compat::Support::Unsupported ? app::UwfCapability::Unavailable : app::UwfCapability::Available);
    QVERIFY(backend->trace().empty());
  }
  void displayedFilePathsBecomeVolumeRelativeWithoutChangingTheirContents() {
    for (const auto& path : {std::string("C:\\Data\\File "), std::string("c:\\Data\\File "), std::string("\\\\?\\C:\\Data\\File ")})
      QCOMPARE(app::toUwfFilePath(path, "C:"), std::string("\\Data\\File "));
    QCOMPARE(app::toUwfFilePath("\\Data\\File ", "C:"), std::string("\\Data\\File "));
    for (const auto& pattern : {std::string(R"(\\?\Entry)"), std::string(R"(\\.\Entry)"), std::string(R"(\\Server\Share\Entry)")})
      QCOMPARE(app::toUwfFilePath(pattern, "C:"), pattern);
    QVERIFY_THROWS_EXCEPTION(std::invalid_argument, (void)app::toUwfFilePath("D:\\Data\\File", "C:"));
  }
  void publishedExclusionsRetainProviderPatternsAndTheirOwningVolume() {
    const auto guidLookingPattern = compat::volumePath(dVolumeId) + "Data\\..\\File ";
    std::vector<std::string> patterns{"\\Data\\", guidLookingPattern, "C:\\LiteralProviderData", "\\Data\\"};
    Fake::State state;
    state.current.volumes.emplace(cVolumeId, volume(cVolumeId, "C:", true, false, patterns));
    state.next = state.current;
    const auto backend = std::make_shared<Fake>(state);
    const auto system = simulation::makeSimulatedUwf(backend);
    backend->clearTrace();
    auto facts = system->state();
    facts.targets[cVolumeId].physicalDriveLetters = std::vector<std::string>{"D:"};
    const auto snapshot = app::publishedUwfSnapshot(facts, app::UwfCapability::Available, true, {});
    std::ranges::sort(patterns, lessAsciiInsensitiveCanonical);
    for (const auto* session : {&snapshot.current, &snapshot.next}) {
      QCOMPARE(session->fileExclusions.size(), std::size_t{1});
      QCOMPARE(session->fileExclusions.at("Volume{" + std::string(cVolumeId) + '}'), patterns);
      QVERIFY(!session->fileExclusions.contains("Volume{" + std::string(dVolumeId) + '}'));
    }
    QVERIFY(backend->trace().empty());
  }
  void snapshotKeepsSessionsAndExclusionScopes() {
    Fake::State state;
    state.current.filterEnabled = true;
    state.current.overlayType = static_cast<std::uint32_t>(core::OverlayType::RAM);
    state.current.maximumOverlaySize = 100;
    state.current.warningThreshold = 60;
    state.current.criticalThreshold = 80;
    state.current.volumes.emplace(cVolumeId, volume(cVolumeId, "C:", true, false, {"\\Current"}));
    state.current.volumes.emplace(dVolumeId, volume(dVolumeId, "D:", false, false, {"\\UnprotectedCurrent"}));
    state.current.registryExclusions = {"HKEY_LOCAL_MACHINE\\SOFTWARE\\Current"};
    state.current.persistDomainSecretKey = true;
    state.next = state.current;
    state.next.filterEnabled = false;
    state.next.overlayType = static_cast<std::uint32_t>(core::OverlayType::Disk);
    state.next.maximumOverlaySize = 2048;
    state.next.volumes.at(cVolumeId).fileExclusions = {"\\Next"};
    state.next.volumes.at(dVolumeId).fileExclusions = {"\\PreparedWhileUnprotected"};
    state.next.registryExclusions = {"HKEY_LOCAL_MACHINE\\SOFTWARE\\Next"};
    state.next.persistDomainSecretKey = false;
    state.next.persistTscal = true;
    state.runtime.diagnostics.usageOverride = compat::OverlayUsage{25, 75};
    const auto backend = std::make_shared<Fake>(state);
    const auto system = simulation::makeSimulatedUwf(backend);
    backend->clearTrace();
    auto facts = system->state();
    facts.targets[cVolumeId].physicalDriveLetters = std::vector<std::string>{"C:"};
    facts.targets[dVolumeId].physicalDriveLetters = std::vector<std::string>{"D:"};
    const auto snapshot = app::publishedUwfSnapshot(facts, app::UwfCapability::Available, true, {25, 75});
    QVERIFY(snapshot.uwfAvailable);
    QVERIFY(snapshot.elevated);
    QVERIFY(snapshot.current.filter.enabled);
    QVERIFY(!snapshot.next.filter.enabled);
    QCOMPARE(snapshot.current.overlay.type, core::OverlayType::RAM);
    QCOMPARE(snapshot.next.overlay.type, core::OverlayType::Disk);
    QCOMPARE(snapshot.current.overlay.maximumSizeMb, 100u);
    QCOMPARE(snapshot.next.overlay.maximumSizeMb, 2048u);
    QCOMPARE(snapshot.current.overlay.warningThresholdMb, 60u);
    QCOMPARE(snapshot.next.overlay.criticalThresholdMb, 80u);
    QCOMPARE(snapshot.runtime.currentConsumptionMb, 25u);
    QCOMPARE(snapshot.runtime.availableSpaceMb, 75u);
    QCOMPARE(snapshot.current.fileExclusions.at(std::string("Volume{") + cVolumeId + '}'), std::vector<std::string>{"\\Current"});
    QCOMPARE(snapshot.current.fileExclusions.at(std::string("Volume{") + dVolumeId + '}'), std::vector<std::string>{"\\UnprotectedCurrent"});
    QCOMPARE(snapshot.next.fileExclusions.at(std::string("Volume{") + dVolumeId + '}'), std::vector<std::string>{"\\PreparedWhileUnprotected"});
    QCOMPARE(snapshot.current.registryExclusions.front(), std::string("HKEY_LOCAL_MACHINE\\SOFTWARE\\Current"));
    QCOMPARE(snapshot.next.registryExclusions.front(), std::string("HKEY_LOCAL_MACHINE\\SOFTWARE\\Next"));
    QCOMPARE(snapshot.current.persistDomainSecretKey, std::optional<bool>{true});
    QCOMPARE(snapshot.next.persistDomainSecretKey, std::optional<bool>{false});
    QCOMPARE(snapshot.next.persistTSCAL, std::optional<bool>{true});
    QVERIFY(backend->trace().empty());
  }
  void publishedTopologyPreservesDistinctConfigurationsWithoutQueries() {
    const auto backend = std::make_shared<Fake>(conflicting());
    const auto system = simulation::makeSimulatedUwf(backend);
    backend->clearTrace();
    auto facts = system->state();
    facts.targets[mountedVolumeId].physicalDriveLetters = std::vector<std::string>{"C:"};
    facts.targets[staleVolumeId].physicalDriveLetters = std::vector<std::string>{};
    auto projected = app::publishedUwfSnapshot(facts, app::UwfCapability::Available, true, {});
    QCOMPARE(projected.current.volumes.size(), std::size_t{3});
    QCOMPARE(projected.next.volumes.size(), std::size_t{3});
    const auto* stale = core::findVolumeConfiguration(projected.next, staleVolumeId);
    QVERIFY(stale);
    QCOMPARE(stale->driveLetter, std::string("C:"));
    QCOMPARE(stale->physicalDriveLetter, std::optional<std::string>{""});
    QVERIFY(core::volumeMountDriveLetter(*stale).empty());
    QCOMPARE(core::findVolumeConfiguration(projected.next, "C:")->volumeName, "Volume{" + std::string(mountedVolumeId) + '}');
    facts.targets[mountedVolumeId].physicalDriveLetters = std::vector<std::string>{};
    facts.targets[staleVolumeId].physicalDriveLetters = std::vector<std::string>{"C:"};
    projected = app::publishedUwfSnapshot(facts, app::UwfCapability::Available, true, {});
    QCOMPARE(projected.current.volumes.size(), std::size_t{3});
    const auto moved = std::ranges::find_if(
        projected.current.volumes, [](const auto& record) { return compat::parseVolumeId(record.volumeName) == compat::parseVolumeId(staleVolumeId); });
    QVERIFY(moved != projected.current.volumes.end());
    QCOMPARE(core::volumeMountDriveLetter(*moved), std::string("C:"));
    // Projection preserves even conflicting addresses. Selection reports an
    // ambiguity instead of discarding one configuration's baseline.
    facts.targets[mountedVolumeId].physicalDriveLetters = std::vector<std::string>{"C:"};
    facts.targets[staleVolumeId].physicalDriveLetters = std::vector<std::string>{"C:"};
    projected = app::publishedUwfSnapshot(facts, app::UwfCapability::Available, true, {});
    QCOMPARE(projected.next.volumes.size(), std::size_t{3});
    QVERIFY_THROWS_EXCEPTION(std::runtime_error, static_cast<void>(core::findVolumeConfiguration(projected.next, "C:")));
    QVERIFY(core::findVolumeConfiguration(projected.next, staleVolumeId));
    QVERIFY(backend->trace().empty());
  }
  void offlineConfigurationsDoNotClaimTheirSavedDriveLetter() {
    Fake::State state;
    state.current.volumes.emplace(mountedVolumeId, volume(mountedVolumeId, "C:", true));
    state.next.volumes.emplace(configuredVolumeId, volume(configuredVolumeId, "C:", true, true));
    state.next.volumes.emplace(retiredVolumeId, volume(retiredVolumeId, "C:"));
    const auto backend = std::make_shared<Fake>(state);
    const auto system = simulation::makeSimulatedUwf(backend);
    backend->clearTrace();
    auto facts = system->state();
    facts.targets[configuredVolumeId].physicalDriveLetters = std::vector<std::string>{};
    facts.targets[retiredVolumeId].physicalDriveLetters = std::vector<std::string>{};
    const auto projected = app::publishedUwfSnapshot(facts, app::UwfCapability::Available, true, {});
    QCOMPARE(projected.current.volumes.front().volumeName, "Volume{" + std::string(mountedVolumeId) + '}');
    QCOMPARE(projected.next.volumes.size(), std::size_t{2});
    QVERIFY(!core::findVolumeConfiguration(projected.next, "C:"));
    for (const auto id : {configuredVolumeId, retiredVolumeId}) {
      const auto* selected = core::findVolumeConfiguration(projected.next, id);
      QVERIFY(selected);
      QCOMPARE(compat::parseVolumeId(selected->volumeName), compat::parseVolumeId(id));
      QVERIFY(core::volumeMountDriveLetter(*selected).empty());
    }
    QVERIFY(backend->trace().empty());
  }
  void duplicateSavedLettersPreserveBothPhysicalConfigurationOwners() {
    for (const bool loose : {false, true}) {
      Fake::State state;
      state.current.volumes.emplace(configuredVolumeId, volume(configuredVolumeId, "D:", true, loose, {"\\FromA"}));
      state.current.volumes.emplace(mountedVolumeId, volume(mountedVolumeId, "D:", true, loose, {"\\FromB"}));
      state.next = state.current;
      const auto backend = std::make_shared<Fake>(state);
      const auto system = simulation::makeSimulatedUwf(backend);
      backend->clearTrace();
      auto facts = system->state();
      facts.targets[configuredVolumeId].physicalDriveLetters = std::vector<std::string>{"E:"};
      facts.targets[mountedVolumeId].physicalDriveLetters = std::vector<std::string>{"D:"};
      const auto projected = app::publishedUwfSnapshot(facts, app::UwfCapability::Available, true, {});
      const core::VolumeInfo physicalA{.driveLetter = "E:", .volumeName = compat::volumePath(configuredVolumeId), .fileSystem = {}, .label = {}};
      const core::VolumeInfo physicalB{.driveLetter = "D:", .volumeName = compat::volumePath(mountedVolumeId), .fileSystem = {}, .label = {}};
      for (const auto* session : {&projected.current, &projected.next}) {
        QCOMPARE(session->volumes.size(), std::size_t{2});
        const auto* a = core::findVolumeConfiguration(*session, physicalA);
        const auto* b = core::findVolumeConfiguration(*session, physicalB);
        QVERIFY(a && b && a != b);
        QCOMPARE(compat::parseVolumeId(a->volumeName), compat::parseVolumeId(configuredVolumeId));
        QCOMPARE(compat::parseVolumeId(b->volumeName), compat::parseVolumeId(mountedVolumeId));
        QCOMPARE(core::findVolumeConfiguration(*session, "E:"), a);
        QCOMPARE(core::findVolumeConfiguration(*session, "D:"), b);
        QCOMPARE(a->driveLetter, std::string("D:"));
        QCOMPARE(core::volumeMountDriveLetter(*a), std::string("E:"));
        QCOMPARE(session->fileExclusions.at(a->volumeName), std::vector<std::string>{"\\FromA"});
        QCOMPARE(session->fileExclusions.at(b->volumeName), std::vector<std::string>{"\\FromB"});
      }
      QVERIFY(backend->trace().empty());
    }
  }
  void anUnknownOverlayTypeIsNotPresentedAsRam() {
    Fake::State state;
    state.current.overlayType = 42;
    const auto system = simulation::makeSimulatedUwf(std::make_shared<Fake>(state));
    QVERIFY_THROWS_EXCEPTION(app::OperationError, (void)app::publishedUwfSnapshot(system->state(), app::UwfCapability::Available, false, {}));
  }
  void hostWithoutOptionalPolicyAndMaintenanceFieldsDegradesUnsupportedReads() {
    Fake::State initial;
    initial.current.filterEnabled = true;
    initial.next.overlayType = static_cast<std::uint32_t>(core::OverlayType::Disk);
    initial.current.volumes.emplace(cVolumeId, volume(cVolumeId, "C:", true));
    initial.next = initial.current;
    initial.next.overlayType = static_cast<std::uint32_t>(core::OverlayType::Disk);
    const auto backend = std::make_shared<Fake>(initial);
    // Simulates a core-inventory-capable primary backend on a host where
    // optional overlay flags, reset-state, and overlay-commit reads are unsupported.
    const compat::Capability unsupported{compat::Support::Unsupported, "optional policy field unsupported on host"};
    backend->setCapability(compat::GetNumber{compat::NumberProperty::OverlayFlags, Session::Current}, unsupported);
    backend->setCapability(compat::GetNumber{compat::NumberProperty::OverlayFlags, Session::Next}, unsupported);
    backend->setCapability(compat::GetNumber{compat::NumberProperty::ResetPersistentState}, unsupported);
    backend->setCapability(compat::GetBoolean{compat::BooleanProperty::OverlayCommit}, unsupported);
    const auto system = simulation::makeSimulatedUwf(backend);
    const auto refreshed = system->refreshState();
    QVERIFY(refreshed.succeeded());
    const auto facts = system->state();
    QVERIFY(facts.current.overlayFlags.isUnsupported());
    QVERIFY(facts.next.overlayFlags.isUnsupported());
    QVERIFY(facts.runtime.resetState.isUnsupported());
    const auto policy = app::publishedOverlayPolicy(facts);
    QVERIFY(policy.current.flags.isUnsupported());
    QVERIFY(policy.next.flags.isUnsupported());
    QVERIFY(policy.resetPersistentState.isUnsupported());
    QVERIFY(policy.current.filterEnabled.isAvailable());
    QCOMPARE(policy.current.filterEnabled.observedValue(), std::optional<bool>{true});
    QVERIFY(policy.next.overlayType.isAvailable());
    QCOMPARE(policy.next.overlayType.observedValue(), std::optional<std::int64_t>{static_cast<std::int64_t>(core::OverlayType::Disk)});
  }
  void unknownPersistTscalStaysOptionalAcrossReadDraftAndDiagnostics() {
    Fake::State initial;
    initial.current.filterEnabled = true;
    initial.next = initial.current;
    const auto backend = std::make_shared<Fake>(initial);
    const auto system = simulation::makeSimulatedUwf(backend);
    auto facts = system->state();
    facts.current.persistTscal = std::nullopt;
    facts.next.persistTscal = std::nullopt;
    const auto snapshot = app::publishedUwfSnapshot(facts, app::UwfCapability::Available, true, {});
    QCOMPARE(snapshot.current.persistTSCAL, std::optional<bool>{});
    QCOMPARE(snapshot.next.persistTSCAL, std::optional<bool>{});

    app::ExclusionEditor editor(app::ExclusionEditor::Kind::Registry);
    editor.setPersistBaseline(snapshot.current.persistDomainSecretKey, snapshot.next.persistDomainSecretKey, snapshot.current.persistTSCAL,
                              snapshot.next.persistTSCAL);
    QVERIFY(!editor.draft().tscal.baseCurrent.has_value());
    QVERIFY(!editor.draft().tscal.baseNext.has_value());
    QVERIFY(editor.draft().tscal.visible());
    QVERIFY(!editor.pendingPersistTSCAL().has_value());
    editor.enablePersistence(app::ExclusionEditor::PersistenceItem::Tscal);
    QCOMPARE(editor.pendingPersistTSCAL(), std::optional<bool>{true});
    QVERIFY(editor.draft().tscal.visible());

    const auto context = app::DiagnosticReportService::capture({.capability = app::UwfCapability::Available, .snapshot = &snapshot});
    QVERIFY(context.uwf.snapshot.has_value());
    QCOMPARE(context.uwf.snapshot->current.persistTscal, std::optional<bool>{});
    QCOMPARE(context.uwf.snapshot->next.persistTscal, std::optional<bool>{});

    // A protocol error on optional PersistTSCAL during full refresh must degrade
    // only that field to unknown with a warning and must not lock out writes,
    // while direct reads still surface the raw protocol failure.
    backend->inject({compat::GetBoolean{compat::BooleanProperty::PersistTscal, Session::Next}, {}, Fake::FaultTiming::Before, compat::ErrorKind::Protocol,
                     "PersistTSCAL property missing from WMI row"});
    const auto refreshed = system->refreshState();
    QVERIFY2(refreshed.succeeded(), refreshed.failure ? refreshed.failure->message.c_str() : "");
    QVERIFY(!system->state().refreshFailure);
    QVERIFY(!system->state().next.persistTscal.has_value());
    QVERIFY(std::ranges::any_of(refreshed.warnings, [](const auto& warning) { return warning.find("PersistTSCAL property missing") != std::string::npos; }));
    const auto writeAllowed = system->execute(compat::SetBoolean{compat::BooleanProperty::PersistDomainSecretKey, true});
    QVERIFY2(writeAllowed.succeeded(), writeAllowed.failure ? writeAllowed.failure->message.c_str() : "");
    backend->inject({compat::GetBoolean{compat::BooleanProperty::PersistTscal, Session::Next}, {}, Fake::FaultTiming::Before, compat::ErrorKind::Protocol,
                     "PersistTSCAL property missing from WMI row"});
    const auto directRead = system->execute(compat::GetBoolean{compat::BooleanProperty::PersistTscal, Session::Next});
    QVERIFY(directRead.failure.has_value());
    QCOMPARE(directRead.failure->kind, compat::ErrorKind::Protocol);
  }
  void completeCoreInventoryWithAbsentOptionalPolicyFieldsMarksThemUnsupported() {
    class ProbeUnsupportedBackend final : public compat::Backend {
     public:
      explicit ProbeUnsupportedBackend(std::string label) : m_name(std::move(label)) {}
      std::string name() const override { return m_name; }
      compat::Capability probeImpl(const compat::Request&) const override { return {compat::Support::Unsupported, m_name + " absent on host"}; }
      compat::Response dispatch(const compat::Request&, const compat::Context&) const override {
        return compat::Response::fail(compat::ErrorKind::Unsupported, m_name + " absent on host");
      }

     private:
      std::string m_name;
    };

    Fake::State initial;
    initial.current.filterEnabled = true;
    initial.next.overlayType = static_cast<std::uint32_t>(core::OverlayType::Disk);
    initial.current.volumes.emplace(cVolumeId, volume(cVolumeId, "C:", true));
    initial.next = initial.current;
    initial.next.overlayType = static_cast<std::uint32_t>(core::OverlayType::Disk);
    const auto provider = std::make_shared<Fake>(initial);
    const compat::Capability unsupported{compat::Support::Unsupported, "Optional property absent on host"};
    provider->setCapability(compat::GetNumber{compat::NumberProperty::OverlayFlags, Session::Current}, unsupported);
    provider->setCapability(compat::GetNumber{compat::NumberProperty::OverlayFlags, Session::Next}, unsupported);
    provider->setCapability(compat::GetNumber{compat::NumberProperty::ResetPersistentState}, unsupported);
    provider->setCapability(compat::GetBoolean{compat::BooleanProperty::OverlayCommit}, unsupported);

    auto router = std::make_shared<compat::FallbackUwf>(std::vector<std::shared_ptr<compat::Backend>>{
        provider, std::make_shared<ProbeUnsupportedBackend>("CSP"), std::make_shared<ProbeUnsupportedBackend>("Native")});
    app::PrecheckedUwf system(std::move(router));
    const auto refreshed = system.refreshState();
    QVERIFY2(refreshed.succeeded(), refreshed.failure ? refreshed.failure->message.c_str() : "");
    const auto facts = system.state();
    QVERIFY(!facts.refreshFailure);
    QVERIFY(facts.current.overlayFlags.isUnsupported());
    QVERIFY(facts.next.overlayFlags.isUnsupported());
    QVERIFY(facts.runtime.resetState.isUnsupported());
    const auto policy = app::publishedOverlayPolicy(facts);
    QVERIFY(policy.current.flags.isUnsupported());
    QVERIFY(policy.next.flags.isUnsupported());
    QVERIFY(policy.resetPersistentState.isUnsupported());

    // Conversely, a true WMI-only host without GetVolumes fails global refresh
    // because the core volume inventory is incomplete, while preserving the
    // root FilterEnabled observation that UWF is installed on this host.
    provider->setCapability(compat::GetVolumes{Session::Current}, unsupported);
    provider->setCapability(compat::GetVolumes{Session::Next}, unsupported);
    const auto missingCore = system.refreshState();
    QVERIFY(missingCore.failure.has_value());
    QVERIFY(system.state().refreshFailure.has_value());
    QCOMPARE(system.state().componentAvailable, std::optional<bool>{true});
  }
  void runtimeFailureFollowedByUnsupportedRecordsFieldFailureWithoutBlockingUnrelatedWrites() {
    class RuntimeFailBackend final : public compat::Backend {
     public:
      std::string name() const override { return "Native"; }
      compat::Capability probeImpl(const compat::Request& request) const override {
        if (const auto* number = std::get_if<compat::GetNumber>(&request);
            number && (number->property == compat::NumberProperty::ResetPersistentState ||
                       (number->property == compat::NumberProperty::OverlayFlags && number->session == Session::Next)))
          return {compat::Support::Supported, {}};
        return {compat::Support::Unsupported, "not handled"};
      }
      compat::Response dispatch(const compat::Request&, const compat::Context&) const override {
        return compat::Response::fail(compat::ErrorKind::Unavailable, "native driver ioctl unavailable at runtime");
      }
    };
    class TrailingUnsupportedBackend final : public compat::Backend {
     public:
      std::string name() const override { return "Trailing"; }
      compat::Capability probeImpl(const compat::Request&) const override { return {compat::Support::Unknown, "resolved during execution"}; }
      compat::Response dispatch(const compat::Request&, const compat::Context&) const override {
        return compat::Response::fail(compat::ErrorKind::Unsupported, "trailing backend does not implement this");
      }
    };

    Fake::State initial;
    initial.current.filterEnabled = false;
    initial.current.volumes.emplace(cVolumeId, volume(cVolumeId, "C:", true));
    initial.next = initial.current;
    const auto primary = std::make_shared<Fake>(initial);
    primary->setCapability(compat::GetNumber{compat::NumberProperty::ResetPersistentState}, {compat::Support::Unsupported, "delegated"});
    primary->setCapability(compat::GetNumber{compat::NumberProperty::OverlayFlags, Session::Next}, {compat::Support::Unsupported, "delegated"});
    auto router = std::make_shared<compat::FallbackUwf>(std::vector<std::shared_ptr<compat::Backend>>{
        primary, std::make_shared<RuntimeFailBackend>(), std::make_shared<TrailingUnsupportedBackend>()});
    app::PrecheckedUwf system(std::move(router));
    const auto refreshed = system.refreshState();
    QVERIFY2(refreshed.succeeded(), refreshed.failure ? refreshed.failure->message.c_str() : "");
    const auto facts = system.state();
    QVERIFY(!facts.refreshFailure.has_value());
    QVERIFY(!facts.runtime.resetState.isUnsupported());
    QVERIFY(facts.runtime.resetState.isFailed());
    QCOMPARE(facts.runtime.resetState.failure()->kind, compat::ErrorKind::Unavailable);
    QVERIFY(!facts.next.overlayFlags.isUnsupported());
    QVERIFY(facts.next.overlayFlags.isFailed());
    QCOMPARE(facts.next.overlayFlags.failure()->kind, compat::ErrorKind::Unavailable);
    const auto policy = app::publishedOverlayPolicy(facts);
    QVERIFY(policy.resetPersistentState.isFailed());
    QVERIFY(policy.resetPersistentState.failure() != nullptr);
    QVERIFY(policy.next.flags.isFailed());
    QVERIFY(policy.next.flags.failure() != nullptr);
    // Operations requiring complete Next.OverlayFlags must be rejected with the
    // recorded field failure, while unrelated writes (such as Power) remain allowed.
    const auto flagWrite = system.execute(compat::SetOverlayOption{core::OverlayOption::Passthrough, true});
    QVERIFY(flagWrite.failure.has_value());
    QCOMPARE(flagWrite.failure->kind, compat::ErrorKind::Unavailable);
    QCOMPARE(flagWrite.effect, compat::Effect::None);
    auto ready = system.state();
    ready.administrator = true;
    ready.runtime.shutdownPrivilegeAvailable = true;
    system.updateState(std::move(ready));
    const auto power = system.execute(compat::Power{compat::PowerAction::Restart});
    QVERIFY2(power.succeeded(), power.failure ? power.failure->message.c_str() : "");
  }
  void failedPhysicalRefreshPreservesPreviousStateAndUnknownCspCapabilityDegrades() {
    // 1. Non-canceled refresh failure must leave previously published physical
    // mounts intact instead of mutating state before refresh completes.
    {
      Fake::State initial;
      initial.current.filterEnabled = false;
      initial.current.volumes.emplace(cVolumeId, volume(cVolumeId, "C:", true));
      initial.next = initial.current;
      const auto backend = std::make_shared<Fake>(initial);
      const auto system = simulation::makeSimulatedUwf(backend);
      core::VolumeInfo beforePhysical;
      beforePhysical.volumeName = compat::volumePath(cVolumeId);
      beforePhysical.driveLetter = "C:";
      QVERIFY(app::refreshUwfStateWithPhysicalInventory(*system, {beforePhysical}).succeeded());
      QCOMPARE(compat::resolvedPhysicalDriveLetter(system->state(), cVolumeId), std::optional<std::string>{"C:"});

      backend->inject({compat::GetBoolean{compat::BooleanProperty::FilterEnabled, Session::Current}, {}, Fake::FaultTiming::Before,
                       compat::ErrorKind::Unavailable, "provider disconnected"});
      core::VolumeInfo changedPhysical = beforePhysical;
      changedPhysical.driveLetter = "Z:";
      const auto failed = app::refreshUwfStateWithPhysicalInventory(*system, {changedPhysical});
      QVERIFY(failed.failure.has_value());
      QVERIFY(system->state().refreshFailure.has_value());
      QCOMPARE(compat::resolvedPhysicalDriveLetter(system->state(), cVolumeId), std::optional<std::string>{"C:"});
    }
    // 2. Primary Unsupported + CSP Support::Unknown failing with Unsupported
    // (COM class absent on host) + Native Support::Unsupported degrades optional
    // fields without blocking writes, whereas a transient CSP RPC failure keeps
    // those fields in PolicyObservationStatus::Failed.
    {
      class UnknownActivationFailCsp final : public compat::Backend {
       public:
        explicit UnknownActivationFailCsp(const compat::ErrorKind kind) : m_kind(kind) {}
        std::string name() const override { return "CSP"; }
        compat::Capability probeImpl(const compat::Request&) const override { return {compat::Support::Unknown, "resolved on dispatch"}; }
        compat::Response dispatch(const compat::Request&, const compat::Context&) const override {
          return compat::Response::fail(m_kind, m_kind == compat::ErrorKind::Unsupported ? "CSP COM class unavailable on host" : "CSP RPC call failed",
                                        compat::Effect::None);
        }

       private:
        compat::ErrorKind m_kind;
      };
      class AbsentNative final : public compat::Backend {
       public:
        std::string name() const override { return "Native"; }
        compat::Capability probeImpl(const compat::Request&) const override { return {compat::Support::Unsupported, "uwfcfgmgmt absent"}; }
        compat::Response dispatch(const compat::Request&, const compat::Context&) const override {
          return compat::Response::fail(compat::ErrorKind::Unsupported, "uwfcfgmgmt absent");
        }
      };
      Fake::State initial;
      initial.current.filterEnabled = true;
      initial.current.volumes.emplace(cVolumeId, volume(cVolumeId, "C:", true));
      initial.next = initial.current;
      // Primary stands in for a core-inventory-capable backend that does not
      // expose optional overlay policy or maintenance properties.
      const auto primary = std::make_shared<Fake>(initial);
      const compat::Capability unsupported{compat::Support::Unsupported, "optional policy field unsupported"};
      primary->setCapability(compat::GetNumber{compat::NumberProperty::OverlayFlags, Session::Current}, unsupported);
      primary->setCapability(compat::GetNumber{compat::NumberProperty::OverlayFlags, Session::Next}, unsupported);
      primary->setCapability(compat::GetNumber{compat::NumberProperty::ResetPersistentState}, unsupported);
      primary->setCapability(compat::GetBoolean{compat::BooleanProperty::OverlayCommit}, unsupported);
      {
        auto router = std::make_shared<compat::FallbackUwf>(std::vector<std::shared_ptr<compat::Backend>>{
            primary, std::make_shared<UnknownActivationFailCsp>(compat::ErrorKind::Unsupported), std::make_shared<AbsentNative>()});
        app::PrecheckedUwf system(std::move(router));
        const auto refreshed = system.refreshState();
        QVERIFY2(refreshed.succeeded(), refreshed.failure ? refreshed.failure->message.c_str() : "");
        QVERIFY(!system.state().refreshFailure.has_value());
        QVERIFY(system.state().current.overlayFlags.isUnsupported());
        QVERIFY(system.state().next.overlayFlags.isUnsupported());
        QVERIFY(system.state().runtime.resetState.isUnsupported());
        const auto policy = app::publishedOverlayPolicy(system.state());
        QVERIFY(policy.current.flags.isUnsupported());
        QVERIFY(policy.next.flags.isUnsupported());
        QVERIFY(policy.resetPersistentState.isUnsupported());
      }
      {
        // When OverlayCommit also hits a transient CSP RPC failure while the
        // filter is active, refresh fails instead of misclassifying it as unsupported.
        auto router = std::make_shared<compat::FallbackUwf>(std::vector<std::shared_ptr<compat::Backend>>{
            primary, std::make_shared<UnknownActivationFailCsp>(compat::ErrorKind::Unavailable), std::make_shared<AbsentNative>()});
        app::PrecheckedUwf system(std::move(router));
        const auto refreshed = system.refreshState();
        QVERIFY(!refreshed.succeeded());
        QVERIFY(system.state().refreshFailure.has_value());
      }
      {
        // For optional policy fields (OverlayFlags, ResetPersistentState), a
        // transient CSP RPC failure publishes PolicyObservationStatus::Failed
        // instead of borrowing the primary backend's Unsupported classification.
        const auto policyPrimary = std::make_shared<Fake>(initial);
        policyPrimary->setCapability(compat::GetNumber{compat::NumberProperty::OverlayFlags, Session::Current}, unsupported);
        policyPrimary->setCapability(compat::GetNumber{compat::NumberProperty::OverlayFlags, Session::Next}, unsupported);
        policyPrimary->setCapability(compat::GetNumber{compat::NumberProperty::ResetPersistentState}, unsupported);
        auto router = std::make_shared<compat::FallbackUwf>(std::vector<std::shared_ptr<compat::Backend>>{
            policyPrimary, std::make_shared<UnknownActivationFailCsp>(compat::ErrorKind::Unavailable), std::make_shared<AbsentNative>()});
        app::PrecheckedUwf system(std::move(router));
        const auto refreshed = system.refreshState();
        QVERIFY2(refreshed.succeeded(), refreshed.failure ? refreshed.failure->message.c_str() : "");
        QVERIFY(!system.state().refreshFailure.has_value());
        QVERIFY(system.state().current.overlayFlags.isFailed());
        QVERIFY(system.state().next.overlayFlags.isFailed());
        QVERIFY(system.state().runtime.resetState.isFailed());
        const auto policy = app::publishedOverlayPolicy(system.state());
        QVERIFY(policy.current.flags.isFailed());
        QVERIFY(policy.next.flags.isFailed());
        QVERIFY(policy.resetPersistentState.isFailed());
      }
    }
  }
  void fakeBackendCanDisableTraceAndCopiesLargeCommitsIncrementally() {
    Fake::State initial;
    initial.current.filterEnabled = true;
    initial.current.volumes.emplace(cVolumeId, volume(cVolumeId, "C:", true));
    initial.next = initial.current;
    Fake backend(std::move(initial));
    backend.setTraceEnabled(false);
    QVERIFY(!backend.traceEnabled());
    std::string payload(150000, '\0');
    for (std::size_t i = 0; i < payload.size(); ++i) payload[i] = static_cast<char>('A' + (i % 26));
    backend.seedFile(cVolumeId, "\\large.bin", payload, Fake::Storage::Overlay);
    const auto committed = backend.execute(compat::CommitFile{cVolumeId, "\\large.bin"});
    QVERIFY2(committed.succeeded(), committed.failure ? committed.failure->message.c_str() : "");
    QCOMPARE(backend.readFile(cVolumeId, "\\large.bin", Fake::Storage::Durable), std::optional{payload});
    QVERIFY(backend.trace().empty());
    QVERIFY(backend.primitiveRequests().empty());
    QVERIFY(backend.stages().empty());
  }
  void commitRuntimeRefreshReadsMinimalFactSubset() {
    Fake::State initial;
    initial.current.filterEnabled = true;
    initial.current.overlayType = static_cast<std::uint32_t>(core::OverlayType::RAM);
    initial.current.overlayFlags = compat::flags::readOnlyMedia;
    initial.current.volumes.emplace(cVolumeId, volume(cVolumeId, "C:", true, false, {"\\Excluded"}));
    initial.current.registryExclusions = {"HKEY_LOCAL_MACHINE\\SOFTWARE\\Test"};
    initial.next = initial.current;
    initial.runtime.host.systemVolumeId = cVolumeId;
    initial.runtime.horm.romDisposition = compat::disposition::fullCommit;
    const auto backend = std::make_shared<Fake>(initial);
    const auto system = simulation::makeSimulatedUwf(backend);
    backend->clearTrace();

    const auto refreshed = system->refreshState(compat::Context{{}, nullptr, compat::RefreshScope::CommitRuntime});
    QVERIFY2(refreshed.succeeded(), refreshed.failure ? refreshed.failure->message.c_str() : "");
    const auto facts = system->state();
    // Minimal CommitRuntime facts required by FileStagingCommitter + AutomaticCommitPolicy are populated.
    QCOMPARE(facts.current.filterEnabled, std::optional<bool>{true});
    QCOMPARE(facts.next.filterEnabled, std::optional<bool>{true});
    QCOMPARE(facts.current.overlayType, std::optional<std::uint32_t>{0u});
    QCOMPARE(facts.current.overlayFlags.completeValue(), std::optional<std::uint32_t>{compat::flags::readOnlyMedia});
    QVERIFY(static_cast<bool>(facts.current.volumes));
    QCOMPARE(facts.current.volumes.find(cVolumeId)->fileExclusions, std::optional<std::vector<std::string>>{std::vector<std::string>{"\\Excluded"}});
    QCOMPARE(facts.runtime.horm, std::optional<bool>{false});
    QCOMPARE(facts.administrator, std::optional<bool>{true});
    QCOMPARE(facts.systemVolumeId, std::optional<std::string>{cVolumeId});
    QCOMPARE(facts.runtime.romDisposition.valueBits, compat::disposition::fullCommit);

    // Non-CommitRuntime facts (servicing, thresholds, swapfile, registry exclusions, protectScope) are skipped.
    QVERIFY(!facts.current.servicingEnabled.has_value());
    QVERIFY(!facts.runtime.warningThreshold.has_value());
    QVERIFY(!facts.runtime.criticalThreshold.has_value());
    QVERIFY(!facts.current.registryExclusions.has_value());
    QVERIFY(!facts.next.registryExclusions.has_value());
    QVERIFY(std::holds_alternative<std::monostate>(facts.runtime.protectScope));
    for (const auto& entry : backend->trace()) {
      QVERIFY(!std::holds_alternative<compat::GetRegistryExclusions>(entry.request));
      QVERIFY(!std::holds_alternative<compat::GetSwapfileSize>(entry.request));
      if (const auto* number = std::get_if<compat::GetNumber>(&entry.request)) {
        QVERIFY(number->property != compat::NumberProperty::WarningThreshold);
        QVERIFY(number->property != compat::NumberProperty::CriticalThreshold);
        QVERIFY(number->property != compat::NumberProperty::MaximumOverlaySize);
      }
    }
  }
  void publishedOverlayPolicyPreservesUnsupportedAndFailedIssuesAcrossWrites() {
    // WMI-only baseline: Next OverlayFlags is Unsupported, Current filter is off.
    compat::UwfStateFacts unsupported;
    unsupported.current.filterEnabled = false;
    unsupported.next.filterEnabled = false;
    unsupported.next.overlayType = static_cast<std::uint32_t>(core::OverlayType::Disk);
    unsupported.next.overlayFlags = compat::ObservedBitFacts::unsupported();
    unsupported.runtime.controlDevicePresent = false;
    QVERIFY(app::publishedOverlayPolicy(unsupported).next.flags.isUnsupported());

    // Recording SetNumber(OverlayType) and offline Disk FilterEnabled must not
    // fabricate partial knownMask bits that hide Unsupported as PolicyUnobserved.
    QCOMPARE(app::recordUwfState(unsupported, compat::SetNumber{compat::NumberProperty::OverlayType, static_cast<std::uint32_t>(core::OverlayType::RAM)},
                                 compat::Response::success(std::monostate{}, compat::Effect::Confirmed)),
             app::UwfStateUpdate::Complete);
    QVERIFY(unsupported.next.overlayFlags.isUnsupported());
    QVERIFY(app::publishedOverlayPolicy(unsupported).next.flags.isUnsupported());
    QCOMPARE(app::recordUwfState(unsupported, compat::SetNumber{compat::NumberProperty::OverlayType, static_cast<std::uint32_t>(core::OverlayType::Disk)},
                                 compat::Response::success(std::monostate{}, compat::Effect::Confirmed)),
             app::UwfStateUpdate::Complete);
    QCOMPARE(app::recordUwfState(unsupported, compat::SetBoolean{compat::BooleanProperty::FilterEnabled, true},
                                 compat::Response::success(std::monostate{}, compat::Effect::Confirmed)),
             app::UwfStateUpdate::Complete);
    QVERIFY(unsupported.next.overlayFlags.isUnsupported());
    QVERIFY(app::publishedOverlayPolicy(unsupported).next.flags.isUnsupported());

    // Failed Next OverlayFlags also retains its failure diagnostics and refuses
    // side-effect bit fabrication when offline Disk FilterEnabled succeeds.
    compat::UwfStateFacts failed = unsupported;
    failed.next.overlayFlags = compat::ObservedBitFacts::failed({compat::ErrorKind::Unavailable, compat::Effect::None, "rpc error", {}});
    QCOMPARE(app::recordUwfState(failed, compat::SetBoolean{compat::BooleanProperty::FilterEnabled, false},
                                 compat::Response::success(std::monostate{}, compat::Effect::Confirmed)),
             app::UwfStateUpdate::Complete);
    QVERIFY(failed.next.overlayFlags.isFailed());
    const auto publishedFailed = app::publishedOverlayPolicy(failed);
    QVERIFY(publishedFailed.next.flags.isFailed());
    QCOMPARE(publishedFailed.next.flags.failure()->message, std::string("rpc error"));

    // publishedUwfSnapshot preserves unobserved persistDomainSecretKey (CSP-only Next).
    compat::UwfStateFacts cspFacts;
    cspFacts.current.filterEnabled = false;
    cspFacts.current.overlayType = 0;
    cspFacts.current.maximumOverlaySize = 1024;
    cspFacts.current.volumes.emplace();
    cspFacts.current.registryExclusions.emplace();
    cspFacts.current.persistDomainSecretKey = true;
    cspFacts.next = cspFacts.current;
    cspFacts.next.persistDomainSecretKey.reset();
    cspFacts.runtime.warningThreshold = 512;
    cspFacts.runtime.criticalThreshold = 768;
    const auto snapshot = app::publishedUwfSnapshot(cspFacts, app::UwfCapability::Available, true, {});
    QCOMPARE(snapshot.current.persistDomainSecretKey, std::optional<bool>{true});
    QCOMPARE(snapshot.next.persistDomainSecretKey, std::optional<bool>{});
  }
  void confirmSessionVolumeRollsBackWhenFileExclusionsReadFails() {
    auto initial = uwf::simulation::FakeUwfBackend::State{};
    initial.current.filterEnabled = true;
    initial.current.volumes.emplace(cVolumeId, uwf::simulation::FakeUwfBackend::VolumeConfiguration{{cVolumeId, "C:", true, false, false}, {}, 0});
    initial.current.volumes.emplace(dVolumeId, uwf::simulation::FakeUwfBackend::VolumeConfiguration{{dVolumeId, "D:", true, false, false}, {}, 0});
    initial.next = initial.current;
    const auto backend = std::make_shared<uwf::simulation::FakeUwfBackend>(initial);
    const auto system = uwf::simulation::makeSimulatedUwf(backend);
    auto partial = system->state();
    partial.current.volumes.setInventory(compat::VolumeInventory{{{cVolumeId, "C:", true, false, false}}, false});
    system->updateState(std::move(partial));
    backend->inject({.request = compat::GetFileExclusions{dVolumeId, compat::Session::Current},
                     .operation = {},
                     .kind = compat::ErrorKind::Unavailable,
                     .message = "Exclusions read failed"});
    const auto confirmed = app::confirmSessionVolume(*system, dVolumeId, compat::Session::Current, false);
    QVERIFY(confirmed->current.volumes.find(dVolumeId) == nullptr);
    QCOMPARE(confirmed->current.volumes.presence(dVolumeId), std::nullopt);

    // Exception-safe rollback: if GetFileExclusions throws during confirmSessionVolume,
    // prior state must be restored rather than publishing a half-populated entry.
    class ThrowingExclusionsPort final : public compat::Uwf {
     public:
      explicit ThrowingExclusionsPort(std::shared_ptr<compat::Uwf> inner) : m_inner(std::move(inner)) {}
      compat::UwfStateSnapshot stateSnapshot() const override { return m_inner->stateSnapshot(); }
      compat::Response dispatch(const compat::Request& request, const compat::Context& context) const override {
        if (std::holds_alternative<compat::GetFileExclusions>(request)) throw std::runtime_error("unexpected exclusions exception");
        return m_inner->execute(request, context);
      }
      compat::Capability probeImpl(const compat::Request& request) const override { return m_inner->probe(request); }
      void updateState(compat::UwfStateFacts state) const override { m_inner->updateState(std::move(state)); }
      void synchronize(const std::function<void()>& work) const override { m_inner->synchronize(work); }
      compat::Response refreshState(const compat::Context& context) const override { return m_inner->refreshState(context); }

     private:
      std::shared_ptr<compat::Uwf> m_inner;
    };
    ThrowingExclusionsPort throwing(system);
    bool threw = false;
    try {
      (void)app::confirmSessionVolume(throwing, dVolumeId, compat::Session::Current, false);
    } catch (const std::runtime_error&) {
      threw = true;
    }
    QVERIFY(threw);
    QVERIFY(system->stateSnapshot()->current.volumes.find(dVolumeId) == nullptr);
    QCOMPARE(system->stateSnapshot()->current.volumes.presence(dVolumeId), std::nullopt);
  }
  void externalVolumeRegistrationConflictRecoveryKeepsPublishedSnapshotComplete() {
    auto initial = uwf::simulation::FakeUwfBackend::State{};
    initial.current.filterEnabled = false;
    initial.next.filterEnabled = false;
    initial.runtime.host.physicalVolumes[cVolumeId] = {true, true};
    initial.runtime.host.physicalVolumes[dVolumeId] = {true, true};
    initial.current.volumes.emplace(cVolumeId, uwf::simulation::FakeUwfBackend::VolumeConfiguration{{cVolumeId, "C:", true, false, false}, {}, 0});
    initial.next = initial.current;
    const auto backend = std::make_shared<uwf::simulation::FakeUwfBackend>(initial);
    const auto system = uwf::simulation::makeSimulatedUwf(backend);
    // Simulate an external tool registering D: with an existing exclusion after our last refresh.
    QVERIFY(backend->execute(compat::AddVolume{dVolumeId, "D:"}).succeeded());
    QVERIFY(backend->execute(compat::EditFileExclusion{dVolumeId, "\\External", compat::ExclusionAction::Add}).succeeded());

    const compat::Request protect = compat::SetVolume{dVolumeId, compat::VolumeProperty::Protected, true, "D:", true};
    const auto first = system->execute(protect);
    QVERIFY(first.failure.has_value());
    QCOMPARE(first.failure->kind, compat::ErrorKind::Conflict);
    // Snapshot projection immediately after conflict recovery must stay complete.
    const auto recovered = app::publishedUwfSnapshot(system->state(), app::UwfCapability::Available, true, {});
    const auto* dBefore = core::findVolumeConfiguration(recovered.next, std::string("Volume{") + dVolumeId + '}');
    QVERIFY(dBefore != nullptr);
    QVERIFY(!dBefore->isProtected);
    QCOMPARE(recovered.next.fileExclusions.at(dBefore->volumeName), (std::vector<std::string>{"\\External"}));

    // Retrying SetVolume succeeds and produces a complete snapshot without requiring a manual refresh.
    const auto retry = system->execute(protect);
    QVERIFY2(retry.succeeded(), retry.failure ? retry.failure->message.c_str() : "");
    const auto updated = app::publishedUwfSnapshot(system->state(), app::UwfCapability::Available, true, {});
    const auto* dAfter = core::findVolumeConfiguration(updated.next, std::string("Volume{") + dVolumeId + '}');
    QVERIFY(dAfter != nullptr);
    QVERIFY(dAfter->isProtected);
    QCOMPARE(updated.next.fileExclusions.at(dAfter->volumeName), (std::vector<std::string>{"\\External"}));
  }
  void partialRefreshPrunesUnpluggedUnregisteredVolumesAndStopsRequeryingThem() {
    class PartialVolumesBackend final : public compat::Backend {
     public:
      explicit PartialVolumesBackend(std::shared_ptr<Fake> inner) : m_inner(std::move(inner)) {}
      std::string name() const override { return "WMI"; }
      mutable std::vector<std::pair<std::string, Session>> queriedVolumes;
      compat::Capability probeImpl(const compat::Request& request) const override { return m_inner->probe(request); }
      compat::Response dispatch(const compat::Request& request, const compat::Context& context) const override {
        if (std::holds_alternative<compat::GetVolumes>(request)) {
          const auto full = m_inner->execute(request, context);
          if (!full.succeeded()) return full;
          compat::VolumeInventory partial;
          partial.complete = false;
          for (const auto& entry : std::get<compat::VolumeInventory>(full.value).volumes) {
            if (entry.id == cVolumeId) partial.volumes.push_back(entry);
          }
          return compat::Response::success(std::move(partial));
        }
        if (const auto* single = std::get_if<compat::GetVolume>(&request)) queriedVolumes.emplace_back(single->volume, single->session);
        return m_inner->execute(request, context);
      }

     private:
      std::shared_ptr<Fake> m_inner;
    };

    Fake::State initial;
    initial.current.filterEnabled = false;
    initial.current.volumes.emplace(cVolumeId, volume(cVolumeId, "C:", true));
    initial.current.volumes.emplace(dVolumeId, volume(dVolumeId, "D:", true));
    initial.next = initial.current;
    const auto fake = std::make_shared<Fake>(initial);
    const auto partial = std::make_shared<PartialVolumesBackend>(fake);
    auto router = std::make_shared<compat::FallbackUwf>(std::vector<std::shared_ptr<compat::Backend>>{partial});
    app::PrecheckedUwf system(std::move(router));

    const auto makePhysical = [](const std::string& drive, const std::string& id) {
      core::VolumeInfo info;
      info.driveLetter = drive;
      info.volumeName = compat::volumePath(id);
      return info;
    };
    const auto cPhysical = makePhysical("C:", cVolumeId);
    const auto dPhysical = makePhysical("D:", dVolumeId);
    const auto usbPhysical = makePhysical("E:", retiredVolumeId);
    const auto letterlessPhysical = makePhysical({}, configuredVolumeId);

    const auto first = app::refreshUwfStateWithPhysicalInventory(system, {cPhysical, dPhysical, usbPhysical, letterlessPhysical});
    QVERIFY2(first.succeeded(), first.failure ? first.failure->message.c_str() : "");
    const auto firstState = system.state();
    QVERIFY(firstState.targets.contains(retiredVolumeId));
    QVERIFY(firstState.targets.contains(dVolumeId));
    QVERIFY(firstState.targets.contains(configuredVolumeId));
    QCOMPARE(firstState.current.volumes.presence(retiredVolumeId), std::optional<bool>{false});
    QCOMPARE(firstState.next.volumes.presence(retiredVolumeId), std::optional<bool>{false});
    QVERIFY(firstState.current.volumes.find(dVolumeId) != nullptr);

    // Unplug the unregistered USB drive and the registered D: drive, keeping C:
    // and the unlettered physical volume mounted with complete identities.
    partial->queriedVolumes.clear();
    const auto second = app::refreshUwfStateWithPhysicalInventory(system, {cPhysical, letterlessPhysical});
    QVERIFY2(second.succeeded(), second.failure ? second.failure->message.c_str() : "");
    const auto secondState = system.state();
    QVERIFY(!secondState.targets.contains(retiredVolumeId));
    QVERIFY(std::ranges::none_of(partial->queriedVolumes, [](const auto& query) { return query.first == retiredVolumeId; }));
    // Offline registered volumes and mounted unlettered volumes must remain tracked.
    QVERIFY(secondState.targets.contains(dVolumeId));
    QCOMPARE(compat::resolvedPhysicalDriveLetter(secondState, dVolumeId), std::optional<std::string>{""});
    QVERIFY(secondState.current.volumes.find(dVolumeId) != nullptr);
    QVERIFY(secondState.targets.contains(configuredVolumeId));
    QVERIFY(std::ranges::any_of(partial->queriedVolumes, [](const auto& query) { return query.first == configuredVolumeId; }));
  }
  void onlineLetterlessVolumeRetainsEligibilityAfterPhysicalRefreshAndCanBeProtectedByGuid() {
    class PartialVolumesBackend final : public compat::Backend {
     public:
      explicit PartialVolumesBackend(std::shared_ptr<Fake> inner) : m_inner(std::move(inner)) {}
      std::string name() const override { return "WMI"; }
      mutable std::vector<std::pair<std::string, Session>> queriedVolumes;
      compat::Capability probeImpl(const compat::Request& request) const override { return m_inner->probe(request); }
      compat::Response dispatch(const compat::Request& request, const compat::Context& context) const override {
        if (std::holds_alternative<compat::GetVolumes>(request)) {
          const auto full = m_inner->execute(request, context);
          if (!full.succeeded()) return full;
          compat::VolumeInventory partial;
          partial.complete = false;
          for (const auto& entry : std::get<compat::VolumeInventory>(full.value).volumes) {
            if (entry.id == cVolumeId) partial.volumes.push_back(entry);
          }
          return compat::Response::success(std::move(partial));
        }
        if (const auto* single = std::get_if<compat::GetVolume>(&request)) queriedVolumes.emplace_back(single->volume, single->session);
        return m_inner->execute(request, context);
      }

     private:
      std::shared_ptr<Fake> m_inner;
    };

    Fake::State initial;
    initial.current.filterEnabled = false;
    initial.next.filterEnabled = false;
    initial.current.volumes.emplace(cVolumeId, volume(cVolumeId, "C:", true));
    initial.next = initial.current;
    initial.runtime.host.physicalVolumes[cVolumeId] = {true, true};
    initial.runtime.host.physicalVolumes[mountedVolumeId] = {true, true};  // Online folder-mounted NTFS data volume (no drive letter)
    initial.runtime.host.physicalVolumes[healthyVolumeId] = {true, true};  // Second online folder-mounted volume, never registered
    const auto fake = std::make_shared<Fake>(initial);
    const auto partial = std::make_shared<PartialVolumesBackend>(fake);
    bool usbPluggedIn = true;
    auto router = std::make_shared<compat::FallbackUwf>(std::vector<std::shared_ptr<compat::Backend>>{partial});
    app::PrecheckedUwf system(
        std::move(router), nullptr,
        [&](const compat::UwfTransport& transport, compat::UwfStateFacts& state, const compat::Context& context) {
          return app::readUwfState(transport, state, context, [&](const app::ReadUwfEnvironment& observe) {
            compat::UwfStateEnvironment env;
            env.isAdministrator = [] { return true; };
            env.systemVolumeId = [] { return std::optional<std::string>{cVolumeId}; };
            env.volumeProtectionInventory = [&](bool, const compat::Context&) {
              compat::VolumeProtectionInventory inventory;
              inventory.recordAdmission(cVolumeId, compat::VolumeAdmission{true, true}, false);
              inventory.recordAdmission(mountedVolumeId, compat::VolumeAdmission{true, true}, false);
              inventory.recordAdmission(healthyVolumeId, compat::VolumeAdmission{true, true}, false);
              if (usbPluggedIn) inventory.recordAdmission(retiredVolumeId, compat::VolumeAdmission{false, false}, false);
              return inventory;
            };
            observe(env);
          });
        });

    const auto makePhysical = [](const std::string& drive, const std::string& id) {
      core::VolumeInfo info;
      info.driveLetter = drive;
      info.volumeName = compat::volumePath(id);
      return info;
    };
    const auto cPhysical = makePhysical("C:", cVolumeId);
    const auto usbPhysical = makePhysical("E:", retiredVolumeId);

    // Logical-drive inventory only contains drive-lettered volumes (C: and E:),
    // never folder-mounted/letterless volumes.
    const auto first = app::refreshUwfStateWithPhysicalInventory(system, {cPhysical, usbPhysical});
    QVERIFY2(first.succeeded(), first.failure ? first.failure->message.c_str() : "");
    const auto stateAfterFirst = system.state();
    QVERIFY(stateAfterFirst.targets.contains(mountedVolumeId));
    QCOMPARE(stateAfterFirst.targets.at(mountedVolumeId).volumeEligibility, (std::optional<compat::VolumeAdmission>{compat::VolumeAdmission{true, true}}));
    QCOMPARE(compat::resolvedPhysicalDriveLetter(stateAfterFirst, mountedVolumeId), std::optional<std::string>{""});
    QVERIFY(stateAfterFirst.targets.contains(healthyVolumeId));
    QCOMPARE(stateAfterFirst.targets.at(healthyVolumeId).volumeEligibility, (std::optional<compat::VolumeAdmission>{compat::VolumeAdmission{true, true}}));

    // Protecting the online folder-mounted volume by GUID for the first time must succeed.
    const auto protect = system.execute(compat::SetVolume{mountedVolumeId, compat::VolumeProperty::Protected, true, "", true});
    QVERIFY2(protect.succeeded(), protect.failure ? protect.failure->message.c_str() : "");
    QVERIFY(fake->snapshot().next.volumes.at(mountedVolumeId).volume.protectedVolume);

    // After unplugging the removable USB drive (which had volumeEligibility from
    // refresh 1), refresh 2 must prune it before partial-inventory reconciliation
    // (zero GetVolume queries) while keeping the unregistered online folder-mounted volume.
    usbPluggedIn = false;
    partial->queriedVolumes.clear();
    const auto second = app::refreshUwfStateWithPhysicalInventory(system, {cPhysical});
    QVERIFY2(second.succeeded(), second.failure ? second.failure->message.c_str() : "");
    const auto stateAfterSecond = system.state();
    QVERIFY(!stateAfterSecond.targets.contains(retiredVolumeId));
    QVERIFY(std::ranges::none_of(partial->queriedVolumes, [](const auto& query) { return query.first == retiredVolumeId; }));
    QVERIFY(stateAfterSecond.targets.contains(healthyVolumeId));
    QCOMPARE(stateAfterSecond.targets.at(healthyVolumeId).volumeEligibility, (std::optional<compat::VolumeAdmission>{compat::VolumeAdmission{true, true}}));
  }
};
}  // namespace
QTEST_APPLESS_MAIN(UwfReadStateTests)
#include "UwfReadStateTests.moc"
