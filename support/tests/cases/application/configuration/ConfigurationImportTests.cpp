// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QSignalSpy>
#include <QTest>
#include <algorithm>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

#include "application/configuration/commands/UwfmgrCommandCodec.h"
#include "application/configuration/contracts/ConfigurationPlan.h"
#include "application/configuration/editing/ConfigurationEditSession.h"
#include "application/configuration/editing/GlobalConfigurationEditor.h"
#include "application/configuration/planning/ConfigurationScript.h"
#include "application/configuration/volumes/VolumeConfigurationEditor.h"
#include "domain/uwf/policies/UwfConstraints.h"

namespace {
using namespace uwf;

QList<app::UwfmgrCommand> commands(const std::string& text) {
  const auto parsed = app::parseUwfmgrText(text);
  return {parsed.begin(), parsed.end()};
}

std::string protectionCommand(const bool enabled, const std::string& identity) {
  app::UwfmgrCommand command;
  command.kind = enabled ? app::UwfmgrKind::VolumeProtect : app::UwfmgrKind::VolumeUnprotect;
  command.args = {compat::volumePath(identity)};
  return app::renderUwfmgrCommand(command);
}

app::DriveResolver noDriveResolution() {
  return [](const std::string&) -> std::string { throw std::logic_error("unexpected drive resolution"); };
}

core::SessionSnapshot baseline(uint32_t warning = 1000, uint32_t critical = 3000) {
  core::SessionSnapshot state;
  state.overlay = {.type = core::OverlayType::Disk, .maximumSizeMb = 8192, .warningThresholdMb = warning, .criticalThresholdMb = critical};
  return state;
}

struct OverlayImportFixture {
  core::UwfSnapshot snapshot;
  app::OverlayPolicySnapshot policy;
  app::ConfigurationEditSession session{16384};

  OverlayImportFixture(const core::OverlayType type, const uint32_t flags, const bool currentFilter = false) {
    snapshot.uwfAvailable = snapshot.elevated = true;
    snapshot.current = snapshot.next = baseline();
    snapshot.current.overlay.type = snapshot.next.overlay.type = type;
    snapshot.current.filter.enabled = currentFilter;
    snapshot.runtime.hormEnabled = false;
    snapshot.runtime.currentOverlayFlags = uwf::core::ObservedOverlayFlags::observed(flags);
    snapshot.runtime.systemVolumeProtected = false;
    snapshot.runtime.romDisposition = 0;
    snapshot.runtime.fullCommit = false;
    policy.transportAvailable = true;
    policy.current.filterEnabled.setValue(currentFilter);
    policy.current.overlayType.setValue(static_cast<std::int64_t>(type));
    policy.next.overlayType.setValue(static_cast<std::int64_t>(type));
    policy.current.flags.setValue(app::OverlayFlags{flags});
    policy.next.flags.setValue(app::OverlayFlags{flags});
    policy.resetPersistentState.setValue(0);
    session.resetSnapshot(snapshot, policy);
  }
};

struct MaintenanceImportFixture {
  static constexpr const char* storageId = "66666666-7777-8888-9999-aaaaaaaaaaaa";
  core::UwfSnapshot snapshot;
  app::OverlayPolicySnapshot policy;
  app::OverlayMaintenanceSnapshot observed;
  app::ConfigurationEditSession session{16384, QStringLiteral("C:")};
  explicit MaintenanceImportFixture(const int operation) {
    const bool activeHorm = operation == 0;
    const bool filter = operation != 3;
    const std::uint32_t flags = filter ? app::OverlayFlags::ReadOnlyMedia : 0u;
    snapshot.uwfAvailable = snapshot.elevated = true;
    snapshot.current = snapshot.next = baseline();
    snapshot.current.filter.enabled = snapshot.next.filter.enabled = filter;
    snapshot.current.overlay.type = snapshot.next.overlay.type = core::OverlayType::RAM;
    snapshot.runtime.hormEnabled = activeHorm;
    snapshot.runtime.currentOverlayFlags = uwf::core::ObservedOverlayFlags::observed(flags);
    snapshot.runtime.systemVolumeProtected = true;
    snapshot.runtime.romDisposition = activeHorm ? 2u : 0u;
    snapshot.runtime.fullCommit = false;
    policy.transportAvailable = true;
    policy.current.filterEnabled.setValue(filter);
    policy.next.filterEnabled.setValue(filter);
    policy.current.overlayType.setValue(0);
    policy.next.overlayType.setValue(0);
    policy.current.flags.setValue(app::OverlayFlags{flags});
    policy.next.flags.setValue(app::OverlayFlags{flags});
    policy.resetPersistentState.setValue(0);
    observed.policy.current.filterEnabled.setValue(filter);
    observed.systemVolumeProtected = true;
    observed.runtime.hormEnabled = activeHorm;
    observed.runtime.fullCommit = false;
    observed.policy.next.overlayType.setValue(0);
    observed.policy.current.overlayType.setValue(0);
    observed.policy.next.flags.setValue(app::OverlayFlags{flags});
    observed.policy.current.flags.setValue(app::OverlayFlags{flags});
    observed.storage.maximumOverlaySize = snapshot.next.overlay.maximumSizeMb;
    observed.runtime.romDisposition = activeHorm ? 2u : 0u;
    observed.horm.hibernationAvailable = observed.horm.allVolumesProtected = true;
    observed.storage.volumes = std::vector<app::OverlaySwapVolume>{{QString::fromLatin1(storageId), QStringLiteral("D:"), {}, 16ULL << 30, true, 0, 0}};
    observed.capabilities.horm.support = observed.capabilities.fullCommit.support = observed.capabilities.swap.support = app::OverlayMaintenanceSupport::Supported;
    session.resetSnapshot(snapshot, policy);
    session.maintenanceEditor()->setInteractionContext(true, false);
    session.maintenanceEditor()->reconcileAppliedDraft({}, observed);
  }
  app::ConfigurationPlan plan(const int operation) const {
    app::ConfigurationPlan result;
    result.snapshot = snapshot;
    result.policySnapshot = policy;
    result.setOverlayObservations(result.policySnapshot, observed);
    if (operation < 2)
      result.maintenance.hormEnabled = operation == 1;
    else if (operation == 2)
      result.maintenance.fullCommit = true;
    else
      result.maintenance.storageVolume = QString::fromLatin1(storageId);
    return result;
  }
};

std::shared_ptr<app::VolumeConfigurationEditor> registeredVolume(app::ConfigurationEditSession& session, bool protectedVolume = false) {
  const core::VolumeInfo info{"Z:", "Volume{11111111-1111-1111-1111-111111111111}", "NTFS", "Data", 0, 0, core::VolumeSupport::Supported};
  auto editor = session.editVolume(info, false);
  core::UwfSnapshot snapshot;
  snapshot.uwfAvailable = snapshot.elevated = true;
  snapshot.current.volumes = {{info.volumeName, info.driveLetter, protectedVolume, core::VolumeBinding::VolumeId, info.driveLetter}};
  snapshot.next = snapshot.current;
  editor->applySnapshot(snapshot);
  return editor;
}

class ConfigurationImportTests final : public QObject {
  Q_OBJECT

 private slots:
  void largeExclusionBatchKeepsCommandOrderAndStoredAliases() {
    constexpr int count = 1000;
    const std::string identity = "Volume{11111111-2222-3333-4444-555555555555}";
    app::ConfigurationEditSession session(16384, QStringLiteral("C:"));
    const auto volume = session.editVolume({"C:", identity, "NTFS", "Data", 1000, 500, core::VolumeSupport::Supported}, false);
    core::UwfSnapshot snapshot;
    snapshot.uwfAvailable = snapshot.elevated = true;
    snapshot.current = snapshot.next = baseline();
    snapshot.current.volumes.push_back({identity, "C:", true, core::VolumeBinding::DriveLetter, std::string{"C:"}});
    snapshot.next.volumes = snapshot.current.volumes;
    snapshot.runtime.hormEnabled = false;
    snapshot.runtime.currentOverlayFlags = uwf::core::ObservedOverlayFlags::observed(0);
    for (int index = 0; index < count; ++index) snapshot.next.fileExclusions[identity].push_back("\\Data\\saved-" + std::to_string(index) + ".bin");
    session.resetSnapshot(snapshot);
    volume->fileConflicts().setStagedEntries({{app::FileStagingKind::File, QStringLiteral("C:\\Blocked\\state.bin")}});
    std::string text;
    for (int index = 0; index < count; ++index) text += "uwfmgr file add-exclusion C:\\Data\\new-" + std::to_string(index) + ".bin\n";
    const auto alias = compat::volumePath(identity);
    text += "uwfmgr file remove-exclusion C:\\Data\\new-0.bin\nuwfmgr file add-exclusion " + alias +
            "Data\\new-0.bin\nuwfmgr file add-exclusion c:\\data\\NEW-0.bin\nuwfmgr file remove-exclusion " + alias +
            "Data\\saved-0.bin\nuwfmgr file add-exclusion C:\\Data\\saved-0.bin\nuwfmgr file add-exclusion C:\\Blocked\n";
    const auto input = commands(text);
    QSignalSpy states(volume->files().get(), &app::ExclusionEditor::stateChanged);
    QSignalSpy pending(volume->files().get(), &app::ExclusionEditor::pendingChanged);
    QList<app::ImportResult> report;
    QBENCHMARK_ONCE { report = session.importCommands(input); }
    QCOMPARE(report.size(), count + 6);
    for (int index = 0; index < count + 6; ++index) {
      const auto expected = index == count + 2   ? app::ImportResult::Status::Duplicate
                            : index == count + 5 ? app::ImportResult::Status::Failed
                                                 : app::ImportResult::Status::Success;
      QCOMPARE(report[index].status, expected);
    }
    QCOMPARE(volume->files()->pendingAdded().size(), count);
    QVERIFY(volume->files()->pendingRemoved().isEmpty());
    QCOMPARE(volume->files()->draft().next().size(), count);
    QCOMPARE(volume->files()->effectiveFileExclusions().size(), 2 * count);
    QCOMPARE(states.size(), 1);
    QCOMPARE(pending.size(), 1);
  }
  void exportedMaintenanceCommandsRoundTripIntoDraftsWithoutExecution_data() {
    QTest::addColumn<int>("operation");
    QTest::newRow("disable-HORM-while-active") << 0;
    QTest::newRow("enable-HORM") << 1;
    QTest::newRow("explicit-FullCommit") << 2;
    QTest::newRow("native-storage-configuration") << 3;
  }
  void exportedMaintenanceCommandsRoundTripIntoDraftsWithoutExecution() {
    QFETCH(int, operation);
    MaintenanceImportFixture fixture(operation);
    const auto requested = fixture.plan(operation);
    const auto script = app::configurationChangeScript(requested);
    QVERIFY(script.exportSupported);
    QCOMPARE(script.commands.size(), std::size_t{1});
    auto decoded = app::parseUwfmgrText(app::renderConfigurationScript(script));
    for (const auto& command : decoded) QVERIFY(command.parseError == app::ParseError::None || command.parseError == app::ParseError::Comment);
    std::erase_if(decoded, [](const auto& command) { return command.parseError == app::ParseError::Comment; });
    QCOMPARE(decoded.size(), std::size_t{1});
    const QList<app::UwfmgrCommand> input(decoded.begin(), decoded.end());
    const auto imported = fixture.session.importCommands(input);
    QCOMPARE(imported.size(), 1);
    QCOMPARE(imported.front().status, app::ImportResult::Status::Success);
    const auto pending = fixture.session.pendingConfiguration();
    QCOMPARE(pending.maintenance, requested.maintenance);
    QVERIFY(pending.settings.empty());
    QVERIFY(pending.overlayPolicy.empty());
    const auto duplicate = fixture.session.importCommands(input);
    QCOMPARE(duplicate.front().status, app::ImportResult::Status::Duplicate);
    QCOMPARE(fixture.session.pendingConfiguration().maintenance, requested.maintenance);
    // Import only stages intent; it cannot acknowledge a runtime transition.
    QCOMPARE(fixture.session.maintenanceEditor()->snapshot().runtime.hormEnabled, fixture.observed.runtime.hormEnabled);
    QCOMPARE(fixture.session.maintenanceEditor()->snapshot().runtime.fullCommit, std::optional{false});
    QCOMPARE(fixture.session.maintenanceEditor()->snapshot().storage.volumes->front().nextMarker, std::optional<std::uint32_t>{0});
  }
  void maintenanceImportHonorsTheExternalSessionWriteGate_data() { exportedMaintenanceCommandsRoundTripIntoDraftsWithoutExecution_data(); }
  void maintenanceImportHonorsTheExternalSessionWriteGate() {
    QFETCH(int, operation);
    MaintenanceImportFixture fixture(operation);
    const auto script = app::configurationChangeScript(fixture.plan(operation));
    const auto input = commands(app::renderUwfmgrCommand(script.commands.front()));
    fixture.session.setEditingAllowed(false);
    const auto denied = fixture.session.importCommands(input);
    QCOMPARE(denied.front().status, app::ImportResult::Status::Failed);
    QVERIFY(fixture.session.pendingConfiguration().empty());
    fixture.session.setEditingAllowed(true);
    QCOMPARE(fixture.session.importCommands(input).constFirst().status, app::ImportResult::Status::Success);
  }
  void activeHormOnlyAdmitsItsOwnDisableIntentAndKeepsOtherCommandsRestricted() {
    MaintenanceImportFixture fixture(0);
    const auto input = commands(
        "uwfmgr filter disable-HORM\nuwfmgr filter disable\nuwfmgr overlay set-warningthreshold 1500\n"
        "uwfmgr registry add-exclusion HKEY_LOCAL_MACHINE\\SOFTWARE\\ShouldStayReadOnly\nuwfmgr overlay commit");
    const auto report = fixture.session.importCommands(input);
    QCOMPARE(report.size(), 5);
    QCOMPARE(report.front().status, app::ImportResult::Status::Success);
    for (qsizetype index = 1; index < report.size(); ++index) QCOMPARE(report[index].status, app::ImportResult::Status::Failed);
    const auto pending = fixture.session.pendingConfiguration();
    QCOMPARE(pending.maintenance.hormEnabled, std::optional{false});
    QVERIFY(!pending.maintenance.fullCommit);
    QVERIFY(pending.settings.empty());
    QVERIFY(pending.overlayPolicy.empty());
    QCOMPARE(fixture.session.maintenanceEditor()->snapshot().runtime.hormEnabled, std::optional{true});
  }
  void nativeMaintenanceImportDoesNotBroadenUnsupportedCliScopes() {
    MaintenanceImportFixture fixture(3);
    const auto report =
        fixture.session.importCommands(commands("uwfmgr volume unprotect all\nuwfmgr overlay commit-all\n"
                                                "uwfmgr filter disable-HORM extra\nuwfmgr overlay commit C:"));
    QCOMPARE(report.size(), 4);
    QCOMPARE(report[0].status, app::ImportResult::Status::Unsupported);
    QCOMPARE(report[1].status, app::ImportResult::Status::Unsupported);
    QCOMPARE(report[2].status, app::ImportResult::Status::Failed);
    QCOMPARE(report[3].status, app::ImportResult::Status::Failed);
    QVERIFY(fixture.session.pendingConfiguration().empty());
  }
  void matchingHormIsANoOpButObservedFullCommitCannotBeTriggeredAgain() {
    MaintenanceImportFixture active(0);
    const auto unchanged = active.session.importCommands(commands("uwfmgr filter enable-HORM"));
    QCOMPARE(unchanged.front().status, app::ImportResult::Status::Duplicate);
    QVERIFY(active.session.pendingConfiguration().empty());
    MaintenanceImportFixture committed(2);
    committed.observed.runtime.fullCommit = true;
    committed.observed.runtime.romDisposition = 4;
    committed.session.maintenanceEditor()->reconcileAppliedDraft({}, committed.observed);
    const auto repeated = committed.session.importCommands(commands("uwfmgr overlay commit"));
    QCOMPARE(repeated.front().status, app::ImportResult::Status::Failed);
    QVERIFY(committed.session.pendingConfiguration().empty());
  }
  void overlayStorageAdmissionIsSharedByEditingImportAndPlanning() {
    app::ConfigurationEditSession session(16384);
    core::UwfSnapshot snapshot;
    snapshot.uwfAvailable = snapshot.elevated = true;
    snapshot.current = baseline();
    snapshot.current.filter.enabled = true;
    snapshot.next = snapshot.current;
    snapshot.runtime.hormEnabled = false;
    snapshot.runtime.currentOverlayFlags = uwf::core::ObservedOverlayFlags::observed(0);
    snapshot.runtime.systemVolumeProtected = false;
    snapshot.runtime.romDisposition = 0;
    snapshot.runtime.fullCommit = false;
    session.resetSnapshot(snapshot);
    const auto editor = session.globalEditor();
    QVERIFY(editor->editingAllowed());
    QVERIFY(!editor->overlayStorageEditingAllowed());
    QVERIFY(!editor->overlayStorageRestriction().isEmpty());
    editor->editOverlayType(core::OverlayType::RAM);
    editor->editMaximumSize(16384);
    QVERIFY(editor->pendingOverlay().empty());
    QCOMPARE(editor->importOverlayType(core::OverlayType::Disk).outcome, app::GlobalEditOutcome::Unchanged);
    QCOMPARE(editor->importOverlayMaxMb(8192).outcome, app::GlobalEditOutcome::Unchanged);
    QCOMPARE(editor->importOverlayType(core::OverlayType::RAM).outcome, app::GlobalEditOutcome::Rejected);
    QCOMPARE(editor->importOverlayMaxMb(16384).outcome, app::GlobalEditOutcome::Rejected);
    const auto report =
        session.importCommands(commands("uwfmgr overlay set-size 16384 && uwfmgr filter disable\n"
                                        "uwfmgr overlay set-type RAM\nuwfmgr overlay set-size 8192\n"
                                        "uwfmgr overlay set-warningthreshold 500\nuwfmgr overlay set-criticalthreshold 2500\nuwfmgr filter disable"));
    QCOMPARE(report.size(), 7);
    for (int index : {0, 1, 2}) QCOMPARE(report[index].status, app::ImportResult::Status::Failed);
    QCOMPARE(report[0].detail, editor->overlayStorageRestriction());
    QCOMPARE(report[3].status, app::ImportResult::Status::Duplicate);
    for (int index : {4, 5, 6}) QCOMPARE(report[index].status, app::ImportResult::Status::Success);
    QVERIFY(!editor->overlayStorageEditingAllowed());  // Next disable does not change Current admission.
    const auto changes = session.pendingConfiguration();
    QVERIFY(!changes.settings.setOverlay.type);
    QVERIFY(!changes.settings.setOverlay.maximumSizeMb);
    QCOMPARE(changes.settings.setOverlay.warningThresholdMb, std::optional<uint32_t>{500});
    app::OverlayPolicySnapshot policy;
    policy.transportAvailable = true;
    const auto plan = app::planApplicationConfiguration({changes, snapshot, policy});
    QVERIFY(!app::configurationChangeScript(plan).commands.empty());
    QVERIFY(!app::configurationTargetScript(plan).commands.empty());
    snapshot.current.filter.enabled = false;
    snapshot.next.filter.enabled = false;
    session.resetSnapshot(snapshot);
    QVERIFY(editor->overlayStorageEditingAllowed());
    QVERIFY(editor->overlayStorageRestriction().isEmpty());
    QCOMPARE(editor->importOverlayType(core::OverlayType::RAM).outcome, app::GlobalEditOutcome::Applied);
    QCOMPARE(editor->importOverlayMaxMb(4096).outcome, app::GlobalEditOutcome::Applied);
    session.setEditingAllowed(false);
    QVERIFY(!editor->overlayStorageEditingAllowed());
    QCOMPARE(editor->importOverlayMaxMb(8192).outcome, app::GlobalEditOutcome::Rejected);
  }
  void zeroCapacityImportFailsWithoutNormalizingObservedStateOrUnlockingDependents() {
    app::ConfigurationEditSession session;
    auto& editor = *session.globalEditor();
    auto state = baseline();
    state.overlay.type = core::OverlayType::RAM;
    state.overlay.maximumSizeMb = 0;  // Preserve an abnormal raw observation.
    editor.reset(state);
    const auto report = session.importCommands(commands("uwfmgr overlay set-size 0 && uwfmgr filter enable\n"
                                                          "uwfmgr overlay set-warningthreshold 0\nuwfmgr overlay set-criticalthreshold 0"));
    QCOMPARE(report.size(), 4);
    QCOMPARE(report.at(0).status, app::ImportResult::Status::Failed);
    QCOMPARE(report.at(1).status, app::ImportResult::Status::Failed);
    QVERIFY(!editor.draft().filterEnabled);
    QCOMPARE(editor.draft().overlay.maximumSizeMb, uint32_t{0});
    QVERIFY(!editor.pendingOverlay().maximumSizeMb);
    QCOMPARE(editor.draft().overlay.warningThresholdMb, uint32_t{0});
    QCOMPARE(editor.draft().overlay.criticalThresholdMb, uint32_t{0});
    const auto repaired = session.importCommands(commands("uwfmgr overlay set-size 1"));
    QCOMPARE(repaired.front().status, app::ImportResult::Status::Success);
    QCOMPARE(editor.pendingOverlay().maximumSizeMb, std::optional<uint32_t>{1});
  }
  void protectAllImportsUseTheSharedDraftAndHonorReadOnlyAndDependencies() {
    app::ConfigurationEditSession session;
    session.globalEditor()->reset(baseline());
    const auto editor = session.maintenanceEditor();
    app::OverlayMaintenanceSnapshot observed;
    observed.runtime.fullCommit = false;
    observed.runtime.hormEnabled = false;
    observed.policy.current.filterEnabled.setValue(false);
    editor->applySnapshot(observed);
    editor->setInteractionContext(true, false);
    const auto result =
        session.importCommands(commands("uwfmgr volume protect all && uwfmgr filter enable\nuwfmgr volume protect all\n"
                                        "uwfmgr volume unprotect all"));
    QCOMPARE(result.size(), 4);
    QCOMPARE(result[0].status, app::ImportResult::Status::Success);
    QCOMPARE(result[1].status, app::ImportResult::Status::Success);
    QCOMPARE(result[2].status, app::ImportResult::Status::Duplicate);
    QCOMPARE(result[3].status, app::ImportResult::Status::Unsupported);
    QCOMPARE(session.pendingConfiguration().maintenance.allVolumesProtected, std::optional<bool>{true});
    session.globalEditor()->setControlsEnabled(false);
    const auto readOnly = session.importCommands(commands("uwfmgr volume protect all"));
    QCOMPARE(readOnly[0].status, app::ImportResult::Status::Failed);
    QCOMPARE(session.pendingConfiguration().maintenance.allVolumesProtected, std::optional<bool>{true});
    session.globalEditor()->setControlsEnabled(true);
    editor->setInteractionContext(true, true);
    const auto rejected = session.importCommands(commands("uwfmgr volume protect all && uwfmgr filter disable"));
    QCOMPARE(rejected[0].status, app::ImportResult::Status::Failed);
    QCOMPARE(rejected[1].status, app::ImportResult::Status::Failed);
    QVERIFY(session.globalEditor()->draft().filterEnabled);
    QCOMPARE(session.pendingConfiguration().maintenance.allVolumesProtected, std::optional<bool>{true});
  }
  void guidImportUsesConfigurationIdentityWithoutResolvingADrive() {
    app::ConfigurationEditSession session(0, {}, noDriveResolution());
    const auto editor = registeredVolume(session, true);
    app::UwfmgrCommand command;
    command.kind = app::UwfmgrKind::VolumeUnprotect;
    command.args = {R"(\\?\Volume{11111111-1111-1111-1111-111111111111}\)"};
    const auto report = session.importCommands(commands(app::renderUwfmgrCommand(command)));
    QCOMPARE(report[0].status, app::ImportResult::Status::Success);
    QVERIFY(!editor->status()->draft().protectedVolume());
  }
  void exportedUnprotectAllRoundTripsMountedAndOfflineRegistrations() {
    constexpr auto mounted = "11111111-2222-3333-4444-555555555555";
    constexpr auto offline = "22222222-2222-3333-4444-555555555555";
    core::UwfSnapshot snapshot;
    snapshot.runtime.hormEnabled = false;
    snapshot.uwfAvailable = snapshot.elevated = true;
    snapshot.current = snapshot.next = baseline();
    snapshot.next.volumes = {{compat::volumePath(mounted), "C:", true, core::VolumeBinding::VolumeId, std::string("C:")},
                             {compat::volumePath(offline), "D:", true, core::VolumeBinding::VolumeId, std::string{}}};
    app::ConfigurationEditSession session(16384, {}, noDriveResolution());
    const auto page = session.editVolume({.driveLetter = "C:", .volumeName = compat::volumePath(mounted), .fileSystem = "NTFS", .label = {}}, false);
    session.resetSnapshot(snapshot);
    app::ConfigurationPlan plan;
    plan.snapshot = snapshot;
    plan.maintenance.allVolumesProtected = false;
    plan.maintenanceSnapshot.emplace();
    plan.maintenanceSnapshot->bulkProtection.unprotectAll.targetVolumes = std::vector<QString>{QString::fromLatin1(mounted), QString::fromLatin1(offline)};
    const auto script = app::configurationChangeScript(plan);
    QVERIFY(script.exportSupported);
    std::string text;
    for (const auto& command : script.commands) text += app::renderUwfmgrCommand(command) + "\n";
    text += "uwfmgr filter enable\n";
    QSignalSpy changed(&session, &app::ConfigurationEditSession::pendingChanged);
    const auto result = session.importCommands(commands(text));
    QCOMPARE(result.size(), 3);
    for (const auto& row : result) QCOMPARE(row.status, app::ImportResult::Status::Success);
    const auto pending = session.pendingChanges();
    QCOMPARE(pending.volumeProtect.size(), std::size_t{2});
    QCOMPARE(pending.volumeProtect.at(mounted), false);
    QCOMPARE(pending.volumeProtect.at(offline), false);
    QCOMPARE(pending.setFilterEnabled, std::optional{true});
    QCOMPARE(changed.size(), 1);
    QVERIFY(!page->status()->draft().protectedVolume());
    session.setEditingAllowed(false);
    const auto rejected = session.importCommands(commands(protectionCommand(true, offline) + " && uwfmgr filter disable"));
    QCOMPARE(rejected.size(), 2);
    QCOMPARE(rejected[0].status, app::ImportResult::Status::Failed);
    QCOMPARE(rejected[1].status, app::ImportResult::Status::Failed);
    QCOMPARE(session.pendingChanges().volumeProtect.at(offline), false);
    session.discardChanges(snapshot);
    QVERIFY(session.pendingChanges().volumeProtect.empty());
  }
  void physicalPagesKeepTheirOwnCurrentStateAndUseNextBindingTargets_data() {
    QTest::addColumn<bool>("loose");
    QTest::newRow("tight") << false;
    QTest::newRow("loose") << true;
  }
  void physicalPagesKeepTheirOwnCurrentStateAndUseNextBindingTargets() {
    QFETCH(bool, loose);
    constexpr auto a = "11111111-2222-3333-4444-555555555555";
    constexpr auto b = "22222222-2222-3333-4444-555555555555";
    app::ConfigurationEditSession session(16384, {}, noDriveResolution());
    const auto e =
        session.editVolume({.driveLetter = "E:", .volumeName = compat::volumePath(a), .fileSystem = "NTFS", .label = {}, .physical = {true, true}}, false);
    const auto d =
        session.editVolume({.driveLetter = "D:", .volumeName = compat::volumePath(b), .fileSystem = "NTFS", .label = {}, .physical = {true, true}}, false);
    core::UwfSnapshot snapshot;
    snapshot.runtime.hormEnabled = false;
    snapshot.uwfAvailable = snapshot.elevated = true;
    snapshot.current = snapshot.next = baseline();
    snapshot.current.volumes = {{compat::volumePath(a), "D:", true, core::VolumeBinding::VolumeId, std::string("E:")},
                                {compat::volumePath(b), "D:", false, core::VolumeBinding::VolumeId, std::string("D:")}};
    snapshot.current.fileExclusions[compat::volumePath(a)] = {"\\A"};
    snapshot.next = snapshot.current;
    snapshot.next.volumes.front().binding = loose ? core::VolumeBinding::DriveLetter : core::VolumeBinding::VolumeId;
    snapshot.next.fileExclusions[compat::volumePath(a)] = {"\\NextA"};
    session.resetSnapshot(snapshot);
    QVERIFY(e->status()->currentProtection() == true);
    QCOMPARE(e->status()->draft().baselineProtected, std::optional{true});
    QVERIFY(d->status()->currentProtection() == false);
    QCOMPARE(d->status()->draft().baselineProtected, std::optional{false});
    QCOMPARE(e->files()->draft().current(), QStringList{"E:\\A"});
    QCOMPARE(e->files()->draft().next(), QStringList{"E:\\NextA"});
    QVERIFY(d->files()->draft().current().isEmpty());
    QVERIFY(d->files()->draft().next().isEmpty());
    const auto result = session.importCommands(commands("uwfmgr volume protect D: && uwfmgr volume unprotect E:"));
    QCOMPARE(result.size(), 2);
    for (const auto& row : result) QCOMPARE(row.status, app::ImportResult::Status::Success);
    QCOMPARE(session.pendingChanges().volumeProtect, (std::map<std::string, bool>{{a, false}, {b, true}}));
    session.discardChanges(snapshot);
    const auto unchanged = session.importCommands(commands("uwfmgr volume unprotect D:"));
    QCOMPARE(unchanged.front().status, app::ImportResult::Status::Duplicate);
    QVERIFY(session.pendingChanges().empty());
    const auto byGuid = session.importCommands(commands(protectionCommand(false, a)));
    QCOMPARE(byGuid.front().status, app::ImportResult::Status::Success);
    QCOMPARE(session.pendingChanges().volumeProtect, (std::map<std::string, bool>{{a, false}}));
  }
  void newProtectionImportRetainsItsOriginalCreationSelector_data() {
    QTest::addColumn<bool>("byGuid");
    QTest::newRow("guid-on-lettered-volume") << true;
    QTest::newRow("drive-letter") << false;
  }
  void newProtectionImportRetainsItsOriginalCreationSelector() {
    QFETCH(bool, byGuid);
    constexpr auto a = "11111111-2222-3333-4444-555555555555";
    app::ConfigurationEditSession session(16384, {}, noDriveResolution());
    const auto editor =
        session.editVolume({.driveLetter = "C:", .volumeName = compat::volumePath(a), .fileSystem = "NTFS", .label = {}, .physical = {true, true}}, false);
    core::UwfSnapshot snapshot;
    snapshot.runtime.hormEnabled = false;
    snapshot.uwfAvailable = snapshot.elevated = true;
    snapshot.current = snapshot.next = baseline();
    session.resetSnapshot(snapshot);
    const auto text = byGuid ? protectionCommand(true, a) : std::string("uwfmgr volume protect C:");
    const auto result = session.importCommands(commands(text));
    QCOMPARE(result.front().status, app::ImportResult::Status::Success);
    const std::string target = byGuid ? a : "C:";
    const auto binding = byGuid ? core::VolumeBinding::VolumeId : core::VolumeBinding::DriveLetter;
    QCOMPARE(editor->status()->draft().protectionTarget, target);
    QCOMPARE(editor->status()->draft().binding, binding);
    QCOMPARE(session.pendingChanges().volumeProtect, (std::map<std::string, bool>{{target, true}}));
    QVERIFY(session.pendingChanges().volumeBindings.empty());
    // The native protect entry point does not recreate an already planned registration.
    const auto repeated = session.importCommands(commands(byGuid ? "uwfmgr volume protect C:" : protectionCommand(true, a)));
    QCOMPARE(repeated.front().status, app::ImportResult::Status::Duplicate);
    QCOMPARE(editor->status()->draft().protectionTarget, target);
    QCOMPARE(editor->status()->draft().binding, binding);
    QVERIFY(session.pendingChanges().volumeBindings.empty());
    const auto plan = app::reviewApplicationConfiguration({session.pendingConfiguration(), snapshot, {}});
    const auto script = app::configurationChangeScript(plan);
    QVERIFY(script.exportSupported);
    QCOMPARE(script.commands.size(), std::size_t{1});
    QCOMPARE(script.commands.front().args.front(), byGuid ? compat::volumePath(a) : std::string("C:"));
    session.discardChanges(snapshot);
    QVERIFY(session.pendingChanges().empty());
    QCOMPARE(editor->status()->draft().protectionTarget, std::string("C:"));
  }
  void bulkProtectionKeepsTheBindingOfAnAlreadyPlannedCreation_data() {
    QTest::addColumn<bool>("byGuid");
    QTest::newRow("guid-creation-then-explicit-loose") << true;
    QTest::newRow("letter-creation-before-protect-all") << false;
  }
  void bulkProtectionKeepsTheBindingOfAnAlreadyPlannedCreation() {
    QFETCH(bool, byGuid);
    constexpr auto a = "11111111-2222-3333-4444-555555555555";
    app::ConfigurationEditSession session;
    const auto editor =
        session.editVolume({.driveLetter = "C:", .volumeName = compat::volumePath(a), .fileSystem = "NTFS", .label = {}, .physical = {true, true}}, false);
    core::UwfSnapshot snapshot;
    snapshot.runtime.hormEnabled = false;
    snapshot.uwfAvailable = snapshot.elevated = true;
    snapshot.current = snapshot.next = baseline();
    session.resetSnapshot(snapshot);
    const auto result = session.importCommands(commands(byGuid ? protectionCommand(true, a) : "uwfmgr volume protect C:"));
    QCOMPARE(result.front().status, app::ImportResult::Status::Success);
    if (byGuid) QVERIFY(editor->status()->editBinding(core::VolumeBinding::DriveLetter));
    const auto maintenance = session.maintenanceEditor();
    app::OverlayMaintenanceSnapshot observed;
    observed.runtime.fullCommit = false;
    observed.runtime.hormEnabled = false;
    observed.policy.current.filterEnabled.setValue(false);
    observed.bulkProtection.protectAll.targetVolumes = std::vector<QString>{QString::fromLatin1(a)};
    maintenance->applySnapshot(observed);
    maintenance->setInteractionContext(true, false);
    QVERIFY(maintenance->stageAllVolumesProtection(true));
    QCOMPARE(editor->status()->draft().binding, core::VolumeBinding::DriveLetter);
    const auto pending = session.pendingChanges();
    QVERIFY(pending.volumeProtect.empty());
    QCOMPARE(pending.volumeBindings, (std::map<std::string, core::VolumeBinding>{{a, core::VolumeBinding::DriveLetter}}));
  }
  void bulkImportReportsResettingAHiddenGuidOverrideAsAChange() {
    constexpr auto hidden = "22222222-2222-3333-4444-555555555555";
    core::UwfSnapshot snapshot;
    snapshot.runtime.hormEnabled = false;
    snapshot.uwfAvailable = snapshot.elevated = true;
    snapshot.current = snapshot.next = baseline();
    snapshot.next.volumes = {{compat::volumePath(hidden), "D:", true, core::VolumeBinding::VolumeId, std::string{}}};
    app::ConfigurationEditSession session;
    session.resetSnapshot(snapshot);
    const auto maintenance = session.maintenanceEditor();
    app::OverlayMaintenanceSnapshot observed;
    observed.runtime.fullCommit = false;
    observed.runtime.hormEnabled = false;
    observed.policy.current.filterEnabled.setValue(false);
    observed.bulkProtection.protectAll.targetVolumes = std::vector<QString>{QString::fromLatin1(hidden)};
    maintenance->applySnapshot(observed);
    maintenance->setInteractionContext(true, false);
    auto result = session.importCommands(commands("uwfmgr volume protect all"));
    QCOMPARE(result.front().status, app::ImportResult::Status::Success);
    result = session.importCommands(commands(protectionCommand(false, hidden)));
    QCOMPARE(result.front().status, app::ImportResult::Status::Success);
    QCOMPARE(session.pendingChanges().volumeProtect.at(hidden), false);
    result = session.importCommands(commands("uwfmgr volume protect all"));
    QCOMPARE(result.front().status, app::ImportResult::Status::Success);
    QVERIFY(session.pendingChanges().volumeProtect.empty());
  }
  void unletteredConfigurationDoesNotMoveToAReusedLetter() {
    constexpr auto a = "11111111-2222-3333-4444-555555555555";
    constexpr auto b = "22222222-2222-3333-4444-555555555555";
    app::ConfigurationEditSession session;
    const auto hidden = session.editVolume({.driveLetter = {}, .volumeName = compat::volumePath(a), .fileSystem = "NTFS", .label = {}}, false);
    const auto d = session.editVolume({.driveLetter = "D:", .volumeName = compat::volumePath(b), .fileSystem = "NTFS", .label = {}}, false);
    core::UwfSnapshot snapshot;
    snapshot.runtime.hormEnabled = false;
    snapshot.uwfAvailable = snapshot.elevated = true;
    snapshot.current = snapshot.next = baseline();
    snapshot.current.volumes = {{compat::volumePath(a), "D:", true, core::VolumeBinding::VolumeId, std::string{}}};
    snapshot.next.volumes = {{compat::volumePath(a), "D:", true, core::VolumeBinding::DriveLetter, std::string{}}};
    session.resetSnapshot(snapshot);
    QVERIFY(hidden->status()->currentProtection() == true);
    QVERIFY(hidden->status()->draft().hasConfiguration);
    QCOMPARE(hidden->status()->draft().baselineBinding, core::VolumeBinding::DriveLetter);
    QVERIFY(!d->status()->draft().hasConfiguration);
    const auto result = session.importCommands(commands(protectionCommand(false, a)));
    QCOMPARE(result.front().status, app::ImportResult::Status::Success);
    QVERIFY(!hidden->status()->draft().protectedVolume());
    QVERIFY(!d->status()->draft().protectedVolume());
    QCOMPARE(session.pendingChanges().volumeProtect, (std::map<std::string, bool>{{a, false}}));
  }
  void fileExclusionsRoundTripOnARegistrationWithoutAMount() {
    constexpr auto id = "11111111-2222-3333-4444-555555555555";
    const auto volume = compat::volumePath(id);
    core::UwfSnapshot snapshot;
    snapshot.uwfAvailable = snapshot.elevated = true;
    snapshot.current = snapshot.next = baseline();
    snapshot.next.volumes = {{volume, "", true, core::VolumeBinding::VolumeId, std::string{}}};
    snapshot.next.fileExclusions[volume] = {"\\Previous"};
    app::ConfigurationEditSession session(0, {}, noDriveResolution());
    session.resetSnapshot(snapshot);
    const auto invalidReport = session.importCommands(commands("uwfmgr file add-exclusion " + volume.substr(0, volume.size() - 1)));
    QCOMPARE(invalidReport.front().status, app::ImportResult::Status::Failed);
    QVERIFY(session.pendingChanges().empty());
    app::ConfigurationPlan plan;
    plan.snapshot = snapshot;
    plan.changes.addFileExclusions[id] = {volume + "New\\Entry"};
    plan.changes.removeFileExclusions[id] = {volume + "Previous"};
    const auto script = app::configurationChangeScript(plan);
    QVERIFY(script.exportSupported);
    const auto report = session.importCommands(commands(app::renderConfigurationScript(script)));
    QCOMPARE(report.size(), 2);
    for (const auto& row : report) QCOMPARE(row.status, app::ImportResult::Status::Success);
    QCOMPARE(session.pendingChanges().addFileExclusions, plan.changes.addFileExclusions);
    QCOMPARE(session.pendingChanges().removeFileExclusions, plan.changes.removeFileExclusions);
  }
  void matchingThresholdsNeedNoRestrictedWrite() {
    MaintenanceImportFixture fixture(1);
    const auto editor = fixture.session.globalEditor();
    QVERIFY(editor->editingAllowed());
    QVERIFY(!editor->thresholdEditingAllowed());
    const auto report = fixture.session.importCommands(commands("uwfmgr overlay set-warningthreshold 1000\nuwfmgr overlay set-criticalthreshold 3000\n"
                                                               "uwfmgr overlay set-warningthreshold 500"));
    QCOMPARE(report.size(), 3);
    QCOMPARE(report[0].status, app::ImportResult::Status::Duplicate);
    QCOMPARE(report[1].status, app::ImportResult::Status::Duplicate);
    QCOMPARE(report[2].status, app::ImportResult::Status::Failed);
    QVERIFY(!report[2].detail.isEmpty());
    fixture.session.setEditingAllowed(false);
    QVERIFY(!editor->thresholdRestriction().isEmpty());
  }
  void reportsNormalizedThresholds_data();
  void reportsNormalizedThresholds();
  void importsFullUint32SizesAndReportsRepeatedNoOps_data();
  void importsFullUint32SizesAndReportsRepeatedNoOps();
  void matchingUint32MaximumBaselineDoesNotQueueChange();
  void repeatedFieldsReportTheirFinalValueWithoutReordering();
  void reverseCommandsReportNoNetChange_data();
  void reverseCommandsReportNoNetChange();
  void oneUnchangedSettingDoesNotHideOtherPendingChanges_data();
  void oneUnchangedSettingDoesNotHideOtherPendingChanges();
  void supersededGlobalCommandsKeepTheirAcceptedDependencies();
  void normalizationBackToTheOriginalValueIsANoOp();
  void unchangedCommandRemainsANoOpWhenAnotherFieldNormalizesIt();
  void policyReportsUseTheFinalStructuralTarget_data();
  void policyReportsUseTheFinalStructuralTarget();
  void repeatedPolicyCommandsReportTheirFinalValue_data();
  void repeatedPolicyCommandsReportTheirFinalValue();
  void globalTypeReportUsesTheSharedStorageTarget();
  void unreadablePolicyTypesDoNotReplaceAGlobalTypeReport_data();
  void unreadablePolicyTypesDoNotReplaceAGlobalTypeReport();
  void acceptedPolicyCommandsRetainTheirOwnFinalStateWhenGlobalAdmissionCloses();
  void unavailableGlobalRejectsCommandsAndTheirDependents();
  void parseFailuresAndNoOpsKeepDependencySemantics();
  void fileRoutingUsesTheInjectedResolver();
  void importingTheSystemValueRestoresAManualDraft_data();
  void importingTheSystemValueRestoresAManualDraft();
  void importingTheOriginalVolumeProtectionRestoresAManualDraft();
  void importingAnOriginalExclusionRestoresAManualDraft();
  void fileImportRejectsInvalidAddWithoutRewritingRawRemoval_data();
  void fileImportRejectsInvalidAddWithoutRewritingRawRemoval();
  void unsupportedCommitResetBaselineRejectsResetModeImport();
  void unprotectImportStagesChangeWhenNextVolumeBaselineIsUnknown();
  void implicitOverlayAdjustmentsAreReportedOnCausingRow();
};

void ConfigurationImportTests::fileImportRejectsInvalidAddWithoutRewritingRawRemoval_data() {
  QTest::addColumn<QString>("pattern");
  QTest::addColumn<bool>("existing");
  QTest::addColumn<bool>("adding");
  const QStringList patterns{QStringLiteral("Z:\\Data/Cache"), QStringLiteral("Z:/Data/Cache"), QStringLiteral("Z:\\Data\\Cache/")};
  for (qsizetype index = 0; index < patterns.size(); ++index)
    for (const bool existing : {false, true})
      for (const bool adding : {false, true})
        QTest::newRow(qPrintable(QStringLiteral("pattern-%1-existing-%2-add-%3").arg(index).arg(existing).arg(adding)))
            << patterns.at(index) << existing << adding;
}
void ConfigurationImportTests::fileImportRejectsInvalidAddWithoutRewritingRawRemoval() {
  QFETCH(QString, pattern);
  QFETCH(bool, existing);
  QFETCH(bool, adding);
  const auto native = QString(pattern).replace(u'/', u'\\');
  core::VolumeInfo info;
  info.driveLetter = "Z:";
  info.volumeName = "Volume{11111111-2222-3333-4444-555555555555}";
  info.support = core::VolumeSupport::Supported;
  QStringList resolved;
  const app::DriveResolver resolve = [&](const std::string& path) {
    resolved.append(QString::fromStdString(path));
    return std::string("Z:");
  };
  app::ConfigurationEditSession session(0, {}, resolve);
  const auto volume = session.editVolume(info, false);
  core::UwfSnapshot snapshot;
  snapshot.uwfAvailable = true;
  snapshot.elevated = true;
  snapshot.current.volumes = {{info.volumeName, info.driveLetter, true, core::VolumeBinding::VolumeId, info.driveLetter}};
  auto& observed = snapshot.current.fileExclusions[info.volumeName];
  observed = {native.mid(2).toStdString()};
  if (existing) observed.push_back(pattern.mid(2).toStdString());
  snapshot.next = snapshot.current;
  volume->applySnapshot(snapshot);
  const auto script = QStringLiteral("uwfmgr file %1 \"%2\" && uwfmgr volume unprotect Z:\nuwfmgr file add-exclusion \"Z:\\Data\\Allowed\"")
                          .arg(adding ? QStringLiteral("add-exclusion") : QStringLiteral("remove-exclusion"), pattern);
  const auto report = session.importCommands(commands(script.toStdString()));
  QCOMPARE(report.size(), 3);
  if (adding) {
    QCOMPARE(report.front().status, app::ImportResult::Status::Failed);
    QCOMPARE(report.front().detail, QStringLiteral("UWF exclusion paths must use backslashes."));
    QCOMPARE(report.at(1).status, app::ImportResult::Status::Failed);
    QVERIFY(report.at(1).detail.contains(QStringLiteral("prerequisite")));
    QVERIFY(!volume->status()->pendingProtection());
    QCOMPARE(resolved, QStringList{QStringLiteral("Z:\\Data\\Allowed")});
  } else {
    QCOMPARE(report.front().status, existing ? app::ImportResult::Status::Success : app::ImportResult::Status::Duplicate);
    QCOMPARE(report.at(1).status, app::ImportResult::Status::Success);
    QCOMPARE(volume->status()->pendingProtection(), std::optional<bool>{false});
    QCOMPARE(resolved, QStringList({native, QStringLiteral("Z:\\Data\\Allowed")}));
  }
  QCOMPARE(report.back().status, app::ImportResult::Status::Success);
  QCOMPARE(volume->files()->pendingAdded(), QStringList{QStringLiteral("Z:\\Data\\Allowed")});
  QCOMPARE(volume->files()->pendingRemoved(), !adding && existing ? QStringList{pattern} : QStringList{});
  QVERIFY(volume->files()->draft().next().contains(native));
  QCOMPARE(volume->files()->draft().next().contains(pattern), existing);
}

void ConfigurationImportTests::reportsNormalizedThresholds_data() {
  QTest::addColumn<bool>("criticalFirst");
  QTest::newRow("warning-first") << false;
  QTest::newRow("critical-first") << true;
}

void ConfigurationImportTests::reportsNormalizedThresholds() {
  QFETCH(bool, criticalFirst);
  app::ConfigurationEditSession session;
  auto& editor = *session.globalEditor();
  editor.reset(baseline());
  const auto warning = std::string("uwfmgr overlay set-warningthreshold 500");
  const auto critical = std::string("uwfmgr overlay set-criticalthreshold 400");
  const auto input = commands(criticalFirst ? critical + "\n" + warning : warning + "\n" + critical);
  const auto report = session.importCommands(input);

  QCOMPARE(report.size(), 2);
  QCOMPARE(editor.draft().overlay.warningThresholdMb, uint32_t{399});
  QCOMPARE(editor.draft().overlay.criticalThresholdMb, uint32_t{400});
  const auto& warningReport = report.at(criticalFirst ? 1 : 0);
  const auto& criticalReport = report.at(criticalFirst ? 0 : 1);
  QCOMPARE(warningReport.status, app::ImportResult::Status::Success);
  QVERIFY(warningReport.detail.contains(QStringLiteral("→ 399 MB")));
  QVERIFY(warningReport.detail.contains(QStringLiteral("requested 500 MB")));
  QCOMPARE(criticalReport.status, app::ImportResult::Status::Success);
  QVERIFY(criticalReport.detail.contains(QStringLiteral("→ 400 MB")));
  QCOMPARE(report.at(0).lineNo, 1);
  QCOMPARE(report.at(1).lineNo, 2);
  QCOMPARE(report.at(0).lineText, QString::fromStdString(input.at(0).rawLine));
  QCOMPARE(report.at(1).lineText, QString::fromStdString(input.at(1).rawLine));
}

void ConfigurationImportTests::importsFullUint32SizesAndReportsRepeatedNoOps_data() {
  QTest::addColumn<uint32_t>("maximumSize");
  constexpr auto signedMaximum = static_cast<uint32_t>(std::numeric_limits<int32_t>::max());
  QTest::newRow("signed-maximum") << signedMaximum;
  QTest::newRow("first-unsigned-only-value") << signedMaximum + uint32_t{1};
  QTest::newRow("uint32-maximum") << std::numeric_limits<uint32_t>::max();
}
void ConfigurationImportTests::importsFullUint32SizesAndReportsRepeatedNoOps() {
  QFETCH(uint32_t, maximumSize);
  const auto command = "uwfmgr overlay set-size " + std::to_string(maximumSize);
  const auto finalValue = QString::number(maximumSize) + QStringLiteral(" MB");
  auto ramBaseline = baseline();
  ramBaseline.overlay.type = core::OverlayType::RAM;
  app::ConfigurationEditSession session;
  auto& editor = *session.globalEditor();
  editor.reset(ramBaseline);
  const auto initial = session.importCommands(commands(command));
  QCOMPARE(initial.size(), 1);
  QCOMPARE(initial.at(0).status, app::ImportResult::Status::Success);
  QVERIFY(initial.at(0).detail.contains(QStringLiteral("→ ") + finalValue));
  QVERIFY(!initial.at(0).detail.contains(QStringLiteral("requested"), Qt::CaseInsensitive));
  QCOMPARE(editor.draft().overlay.maximumSizeMb, maximumSize);

  editor.reset(ramBaseline);
  const auto report = session.importCommands(commands(command + '\n' + command));

  QCOMPARE(report.size(), 2);
  QCOMPARE(editor.draft().overlay.maximumSizeMb, maximumSize);
  QCOMPARE(report.at(0).status, app::ImportResult::Status::Success);
  QVERIFY(report.at(0).detail.contains(QStringLiteral("replaced by a later command")));
  QVERIFY(report.at(0).detail.contains(QStringLiteral("Final draft value → ") + finalValue));
  QCOMPARE(report.at(1).status, app::ImportResult::Status::Duplicate);
  QVERIFY(report.at(1).detail.contains(QStringLiteral("→ ") + finalValue));
  QVERIFY(!report.at(1).detail.contains(QStringLiteral("requested"), Qt::CaseInsensitive));
  QCOMPARE((editor.importOverlayMaxMb(maximumSize)).outcome, uwf::app::GlobalEditOutcome::Unchanged);

  // Disk overlay capacity is bounded to kDiskOverlayMaxSizeMb; values above it
  // normalize to kDiskOverlayMaxSizeMb cleanly.
  editor.reset(baseline());
  const auto diskReport = session.importCommands(commands(command));
  QCOMPARE(diskReport.size(), 1);
  const uint32_t expectedDiskSize = std::min(maximumSize, core::kDiskOverlayMaxSizeMb);
  QCOMPARE(editor.draft().overlay.maximumSizeMb, expectedDiskSize);
  QVERIFY(diskReport.at(0).detail.contains(QString::number(expectedDiskSize) + QStringLiteral(" MB")));
  QCOMPARE(diskReport.at(0).detail.contains(QStringLiteral("requested"), Qt::CaseInsensitive), maximumSize > core::kDiskOverlayMaxSizeMb);
}

void ConfigurationImportTests::repeatedFieldsReportTheirFinalValueWithoutReordering() {
  app::ConfigurationEditSession session;
  auto& editor = *session.globalEditor();
  editor.reset(baseline());
  const auto input = commands(
      "uwfmgr overlay set-warningthreshold 500\nuwfmgr overlay set-criticalthreshold 800\n"
      "uwfmgr overlay set-warningthreshold 600\nuwfmgr overlay set-warningthreshold 600");
  const auto report = session.importCommands(input);

  QCOMPARE(report.size(), 4);
  QCOMPARE(editor.draft().overlay.warningThresholdMb, uint32_t{600});
  QCOMPARE(editor.draft().overlay.criticalThresholdMb, uint32_t{800});
  QCOMPARE(report.at(0).status, app::ImportResult::Status::Success);
  QCOMPARE(report.at(1).status, app::ImportResult::Status::Success);
  QCOMPARE(report.at(2).status, app::ImportResult::Status::Success);
  QCOMPARE(report.at(3).status, app::ImportResult::Status::Duplicate);
  QVERIFY(report.at(0).detail.contains(QStringLiteral("Final draft value → 600 MB")));
  QVERIFY(report.at(2).detail.contains(QStringLiteral("Final draft value → 600 MB")));
  QVERIFY(report.at(3).detail.contains(QStringLiteral("Final draft warning threshold → 600 MB")));
  for (qsizetype index = 0; index < report.size(); ++index) {
    QCOMPARE(report.at(index).lineNo, input.at(index).sourceLineNo);
    QCOMPARE(report.at(index).lineText, QString::fromStdString(input.at(index).rawLine));
  }
}

void ConfigurationImportTests::normalizationBackToTheOriginalValueIsANoOp() {
  app::ConfigurationEditSession session;
  auto& editor = *session.globalEditor();
  editor.reset(baseline(399, 400));
  const auto report = session.importCommands(commands("uwfmgr overlay set-warningthreshold 500"));

  QCOMPARE(report.size(), 1);
  QCOMPARE(editor.draft().overlay.warningThresholdMb, uint32_t{399});
  QVERIFY(editor.pendingOverlay().empty());
  QCOMPARE(report.at(0).status, app::ImportResult::Status::Duplicate);
  QVERIFY(report.at(0).detail.contains(QStringLiteral("→ 399 MB")));
  QVERIFY(report.at(0).detail.contains(QStringLiteral("requested 500 MB")));
}

void ConfigurationImportTests::reverseCommandsReportNoNetChange_data() {
  QTest::addColumn<QString>("text");
  QTest::newRow("warning") << QStringLiteral("uwfmgr overlay set-warningthreshold 500\nuwfmgr overlay set-warningthreshold 1000");
  QTest::newRow("type") << QStringLiteral("uwfmgr overlay set-type RAM\nuwfmgr overlay set-type Disk");
  QTest::newRow("filter") << QStringLiteral("uwfmgr filter enable\nuwfmgr filter disable");
  QTest::newRow("size") << QStringLiteral("uwfmgr overlay set-size 16000\nuwfmgr overlay set-size 8192");
  QTest::newRow("critical") << QStringLiteral("uwfmgr overlay set-criticalthreshold 2000\nuwfmgr overlay set-criticalthreshold 3000");
}

void ConfigurationImportTests::reverseCommandsReportNoNetChange() {
  QFETCH(QString, text);
  app::ConfigurationEditSession session;
  auto& editor = *session.globalEditor();
  editor.reset(baseline());
  const auto input = commands(text.toStdString());
  const auto report = session.importCommands(input);

  QCOMPARE(report.size(), 2);
  QCOMPARE(report.at(0).status, app::ImportResult::Status::Success);
  QCOMPARE(report.at(1).status, app::ImportResult::Status::Duplicate);
  QVERIFY(report.at(1).detail.contains(QStringLiteral("No net change for this setting")));
  QVERIFY(!report.at(1).detail.contains(QStringLiteral("Pending")));
  QVERIFY(!report.at(0).detail.contains(QStringLiteral("Pending")));
  QVERIFY(report.at(0).detail.contains(QStringLiteral("replaced by a later command")));
  QCOMPARE(editor.draft().overlay.warningThresholdMb, uint32_t{1000});
  QCOMPARE(editor.draft().overlay.type, core::OverlayType::Disk);
  QVERIFY(!editor.draft().filterEnabled);
  QVERIFY(editor.pendingOverlay().empty());
  QVERIFY(!editor.pendingFilterEnabled());
  QCOMPARE(report.at(0).lineText, QString::fromStdString(input.at(0).rawLine));
  QCOMPARE(report.at(1).lineText, QString::fromStdString(input.at(1).rawLine));
}

void ConfigurationImportTests::oneUnchangedSettingDoesNotHideOtherPendingChanges_data() {
  QTest::addColumn<QString>("script");
  QTest::addColumn<bool>("changesCritical");
  QTest::newRow("warning") << QStringLiteral(
                                  "uwfmgr overlay set-warningthreshold 500\nuwfmgr overlay set-warningthreshold 1000\n"
                                  "uwfmgr overlay set-criticalthreshold 2000")
                           << true;
  QTest::newRow("critical") << QStringLiteral(
                                   "uwfmgr overlay set-criticalthreshold 2000\nuwfmgr overlay set-criticalthreshold 3000\n"
                                   "uwfmgr overlay set-warningthreshold 500")
                            << false;
  QTest::newRow("maximum") << QStringLiteral(
                                  "uwfmgr overlay set-size 16000\nuwfmgr overlay set-size 8192\n"
                                  "uwfmgr overlay set-warningthreshold 500")
                           << false;
  QTest::newRow("type") << QStringLiteral(
                               "uwfmgr overlay set-type RAM\nuwfmgr overlay set-type Disk\n"
                               "uwfmgr overlay set-warningthreshold 500")
                        << false;
  QTest::newRow("filter") << QStringLiteral("uwfmgr filter enable\nuwfmgr filter disable\nuwfmgr overlay set-warningthreshold 500") << false;
}

void ConfigurationImportTests::oneUnchangedSettingDoesNotHideOtherPendingChanges() {
  QFETCH(QString, script);
  QFETCH(bool, changesCritical);
  app::ConfigurationEditSession session;
  auto& editor = *session.globalEditor();
  editor.reset(baseline());
  const auto input = commands(script.toStdString());
  const auto report = session.importCommands(input);
  QCOMPARE(report.size(), 3);
  QVERIFY(!editor.pendingOverlay().empty());
  QCOMPARE(editor.draft().overlay.warningThresholdMb, changesCritical ? uint32_t{1000} : uint32_t{500});
  QCOMPARE(editor.draft().overlay.criticalThresholdMb, changesCritical ? uint32_t{2000} : uint32_t{3000});
  QCOMPARE(editor.draft().overlay.maximumSizeMb, uint32_t{8192});
  QCOMPARE(editor.draft().overlay.type, core::OverlayType::Disk);
  QVERIFY(!editor.draft().filterEnabled);
  QCOMPARE(report[0].status, app::ImportResult::Status::Success);
  QCOMPARE(report[1].status, app::ImportResult::Status::Duplicate);
  QCOMPARE(report[2].status, app::ImportResult::Status::Success);
  QVERIFY(report[0].detail.contains(QStringLiteral("replaced by a later command")));
  QVERIFY(!report[0].detail.contains(QStringLiteral("Pending")));
  QVERIFY(report[1].detail.contains(QStringLiteral("No net change for this setting")));
  QVERIFY(report[2].detail.startsWith(QStringLiteral("Final draft ")));
  QVERIFY(!report[2].detail.contains(QStringLiteral("Pending")));
  for (qsizetype row = 0; row < report.size(); ++row) {
    QVERIFY(!report[row].detail.contains(QStringLiteral("No net change from this import")));
    QCOMPARE(report[row].lineNo, input[row].sourceLineNo);
    QCOMPARE(report[row].lineText, QString::fromStdString(input[row].rawLine));
  }
}

void ConfigurationImportTests::supersededGlobalCommandsKeepTheirAcceptedDependencies() {
  app::ConfigurationEditSession session;
  auto& editor = *session.globalEditor();
  editor.reset(baseline());
  const auto volume = registeredVolume(session);
  const auto input = commands(
      "uwfmgr overlay set-warningthreshold 500 && uwfmgr volume protect Z:\n"
      "uwfmgr overlay set-warningthreshold 1000\nuwfmgr overlay set-criticalthreshold 2000");
  const auto report = session.importCommands(input);
  QCOMPARE(report.size(), 4);
  QVERIFY(volume->status()->draft().protectedVolume());
  QCOMPARE(report[0].status, app::ImportResult::Status::Success);
  QCOMPARE(report[1].status, app::ImportResult::Status::Success);
  QCOMPARE(report[2].status, app::ImportResult::Status::Duplicate);
  QCOMPARE(report[3].status, app::ImportResult::Status::Success);
  QVERIFY(report[0].detail.contains(QStringLiteral("replaced by a later command")));
  QVERIFY(!report[0].detail.contains(QStringLiteral("Pending")));
  QCOMPARE(editor.draft().overlay.warningThresholdMb, uint32_t{1000});
  QCOMPARE(editor.draft().overlay.criticalThresholdMb, uint32_t{2000});
}

void ConfigurationImportTests::unchangedCommandRemainsANoOpWhenAnotherFieldNormalizesIt() {
  app::ConfigurationEditSession session;
  auto& editor = *session.globalEditor();
  editor.reset(baseline(500, 1000));
  const auto report = session.importCommands(commands("uwfmgr overlay set-warningthreshold 500\nuwfmgr overlay set-criticalthreshold 400"));

  QCOMPARE(report.size(), 2);
  QCOMPARE(editor.draft().overlay.warningThresholdMb, uint32_t{399});
  QCOMPARE(report.at(0).status, app::ImportResult::Status::Duplicate);
  QVERIFY(report.at(0).detail.contains(QStringLiteral("→ 399 MB")));
  QCOMPARE(report.at(1).status, app::ImportResult::Status::Success);
}

void ConfigurationImportTests::policyReportsUseTheFinalStructuralTarget_data() {
  QTest::addColumn<uint32_t>("flags");
  QTest::addColumn<QString>("script");
  QTest::addColumn<int>("field");
  QTest::addColumn<int>("reportIndex");
  QTest::addColumn<bool>("target");
  QTest::addColumn<bool>("targetRam");
  QTest::newRow("passthrough-between-type-commands") << app::OverlayFlags::Passthrough
                                                     << QStringLiteral(
                                                            "uwfmgr overlay set-type RAM\nuwfmgr overlay set-passthrough off\nuwfmgr overlay set-type Disk")
                                                     << int(app::OverlayPolicyField::Passthrough) << 1 << false << false;
  QTest::newRow("persistent-between-type-commands") << app::OverlayFlags::Persistent
                                                    << QStringLiteral(
                                                           "uwfmgr overlay set-type RAM\nuwfmgr overlay set-persistent off\nuwfmgr overlay set-type Disk")
                                                    << int(app::OverlayPolicyField::Persistent) << 1 << false << false;
  QTest::newRow("same-value-intent-before-type-change")
      << app::OverlayFlags::Passthrough << QStringLiteral("uwfmgr overlay set-passthrough on\nuwfmgr overlay set-type RAM")
      << int(app::OverlayPolicyField::Passthrough) << 0 << true << true;
  QTest::newRow("restore-value-after-type-change") << app::OverlayFlags::Passthrough
                                                   << QStringLiteral("uwfmgr overlay set-type RAM\nuwfmgr overlay set-passthrough on")
                                                   << int(app::OverlayPolicyField::Passthrough) << 1 << true << true;
}

void ConfigurationImportTests::policyReportsUseTheFinalStructuralTarget() {
  QFETCH(uint32_t, flags);
  QFETCH(QString, script);
  QFETCH(int, field);
  QFETCH(int, reportIndex);
  QFETCH(bool, target);
  QFETCH(bool, targetRam);
  OverlayImportFixture fixture(core::OverlayType::Disk, flags);
  const auto input = commands(script.toStdString());
  const auto report = fixture.session.importCommands(input);
  QCOMPARE(report.size(), input.size());
  const auto& row = report.at(reportIndex);
  QCOMPARE(row.status, app::ImportResult::Status::Success);
  QVERIFY(row.detail.startsWith(QStringLiteral("Final draft ")));
  QVERIFY(row.detail.contains(target ? QStringLiteral("→ Enabled") : QStringLiteral("→ Disabled")));
  QVERIFY(!row.detail.contains(QStringLiteral("no-op")));
  QVERIFY(!row.detail.contains(QStringLiteral("No net change")));
  QCOMPARE(row.lineNo, input.at(reportIndex).sourceLineNo);
  QCOMPARE(row.lineText, QString::fromStdString(input.at(reportIndex).rawLine));

  const auto changes = fixture.session.pendingConfiguration();
  const auto option = static_cast<app::OverlayPolicyField>(field);
  QCOMPARE(app::OverlayPolicyEditor::value(changes.overlayPolicy, option), std::optional{target});
  const auto plan = app::planApplicationConfiguration({changes, fixture.snapshot, fixture.policy});
  QCOMPARE(app::configurationOverlayTarget(plan).overlay.type, targetRam ? core::OverlayType::RAM : core::OverlayType::Disk);
  const auto changeScript = app::configurationChangeScript(plan);
  const auto kind = input.at(reportIndex).kind;
  const auto emitted = std::ranges::find(changeScript.commands, kind, &app::UwfmgrCommand::kind);
  QVERIFY(emitted != changeScript.commands.end());
  QCOMPARE(emitted->args, std::vector<std::string>{target ? "on" : "off"});
  QCOMPARE(std::ranges::count(changeScript.commands, kind, &app::UwfmgrCommand::kind), 1);
}

void ConfigurationImportTests::repeatedPolicyCommandsReportTheirFinalValue_data() {
  QTest::addColumn<QString>("verb");
  QTest::addColumn<int>("type");
  QTest::addColumn<uint32_t>("flags");
  QTest::addColumn<bool>("currentFilter");
  const auto add = [&](const char* name, const char* verb, const core::OverlayType type, const uint32_t flags = 0, const bool currentFilter = false) {
    QTest::newRow(name) << QString::fromLatin1(verb) << int(type) << flags << currentFilter;
  };
  add("passthrough", "set-passthrough", core::OverlayType::Disk);
  add("persistent", "set-persistent", core::OverlayType::Disk);
  add("read-only-media", "set-rom-mode", core::OverlayType::RAM);
  add("reset", "reset-persistentstate", core::OverlayType::Disk, app::OverlayFlags::Persistent, true);
}

void ConfigurationImportTests::repeatedPolicyCommandsReportTheirFinalValue() {
  QFETCH(QString, verb);
  QFETCH(int, type);
  QFETCH(uint32_t, flags);
  QFETCH(bool, currentFilter);
  OverlayImportFixture fixture(static_cast<core::OverlayType>(type), flags, currentFilter);
  const auto input = commands(QStringLiteral("uwfmgr overlay %1 on\nuwfmgr overlay %1 off\nuwfmgr overlay %1 off").arg(verb).toStdString());
  const auto report = fixture.session.importCommands(input);
  QCOMPARE(report.size(), 3);
  for (int index : {0, 1}) {
    QCOMPARE(report.at(index).status, app::ImportResult::Status::Success);
    QVERIFY(report.at(index).detail.contains(QStringLiteral("replaced by a later command")));
    QVERIFY(report.at(index).detail.contains(QStringLiteral("Final draft value → Disabled")));
  }
  QCOMPARE(report.back().status, app::ImportResult::Status::Duplicate);
  QVERIFY(report.back().detail.startsWith(QStringLiteral("Final draft ")));
  QVERIFY(report.back().detail.contains(QStringLiteral("→ Disabled")));
  QVERIFY(report.back().detail.contains(QStringLiteral("No net change for this setting")));
  QVERIFY(fixture.session.pendingConfiguration().overlayPolicy.empty());
  for (qsizetype index = 0; index < report.size(); ++index) {
    QCOMPARE(report.at(index).lineNo, input.at(index).sourceLineNo);
    QCOMPARE(report.at(index).lineText, QString::fromStdString(input.at(index).rawLine));
  }
  OverlayImportFixture unchanged(static_cast<core::OverlayType>(type), flags, currentFilter);
  const auto noOpFirst = unchanged.session.importCommands(commands(QStringLiteral("uwfmgr overlay %1 off\nuwfmgr overlay %1 on").arg(verb).toStdString()));
  QCOMPARE(noOpFirst[0].status, app::ImportResult::Status::Duplicate);
  QCOMPARE(noOpFirst[1].status, app::ImportResult::Status::Success);
}

void ConfigurationImportTests::globalTypeReportUsesTheSharedStorageTarget() {
  OverlayImportFixture fixture(core::OverlayType::RAM, 0);
  fixture.session.maintenanceEditor()->replaceDraft({.storageVolume = QStringLiteral("11111111-2222-3333-4444-555555555555")});
  const auto report = fixture.session.importCommands(commands("uwfmgr overlay set-type RAM"));
  QCOMPARE(report.size(), 1);
  QCOMPARE(report.front().status, app::ImportResult::Status::Duplicate);
  QVERIFY(report.front().detail.contains(QStringLiteral("Final draft Overlay type → Disk (requested RAM)")));
  QVERIFY(!fixture.session.pendingChanges().setOverlay.type);
  const auto plan = app::reviewApplicationConfiguration({fixture.session.pendingConfiguration(), fixture.snapshot, fixture.policy});
  QCOMPARE(app::configurationOverlayTarget(plan).overlay.type, core::OverlayType::Disk);
}

void ConfigurationImportTests::unreadablePolicyTypesDoNotReplaceAGlobalTypeReport_data() {
  QTest::addColumn<int>("status");
  QTest::addColumn<std::int64_t>("type");
  QTest::newRow("unobserved") << 0 << std::int64_t{0};
  QTest::newRow("failed-stale-ram") << 1 << std::int64_t{0};
  QTest::newRow("unknown-observed-type") << 2 << std::int64_t{99};
}

void ConfigurationImportTests::unreadablePolicyTypesDoNotReplaceAGlobalTypeReport() {
  QFETCH(int, status);
  QFETCH(std::int64_t, type);
  app::ConfigurationEditSession session;
  auto& global = *session.globalEditor();
  global.reset(baseline());
  app::OverlayPolicySnapshot observations;
  if (status == 0)
    observations.next.overlayType = app::PolicyObservation<std::int64_t>::unobserved();
  else if (status == 1)
    observations.next.overlayType = app::PolicyObservation<std::int64_t>::failed({});
  else
    observations.next.overlayType = app::PolicyObservation<std::int64_t>::available(type);
  session.overlayPolicyEditor()->reset(observations, {});
  const auto report = session.importCommands(commands("uwfmgr overlay set-type Disk"));
  QCOMPARE(report.size(), 1);
  QCOMPARE(report.front().status, app::ImportResult::Status::Duplicate);
  QVERIFY(report.front().detail.contains(QStringLiteral("Final draft Overlay type → Disk")));
  QVERIFY(!report.front().detail.contains(QStringLiteral("requested")));
  QVERIFY(global.pendingOverlay().empty());
}

void ConfigurationImportTests::acceptedPolicyCommandsRetainTheirOwnFinalStateWhenGlobalAdmissionCloses() {
  OverlayImportFixture fixture(core::OverlayType::Disk, 0);
  const auto global = fixture.session.globalEditor();
  QObject receiver;
  connect(fixture.session.overlayPolicyEditor().get(), &app::OverlayPolicyEditor::pendingChanged, &receiver, [global] { global->setAvailable(false); });
  const auto report = fixture.session.importCommands(commands("uwfmgr overlay set-persistent on && uwfmgr filter enable"));
  QCOMPARE(report.size(), 2);
  QVERIFY(!global->available());
  QCOMPARE(report.front().status, app::ImportResult::Status::Success);
  QVERIFY(report.front().detail.contains(QStringLiteral("Final draft Persistent Overlay → Enabled")));
  QCOMPARE(report.back().status, app::ImportResult::Status::Success);
  QVERIFY(global->draft().filterEnabled);
  QCOMPARE(fixture.session.pendingConfiguration().overlayPolicy.persistent, std::optional{true});
}

void ConfigurationImportTests::unavailableGlobalRejectsCommandsAndTheirDependents() {
  app::ConfigurationEditSession session;
  auto& editor = *session.globalEditor();
  editor.reset(baseline());
  editor.setAvailable(false);
  const auto volume = registeredVolume(session);
  const auto input = commands(
      "uwfmgr filter enable && uwfmgr volume protect Z:\nuwfmgr overlay set-size 16000\n"
      "uwfmgr overlay set-type RAM\nuwfmgr volume protect Z:");
  const auto report = session.importCommands(input);

  QCOMPARE(report.size(), 5);
  for (const qsizetype index : {qsizetype{0}, qsizetype{2}, qsizetype{3}}) {
    QCOMPARE(report.at(index).status, app::ImportResult::Status::Failed);
    QVERIFY(report.at(index).detail.contains(QStringLiteral("unavailable")));
  }
  QCOMPARE(report.at(1).status, app::ImportResult::Status::Failed);
  QVERIFY(report.at(1).detail.contains(QStringLiteral("prerequisite")));
  QCOMPARE(report.at(4).status, app::ImportResult::Status::Failed);
  QVERIFY(!volume->status()->draft().protectedVolume());
  QVERIFY(!editor.draft().filterEnabled);
  QCOMPARE(editor.draft().overlay.maximumSizeMb, uint32_t{8192});
  QCOMPARE(editor.draft().overlay.type, core::OverlayType::Disk);
}

void ConfigurationImportTests::parseFailuresAndNoOpsKeepDependencySemantics() {
  app::ConfigurationEditSession session;
  auto& editor = *session.globalEditor();
  editor.reset(baseline());
  const auto input = commands(
      "uwfmgr overlay set-size nope && uwfmgr filter enable\n"
      "uwfmgr overlay set-size 8192 && uwfmgr filter enable");
  const auto report = session.importCommands(input);

  QCOMPARE(report.size(), 4);
  QCOMPARE(report.at(0).status, app::ImportResult::Status::Failed);
  QCOMPARE(report.at(1).status, app::ImportResult::Status::Failed);
  QVERIFY(report.at(1).detail.contains(QStringLiteral("prerequisite")));
  QCOMPARE(report.at(2).status, app::ImportResult::Status::Duplicate);
  QCOMPARE(report.at(3).status, app::ImportResult::Status::Success);
  QVERIFY(editor.draft().filterEnabled);
}

void ConfigurationImportTests::matchingUint32MaximumBaselineDoesNotQueueChange() {
  app::ConfigurationEditSession session;
  auto& editor = *session.globalEditor();
  auto state = baseline();
  state.overlay.maximumSizeMb = std::numeric_limits<uint32_t>::max();
  editor.reset(state);
  const auto report = session.importCommands(commands("uwfmgr overlay set-size 4294967295"));
  QCOMPARE(report.size(), 1);
  QCOMPARE(report.front().status, app::ImportResult::Status::Duplicate);
  QVERIFY(report.front().detail.contains(QStringLiteral("4294967295 MB")));
  QCOMPARE(editor.draft().overlay.maximumSizeMb, std::numeric_limits<uint32_t>::max());
  QVERIFY(editor.pendingOverlay().empty());
}

void ConfigurationImportTests::importingTheSystemValueRestoresAManualDraft_data() {
  QTest::addColumn<int>("field");
  QTest::addColumn<QString>("script");
  QTest::addColumn<QString>("finalValue");
  QTest::newRow("filter") << 0 << QStringLiteral("uwfmgr filter disable") << QStringLiteral("Disabled");
  QTest::newRow("type") << 1 << QStringLiteral("uwfmgr overlay set-type Disk") << QStringLiteral("Disk");
  QTest::newRow("maximum") << 2 << QStringLiteral("uwfmgr overlay set-size 8192") << QStringLiteral("8192 MB");
  QTest::newRow("warning") << 3 << QStringLiteral("uwfmgr overlay set-warningthreshold 1000") << QStringLiteral("1000 MB");
  QTest::newRow("critical") << 4 << QStringLiteral("uwfmgr overlay set-criticalthreshold 3000") << QStringLiteral("3000 MB");
}

void ConfigurationImportTests::importingTheSystemValueRestoresAManualDraft() {
  QFETCH(int, field);
  QFETCH(QString, script);
  QFETCH(QString, finalValue);
  app::ConfigurationEditSession session;
  auto& editor = *session.globalEditor();
  editor.reset(baseline());
  switch (field) {
    case 0:
      editor.editFilterEnabled(true);
      break;
    case 1:
      editor.editOverlayType(core::OverlayType::RAM);
      break;
    case 2:
      editor.editMaximumSize(16000);
      break;
    case 3:
      editor.editWarningThreshold(500);
      break;
    case 4:
      editor.editCriticalThreshold(2000);
      break;
    default:
      QFAIL("unknown test field");
  }
  QVERIFY(editor.pendingFilterEnabled().has_value() || !editor.pendingOverlay().empty());
  const auto report = session.importCommands(commands(script.toStdString()));
  QVERIFY(!editor.pendingFilterEnabled());
  QVERIFY(editor.pendingOverlay().empty());
  QCOMPARE(report.size(), 1);
  QCOMPARE(report.front().status, app::ImportResult::Status::Success);
  QVERIFY(report.front().detail.startsWith(QStringLiteral("Final draft ")));
  QVERIFY(report.front().detail.contains(QStringLiteral("→ ") + finalValue));
  QVERIFY(!report.front().detail.contains(QStringLiteral("Pending")));
}

void ConfigurationImportTests::importingTheOriginalVolumeProtectionRestoresAManualDraft() {
  core::VolumeInfo info;
  info.driveLetter = "Z:";
  info.volumeName = "Volume{11111111-2222-3333-4444-555555555555}";
  info.support = core::VolumeSupport::Supported;
  app::ConfigurationEditSession session;
  auto volume = session.editVolume(info, false);
  core::UwfSnapshot snapshot;
  snapshot.uwfAvailable = true;
  snapshot.elevated = true;
  snapshot.current.volumes = {{info.volumeName, "Z:", true, core::VolumeBinding::DriveLetter, std::string("Z:")}};
  snapshot.next = snapshot.current;
  volume->applySnapshot(snapshot);
  QVERIFY(volume->status()->editProtection(false));
  QVERIFY(volume->status()->pendingProtection().has_value());
  const auto report = session.importCommands(commands("uwfmgr volume protect Z:"));
  QVERIFY(!volume->status()->pendingProtection());
  QCOMPARE(report.size(), 1);
  QCOMPARE(report.front().status, app::ImportResult::Status::Success);
  QVERIFY(report.front().detail.contains(QStringLiteral("draft")));
  QVERIFY(!report.front().detail.contains(QStringLiteral("Pending")));
}

void ConfigurationImportTests::importingAnOriginalExclusionRestoresAManualDraft() {
  app::ConfigurationEditSession session;
  auto& registry = *session.registryEditor();
  const QString key = QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\DraftFixture");
  registry.setBaseline({key}, {key});
  QVERIFY(registry.removeSelection({{key, std::nullopt}}));
  QCOMPARE(registry.pendingRemoved(), QStringList{key});
  const auto report = session.importCommands(commands("uwfmgr registry add-exclusion HKEY_LOCAL_MACHINE\\SOFTWARE\\DraftFixture"));
  QVERIFY(registry.pendingAdded().isEmpty());
  QVERIFY(registry.pendingRemoved().isEmpty());
  QCOMPARE(report.size(), 1);
  QCOMPARE(report.front().status, app::ImportResult::Status::Success);
  QVERIFY(report.front().detail.contains(QStringLiteral("draft")));
  QVERIFY(!report.front().detail.contains(QStringLiteral("pending"), Qt::CaseInsensitive));
}

void ConfigurationImportTests::fileRoutingUsesTheInjectedResolver() {
  QStringList resolved;
  const app::DriveResolver resolve = [&](const std::string& path) {
    resolved.append(QString::fromStdString(path));
    return path == R"(Z:\Data)" ? std::string("Z:") : std::string{};
  };
  app::ConfigurationEditSession session(0, {}, resolve);
  const auto volume = registeredVolume(session, true);
  const auto report = session.importCommands(commands(R"(uwfmgr file add-exclusion "Z:\Unresolved"
uwfmgr file add-exclusion "Z:\Data")"));

  QCOMPARE(report.size(), 2);
  QCOMPARE(report.at(0).status, app::ImportResult::Status::Failed);
  QVERIFY(report.at(0).detail.contains(QStringLiteral("has no drive letter")));
  QCOMPARE(report.at(1).status, app::ImportResult::Status::Success);
  QCOMPARE(resolved, (QStringList{QStringLiteral("Z:\\Unresolved"), QStringLiteral("Z:\\Data")}));
  QCOMPARE(volume->files()->pendingAdded(), QStringList{QStringLiteral("Z:\\Data")});
}

void ConfigurationImportTests::unsupportedCommitResetBaselineRejectsResetModeImport() {
  app::ConfigurationEditSession session;
  core::UwfSnapshot snapshot;
  snapshot.uwfAvailable = snapshot.elevated = true;
  snapshot.current = snapshot.next = baseline();
  snapshot.current.overlay.type = snapshot.next.overlay.type = core::OverlayType::Disk;
  snapshot.current.filter.enabled = true;
  session.resetSnapshot(snapshot);
  app::OverlayPolicySnapshot policy;
  policy.transportAvailable = true;
  policy.current.filterEnabled.setValue(true);
  policy.current.overlayType.setValue(1);
  policy.current.flags.setValue(app::OverlayFlags{app::OverlayFlags::Persistent});
  policy.next = policy.current;
  policy.resetPersistentState.setValue(2);
  session.overlayPolicyEditor()->reset(policy, snapshot);
  const auto report = session.importCommands(commands("uwfmgr overlay reset-persistentstate on"));
  QCOMPARE(report.size(), 1);
  QCOMPARE(report.front().status, app::ImportResult::Status::Failed);
  QVERIFY(session.overlayPolicyEditor()->pendingChanges().empty());
}

void ConfigurationImportTests::unprotectImportStagesChangeWhenNextVolumeBaselineIsUnknown() {
  constexpr auto cId = "11111111-2222-3333-4444-555555555555";
  constexpr auto dId = "66666666-7777-8888-9999-aaaaaaaaaaaa";
  const app::DriveResolver resolveDrive = [](const std::string& p) { return p.size() >= 2 && p[1] == ':' ? p.substr(0, 2) : std::string{}; };
  app::ConfigurationEditSession session(16384, {}, resolveDrive);
  const auto c =
      session.editVolume({.driveLetter = "C:", .volumeName = compat::volumePath(cId), .fileSystem = "NTFS", .label = {}, .physical = {true, true}}, true);
  const auto d =
      session.editVolume({.driveLetter = "D:", .volumeName = compat::volumePath(dId), .fileSystem = "NTFS", .label = {}, .physical = {true, true}}, false);

  core::UwfSnapshot snapshot;
  snapshot.runtime.hormEnabled = false;
  snapshot.runtime.currentOverlayFlags = core::ObservedOverlayFlags::observed(0);
  snapshot.uwfAvailable = snapshot.elevated = true;
  snapshot.current = snapshot.next = baseline();
  snapshot.current.volumes = {{compat::volumePath(cId), "C:", true, core::VolumeBinding::VolumeId, std::string("C:")}};
  snapshot.next.volumes = snapshot.current.volumes;
  // Partial Next inventory omitting fixed disk D: without confirming D: absent:
  // baselineProtected stays unknown (nullopt) so importing unprotect D: stages a real change.
  snapshot.next.volumeInventoryComplete = false;
  session.resetSnapshot(snapshot);
  QCOMPARE(c->status()->draft().baselineProtected, std::optional{true});
  QCOMPARE(d->status()->draft().baselineProtected, std::nullopt);
  QVERIFY(d->status()->controlsEnabled());

  const auto unprotect = session.importCommands(commands("uwfmgr volume unprotect D:"));
  QCOMPARE(unprotect.size(), 1);
  QCOMPARE(unprotect.front().status, app::ImportResult::Status::Success);
  QCOMPARE(session.pendingChanges().volumeProtect, (std::map<std::string, bool>{{"D:", false}}));

  // Repeating unprotect D: now matches the already-staged draft value (Duplicate).
  const auto repeat = session.importCommands(commands("uwfmgr volume unprotect D:"));
  QCOMPARE(repeat.size(), 1);
  QCOMPARE(repeat.front().status, app::ImportResult::Status::Duplicate);

  // Importing unprotect by explicit GUID while D: is omitted from a partial Next inventory
  // must preserve the GUID selector in pendingChanges(), while exporting D: when mounted
  // and falling back to the GUID path only when no mounted drive letter is known.
  session.discardChanges(snapshot);
  const auto guidUnprotect = session.importCommands(commands(protectionCommand(false, dId)));
  QCOMPARE(guidUnprotect.size(), 1);
  QCOMPARE(guidUnprotect.front().status, app::ImportResult::Status::Success);
  QCOMPARE(session.pendingChanges().volumeProtect, (std::map<std::string, bool>{{dId, false}}));
  const auto guidPlan =
      app::planApplicationConfiguration({.changes = session.pendingConfiguration(), .snapshot = snapshot, .physicalVolumes = {c->volume(), d->volume()}});
  const auto guidScript = app::renderConfigurationScript(app::configurationChangeScript(guidPlan));
  QVERIFY2(guidScript.find("volume unprotect D:") != std::string::npos, guidScript.c_str());
  QVERIFY2(guidScript.find(dId) == std::string::npos, guidScript.c_str());
  const auto unletteredPlan = app::planApplicationConfiguration({.changes = session.pendingConfiguration(), .snapshot = snapshot});
  const auto unletteredScript = app::renderConfigurationScript(app::configurationChangeScript(unletteredPlan));
  QVERIFY2(unletteredScript.find("volume unprotect \"\\\\?\\Volume{" + std::string(dId) + "}\"") != std::string::npos, unletteredScript.c_str());

  // Removing a file exclusion while D:'s Next baseline is unknown must fail explicitly
  // (never silently report Duplicate/no-op) and block chained && commands — even if an
  // earlier command in the same draft added the same path (the host may already exclude it).
  session.discardChanges(snapshot);
  const auto unknownRemoveChain = session.importCommands(commands("uwfmgr file remove-exclusion D:\\Data && uwfmgr volume protect D:"));
  QCOMPARE(unknownRemoveChain.size(), 2);
  QCOMPARE(unknownRemoveChain.at(0).status, app::ImportResult::Status::Failed);
  QVERIFY(unknownRemoveChain.at(0).detail.contains(QStringLiteral("next-session configuration could not be confirmed")));
  QCOMPARE(unknownRemoveChain.at(1).status, app::ImportResult::Status::Failed);
  QVERIFY(unknownRemoveChain.at(1).detail.contains(QStringLiteral("prerequisite")));
  QVERIFY(session.pendingChanges().empty());

  const auto addThenRemove = session.importCommands(
      commands("uwfmgr volume protect D: && uwfmgr file add-exclusion D:\\Temp && uwfmgr file remove-exclusion D:\\Temp && uwfmgr filter disable"));
  QCOMPARE(addThenRemove.size(), 4);
  QCOMPARE(addThenRemove.at(0).status, app::ImportResult::Status::Success);
  QCOMPARE(addThenRemove.at(1).status, app::ImportResult::Status::Success);
  QCOMPARE(addThenRemove.at(2).status, app::ImportResult::Status::Failed);
  QVERIFY(addThenRemove.at(2).detail.contains(QStringLiteral("next-session configuration could not be confirmed")));
  QCOMPARE(addThenRemove.at(3).status, app::ImportResult::Status::Failed);
  QVERIFY(addThenRemove.at(3).detail.contains(QStringLiteral("prerequisite")));
  QCOMPARE(d->files()->pendingAdded(), QStringList{QStringLiteral("D:\\Temp")});
  QVERIFY(d->files()->pendingRemoved().isEmpty());

  // Confirming D: absent in the partial inventory restores known baselineProtected == false
  // so unprotect D: and remove-exclusion D:\Data both report Duplicate with no pending change.
  snapshot.next.confirmedAbsentVolumes.insert(dId);
  session.resetSnapshot(snapshot);
  QCOMPARE(d->status()->draft().baselineProtected, std::optional{false});
  const auto confirmedAbsentUnprotect = session.importCommands(commands("uwfmgr volume unprotect D:\nuwfmgr file remove-exclusion D:\\Data"));
  QCOMPARE(confirmedAbsentUnprotect.size(), 2);
  QCOMPARE(confirmedAbsentUnprotect.at(0).status, app::ImportResult::Status::Duplicate);
  QCOMPARE(confirmedAbsentUnprotect.at(1).status, app::ImportResult::Status::Duplicate);
  QVERIFY(session.pendingChanges().empty());
}

void ConfigurationImportTests::implicitOverlayAdjustmentsAreReportedOnCausingRow() {
  app::ConfigurationEditSession session(16384);
  auto& editor = *session.globalEditor();

  // 1. Switching RAM (512 MB) -> Disk implicitly clamps maximum capacity to 1024 MB.
  auto ramSmall = baseline();
  ramSmall.overlay = {.type = core::OverlayType::RAM, .maximumSizeMb = 512, .warningThresholdMb = 256, .criticalThresholdMb = 384};
  editor.reset(ramSmall);
  const auto diskReport = session.importCommands(commands("uwfmgr overlay set-type Disk"));
  QCOMPARE(diskReport.size(), 1);
  QCOMPARE(diskReport.front().status, app::ImportResult::Status::Success);
  QCOMPARE(editor.draft().overlay.maximumSizeMb, std::uint32_t{1024});
  QVERIFY(diskReport.front().detail.contains(QStringLiteral("Final draft Overlay type → Disk")));
  QVERIFY(diskReport.front().detail.contains(QStringLiteral("Final draft maximum capacity → 1024 MB")));

  // 2. Lowering critical threshold below baseline warning implicitly clamps warning threshold.
  editor.reset(baseline(500, 1000));
  const auto criticalReport = session.importCommands(commands("uwfmgr overlay set-criticalthreshold 400"));
  QCOMPARE(criticalReport.size(), 1);
  QCOMPARE(criticalReport.front().status, app::ImportResult::Status::Success);
  QCOMPARE(editor.draft().overlay.warningThresholdMb, std::uint32_t{399});
  QVERIFY(criticalReport.front().detail.contains(QStringLiteral("Final draft critical threshold → 400 MB")));
  QVERIFY(criticalReport.front().detail.contains(QStringLiteral("Final draft warning threshold → 399 MB")));
}

}  // namespace

QTEST_APPLESS_MAIN(ConfigurationImportTests)
#include "ConfigurationImportTests.moc"
