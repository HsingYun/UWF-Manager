// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QTest>
#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "application/configuration/commands/UwfmgrCommandCodec.h"
#include "application/configuration/planning/ConfigurationScript.h"
#include "application/paths/PathPolicy.h"
#include "application/uwf/adapters/UwfOverlayMaintenance.h"
#include "application/uwf/adapters/UwfReadState.h"
#include "domain/uwf/contracts/Types.h"
#include "simulation/app/ConfigurationState.h"
#include "simulation/app/SimulatedUwf.h"
#include "simulation/uwf/FakeUwfBackend.h"
#include "support/app/ConfigurationFixture.h"
#include "support/app/FileTargetFixture.h"

namespace {
QString text(const std::string& value) { return QString::fromUtf8(value); }

QStringList rendered(const std::vector<uwf::app::UwfmgrCommand>& commands) {
  QStringList result;
  result.reserve(static_cast<qsizetype>(commands.size()));
  for (const auto& command : commands) result.append(text(uwf::app::renderUwfmgrCommand(command)));
  return result;
}

uwf::core::UwfSnapshot maintenanceScriptSnapshot() {
  uwf::core::SessionSnapshot session;
  session.filter.enabled = true;
  session.overlay = {uwf::core::OverlayType::RAM, 2048, 512, 1024};
  session.volumes = {{uwf::simulation::application::fixtureVolumeCName, "C:", true, uwf::core::VolumeBinding::VolumeId, std::string("C:")}};
  return uwf::test::application::configurationSnapshot(session, session);
}

class ConfigurationScriptTests final : public QObject {
  Q_OBJECT
 private slots:
  void configurationScriptsOmitUnrepresentableTargetsAndDependencies_data();
  void configurationScriptsOmitUnrepresentableTargetsAndDependencies();
  void uwfmgrRenderingPreservesBusinessOrderAndQuoting();
  void plannedSessionRenderingPreservesFinalTargets();
  void sessionRenderingSkipsVolumesWithoutDriveLetters();
  void exactHiddenGuidProtectionIsExportedAndMergedWithoutADriveAlias();
  void guidOnlyExclusionExportsPreserveTheOwningVolumeAndLiteralSuffix();
  void fileExclusionScriptsHonorNativeSuffixBoundaries_data();
  void fileExclusionScriptsHonorNativeSuffixBoundaries();
  void bulkUnprotectExportsTheCompleteScopeIncludingOfflineRegistrations();
  void bulkUnprotectExportRequiresAnIndependentlyConfirmedValidScope();
  void typedPhasesPreservePolicyAndBulkOrderInBothScriptProducts();
  void fileCommandsRequireAnAddressThatResolvesToTheirConfigurationGuid_data();
  void fileCommandsRequireAnAddressThatResolvesToTheirConfigurationGuid();
  void configurationScriptsDescribeOmittedSettings_data();
  void configurationScriptsDescribeOmittedSettings();
  void configurationScriptsPreserveDependenciesAndArguments();
  void legacyGuardedCommandsPreserveDependenciesAndArguments();
  void nativeMaintenanceCommandsKeepCurrentActionsOutOfNextSnapshots_data();
  void nativeMaintenanceCommandsKeepCurrentActionsOutOfNextSnapshots();
  void maintenanceCommandsPreservePhaseOrderAndNeverInventFullCommit();
  void persistentResetRequestsStayOutOfOfflineConfigurationSnapshots_data();
  void persistentResetRequestsStayOutOfOfflineConfigurationSnapshots();
  void bulkAllVolumesTargetScriptAvoidsRedundantPreBulkTargetsAndDuplicateFilter();
  void bulkProtectAllTargetScriptPreservesOfflineRegisteredVolumes();
  void filterDisablePrecedesAndFilterEnableFollowsChanges();
  void volumeWithoutDriveSuppressesDependentFilterEnableOnly();
  void targetScriptPreservesPhaseOrderingWithDeferredFilterEnableAndStorageVolume();
  void targetScriptEmitsConfiguredDiskSwapfileAndOmitsUnconfirmedDiskStorage();
  void targetScriptOrdersDiskSwapfileBeforeFlagsAndPassthroughOffAfterFilterEnable();
  void volumeIdBindingEmitsGuidFileExclusionsAndRamToDiskSnapshotEmitsNormalizedFlags();
  void partialNextVolumeInventoryRefusesTargetSnapshotWithoutBlockingChangeScript();
  void configurationScriptsMatchStandaloneChangeAndTargetScripts();
  void storageScriptPrefersFreshMaintenanceSnapshotAndFallsBackToGuidOnDriveConflict();
};

void ConfigurationScriptTests::persistentResetRequestsStayOutOfOfflineConfigurationSnapshots_data() {
  QTest::addColumn<bool>("clear");
  QTest::newRow("schedule-clear") << true;
  QTest::newRow("cancel-clear") << false;
}

void ConfigurationScriptTests::persistentResetRequestsStayOutOfOfflineConfigurationSnapshots() {
  QFETCH(bool, clear);
  using namespace uwf;
  using namespace uwf::app;
  ConfigurationPlan plan;
  plan.snapshot = maintenanceScriptSnapshot();
  plan.snapshot.current.overlay.type = plan.snapshot.next.overlay.type = core::OverlayType::Disk;
  plan.snapshot.runtime.currentOverlayFlags = core::ObservedOverlayFlags::observed(OverlayFlags::Persistent);
  auto& policy = plan.policySnapshot;
  policy.transportAvailable = true;
  policy.current.filterEnabled.setValue(true);
  policy.current.overlayType.setValue(1);
  policy.current.flags.setValue(OverlayFlags{OverlayFlags::Persistent});
  policy.next = policy.current;
  policy.resetPersistentState.setValue(clear ? 0 : 1);
  plan.overlayPolicy.reset = clear ? PersistentReset::Clear : PersistentReset::Preserve;
  plan.changes.addRegistryExclusions = {"HKEY_LOCAL_MACHINE\\SOFTWARE\\ResetExport"};

  const auto pending = configurationChangeScript(plan);
  QVERIFY(pending.exportSupported);
  QCOMPARE(pending.commands.size(), std::size_t{2});
  const auto reset = std::ranges::find(pending.commands, UwfmgrKind::OverlayResetPersistentState, &UwfmgrCommand::kind);
  QVERIFY(reset != pending.commands.end());
  QCOMPARE(reset->args, std::vector<std::string>{clear ? "on" : "off"});
  // Cancellation must precede other writes; scheduling follows the settings.
  QCOMPARE(reset - pending.commands.begin(), clear ? std::ptrdiff_t{1} : std::ptrdiff_t{0});
  QVERIFY(std::ranges::none_of(pending.omissions, [](const auto& omission) { return omission.kind == ConfigurationScriptOmissionKind::CurrentSessionAction; }));

  const auto next = configurationTargetScript(plan);
  QVERIFY(next.exportSupported);
  QVERIFY(!next.commands.empty());
  QCOMPARE(std::ranges::count(next.commands, UwfmgrKind::OverlayResetPersistentState, &UwfmgrCommand::kind), std::ptrdiff_t{0});
  QCOMPARE(std::ranges::count(next.commands, UwfmgrKind::RegistryAddExclusion, &UwfmgrCommand::kind), std::ptrdiff_t{1});
  QCOMPARE(std::ranges::count(next.commands, UwfmgrKind::OverlaySetType, &UwfmgrCommand::kind), std::ptrdiff_t{1});
  QCOMPARE(std::ranges::count(next.commands, UwfmgrKind::OverlaySetSize, &UwfmgrCommand::kind), std::ptrdiff_t{1});
  QCOMPARE(std::ranges::count(next.omissions, ConfigurationScriptOmissionKind::CurrentSessionAction, &ConfigurationScriptOmission::kind), std::ptrdiff_t{1});
  for (const auto& product : {pending, next}) {
    auto parsed = parseUwfmgrText(renderConfigurationScript(product));
    std::erase_if(parsed, [](const auto& command) { return command.parseError == ParseError::Comment; });
    QCOMPARE(parsed.size(), product.commands.size());
    for (std::size_t index = 0; index < parsed.size(); ++index) {
      QCOMPARE(product.commands[index].requiresPrevious, index != 0);
      QCOMPARE(parsed[index].parseError, ParseError::None);
      QCOMPARE(parsed[index].kind, product.commands[index].kind);
      QCOMPARE(parsed[index].args, product.commands[index].args);
      QCOMPARE(parsed[index].requiresPrevious, index != 0);
    }
  }
  // An observed reset request is not an exportable action without explicit intent.
  plan.overlayPolicy.reset.reset();
  for (const auto& product : {configurationChangeScript(plan), configurationTargetScript(plan)}) {
    QCOMPARE(std::ranges::count(product.commands, UwfmgrKind::OverlayResetPersistentState, &UwfmgrCommand::kind), std::ptrdiff_t{0});
    QVERIFY(
        std::ranges::none_of(product.omissions, [](const auto& omission) { return omission.kind == ConfigurationScriptOmissionKind::CurrentSessionAction; }));
  }
}

void ConfigurationScriptTests::nativeMaintenanceCommandsKeepCurrentActionsOutOfNextSnapshots_data() {
  QTest::addColumn<int>("operation");
  QTest::newRow("disable-HORM") << 0;
  QTest::newRow("enable-HORM") << 1;
  QTest::newRow("FullCommit") << 2;
  QTest::newRow("storage-location") << 3;
}

void ConfigurationScriptTests::nativeMaintenanceCommandsKeepCurrentActionsOutOfNextSnapshots() {
  QFETCH(int, operation);
  using namespace uwf;
  using namespace uwf::app;
  ConfigurationPlan plan;
  plan.snapshot = maintenanceScriptSnapshot();
  plan.snapshot.current.overlay.type = core::OverlayType::RAM;
  plan.snapshot.runtime.currentOverlayFlags = core::ObservedOverlayFlags::observed(OverlayFlags::ReadOnlyMedia);
  plan.snapshot.runtime.hormEnabled = operation == 0;
  plan.snapshot.runtime.romDisposition = operation == 0 ? 2u : 0u;
  const auto kind = operation == 0   ? UwfmgrKind::FilterDisableHorm
                    : operation == 1 ? UwfmgrKind::FilterEnableHorm
                    : operation == 2 ? UwfmgrKind::OverlayCommit
                                     : UwfmgrKind::VolumeCreateSwapfile;
  if (operation < 2)
    plan.maintenance.hormEnabled = operation == 1;
  else if (operation == 2)
    plan.maintenance.fullCommit = true;
  else {
    plan.snapshot.current.filter.enabled = false;
    plan.snapshot.runtime.currentOverlayFlags = core::ObservedOverlayFlags::observed(0);
    plan.maintenance.storageVolume = QString::fromLatin1(uwf::simulation::application::fixtureVolumeDName);
    auto& observed = plan.maintenanceSnapshot.emplace();
    observed.runtime.fullCommit = false;
    observed.runtime.hormEnabled = false;
    plan.policySnapshot.current.filterEnabled.setValue(false);
    plan.policySnapshot.next.overlayType.setValue(static_cast<int>(core::OverlayType::RAM));
    plan.policySnapshot.current.overlayType.setValue(static_cast<int>(core::OverlayType::RAM));
    plan.policySnapshot.next.flags.setValue(OverlayFlags{0});
    plan.policySnapshot.current.flags.setValue(OverlayFlags{0});
    observed.storage.maximumOverlaySize = plan.snapshot.next.overlay.maximumSizeMb;
    observed.storage.volumes = std::vector<OverlaySwapVolume>{{*plan.maintenance.storageVolume, QStringLiteral("D:"), {}, 0, true, {}, {}}};
  }
  const auto pending = configurationChangeScript(plan);
  QVERIFY(pending.exportSupported);
  QCOMPARE(pending.commands.size(), std::size_t{1});
  QCOMPARE(pending.commands.front().kind, kind);
  QVERIFY(!pending.commands.front().requiresPrevious);
  QVERIFY(std::ranges::none_of(pending.omissions, [](const auto& omission) {
    return omission.kind == ConfigurationScriptOmissionKind::IncompleteVolumeScope || omission.kind == ConfigurationScriptOmissionKind::CurrentSessionAction;
  }));
  if (operation == 3) {
    QCOMPARE(pending.commands.front().args, std::vector<std::string>{"D:"});
  }
  auto parsed = parseUwfmgrText(renderConfigurationScript(pending));
  std::erase_if(parsed, [](const auto& command) { return command.parseError == ParseError::Comment; });
  QCOMPARE(parsed.size(), pending.commands.size());
  QCOMPARE(parsed.front().parseError, ParseError::None);
  QCOMPARE(parsed.front().kind, kind);
  QCOMPARE(parsed.front().args, pending.commands.front().args);

  const auto next = configurationTargetScript(plan);
  QVERIFY(next.exportSupported);
  QCOMPARE(std::ranges::count(next.commands, kind, &UwfmgrCommand::kind), operation == 3 ? std::ptrdiff_t{1} : std::ptrdiff_t{0});
  QCOMPARE(std::ranges::any_of(next.omissions, [](const auto& omission) { return omission.kind == ConfigurationScriptOmissionKind::CurrentSessionAction; }),
           operation != 3);
  QVERIFY(std::ranges::none_of(next.commands, [](const auto& command) {
    return command.kind == UwfmgrKind::FilterEnableHorm || command.kind == UwfmgrKind::FilterDisableHorm || command.kind == UwfmgrKind::OverlayCommit;
  }));
  QVERIFY(!configurationScriptScope(next).empty());
}

void ConfigurationScriptTests::maintenanceCommandsPreservePhaseOrderAndNeverInventFullCommit() {
  using namespace uwf;
  using namespace uwf::app;
  ConfigurationPlan plan;
  plan.snapshot = maintenanceScriptSnapshot();
  plan.snapshot.current.filter.enabled = false;
  plan.maintenance.storageVolume = QString::fromLatin1(uwf::simulation::application::fixtureVolumeDName);
  plan.maintenance.hormEnabled = false;
  plan.changes.addRegistryExclusions = {"HKEY_LOCAL_MACHINE\\SOFTWARE\\ExportOrder"};
  auto& observed = plan.maintenanceSnapshot.emplace();
  observed.runtime.fullCommit = false;
  observed.runtime.hormEnabled = false;
  plan.policySnapshot.current.filterEnabled.setValue(false);
  plan.policySnapshot.next.overlayType.setValue(static_cast<int>(core::OverlayType::RAM));
  plan.policySnapshot.current.overlayType.setValue(static_cast<int>(core::OverlayType::RAM));
  plan.policySnapshot.next.flags.setValue(OverlayFlags{0});
  plan.policySnapshot.current.flags.setValue(OverlayFlags{0});
  observed.storage.maximumOverlaySize = plan.snapshot.next.overlay.maximumSizeMb;
  observed.storage.volumes = std::vector<OverlaySwapVolume>{{*plan.maintenance.storageVolume, QStringLiteral("D:"), {}, 0, true, {}, {}}};
  const auto script = configurationChangeScript(plan);
  const auto position = [&](const UwfmgrKind kind) { return std::ranges::find(script.commands, kind, &UwfmgrCommand::kind) - script.commands.begin(); };
  QVERIFY(position(UwfmgrKind::FilterDisableHorm) < static_cast<std::ptrdiff_t>(script.commands.size()));
  QVERIFY(position(UwfmgrKind::RegistryAddExclusion) < position(UwfmgrKind::VolumeCreateSwapfile));
  QVERIFY(position(UwfmgrKind::VolumeCreateSwapfile) < position(UwfmgrKind::FilterDisableHorm));
  QCOMPARE(std::ranges::count(script.commands, UwfmgrKind::OverlayCommit, &UwfmgrCommand::kind), std::ptrdiff_t{0});
  for (std::size_t index = 0; index < script.commands.size(); ++index) QCOMPARE(script.commands[index].requiresPrevious, index != 0);
  auto parsed = parseUwfmgrText(renderConfigurationScript(script));
  std::erase_if(parsed, [](const auto& command) { return command.parseError == ParseError::Comment; });
  QCOMPARE(parsed.size(), script.commands.size());
  for (std::size_t index = 0; index < parsed.size(); ++index) {
    QCOMPARE(parsed[index].parseError, ParseError::None);
    QCOMPARE(parsed[index].kind, script.commands[index].kind);
    QCOMPARE(parsed[index].requiresPrevious, index != 0);
  }
  // A known FullCommit state never creates a one-shot command in either export.
  plan.maintenance = {};
  plan.maintenanceSnapshot.reset();
  plan.snapshot.runtime.fullCommit = true;
  plan.snapshot.runtime.romDisposition = 4;
  for (const auto& product : {configurationChangeScript(plan), configurationTargetScript(plan)})
    QCOMPARE(std::ranges::count(product.commands, UwfmgrKind::OverlayCommit, &UwfmgrCommand::kind), std::ptrdiff_t{0});
}

void ConfigurationScriptTests::fileCommandsRequireAnAddressThatResolvesToTheirConfigurationGuid_data() {
  QTest::addColumn<bool>("loose");
  QTest::addColumn<QString>("physical");
  QTest::addColumn<bool>("fileExportable");
  QTest::newRow("loose-volume-moved-to-new-letter") << true << QStringLiteral("E:") << true;
  QTest::newRow("tight-volume-moved-to-new-letter") << false << QStringLiteral("E:") << true;
  QTest::newRow("loose-letter-still-matches") << true << QStringLiteral("D:") << true;
  QTest::newRow("loose-unmounted-volume") << true << QString{} << true;
  QTest::newRow("tight-unmounted-volume") << false << QString{} << true;
}
void ConfigurationScriptTests::fileCommandsRequireAnAddressThatResolvesToTheirConfigurationGuid() {
  QFETCH(bool, loose);
  QFETCH(QString, physical);
  QFETCH(bool, fileExportable);
  using namespace uwf;
  using namespace uwf::app;
  const std::string id = test::application::fixtureVolumeId;
  const std::string name = uwf::simulation::application::fixtureVolumeCName;
  const auto address = physical.toStdString();
  ConfigurationPlan plan;
  plan.snapshot.next.overlay = {core::OverlayType::RAM, 2048, 512, 1024};
  plan.snapshot.next.volumes = {{name, "D:", true, loose ? core::VolumeBinding::DriveLetter : core::VolumeBinding::VolumeId, physical.toStdString()}};
  plan.snapshot.next.fileExclusions[name] = {"\\Before"};
  plan.changes.volumeProtect[id] = false;
  plan.changes.addFileExclusions[id] = {address + "\\After"};
  for (const auto& script : {configurationChangeScript(plan), configurationTargetScript(plan)}) {
    QVERIFY(script.exportSupported);
    QCOMPARE(std::ranges::count(script.commands, UwfmgrKind::VolumeProtect, &UwfmgrCommand::kind), std::ptrdiff_t{0});
    QCOMPARE(std::ranges::count(script.commands, UwfmgrKind::VolumeUnprotect, &UwfmgrCommand::kind), std::ptrdiff_t{1});
    const auto unprotect = std::ranges::find(script.commands, UwfmgrKind::VolumeUnprotect, &UwfmgrCommand::kind);
    QCOMPARE(unprotect->args, std::vector<std::string>{address.empty() ? compat::volumePath(id) : address});
    const auto files = std::ranges::count(script.commands, UwfmgrKind::FileAddExclusion, &UwfmgrCommand::kind);
    QCOMPARE(files > 0, fileExportable);
    for (const auto& command : script.commands)
      if (command.kind == UwfmgrKind::FileAddExclusion) {
        QVERIFY(!command.args.empty());
        const auto expectedPrefix = address.empty() ? compat::volumePath(id) : address + "\\";
        QVERIFY2(command.args.front().starts_with(expectedPrefix),
                 qPrintable(QStringLiteral("expected prefix %1, got %2")
                                .arg(QString::fromStdString(expectedPrefix), QString::fromStdString(command.args.front()))));
      }
    const auto omission =
        std::ranges::find_if(script.omissions, [](const auto& value) { return value.kind == ConfigurationScriptOmissionKind::VolumeWithoutDrive; });
    QCOMPARE(omission == script.omissions.end(), fileExportable);
  }
}

void ConfigurationScriptTests::guidOnlyExclusionExportsPreserveTheOwningVolumeAndLiteralSuffix() {
  using namespace uwf;
  using namespace uwf::app;
  const std::string id = test::application::fixtureVolumeId;
  const auto root = compat::volumePath(id);
  const auto raw = compat::volumePath(test::application::otherFixtureVolumeId) + "Data\\..\\Keep ";
  ConfigurationPlan plan;
  plan.snapshot.next.overlay = {core::OverlayType::RAM, 2048, 512, 1024};
  plan.snapshot.next.volumes = {{uwf::simulation::application::fixtureVolumeCName, "C:", true, core::VolumeBinding::VolumeId, std::string{}}};
  plan.snapshot.next.fileExclusions[uwf::simulation::application::fixtureVolumeCName] = {"\\Data", raw};
  plan.changes.addFileExclusions[id] = {root + "Data"};
  const auto script = configurationTargetScript(plan);
  QStringList suffixes;
  for (const auto& command : script.commands) {
    if (command.kind != UwfmgrKind::FileAddExclusion) continue;
    const auto parsed = paths::splitVolumeFilePath(QString::fromStdString(command.args.front()));
    QVERIFY(parsed);
    QCOMPARE(parsed->volume, id);
    suffixes.append(parsed->relativePath);
  }
  QCOMPARE(suffixes.size(), qsizetype{2});
  QVERIFY(suffixes.contains(QStringLiteral("\\Data")));
  QVERIFY(suffixes.contains(QString::fromStdString(raw)));
  QVERIFY(std::ranges::none_of(script.omissions, [](const auto& value) { return value.kind == ConfigurationScriptOmissionKind::VolumeWithoutDrive; }));
}

void ConfigurationScriptTests::fileExclusionScriptsHonorNativeSuffixBoundaries_data() {
  QTest::addColumn<bool>("provider");
  QTest::addColumn<bool>("guid");
  QTest::addColumn<QString>("body");
  QTest::addColumn<bool>("exportable");
  struct Body {
    const char* name;
    QString text;
    bool exportable;
  };
  const auto astral = QStringLiteral("\U0001F680");
  const std::array bodies{
      Body{"empty", {}, false},
      Body{"rootless", QStringLiteral("Data"), true},
      Body{"260-units", QStringLiteral("\\") + QString(259, u'x'), true},
      Body{"261-units", QStringLiteral("\\") + QString(260, u'x'), false},
      Body{"non-BMP-260-units", QStringLiteral("\\") + astral.repeated(129) + u'x', true},
      Body{"non-BMP-261-units", QStringLiteral("\\") + astral.repeated(130), false},
      Body{"extended-260-units", QStringLiteral(R"(\\?\)") + QString(256, u'x'), true},
      Body{"extended-261-units", QStringLiteral(R"(\\?\)") + QString(257, u'x'), false},
      Body{"literal-guid", QString::fromStdString(uwf::compat::volumePath(uwf::test::application::otherFixtureVolumeId)) + QStringLiteral("Data\\..\\Keep "),
           true}};
  for (const bool provider : {false, true})
    for (const bool guid : {false, true})
      for (const auto& body : bodies) {
        const auto row = QStringLiteral("%1/%2/%3")
                             .arg(provider ? QStringLiteral("provider") : QStringLiteral("pending"), guid ? QStringLiteral("guid") : QStringLiteral("drive"),
                                  QString::fromLatin1(body.name));
        QTest::newRow(qUtf8Printable(row)) << provider << guid << body.text << body.exportable;
      }
}

void ConfigurationScriptTests::fileExclusionScriptsHonorNativeSuffixBoundaries() {
  QFETCH(bool, provider);
  QFETCH(bool, guid);
  QFETCH(QString, body);
  QFETCH(bool, exportable);
  using namespace uwf;
  using namespace uwf::app;
  const std::string id = test::application::fixtureVolumeId;
  const auto root = compat::volumePath(id);
  const auto address = guid ? root.substr(0, root.size() - 1) : std::string("C:");
  const auto argument = address + body.toStdString();
  ConfigurationPlan plan;
  plan.snapshot.next.overlay = {core::OverlayType::RAM, 2048, 512, 1024};
  plan.snapshot.next.volumes = {
      {uwf::simulation::application::fixtureVolumeCName, "C:", true, guid ? core::VolumeBinding::VolumeId : core::VolumeBinding::DriveLetter,
       guid ? std::string{} : std::string("C:")}};
  if (provider)
    plan.snapshot.next.fileExclusions[uwf::simulation::application::fixtureVolumeCName] = {body.toStdString()};
  else
    plan.changes.addFileExclusions[id] = {argument};
  std::vector<ConfigurationScript> products{configurationTargetScript(plan)};
  if (!provider) products.push_back(configurationChangeScript(plan));
  for (const auto& script : products) {
    QCOMPARE(std::ranges::count(script.commands, UwfmgrKind::FileAddExclusion, &UwfmgrCommand::kind), exportable ? std::ptrdiff_t{1} : std::ptrdiff_t{0});
    const auto omitted =
        std::ranges::any_of(script.omissions, [](const auto& value) { return value.kind == ConfigurationScriptOmissionKind::VolumeWithoutDrive; });
    QCOMPARE(omitted, !exportable);
    if (!exportable) continue;
    const auto command = std::ranges::find(script.commands, UwfmgrKind::FileAddExclusion, &UwfmgrCommand::kind);
    QCOMPARE(command->args, std::vector<std::string>{argument});
    const auto parsedAddress = paths::splitVolumeFilePath(QString::fromStdString(command->args.front()));
    QVERIFY(parsedAddress);
    QCOMPARE(parsedAddress->volume, guid ? id : std::string("C:"));
    QCOMPARE(parsedAddress->relativePath, body);
    const auto parsedScript = parseUwfmgrText(renderConfigurationScript(script));
    const auto roundTripped = std::ranges::find(parsedScript, UwfmgrKind::FileAddExclusion, &UwfmgrCommand::kind);
    QVERIFY(roundTripped != parsedScript.end());
    QCOMPARE(roundTripped->parseError, ParseError::None);
    QCOMPARE(roundTripped->args, command->args);
  }
}

void ConfigurationScriptTests::typedPhasesPreservePolicyAndBulkOrderInBothScriptProducts() {
  using namespace uwf;
  using namespace uwf::app;
  core::UwfSnapshot snapshot;
  snapshot.uwfAvailable = snapshot.elevated = true;
  snapshot.next.overlay = {.type = core::OverlayType::RAM, .maximumSizeMb = 2048, .warningThresholdMb = 512, .criticalThresholdMb = 1024};
  snapshot.next.volumes = {{uwf::simulation::application::fixtureVolumeCName, "C:", false, core::VolumeBinding::VolumeId, std::string("C:")}};
  OverlayPolicySnapshot policy;
  policy.transportAvailable = true;
  policy.current.filterEnabled.setValue(false);
  policy.current.overlayType.setValue(0);
  policy.current.flags.setValue(OverlayFlags{0});
  policy.next = policy.current;
  policy.next.flags.setValue(OverlayFlags{OverlayFlags::ReadOnlyMedia});
  policy.resetPersistentState.setValue(0);
  ConfigurationChanges changes;
  changes.settings.setOverlay.type = core::OverlayType::Disk;
  changes.settings.volumeProtect["C:"] = false;
  changes.overlayPolicy = {.persistent = true, .readOnlyMedia = false};
  changes.maintenance.allVolumesProtected = true;
  const auto plan = planApplicationConfiguration({changes, snapshot, policy});
  for (const auto& script : {configurationChangeScript(plan), configurationTargetScript(plan)}) {
    QVERIFY(script.exportSupported);
    const auto position = [&](const UwfmgrKind kind) { return std::ranges::find(script.commands, kind, &UwfmgrCommand::kind) - script.commands.begin(); };
    QVERIFY(position(UwfmgrKind::OverlaySetReadOnlyMedia) < position(UwfmgrKind::OverlaySetType));
    QVERIFY(position(UwfmgrKind::OverlaySetType) < position(UwfmgrKind::OverlaySetPersistent));
    QVERIFY(position(UwfmgrKind::OverlaySetPersistent) < position(UwfmgrKind::VolumeProtectAll));
    QCOMPARE(script.commands.back().kind, UwfmgrKind::VolumeUnprotect);
    QCOMPARE(script.commands.back().args, std::vector<std::string>{"C:"});
    QVERIFY(position(UwfmgrKind::VolumeProtectAll) < static_cast<std::ptrdiff_t>(script.commands.size() - 1));
    QCOMPARE(std::ranges::count(script.commands, UwfmgrKind::VolumeProtectAll, &UwfmgrCommand::kind), std::ptrdiff_t{1});
    for (std::size_t index = 0; index < script.commands.size(); ++index) QCOMPARE(script.commands[index].requiresPrevious, index != 0);
  }
}

void ConfigurationScriptTests::bulkUnprotectExportsTheCompleteScopeIncludingOfflineRegistrations() {
  using namespace uwf;
  using Fake = uwf::simulation::FakeUwfBackend;
  const std::string mounted = "11111111-2222-3333-4444-555555555555", offline = "66666666-7777-8888-9999-aaaaaaaaaaaa";
  Fake::State state;
  state.next.volumes.emplace(mounted, Fake::VolumeConfiguration{.volume = {mounted, "C:", true, true, false}, .fileExclusions = {}});
  state.next.volumes.emplace(offline, Fake::VolumeConfiguration{.volume = {offline, "C:", true, false, false}, .fileExclusions = {}});
  state.runtime.host.fileMaintenancePrefixes[mounted] = "C:";
  state.runtime.host.fileMaintenancePrefixes[offline] = "";
  auto system = uwf::simulation::makeSimulatedUwf(std::make_shared<Fake>(state));
  app::ConfigurationPlan plan;
  plan.snapshot = app::publishedUwfSnapshot(system->state(), app::UwfCapability::Available, true, {});
  QCOMPARE(plan.snapshot.next.volumes.size(), std::size_t{2});
  QCOMPARE(compat::parseVolumeId(plan.snapshot.next.volumes.front().volumeName), std::optional<std::string>{mounted});
  plan.setOverlayObservations(plan.policySnapshot, app::uwfOverlayMaintenance(system)->observe());
  QVERIFY(plan.maintenanceSnapshot->bulkProtection.unprotectAll.targetVolumes.has_value());
  QCOMPARE(plan.maintenanceSnapshot->bulkProtection.unprotectAll.targetVolumes->size(), std::size_t{2});
  plan.maintenance.allVolumesProtected = false;
  for (const auto& script : {app::configurationChangeScript(plan), app::configurationTargetScript(plan)}) {
    QVERIFY(script.exportSupported);
    std::vector<std::string> unprotected;
    for (const auto& command : script.commands)
      if (command.kind == app::UwfmgrKind::VolumeUnprotect) unprotected.push_back(command.args.front());
    QCOMPARE(unprotected, (std::vector<std::string>{"C:", compat::volumePath(offline)}));
    const auto output = app::renderConfigurationScript(script);
    QVERIFY(output.find("uwfmgr.exe volume unprotect C:\r\n") != std::string::npos);
    QVERIFY(output.find("uwfmgr.exe volume unprotect \"\\\\?\\Volume{" + offline + "}\"\r\n") != std::string::npos);
    QVERIFY(output.find(mounted) == std::string::npos);
    QVERIFY(output.find(" && ") == std::string::npos);
    auto parsed = app::parseUwfmgrText(output);
    std::erase_if(parsed, [](const auto& command) { return command.parseError == app::ParseError::Comment; });
    QCOMPARE(parsed.size(), script.commands.size());
    for (const auto& command : parsed) QCOMPARE(command.parseError, app::ParseError::None);
  }
}

void ConfigurationScriptTests::bulkUnprotectExportRequiresAnIndependentlyConfirmedValidScope() {
  using namespace uwf;
  app::ConfigurationPlan plan;
  plan.snapshot.uwfAvailable = true;
  plan.snapshot.next.volumes = {{uwf::simulation::application::fixtureVolumeCName, "C:", true, core::VolumeBinding::VolumeId, std::string("C:")}};
  plan.maintenance.allVolumesProtected = false;
  const auto check = [&](const bool supported) {
    for (const auto& script : {app::configurationChangeScript(plan), app::configurationTargetScript(plan)}) {
      QCOMPARE(script.exportSupported, supported);
      if (!supported) {
        QVERIFY(std::ranges::none_of(script.commands, [](const auto& command) { return command.kind == app::UwfmgrKind::VolumeUnprotect; }));
        QVERIFY(std::ranges::any_of(script.omissions,
                                    [](const auto& omission) { return omission.kind == app::ConfigurationScriptOmissionKind::IncompleteVolumeScope; }));
      }
    }
  };
  check(false);  // A readable settings projection is not a complete scope.
  plan.maintenanceSnapshot.emplace();
  check(false);  // Unobserved target scope does not establish completeness.
  plan.maintenanceSnapshot->bulkProtection.unprotectAll.targetVolumes =
      std::vector<QString>{QString::fromLatin1(uwf::simulation::application::fixtureVolumeCName), QStringLiteral("invalid-volume")};
  check(false);
  plan.maintenanceSnapshot->bulkProtection.unprotectAll.targetVolumes = std::vector<QString>{};
  plan.snapshot.next.volumes.clear();
  check(true);  // An explicitly complete empty registry is a valid no-op.
}

void ConfigurationScriptTests::exactHiddenGuidProtectionIsExportedAndMergedWithoutADriveAlias() {
  using namespace uwf;
  const std::string first = "11111111-2222-3333-4444-555555555555", second = "66666666-7777-8888-9999-aaaaaaaaaaaa";
  app::ConfigurationPlan plan;
  plan.snapshot.uwfAvailable = true;
  plan.snapshot.next.volumes = {{"Volume{" + first + "}", {}, false, core::VolumeBinding::VolumeId},
                                {"Volume{" + second + "}", {}, true, core::VolumeBinding::VolumeId}};
  plan.changes.volumeProtect[first] = true;
  plan.changes.volumeProtect[second] = false;
  for (const auto& script : {app::configurationChangeScript(plan), app::configurationTargetScript(plan)}) {
    QVERIFY(script.exportSupported);
    std::vector<app::UwfmgrCommand> protection;
    for (const auto& command : script.commands)
      if (command.kind == app::UwfmgrKind::VolumeProtect || command.kind == app::UwfmgrKind::VolumeUnprotect) protection.push_back(command);
    QCOMPARE(protection.size(), std::size_t{2});
    QCOMPARE(protection[0].kind, app::UwfmgrKind::VolumeProtect);
    QCOMPARE(protection[0].args, std::vector<std::string>{compat::volumePath(first)});
    QCOMPARE(protection[1].kind, app::UwfmgrKind::VolumeUnprotect);
    QCOMPARE(protection[1].args, std::vector<std::string>{compat::volumePath(second)});
    for (const auto& command : protection) {
      const auto rendered = app::renderUwfmgrCommand(command);
      QVERIFY(rendered.find("\"\\\\?\\Volume{") != std::string::npos);
      const auto parsed = app::parseUwfmgrText(rendered);
      QCOMPARE(parsed[0].parseError, app::ParseError::None);
      QCOMPARE(parsed[0].args, command.args);
    }
    QVERIFY(
        std::ranges::none_of(script.omissions, [](const auto& omission) { return omission.kind == app::ConfigurationScriptOmissionKind::VolumeWithoutDrive; }));
  }
}

void ConfigurationScriptTests::configurationScriptsOmitUnrepresentableTargetsAndDependencies_data() {
  QTest::addColumn<int>("control");
  QTest::addColumn<bool>("registry");
  QTest::addColumn<bool>("target");
  QTest::addColumn<bool>("chained");
  for (int control = 0; control <= 0x7f; ++control) {
    if (control >= 0x20 && control != 0x7f) continue;
    for (const bool registry : {false, true})
      for (const bool target : {false, true})
        for (const bool chained : {false, true})
          QTest::newRow(qPrintable(QStringLiteral("control-%1-registry-%2-target-%3-chained-%4").arg(control).arg(registry).arg(target).arg(chained)))
              << control << registry << target << chained;
  }
}

void ConfigurationScriptTests::configurationScriptsOmitUnrepresentableTargetsAndDependencies() {
  QFETCH(int, control);
  QFETCH(bool, registry);
  QFETCH(bool, target);
  QFETCH(bool, chained);
  using namespace uwf::app;
  const auto prefix = std::string(registry ? "HKLM\\SOFTWARE\\" : "C:\\Data\\");
  const auto unsafe = prefix + static_cast<char>(control) + "UWF_OMITTED_TARGET";
  const auto safe = prefix + "SafeTarget";
  UwfmgrCommand manualCommand;
  manualCommand.kind = registry ? UwfmgrKind::RegistryAddExclusion : UwfmgrKind::FileAddExclusion;
  manualCommand.args = {unsafe};
  const ConfigurationScript manual{{manualCommand}, {}};
  QVERIFY_THROWS_EXCEPTION(std::invalid_argument, (void)renderConfigurationScript(manual));
  ConfigurationPlan plan;
  plan.policySnapshot.transportAvailable = chained;
  plan.snapshot.next.overlay = {uwf::core::OverlayType::RAM, 1024, 512, 768};
  plan.snapshot.next.volumes = {{uwf::simulation::application::fixtureVolumeCName, "C:", true, uwf::core::VolumeBinding::VolumeId, std::string("C:")}};
  if (target) {
    if (registry)
      plan.snapshot.next.registryExclusions = {unsafe, safe};
    else
      plan.snapshot.next.fileExclusions[uwf::simulation::application::fixtureVolumeCName] = {unsafe.substr(2), safe.substr(2)};
  } else if (registry)
    plan.changes.addRegistryExclusions = {unsafe, safe};
  else
    plan.changes.addFileExclusions["C:"] = {unsafe, safe};
  const auto product = target ? configurationTargetScript(plan) : configurationChangeScript(plan);
  const auto countOmission = [&](ConfigurationScriptOmissionKind kind) {
    return std::ranges::count_if(product.omissions, [kind](const auto& omission) { return omission.kind == kind; });
  };
  QCOMPARE(countOmission(ConfigurationScriptOmissionKind::UnrepresentableArgument), 1);
  QCOMPARE(countOmission(ConfigurationScriptOmissionKind::DependentCommand), chained ? 1 : 0);
  const auto kind = registry ? UwfmgrKind::RegistryAddExclusion : UwfmgrKind::FileAddExclusion;
  QCOMPARE(std::ranges::count_if(product.commands, [kind](const auto& command) { return command.kind == kind; }), chained ? 0 : 1);
  if (!chained) {
    const auto kept = std::ranges::find_if(product.commands, [kind](const auto& command) { return command.kind == kind; });
    QCOMPARE(kept->args, std::vector<std::string>{safe});
    QVERIFY(!kept->requiresPrevious);
  }
  const auto rendered = renderConfigurationScript(product);
  QVERIFY(rendered.find("UWF_OMITTED_TARGET") == std::string::npos);
  const auto scope = configurationScriptScope(product);
  QVERIFY(scope.find("Settings with control characters in paths or names") != std::string::npos);
  QCOMPARE(scope.find("Commands that depend on omitted settings") != std::string::npos, chained);
  auto parsed = parseUwfmgrText(rendered);
  std::erase_if(parsed, [](const auto& command) { return command.parseError == ParseError::Comment; });
  QCOMPARE(parsed.size(), product.commands.size());
  for (std::size_t index = 0; index < parsed.size(); ++index) {
    QCOMPARE(parsed[index].parseError, ParseError::None);
    QCOMPARE(parsed[index].kind, product.commands[index].kind);
    QCOMPARE(parsed[index].args, product.commands[index].args);
    QCOMPARE(parsed[index].requiresPrevious, product.commands[index].requiresPrevious);
  }
}

void ConfigurationScriptTests::uwfmgrRenderingPreservesBusinessOrderAndQuoting() {
  uwf::core::PendingChanges changes;
  changes.setFilterEnabled = true;
  changes.setOverlay.type = uwf::core::OverlayType::Disk;
  changes.setOverlay.maximumSizeMb = 8192;
  changes.setOverlay.warningThresholdMb = 4096;
  changes.setOverlay.criticalThresholdMb = 6144;
  changes.volumeProtect["C:"] = true;
  changes.volumeBindings["C:"] = uwf::core::VolumeBinding::VolumeId;
  changes.addFileExclusions["C:"] = {R"(C:\Program Files\Demo)"};
  changes.removeFileExclusions["C:"] = {R"(C:\Old)"};
  changes.addRegistryExclusions = {R"(HKEY_LOCAL_MACHINE\Software\Demo App)"};
  changes.removeRegistryExclusions = {R"(HKEY_LOCAL_MACHINE\System\Demo)"};
  changes.setPersistDomainSecretKey = true;

  const uwf::core::OverlayConfig baseline{uwf::core::OverlayType::RAM, 4096, 2048, 3072};
  uwf::app::ConfigurationPlan plan;
  plan.changes = changes;
  plan.snapshot.next.overlay = baseline;
  plan.snapshot.next.volumes = {{uwf::simulation::application::fixtureVolumeCName, "C:", false, uwf::core::VolumeBinding::DriveLetter, std::string("C:")}};
  QCOMPARE(rendered(uwf::app::configurationChangeScript(plan).commands),
           QStringList({"uwfmgr.exe overlay set-size 8192", "uwfmgr.exe overlay set-type Disk", "uwfmgr.exe overlay set-criticalthreshold 6144",
                        "uwfmgr.exe overlay set-warningthreshold 4096", "uwfmgr.exe volume protect C:",
                        "uwfmgr.exe file add-exclusion \"C:\\Program Files\\Demo\"", "uwfmgr.exe file remove-exclusion C:\\Old",
                        "uwfmgr.exe registry add-exclusion \"HKEY_LOCAL_MACHINE\\Software\\Demo App\"",
                        "uwfmgr.exe registry remove-exclusion HKEY_LOCAL_MACHINE\\System\\Demo", "uwfmgr.exe filter enable"}));
}

void ConfigurationScriptTests::plannedSessionRenderingPreservesFinalTargets() {
  using enum uwf::app::UwfmgrKind;
  uwf::core::SessionSnapshot next;
  next.filter.enabled = true;
  next.overlay = {uwf::core::OverlayType::RAM, 4096, 2048, 3072};
  next.volumes = {{uwf::simulation::application::fixtureVolumeCName, "C:", true, uwf::core::VolumeBinding::DriveLetter, std::string("C:")},
                  {uwf::simulation::application::fixtureVolumeDName, "D:", false, uwf::core::VolumeBinding::DriveLetter, std::string("D:")}};
  next.fileExclusions[uwf::simulation::application::fixtureVolumeCName] = {R"(\Keep)", R"(\Old)"};
  next.registryExclusions = {R"(HKEY_LOCAL_MACHINE\SOFTWARE\Keep)", R"(HKEY_LOCAL_MACHINE\SOFTWARE\Old)"};

  uwf::core::PendingChanges changes;
  changes.setFilterEnabled = false;
  changes.setOverlay.type = uwf::core::OverlayType::Disk;
  changes.setOverlay.maximumSizeMb = 8192;
  changes.setOverlay.warningThresholdMb = 4096;
  changes.setOverlay.criticalThresholdMb = 6144;
  changes.volumeProtect["C:"] = false;
  changes.volumeProtect["E:"] = true;
  changes.addFileExclusions["C:"] = {R"(C:\New)"};
  changes.removeFileExclusions["C:"] = {R"(c:\old)"};
  changes.addRegistryExclusions = {R"(HKLM\SOFTWARE\New)"};
  changes.removeRegistryExclusions = {R"(hkey_local_machine\software\old)"};

  uwf::app::ConfigurationPlan plan;
  plan.changes = changes;
  plan.snapshot.next = next;
  const auto targetScript = uwf::app::configurationTargetScript(plan);
  const auto commands = targetScript.commands;
  const auto scopeWithRemovals = uwf::app::configurationScriptScope(targetScript);
  QVERIFY2(scopeWithRemovals.find("explicit exclusion removals") != std::string::npos, scopeWithRemovals.c_str());
  QVERIFY2(scopeWithRemovals.find("do not remove existing exclusions") == std::string::npos, scopeWithRemovals.c_str());

  auto additivePlan = plan;
  additivePlan.changes.removeFileExclusions.clear();
  additivePlan.changes.removeRegistryExclusions.clear();
  const auto additiveScope = uwf::app::configurationScriptScope(uwf::app::configurationTargetScript(additivePlan));
  QVERIFY2(additiveScope.find("do not remove existing exclusions") != std::string::npos, additiveScope.c_str());
  const auto count = [&](const uwf::app::UwfmgrKind kind) {
    return std::ranges::count_if(commands, [kind](const auto& command) { return command.kind == kind; });
  };
  QCOMPARE(count(FilterEnable), 0);
  QCOMPARE(count(FilterDisable), 1);
  QCOMPARE(count(OverlaySetSize), 1);
  QCOMPARE(count(VolumeProtect), 1);
  QCOMPARE(count(VolumeUnprotect), 2);
  QCOMPARE(count(FileAddExclusion), 2);
  QCOMPARE(count(FileRemoveExclusion), 1);
  QCOMPARE(count(RegistryAddExclusion), 2);
  QCOMPARE(count(RegistryRemoveExclusion), 1);
  const auto lines = rendered(commands);
  QVERIFY(lines.contains(QStringLiteral("uwfmgr.exe overlay set-type Disk")));
  QVERIFY(lines.contains(QStringLiteral("uwfmgr.exe overlay set-size 8192")));
  QVERIFY(lines.contains(QStringLiteral("uwfmgr.exe overlay set-warningthreshold 4096")));
  QVERIFY(lines.contains(QStringLiteral("uwfmgr.exe overlay set-criticalthreshold 6144")));
  QVERIFY(lines.contains(QStringLiteral("uwfmgr.exe volume protect E:")));
  QVERIFY(lines.contains(QStringLiteral("uwfmgr.exe file add-exclusion C:\\Keep")));
  QVERIFY(lines.contains(QStringLiteral("uwfmgr.exe file remove-exclusion c:\\old")));
  QVERIFY(lines.contains(QStringLiteral("uwfmgr.exe registry remove-exclusion hkey_local_machine\\software\\old")));
  QVERIFY(next.filter.enabled);
  QCOMPARE(next.overlay.maximumSizeMb, uint32_t{4096});
  QCOMPARE(next.fileExclusions.at(uwf::simulation::application::fixtureVolumeCName).size(), std::size_t{2});
}

void ConfigurationScriptTests::sessionRenderingSkipsVolumesWithoutDriveLetters() {
  uwf::core::SessionSnapshot session;
  session.filter.enabled = false;
  session.overlay = {uwf::core::OverlayType::RAM, 4096, 2048, 3072};
  session.volumes = {{"Volume{A}", "C:", true, uwf::core::VolumeBinding::DriveLetter, std::string("C:")},
                     {"Volume{Hidden}", "", true, uwf::core::VolumeBinding::VolumeId},
                     {"Volume{D}", "D:", false, uwf::core::VolumeBinding::DriveLetter, std::string("D:")}};
  session.fileExclusions["Volume{A}"] = {R"(\Data)"};
  session.fileExclusions["Volume{Hidden}"] = {R"(\HiddenCache)", R"(C:\DetachedVolumeCache)"};
  session.registryExclusions = {R"(HKEY_LOCAL_MACHINE\Software\Demo)"};

  uwf::app::ConfigurationPlan plan;
  plan.snapshot.next = session;
  const auto script = uwf::app::configurationTargetScript(plan);
  const auto output = rendered(script.commands);
  QVERIFY(output.contains(QStringLiteral("uwfmgr.exe volume protect C:")));
  QVERIFY(output.contains(QStringLiteral("uwfmgr.exe volume unprotect D:")));
  for (const auto& line : output) QVERIFY(!line.contains(QStringLiteral("Hidden")));
  for (const auto& line : output) QVERIFY(!line.contains(QStringLiteral("DetachedVolumeCache")));
  const uwf::app::ConfigurationScriptOmission missing{uwf::app::ConfigurationScriptOmissionKind::VolumeWithoutDrive, "Volume{Hidden}"};
  QVERIFY(std::ranges::find(script.omissions, missing) != script.omissions.end());
}

void ConfigurationScriptTests::configurationScriptsDescribeOmittedSettings_data() {
  QTest::addColumn<bool>("target");
  QTest::addColumn<bool>("pending");
  for (const bool target : {false, true})
    for (const bool pending : {false, true}) QTest::newRow(qPrintable(QStringLiteral("target-%1-pending-%2").arg(target).arg(pending))) << target << pending;
}

void ConfigurationScriptTests::configurationScriptsDescribeOmittedSettings() {
  QFETCH(bool, target);
  QFETCH(bool, pending);
  using namespace uwf::app;
  ConfigurationPlan plan;
  plan.snapshot.next.overlay = {uwf::core::OverlayType::RAM, 1024, 512, 768};
  plan.snapshot.next.volumes = {{"Volume{A}", "C:", true, uwf::core::VolumeBinding::VolumeId, std::string("C:")}};
  plan.changes.setFilterEnabled = true;
  if (pending) {
    plan.changes.volumeBindings["C:"] = uwf::core::VolumeBinding::DriveLetter;
    plan.changes.setPersistDomainSecretKey = true;
    plan.changes.setPersistTSCAL = false;
  }
  auto product = target ? configurationTargetScript(plan) : configurationChangeScript(plan);
  QCOMPARE(product.omissions.size(), target || pending ? std::size_t{3} : std::size_t{0});
  const auto scope = configurationScriptScope(product);
  QCOMPARE(scope.empty(), !target && !pending);
  // Annotation target names never enter executable text. The scope records
  // categories, including every omitted change, without interpolating paths.
  for (auto& omission : product.omissions) omission.target = "C:%USERNAME% & echo unsafe|^>file\r\nfilter disable";
  const auto script = renderConfigurationScript(product);
  QVERIFY(script.find("echo unsafe") == std::string::npos);
  QVERIFY(script.find("%USERNAME%") == std::string::npos);
  auto parsed = parseUwfmgrText(script);
  if (!scope.empty()) {
    std::size_t comments = 0;
    for (const auto& row : parsed)
      if (row.parseError == ParseError::Comment) ++comments;
    std::size_t scopeLines = 0;
    std::istringstream lines(scope);
    for (std::string line; std::getline(lines, line);) {
      ++scopeLines;
      QVERIFY(script.find(":: " + line + "\r\n") != std::string::npos);
    }
    QCOMPARE(comments, scopeLines);
  }
  std::erase_if(parsed, [](const auto& row) { return row.parseError == ParseError::Comment; });
  QCOMPARE(parsed.size(), product.commands.size());
  for (std::size_t index = 0; index < parsed.size(); ++index) {
    QCOMPARE(parsed[index].parseError, ParseError::None);
    QCOMPARE(parsed[index].kind, product.commands[index].kind);
    QCOMPARE(parsed[index].args, product.commands[index].args);
    QCOMPARE(parsed[index].requiresPrevious, product.commands[index].requiresPrevious);
  }
}

void ConfigurationScriptTests::configurationScriptsPreserveDependenciesAndArguments() {
  using enum uwf::app::UwfmgrKind;
  uwf::core::PendingChanges changes;
  changes.setOverlay.type = uwf::core::OverlayType::Disk;
  changes.setOverlay.maximumSizeMb = 2048;
  changes.setOverlay.warningThresholdMb = 1024;
  changes.setOverlay.criticalThresholdMb = 1536;
  changes.volumeProtect["C:"] = true;
  const uwf::core::OverlayConfig baseline{uwf::core::OverlayType::RAM, 512, 256, 384};
  uwf::app::ConfigurationPlan plan;
  plan.changes = changes;
  plan.snapshot.next.overlay = baseline;
  const auto product = uwf::app::configurationChangeScript(plan);
  auto parsed = uwf::app::parseUwfmgrText(uwf::app::renderConfigurationScript(product));
  std::erase_if(parsed, [](const auto& row) { return row.parseError == uwf::app::ParseError::Comment; });
  const std::array kinds{OverlaySetSize, OverlaySetType, OverlaySetCriticalThreshold, OverlaySetWarningThreshold, VolumeProtect};
  const std::array<std::string, 5> arguments{"2048", "Disk", "1536", "1024", "C:"};
  const std::array dependent{false, true, false, false, false};
  QCOMPARE(parsed.size(), kinds.size());
  for (std::size_t index = 0; index < parsed.size(); ++index) {
    QCOMPARE(parsed[index].parseError, uwf::app::ParseError::None);
    QCOMPARE(parsed[index].kind, kinds[index]);
    QCOMPARE(parsed[index].args, std::vector<std::string>{arguments[index]});
    QCOMPARE(parsed[index].requiresPrevious, dependent[index]);
  }
}

void ConfigurationScriptTests::legacyGuardedCommandsPreserveDependenciesAndArguments() {
  using enum uwf::app::UwfmgrKind;
  const auto parsed = uwf::app::parseUwfmgrText(
      "uwfmgr.exe overlay set-size 2048 && uwfmgr.exe overlay set-type Disk\n"
      "uwfmgr.exe volume protect C:");
  QCOMPARE(parsed.size(), std::size_t{3});
  QCOMPARE(parsed[0].kind, OverlaySetSize);
  QCOMPARE(parsed[0].args, std::vector<std::string>{"2048"});
  QVERIFY(!parsed[0].requiresPrevious);
  QCOMPARE(parsed[1].kind, OverlaySetType);
  QCOMPARE(parsed[1].args, std::vector<std::string>{"Disk"});
  QVERIFY(parsed[1].requiresPrevious);
  QCOMPARE(parsed[2].kind, VolumeProtect);
  QCOMPARE(parsed[2].args, std::vector<std::string>{"C:"});
  QVERIFY(!parsed[2].requiresPrevious);
  for (const auto& command : parsed) QCOMPARE(command.parseError, uwf::app::ParseError::None);
  QCOMPARE(parsed[0].sourceLineNo, 1);
  QCOMPARE(parsed[1].sourceLineNo, 1);
  QCOMPARE(parsed[2].sourceLineNo, 2);
  const auto commentInChain = uwf::app::parseUwfmgrText("filter enable && # note && overlay set-size 2048");
  QCOMPARE(commentInChain.size(), std::size_t{3});
  QCOMPARE(commentInChain[1].parseError, uwf::app::ParseError::Unsupported);
  QVERIFY(commentInChain[1].requiresPrevious);
  QVERIFY(commentInChain[2].requiresPrevious);

  for (const auto& path : {R"(C:\A&&B)", R"(C:\A"&&B)", R"(C:\A^&&B)"}) {
    uwf::app::UwfmgrCommand command;
    command.kind = FileAddExclusion;
    command.args = {path};
    const auto roundTrip = uwf::app::parseUwfmgrText(uwf::app::renderUwfmgrCommand(command));
    QCOMPARE(roundTrip.size(), std::size_t{1});
    QCOMPARE(roundTrip[0].parseError, uwf::app::ParseError::None);
    QCOMPARE(roundTrip[0].args, command.args);
    QVERIFY(!roundTrip[0].requiresPrevious);
  }
  const auto escaped = uwf::app::parseUwfmgrText("file add-exclusion C:\\A^&^&B");
  QCOMPARE(escaped.size(), std::size_t{1});
  QCOMPARE(escaped[0].args, std::vector<std::string>{R"(C:\A&&B)"});
  for (const auto& text :
       {"&& filter disable", "filter disable &&", "filter disable && && volume protect C:", "filter disable && file add-exclusion \"unterminated"}) {
    const auto invalid = uwf::app::parseUwfmgrText(text);
    QCOMPARE(invalid.size(), std::size_t{1});
    QVERIFY(invalid[0].parseError != uwf::app::ParseError::None);
  }
}

void ConfigurationScriptTests::bulkAllVolumesTargetScriptAvoidsRedundantPreBulkTargetsAndDuplicateFilter() {
  using namespace uwf;
  using namespace uwf::app;
  ConfigurationPlan plan;
  plan.snapshot.next.filter.enabled = false;
  plan.snapshot.next.overlay = {core::OverlayType::RAM, 2048, 512, 1024};
  plan.snapshot.next.volumes = {{simulation::application::fixtureVolumeCName, "C:", true, core::VolumeBinding::DriveLetter, std::string("C:")},
                                {simulation::application::fixtureVolumeDName, "D:", false, core::VolumeBinding::DriveLetter, std::string("D:")}};
  plan.snapshot.next.fileExclusions[simulation::application::fixtureVolumeCName] = {R"(\Keep)", R"(\Removed)"};
  plan.changes.setFilterEnabled = true;
  plan.changes.addFileExclusions["C:"] = {R"(C:\Keep)", R"(C:\Added)"};
  plan.changes.removeFileExclusions["C:"] = {R"(C:\Removed)"};
  plan.maintenance.allVolumesProtected = true;
  OverlayMaintenanceSnapshot maintenance;
  maintenance.bulkProtection.protectAll.targetVolumes = std::vector<QString>{QString::fromStdString(simulation::application::fixtureVolumeCName),
                                                          QString::fromStdString(simulation::application::fixtureVolumeDName)};
  plan.maintenanceSnapshot = std::move(maintenance);

  const auto commands = configurationTargetScript(plan).commands;
  const auto lines = rendered(commands);
  const auto bulkIndex = lines.indexOf(QStringLiteral("uwfmgr.exe volume protect all"));
  QVERIFY(bulkIndex >= 0);
  for (qsizetype i = 0; i < bulkIndex; ++i) {
    QVERIFY2(!lines[i].startsWith(QStringLiteral("uwfmgr.exe volume protect ")), qPrintable(lines[i]));
    QVERIFY2(!lines[i].startsWith(QStringLiteral("uwfmgr.exe volume unprotect ")), qPrintable(lines[i]));
  }
  QCOMPARE(lines.count(QStringLiteral("uwfmgr.exe filter enable")), 1);
  QCOMPARE(lines.count(QStringLiteral("uwfmgr.exe filter disable")), 0);
  QCOMPARE(lines.count(QStringLiteral("uwfmgr.exe file add-exclusion C:\\Keep")), 1);
  QCOMPARE(lines.count(QStringLiteral("uwfmgr.exe file add-exclusion C:\\Added")), 1);
  QCOMPARE(lines.count(QStringLiteral("uwfmgr.exe file add-exclusion C:\\Removed")), 0);
}

void ConfigurationScriptTests::bulkProtectAllTargetScriptPreservesOfflineRegisteredVolumes() {
  using namespace uwf;
  using namespace uwf::app;
  ConfigurationPlan plan;
  plan.snapshot.next.filter.enabled = true;
  plan.snapshot.next.overlay = {core::OverlayType::RAM, 2048, 512, 1024};
  plan.snapshot.next.volumes = {
      {simulation::application::fixtureVolumeCName, "C:", true, core::VolumeBinding::VolumeId, std::string("C:")},
      {simulation::application::fixtureVolumeDName, "D:", true, core::VolumeBinding::VolumeId, std::string{}},
  };
  plan.maintenance.allVolumesProtected = true;
  OverlayMaintenanceSnapshot maintenance;
  maintenance.bulkProtection.protectAll.targetVolumes = std::vector<QString>{QString::fromStdString(simulation::application::fixtureVolumeCName)};
  plan.maintenanceSnapshot = std::move(maintenance);

  const auto lines = rendered(configurationTargetScript(plan).commands);
  const auto offlineGuid = QStringLiteral("uwfmgr.exe volume protect \"\\\\?\\%1\"").arg(text(simulation::application::fixtureVolumeDName));
  QVERIFY2(lines.contains(offlineGuid), qPrintable(lines.join(u'\n')));
  QVERIFY2(lines.contains(QStringLiteral("uwfmgr.exe volume protect all")), qPrintable(lines.join(u'\n')));
  QVERIFY2(!lines.contains(QStringLiteral("uwfmgr.exe volume protect C:")), qPrintable(lines.join(u'\n')));

  // When protect scope is not confirmed, do not infer bulk coverage from a
  // drive letter alone: mounted (potentially ineligible), offline (""), and
  // unknown-mount (nullopt) registrations all retain their baseline command.
  plan.maintenanceSnapshot.reset();
  for (const std::optional<std::string>& physical : {std::optional<std::string>{std::string{}}, std::optional<std::string>{std::nullopt}}) {
    plan.snapshot.next.volumes[1].physicalDriveLetter = physical;
    const auto unconfirmedLines = rendered(configurationTargetScript(plan).commands);
    QVERIFY2(unconfirmedLines.contains(QStringLiteral("uwfmgr.exe volume protect C:")), qPrintable(unconfirmedLines.join(u'\n')));
    QVERIFY2(unconfirmedLines.contains(offlineGuid), qPrintable(unconfirmedLines.join(u'\n')));
    QVERIFY2(unconfirmedLines.contains(QStringLiteral("uwfmgr.exe volume protect all")), qPrintable(unconfirmedLines.join(u'\n')));
  }
}

void ConfigurationScriptTests::filterDisablePrecedesAndFilterEnableFollowsChanges() {
  using namespace uwf;
  using namespace uwf::app;
  ConfigurationPlan disablePlan;
  disablePlan.snapshot.next.filter.enabled = true;
  disablePlan.snapshot.next.overlay = {core::OverlayType::RAM, 2048, 512, 1024};
  disablePlan.changes.setFilterEnabled = false;
  disablePlan.changes.addRegistryExclusions = {R"(HKEY_LOCAL_MACHINE\SOFTWARE\Demo)"};
  const auto disableCommands = configurationChangeScript(disablePlan).commands;
  QCOMPARE(disableCommands.front().kind, UwfmgrKind::FilterDisable);
  QCOMPARE(disableCommands.back().kind, UwfmgrKind::RegistryAddExclusion);

  ConfigurationPlan enablePlan;
  enablePlan.snapshot.next.filter.enabled = false;
  enablePlan.snapshot.next.overlay = {core::OverlayType::RAM, 2048, 512, 1024};
  enablePlan.policySnapshot.transportAvailable = false;
  enablePlan.changes.setFilterEnabled = true;
  enablePlan.changes.addRegistryExclusions = {R"(HKEY_LOCAL_MACHINE\SOFTWARE\Demo)"};
  const auto enableScript = configurationChangeScript(enablePlan);
  QCOMPARE(enableScript.commands.size(), std::size_t{2});
  QCOMPARE(enableScript.commands.front().kind, UwfmgrKind::RegistryAddExclusion);
  QVERIFY(!enableScript.commands.front().requiresPrevious);
  QCOMPARE(enableScript.commands.back().kind, UwfmgrKind::FilterEnable);
  // Even without advanced policy observation, enabling the filter must depend
  // on prior configuration writes succeeding, matching the desktop executor.
  QVERIFY(enableScript.commands.back().requiresPrevious);
  const auto renderedCmd = renderConfigurationScript(enableScript);
  QVERIFY(renderedCmd.find("if not defined _uwf_exit if errorlevel 1 set \"_uwf_exit=%errorlevel%\"\r\n") != std::string::npos);
  QVERIFY(renderedCmd.find("if not defined _uwf_exit if not errorlevel 0 set \"_uwf_exit=%errorlevel%\"\r\n") != std::string::npos);
  QVERIFY(renderedCmd.find("if not defined _uwf_exit set \"_uwf_exit=0\"\r\n") != std::string::npos);
}

void ConfigurationScriptTests::volumeWithoutDriveSuppressesDependentFilterEnableOnly() {
  using namespace uwf;
  using namespace uwf::app;
  // An omitted file exclusion that cannot be expressed in uwfmgr syntax
  // (VolumeWithoutDrive) must suppress dependent FilterEnable.
  const std::string id = test::application::fixtureVolumeId;
  ConfigurationPlan blockedPlan;
  blockedPlan.snapshot.next.filter.enabled = false;
  blockedPlan.snapshot.next.overlay = {core::OverlayType::RAM, 2048, 512, 1024};
  blockedPlan.snapshot.next.volumes = {{simulation::application::fixtureVolumeCName, "C:", true, core::VolumeBinding::VolumeId, std::string{}}};
  const std::string oversizedSuffix = "\\" + std::string(260, 'x');
  blockedPlan.changes.addFileExclusions[id] = {compat::volumePath(id).substr(0, compat::volumePath(id).size() - 1) + oversizedSuffix};
  blockedPlan.changes.addRegistryExclusions = {R"(HKEY_LOCAL_MACHINE\SOFTWARE\Demo)"};
  blockedPlan.changes.setFilterEnabled = true;
  for (const auto& script : {configurationChangeScript(blockedPlan), configurationTargetScript(blockedPlan)}) {
    QVERIFY(std::ranges::any_of(script.commands, [](const auto& command) { return command.kind == UwfmgrKind::RegistryAddExclusion; }));
    QVERIFY(std::ranges::none_of(script.commands, [](const auto& command) { return command.kind == UwfmgrKind::FilterEnable; }));
    QVERIFY(std::ranges::any_of(script.omissions, [](const auto& omission) { return omission.kind == ConfigurationScriptOmissionKind::VolumeWithoutDrive; }));
    QVERIFY(std::ranges::any_of(script.omissions, [](const auto& omission) { return omission.kind == ConfigurationScriptOmissionKind::DependentCommand; }));
  }

  // Non-CLI scope annotations (VolumeBinding/DomainPersistence/LicensePersistence)
  // keep the existing contract and do not suppress FilterEnable.
  ConfigurationPlan annotatedPlan;
  annotatedPlan.snapshot.next.filter.enabled = false;
  annotatedPlan.snapshot.next.overlay = {core::OverlayType::RAM, 2048, 512, 1024};
  annotatedPlan.snapshot.next.volumes = {{"Volume{A}", "C:", true, core::VolumeBinding::VolumeId, std::string("C:")}};
  annotatedPlan.changes.volumeBindings["C:"] = core::VolumeBinding::DriveLetter;
  annotatedPlan.changes.setPersistDomainSecretKey = true;
  annotatedPlan.changes.setPersistTSCAL = true;
  annotatedPlan.changes.setFilterEnabled = true;
  for (const auto& script : {configurationChangeScript(annotatedPlan), configurationTargetScript(annotatedPlan)}) {
    QVERIFY(std::ranges::any_of(script.commands, [](const auto& command) { return command.kind == UwfmgrKind::FilterEnable; }));
    QVERIFY(std::ranges::none_of(script.omissions, [](const auto& omission) { return omission.kind == ConfigurationScriptOmissionKind::DependentCommand; }));
  }
}

void ConfigurationScriptTests::targetScriptPreservesPhaseOrderingWithDeferredFilterEnableAndStorageVolume() {
  using namespace uwf;
  using namespace uwf::app;
  // 1. Deferred FilterEnable + type=Disk + persistent=true: target script must
  // emit overlay set-type before set-persistent, and filter enable last.
  {
    core::UwfSnapshot snapshot;
    snapshot.uwfAvailable = snapshot.elevated = true;
    snapshot.current.filter.enabled = false;
    snapshot.next.filter.enabled = false;
    snapshot.next.overlay = {.type = core::OverlayType::RAM, .maximumSizeMb = 2048, .warningThresholdMb = 512, .criticalThresholdMb = 1024};
    snapshot.next.volumes = {{simulation::application::fixtureVolumeCName, "C:", true, core::VolumeBinding::VolumeId, std::string("C:")}};
    OverlayPolicySnapshot policy;
    policy.transportAvailable = true;
    policy.current.filterEnabled.setValue(false);
    policy.current.overlayType.setValue(0);
    policy.current.flags.setValue(OverlayFlags{0});
    policy.next = policy.current;
    policy.resetPersistentState.setValue(0);
    ConfigurationChanges changes;
    changes.settings.setFilterEnabled = true;
    changes.settings.setOverlay.type = core::OverlayType::Disk;
    changes.overlayPolicy.persistent = true;
    const auto plan = planApplicationConfiguration({changes, snapshot, policy});
    const auto script = configurationTargetScript(plan);
    QVERIFY(script.exportSupported);
    const auto pos = [&](const UwfmgrKind kind) { return std::ranges::find(script.commands, kind, &UwfmgrCommand::kind) - script.commands.begin(); };
    QVERIFY(pos(UwfmgrKind::OverlaySetType) < pos(UwfmgrKind::OverlaySetPersistent));
    QCOMPARE(script.commands.back().kind, UwfmgrKind::FilterEnable);
  }
  // 2. storageVolume + before.readOnlyMedia=false with no ordinary settings:
  // target script must disable read-only media before overlay type/storage commands.
  {
    core::UwfSnapshot snapshot;
    snapshot.uwfAvailable = snapshot.elevated = true;
    snapshot.current.filter.enabled = false;
    snapshot.next.filter.enabled = false;
    snapshot.next.overlay = {.type = core::OverlayType::RAM, .maximumSizeMb = 2048, .warningThresholdMb = 512, .criticalThresholdMb = 1024};
    snapshot.next.volumes = {{simulation::application::fixtureVolumeCName, "C:", true, core::VolumeBinding::VolumeId, std::string("C:")}};
    OverlayPolicySnapshot policy;
    policy.transportAvailable = true;
    policy.current.filterEnabled.setValue(false);
    policy.current.overlayType.setValue(0);
    policy.current.flags.setValue(OverlayFlags{0});
    policy.next = policy.current;
    policy.next.flags.setValue(OverlayFlags{OverlayFlags::ReadOnlyMedia});
    policy.resetPersistentState.setValue(0);
    ConfigurationChanges changes;
    changes.maintenance.storageVolume = QString::fromLatin1(simulation::application::fixtureVolumeCName);
    changes.overlayPolicy.readOnlyMedia = false;
    const auto plan = planApplicationConfiguration({changes, snapshot, policy});
    const auto script = configurationTargetScript(plan);
    QVERIFY(script.exportSupported);
    const auto pos = [&](const UwfmgrKind kind) { return std::ranges::find(script.commands, kind, &UwfmgrCommand::kind) - script.commands.begin(); };
    QVERIFY(pos(UwfmgrKind::OverlaySetReadOnlyMedia) < pos(UwfmgrKind::OverlaySetType));
    QVERIFY(pos(UwfmgrKind::OverlaySetType) < pos(UwfmgrKind::VolumeCreateSwapfile));
  }
  // 3. Unregistered GUID target with drive-prefixed file exclusion must export
  // cleanly using the canonical GUID prefix instead of being dropped.
  {
    const std::string id = test::application::fixtureVolumeId;
    ConfigurationPlan plan;
    plan.snapshot.next.overlay = {core::OverlayType::RAM, 2048, 512, 1024};
    plan.changes.volumeProtect[id] = true;
    plan.changes.addFileExclusions[id] = {"C:\\Data\\Cache"};
    for (const auto& script : {configurationChangeScript(plan), configurationTargetScript(plan)}) {
      QVERIFY(script.exportSupported);
      const auto found = std::ranges::find(script.commands, UwfmgrKind::FileAddExclusion, &UwfmgrCommand::kind);
      QVERIFY(found != script.commands.end());
      QCOMPARE(found->args, std::vector<std::string>{compat::volumePath(id) + "Data\\Cache"});
    }
  }
}

void ConfigurationScriptTests::targetScriptEmitsConfiguredDiskSwapfileAndOmitsUnconfirmedDiskStorage() {
  using namespace uwf;
  using namespace uwf::app;
  // 1. Confirmed Disk swapfile host (ConfiguredMarker) emits VolumeCreateSwapfile after OverlaySetType.
  {
    ConfigurationPlan plan;
    plan.snapshot.next.overlay = {core::OverlayType::Disk, 2048, 512, 1024};
    plan.snapshot.next.volumes = {{simulation::application::fixtureVolumeCName, "C:", true, core::VolumeBinding::DriveLetter, std::string("C:")}};
    OverlayMaintenanceDetails maintenance;
    maintenance.storage.next = {OverlayStorageOrigin::ConfiguredMarker, QString::fromLatin1(simulation::application::fixtureVolumeDName),
                               QStringLiteral("D:"), {}, OverlayStorageIssue::None};
    plan.maintenanceSnapshot = std::move(maintenance);
    const auto script = configurationTargetScript(plan);
    QVERIFY(script.exportSupported);
    const auto swap = std::ranges::find(script.commands, UwfmgrKind::VolumeCreateSwapfile, &UwfmgrCommand::kind);
    const auto type = std::ranges::find(script.commands, UwfmgrKind::OverlaySetType, &UwfmgrCommand::kind);
    QVERIFY(swap != script.commands.end());
    QVERIFY(type != script.commands.end());
    QVERIFY(type < swap);
    QCOMPARE(swap->args, std::vector<std::string>{compat::volumePath(*compat::parseVolumeId(simulation::application::fixtureVolumeDName))});
    QVERIFY(std::ranges::none_of(script.omissions, [](const auto& omission) { return omission.kind == ConfigurationScriptOmissionKind::OverlayStorageLocation; }));
  }
  // 2. Unconfirmed Disk storage location emits OverlayStorageLocation omission.
  {
    ConfigurationPlan plan;
    plan.snapshot.next.overlay = {core::OverlayType::Disk, 2048, 512, 1024};
    plan.snapshot.next.volumes = {{simulation::application::fixtureVolumeCName, "C:", true, core::VolumeBinding::DriveLetter, std::string("C:")}};
    const auto script = configurationTargetScript(plan);
    QVERIFY(script.exportSupported);
    QVERIFY(std::ranges::none_of(script.commands, [](const auto& command) { return command.kind == UwfmgrKind::VolumeCreateSwapfile; }));
    QVERIFY(std::ranges::any_of(script.omissions, [](const auto& omission) { return omission.kind == ConfigurationScriptOmissionKind::OverlayStorageLocation; }));
    QVERIFY(!configurationScriptScope(script).empty());
  }
  // 3. SystemDriveDefault on a Disk target cannot clear an explicit host marker on
  // another machine via uwfmgr, so it must also report OverlayStorageLocation omission.
  {
    ConfigurationPlan plan;
    plan.snapshot.next.overlay = {core::OverlayType::Disk, 2048, 512, 1024};
    plan.snapshot.next.volumes = {{simulation::application::fixtureVolumeCName, "C:", true, core::VolumeBinding::DriveLetter, std::string("C:")}};
    OverlayMaintenanceDetails maintenance;
    maintenance.storage.next = {OverlayStorageOrigin::SystemDriveDefault, QString::fromLatin1(simulation::application::fixtureVolumeCName),
                                QStringLiteral("C:"), {}, OverlayStorageIssue::None};
    plan.maintenanceSnapshot = std::move(maintenance);
    const auto script = configurationTargetScript(plan);
    QVERIFY(script.exportSupported);
    QVERIFY(std::ranges::none_of(script.commands, [](const auto& command) { return command.kind == UwfmgrKind::VolumeCreateSwapfile; }));
    QVERIFY(std::ranges::any_of(script.omissions, [](const auto& omission) { return omission.kind == ConfigurationScriptOmissionKind::OverlayStorageLocation; }));
  }
}

void ConfigurationScriptTests::targetScriptOrdersDiskSwapfileBeforeFlagsAndPassthroughOffAfterFilterEnable() {
  using namespace uwf;
  using namespace uwf::app;
  // B1a: Disk target with observed Passthrough=off and FilterEnable=true must emit
  // `overlay set-passthrough off` after `filter enable` so enabling UWF while
  // Current UWF is off cannot silently re-enable Disk Passthrough.
  {
    core::UwfSnapshot snapshot;
    snapshot.uwfAvailable = snapshot.elevated = true;
    snapshot.current.filter.enabled = false;
    snapshot.next.filter.enabled = false;
    snapshot.current.overlay = snapshot.next.overlay = {core::OverlayType::Disk, 2048, 512, 1024};
    snapshot.next.volumes = {{simulation::application::fixtureVolumeCName, "C:", true, core::VolumeBinding::VolumeId, std::string("C:")}};
    OverlayPolicySnapshot policy;
    policy.transportAvailable = true;
    policy.current.filterEnabled = policy.next.filterEnabled = PolicyObservation<bool>::available(false);
    policy.current.overlayType = policy.next.overlayType = PolicyObservation<std::int64_t>::available(1);
    policy.current.flags = policy.next.flags = PolicyObservation<OverlayFlags>::available(OverlayFlags{OverlayFlags::Persistent});
    policy.resetPersistentState = PolicyObservation<std::int64_t>::available(0);
    ConfigurationChanges changes;
    changes.settings.setFilterEnabled = true;
    const auto plan = planApplicationConfiguration({.changes = changes, .snapshot = snapshot, .policy = policy});
    const auto script = configurationTargetScript(plan);
    QVERIFY(script.exportSupported);
    const auto pos = [&](const UwfmgrKind kind) { return std::ranges::find(script.commands, kind, &UwfmgrCommand::kind) - script.commands.begin(); };
    QVERIFY(pos(UwfmgrKind::FilterEnable) < static_cast<std::ptrdiff_t>(script.commands.size()));
    QVERIFY(pos(UwfmgrKind::OverlaySetPassthrough) < static_cast<std::ptrdiff_t>(script.commands.size()));
    QVERIFY(pos(UwfmgrKind::FilterEnable) < pos(UwfmgrKind::OverlaySetPassthrough));
    QCOMPARE(script.commands[static_cast<std::size_t>(pos(UwfmgrKind::OverlaySetPassthrough))].args, std::vector<std::string>{"off"});
  }
  // B1b: Disk target with observed ConfiguredMarker swapfile + Persistent=on + bulk
  // protection must emit `volume create-swapfile` before `overlay set-persistent on`
  // so creating the swapfile does not wipe Persistent.
  {
    core::UwfSnapshot snapshot;
    snapshot.uwfAvailable = snapshot.elevated = true;
    snapshot.current.filter.enabled = false;
    snapshot.next.filter.enabled = true;
    snapshot.current.overlay = snapshot.next.overlay = {core::OverlayType::Disk, 2048, 512, 1024};
    snapshot.next.volumes = {{simulation::application::fixtureVolumeCName, "C:", false, core::VolumeBinding::VolumeId, std::string("C:")}};
    OverlayPolicySnapshot policy;
    policy.transportAvailable = true;
    policy.current.filterEnabled = PolicyObservation<bool>::available(false);
    policy.next.filterEnabled = PolicyObservation<bool>::available(true);
    policy.current.overlayType = policy.next.overlayType = PolicyObservation<std::int64_t>::available(1);
    policy.current.flags = policy.next.flags = PolicyObservation<OverlayFlags>::available(OverlayFlags{OverlayFlags::Persistent});
    policy.resetPersistentState = PolicyObservation<std::int64_t>::available(0);
    OverlayMaintenanceSnapshot maintenance;
    maintenance.storage.next = {OverlayStorageOrigin::ConfiguredMarker, QString::fromLatin1(simulation::application::fixtureVolumeDName),
                                QStringLiteral("D:"), {}, OverlayStorageIssue::None};
    maintenance.capabilities.protectAll.support = OverlayMaintenanceSupport::Supported;
    ConfigurationChanges changes;
    changes.maintenance.allVolumesProtected = true;
    const auto plan = planApplicationConfiguration({.changes = changes, .snapshot = snapshot, .policy = policy, .maintenanceSnapshot = maintenance});
    const auto script = configurationTargetScript(plan);
    QVERIFY(script.exportSupported);
    const auto pos = [&](const UwfmgrKind kind) { return std::ranges::find(script.commands, kind, &UwfmgrCommand::kind) - script.commands.begin(); };
    QVERIFY(pos(UwfmgrKind::VolumeCreateSwapfile) < pos(UwfmgrKind::OverlaySetPersistent));
    QVERIFY(pos(UwfmgrKind::OverlaySetPersistent) < pos(UwfmgrKind::VolumeProtectAll));
    QVERIFY(pos(UwfmgrKind::FilterEnable) < pos(UwfmgrKind::OverlaySetPassthrough));
  }
  // Sub-1024 RAM + storageVolume (with or without sub-1024 size edit) is valid
  // via CreateSwapfile and emits RAM size + swapfile without InvalidObservedOverlayStorage.
  {
    core::UwfSnapshot snapshot;
    snapshot.uwfAvailable = snapshot.elevated = true;
    snapshot.current.filter.enabled = false;
    snapshot.next.filter.enabled = false;
    snapshot.current.overlay = snapshot.next.overlay = {core::OverlayType::RAM, 512, 128, 256};
    snapshot.next.volumes = {{simulation::application::fixtureVolumeCName, "C:", true, core::VolumeBinding::VolumeId, std::string("C:")}};
    OverlayPolicySnapshot policy;
    policy.transportAvailable = true;
    policy.current.filterEnabled = policy.next.filterEnabled = PolicyObservation<bool>::available(false);
    policy.current.overlayType = policy.next.overlayType = PolicyObservation<std::int64_t>::available(0);
    policy.current.flags = policy.next.flags = PolicyObservation<OverlayFlags>::available(OverlayFlags{0});
    policy.resetPersistentState = PolicyObservation<std::int64_t>::available(0);
    OverlayMaintenanceSnapshot maintenance;
    maintenance.capabilities.swap.support = OverlayMaintenanceSupport::Supported;
    ConfigurationChanges changes;
    changes.settings.setOverlay.maximumSizeMb = 768;
    changes.maintenance.storageVolume = QString::fromLatin1(simulation::application::fixtureVolumeDName);
    const auto plan = planApplicationConfiguration({.changes = changes, .snapshot = snapshot, .policy = policy, .maintenanceSnapshot = maintenance});
    const auto script = configurationTargetScript(plan);
    QVERIFY(script.exportSupported);
    QVERIFY(std::ranges::none_of(
        script.omissions, [](const auto& omission) { return omission.kind == ConfigurationScriptOmissionKind::InvalidObservedOverlayStorage; }));
    const auto pos = [&](const UwfmgrKind kind) { return std::ranges::find(script.commands, kind, &UwfmgrCommand::kind) - script.commands.begin(); };
    QVERIFY(pos(UwfmgrKind::OverlaySetSize) < pos(UwfmgrKind::VolumeCreateSwapfile));
    QCOMPARE(script.commands[static_cast<std::size_t>(pos(UwfmgrKind::OverlaySetSize))].args, std::vector<std::string>{"768"});
  }
  // Combined allVolumesProtected + storageVolume + explicit setOverlay.type=Disk +
  // passthrough=false must not leak a trailing overlay set-type Disk after bulk protection.
  {
    core::UwfSnapshot snapshot;
    snapshot.uwfAvailable = snapshot.elevated = true;
    snapshot.current.filter.enabled = false;
    snapshot.next.filter.enabled = false;
    snapshot.current.overlay = snapshot.next.overlay = {core::OverlayType::RAM, 2048, 512, 1024};
    snapshot.next.volumes = {{simulation::application::fixtureVolumeCName, "C:", false, core::VolumeBinding::VolumeId, std::string("C:")}};
    OverlayPolicySnapshot policy;
    policy.transportAvailable = true;
    policy.current.filterEnabled = policy.next.filterEnabled = PolicyObservation<bool>::available(false);
    policy.current.overlayType = policy.next.overlayType = PolicyObservation<std::int64_t>::available(0);
    policy.current.flags = policy.next.flags = PolicyObservation<OverlayFlags>::available(OverlayFlags{0});
    policy.resetPersistentState = PolicyObservation<std::int64_t>::available(0);
    OverlayMaintenanceSnapshot maintenance;
    maintenance.capabilities.swap.support = OverlayMaintenanceSupport::Supported;
    maintenance.capabilities.protectAll.support = OverlayMaintenanceSupport::Supported;
    ConfigurationChanges changes;
    changes.settings.setOverlay.type = core::OverlayType::Disk;
    changes.overlayPolicy.passthrough = false;
    changes.maintenance.storageVolume = QString::fromLatin1(simulation::application::fixtureVolumeDName);
    changes.maintenance.allVolumesProtected = true;
    const auto plan = planApplicationConfiguration({.changes = changes, .snapshot = snapshot, .policy = policy, .maintenanceSnapshot = maintenance});
    const auto script = configurationTargetScript(plan);
    QVERIFY(script.exportSupported);
    const auto bulkIt = std::ranges::find(script.commands, UwfmgrKind::VolumeProtectAll, &UwfmgrCommand::kind);
    QVERIFY(bulkIt != script.commands.end());
    QVERIFY(std::ranges::none_of(bulkIt, script.commands.end(), [](const auto& command) { return command.kind == UwfmgrKind::OverlaySetType; }));
    const auto swapIt = std::ranges::find(script.commands, UwfmgrKind::VolumeCreateSwapfile, &UwfmgrCommand::kind);
    const auto passthroughIt = std::ranges::find(script.commands, UwfmgrKind::OverlaySetPassthrough, &UwfmgrCommand::kind);
    QVERIFY(swapIt < passthroughIt && passthroughIt < bulkIt);
  }
}

void ConfigurationScriptTests::volumeIdBindingEmitsGuidFileExclusionsAndRamToDiskSnapshotEmitsNormalizedFlags() {
  using namespace uwf;
  using namespace uwf::app;
  const std::string idC = test::application::fixtureVolumeId;
  const std::string idD = test::application::otherFixtureVolumeId;

  // 1. Mounted volumes always export drive-letter file exclusions regardless of
  // VolumeId vs DriveLetter binding; GUID paths are used only when unlettered.
  {
    ConfigurationPlan plan;
    plan.snapshot.next.overlay = {core::OverlayType::RAM, 2048, 512, 1024};
    plan.snapshot.next.volumes = {
        {simulation::application::fixtureVolumeCName, "C:", true, core::VolumeBinding::VolumeId, std::string("C:")},
        {simulation::application::fixtureVolumeDName, "D:", true, core::VolumeBinding::DriveLetter, std::string("D:")},
    };
    plan.snapshot.next.fileExclusions[simulation::application::fixtureVolumeCName] = {"\\GuidBase"};
    plan.snapshot.next.fileExclusions[simulation::application::fixtureVolumeDName] = {"\\LetterBase"};
    plan.changes.addFileExclusions[idC] = {"C:\\GuidAdded"};
    plan.changes.addFileExclusions["D:"] = {"D:\\LetterAdded"};
    for (const auto& script : {configurationChangeScript(plan), configurationTargetScript(plan)}) {
      QVERIFY(script.exportSupported);
      bool sawVolumeIdBound = false;
      bool sawLetterBound = false;
      for (const auto& command : script.commands) {
        if (command.kind != UwfmgrKind::FileAddExclusion) continue;
        QVERIFY(!command.args.empty());
        if (command.args.front().find("Guid") != std::string::npos) {
          QVERIFY2(command.args.front().starts_with("C:\\"), command.args.front().c_str());
          sawVolumeIdBound = true;
        } else if (command.args.front().find("Letter") != std::string::npos) {
          QVERIFY2(command.args.front().starts_with("D:\\"), command.args.front().c_str());
          sawLetterBound = true;
        }
      }
      QVERIFY(sawVolumeIdBound);
      QVERIFY(sawLetterBound);
    }

    // 1b. Pending volumeBindings transitions keep mounted drive-letter export paths.
    {
      ConfigurationPlan swapBindings;
      swapBindings.snapshot.next.overlay = {core::OverlayType::RAM, 2048, 512, 1024};
      swapBindings.snapshot.next.volumes = {
          {simulation::application::fixtureVolumeCName, "C:", true, core::VolumeBinding::VolumeId, std::string("C:")},
          {simulation::application::fixtureVolumeDName, "D:", true, core::VolumeBinding::DriveLetter, std::string("D:")},
      };
      swapBindings.snapshot.next.fileExclusions[simulation::application::fixtureVolumeCName] = {"\\WasGuid"};
      swapBindings.snapshot.next.fileExclusions[simulation::application::fixtureVolumeDName] = {"\\WasLetter"};
      swapBindings.changes.volumeBindings[idC] = core::VolumeBinding::DriveLetter;
      swapBindings.changes.volumeBindings[idD] = core::VolumeBinding::VolumeId;
      swapBindings.changes.addFileExclusions[idC] = {"C:\\NowLetter"};
      swapBindings.changes.addFileExclusions[idD] = {"D:\\NowGuid"};
      const auto targetScript = configurationTargetScript(swapBindings);
      QVERIFY(targetScript.exportSupported);
      for (const auto& command : targetScript.commands) {
        if (command.kind != UwfmgrKind::FileAddExclusion) continue;
        if (command.args.front().find("NowGuid") != std::string::npos || command.args.front().find("WasLetter") != std::string::npos)
          QVERIFY2(command.args.front().starts_with("D:\\"), command.args.front().c_str());
        if (command.args.front().find("WasGuid") != std::string::npos || command.args.front().find("NowLetter") != std::string::npos)
          QVERIFY2(command.args.front().starts_with("C:\\"), command.args.front().c_str());
      }
    }
    {
      ConfigurationPlan freshGuid;
      freshGuid.snapshot.next.overlay = {core::OverlayType::RAM, 2048, 512, 1024};
      freshGuid.maintenanceSnapshot = OverlayMaintenanceSnapshot{};
      freshGuid.maintenanceSnapshot->storage.volumes = std::vector<OverlaySwapVolume>{
          {QString::fromLatin1(simulation::application::fixtureVolumeDName), QStringLiteral("D:"), {}, 16ULL << 30, true, 0, 0}};
      freshGuid.changes.volumeProtect["D:"] = true;
      freshGuid.changes.volumeBindings["D:"] = core::VolumeBinding::VolumeId;
      freshGuid.changes.addFileExclusions["D:"] = {"D:\\FreshGuid"};
      for (const auto& script : {configurationChangeScript(freshGuid), configurationTargetScript(freshGuid)}) {
        QVERIFY(script.exportSupported);
        const auto protectedVol = std::ranges::find(script.commands, UwfmgrKind::VolumeProtect, &UwfmgrCommand::kind);
        const auto added = std::ranges::find(script.commands, UwfmgrKind::FileAddExclusion, &UwfmgrCommand::kind);
        QVERIFY(protectedVol != script.commands.end());
        QVERIFY(added != script.commands.end());
        QCOMPARE(protectedVol->args, std::vector<std::string>{"D:"});
        QCOMPARE(added->args, std::vector<std::string>{"D:\\FreshGuid"});
      }

      // Same newly VolumeId-bound volume when maintenanceSnapshot is absent and only
      // plan.physicalVolumes (from MainWindowViewModel::reviewConfiguration) supplies the mount.
      ConfigurationPlan freshGuidViaPhysical;
      freshGuidViaPhysical.snapshot.next.overlay = {core::OverlayType::RAM, 2048, 512, 1024};
      freshGuidViaPhysical.physicalVolumes = {{"D:", simulation::application::fixtureVolumeDName, "NTFS", "Data", 16ULL << 30, 8ULL << 30,
                                               core::VolumeSupport::Supported}};
      freshGuidViaPhysical.changes.volumeProtect["D:"] = true;
      freshGuidViaPhysical.changes.volumeBindings["D:"] = core::VolumeBinding::VolumeId;
      freshGuidViaPhysical.changes.addFileExclusions["D:"] = {"D:\\FreshGuidPhysical"};
      for (const auto& script : {configurationChangeScript(freshGuidViaPhysical), configurationTargetScript(freshGuidViaPhysical)}) {
        QVERIFY(script.exportSupported);
        const auto protectedVol = std::ranges::find(script.commands, UwfmgrKind::VolumeProtect, &UwfmgrCommand::kind);
        const auto added = std::ranges::find(script.commands, UwfmgrKind::FileAddExclusion, &UwfmgrCommand::kind);
        QVERIFY(protectedVol != script.commands.end());
        QVERIFY(added != script.commands.end());
        QCOMPARE(protectedVol->args, std::vector<std::string>{"D:"});
        QCOMPARE(added->args, std::vector<std::string>{"D:\\FreshGuidPhysical"});
      }
    }
    // 1c. Unlettered GUID targets still fall back to GUID paths without dropping exclusions;
    // mounted GUID targets export their drive letter and still omit cross-drive mismatches.
    {
      ConfigurationPlan freshGuidNoSnap;
      freshGuidNoSnap.snapshot.next.overlay = {core::OverlayType::RAM, 2048, 512, 1024};
      freshGuidNoSnap.changes.setFilterEnabled = true;
      freshGuidNoSnap.changes.volumeProtect[idD] = true;
      freshGuidNoSnap.changes.volumeBindings[idD] = core::VolumeBinding::VolumeId;
      freshGuidNoSnap.changes.addFileExclusions[idD] = {"D:\\FreshGuidNoSnap"};
      for (const auto& script : {configurationChangeScript(freshGuidNoSnap), configurationTargetScript(freshGuidNoSnap)}) {
        QVERIFY(script.exportSupported);
        const auto added = std::ranges::find(script.commands, UwfmgrKind::FileAddExclusion, &UwfmgrCommand::kind);
        QVERIFY(added != script.commands.end());
        QCOMPARE(added->args, std::vector<std::string>{compat::volumePath(idD) + "FreshGuidNoSnap"});
        QVERIFY(std::ranges::any_of(script.commands, [](const auto& cmd) { return cmd.kind == UwfmgrKind::FilterEnable; }));
        QVERIFY(std::ranges::none_of(script.omissions, [](const auto& o) { return o.kind == ConfigurationScriptOmissionKind::VolumeWithoutDrive; }));
      }

      ConfigurationPlan freshGuidWithSnap;
      freshGuidWithSnap.snapshot.next.overlay = {core::OverlayType::RAM, 2048, 512, 1024};
      freshGuidWithSnap.maintenanceSnapshot = OverlayMaintenanceSnapshot{};
      freshGuidWithSnap.maintenanceSnapshot->storage.volumes = std::vector<OverlaySwapVolume>{
          {QString::fromLatin1(simulation::application::fixtureVolumeDName), QStringLiteral("D:"), {}, 16ULL << 30, true, 0, 0}};
      freshGuidWithSnap.changes.setFilterEnabled = true;
      freshGuidWithSnap.changes.volumeProtect[idD] = true;
      freshGuidWithSnap.changes.volumeBindings[idD] = core::VolumeBinding::VolumeId;
      freshGuidWithSnap.changes.addFileExclusions["D:"] = {"\\ByLetter"};
      freshGuidWithSnap.changes.addFileExclusions[idD] = {"C:\\WrongDrive"};
      const auto script = configurationChangeScript(freshGuidWithSnap);
      const auto added = std::ranges::find(script.commands, UwfmgrKind::FileAddExclusion, &UwfmgrCommand::kind);
      QVERIFY(added != script.commands.end());
      QCOMPARE(added->args, std::vector<std::string>{"D:\\ByLetter"});
      QVERIFY(std::ranges::any_of(script.omissions, [&](const auto& o) {
        return o.kind == ConfigurationScriptOmissionKind::VolumeWithoutDrive && o.target == idD;
      }));
      QVERIFY(std::ranges::none_of(script.commands, [](const auto& cmd) { return cmd.kind == UwfmgrKind::FilterEnable; }));

      // Stale maintenanceSnapshot collisions (existing letterless GUID or colliding physical drive
      // letter) must never steal a letter owned by another session volume.
      ConfigurationPlan collisionPlan;
      collisionPlan.snapshot.next.overlay = {core::OverlayType::RAM, 2048, 512, 1024};
      collisionPlan.snapshot.next.volumes = {
          {simulation::application::fixtureVolumeDName, "", true, core::VolumeBinding::DriveLetter, std::nullopt},
          {simulation::application::fixtureVolumeCName, "E:", true, core::VolumeBinding::DriveLetter, std::string("E:")},
      };
      collisionPlan.maintenanceSnapshot = OverlayMaintenanceSnapshot{};
      collisionPlan.maintenanceSnapshot->storage.volumes = std::vector<OverlaySwapVolume>{
          {QString::fromLatin1(simulation::application::fixtureVolumeDName), QStringLiteral("D:"), {}, 16ULL << 30, true, 0, 0},
          {QStringLiteral("Volume{33333333-4444-5555-6666-777777777777}"), QStringLiteral("E:"), {}, 16ULL << 30, true, 0, 0},
      };
      collisionPlan.changes.volumeBindings["D:"] = core::VolumeBinding::VolumeId;
      collisionPlan.changes.volumeBindings["{33333333-4444-5555-6666-777777777777}"] = core::VolumeBinding::VolumeId;
      collisionPlan.changes.addFileExclusions[idD] = {"\\NoDuplicateGuid"};
      QCOMPARE(collisionPlan.volumeDriveLetter("33333333-4444-5555-6666-777777777777"), std::string{});
      const auto collisionScript = configurationTargetScript(collisionPlan);
      QVERIFY(collisionScript.exportSupported);
      const auto noDup = std::ranges::find(collisionScript.commands, UwfmgrKind::FileAddExclusion, &UwfmgrCommand::kind);
      QVERIFY(noDup != collisionScript.commands.end());
      QCOMPARE(noDup->args, std::vector<std::string>{"D:\\NoDuplicateGuid"});
    }
  }

  // 2. Target snapshots across RAM -> Disk transitions explicitly emit all
  // normalized final flags so replaying on an already-Disk host cannot retain stale Persistent/ROM bits.
  for (const bool viaStorage : {false, true}) {
    core::UwfSnapshot snapshot;
    snapshot.uwfAvailable = snapshot.elevated = true;
    snapshot.current.filter.enabled = false;
    snapshot.next.filter.enabled = false;
    snapshot.current.overlay = snapshot.next.overlay = {core::OverlayType::RAM, 2048, 512, 1024};
    snapshot.next.volumes = {{simulation::application::fixtureVolumeCName, "C:", true, core::VolumeBinding::VolumeId, std::string("C:")}};
    OverlayPolicySnapshot policy;
    policy.transportAvailable = true;
    policy.current.filterEnabled = policy.next.filterEnabled = PolicyObservation<bool>::available(false);
    policy.current.overlayType = policy.next.overlayType = PolicyObservation<std::int64_t>::available(0);
    policy.current.flags = policy.next.flags = PolicyObservation<OverlayFlags>::available(OverlayFlags{0});
    policy.resetPersistentState = PolicyObservation<std::int64_t>::available(0);
    OverlayMaintenanceSnapshot maintenance;
    maintenance.capabilities.swap.support = OverlayMaintenanceSupport::Supported;
    ConfigurationChanges changes;
    if (viaStorage)
      changes.maintenance.storageVolume = QString::fromLatin1(simulation::application::fixtureVolumeDName);
    else
      changes.settings.setOverlay.type = core::OverlayType::Disk;
    const auto plan = planApplicationConfiguration({.changes = changes, .snapshot = snapshot, .policy = policy, .maintenanceSnapshot = maintenance});
    const auto script = configurationTargetScript(plan);
    QVERIFY(script.exportSupported);
    const auto findFlag = [&](const UwfmgrKind kind) -> std::optional<std::string> {
      const auto it = std::ranges::find(script.commands, kind, &UwfmgrCommand::kind);
      return it != script.commands.end() && !it->args.empty() ? std::optional{it->args.front()} : std::nullopt;
    };
    QCOMPARE(findFlag(UwfmgrKind::OverlaySetPassthrough), std::optional<std::string>{"on"});
    QCOMPARE(findFlag(UwfmgrKind::OverlaySetPersistent), std::optional<std::string>{"off"});
    QCOMPARE(findFlag(UwfmgrKind::OverlaySetReadOnlyMedia), std::optional<std::string>{"off"});
  }
}

void ConfigurationScriptTests::partialNextVolumeInventoryRefusesTargetSnapshotWithoutBlockingChangeScript() {
  using namespace uwf;
  using namespace uwf::app;
  ConfigurationPlan plan;
  plan.snapshot = maintenanceScriptSnapshot();
  plan.snapshot.current.filter.enabled = false;
  plan.snapshot.next.filter.enabled = true;
  plan.snapshot.next.volumeInventoryComplete = false;
  plan.changes.setFilterEnabled = false;

  // Pending changes export only the explicit diff and stay exportable.
  const auto changes = configurationChangeScript(plan);
  QVERIFY(changes.exportSupported);
  QCOMPARE(changes.commands.size(), std::size_t{1});
  QCOMPARE(changes.commands.front().kind, UwfmgrKind::FilterDisable);
  QVERIFY(configurationScriptExportRestriction(changes).empty());

  // Target snapshot refuses export because omitted offline volumes would be lost.
  const auto target = configurationTargetScript(plan);
  QCOMPARE(target.scope, ConfigurationScriptScope::NextConfiguration);
  QVERIFY(!target.exportSupported);
  QVERIFY(target.commands.empty());
  QVERIFY(std::ranges::any_of(target.omissions, [](const auto& o) { return o.kind == ConfigurationScriptOmissionKind::IncompleteVolumeInventory; }));
  const auto restriction = configurationScriptExportRestriction(target);
  QCOMPARE(restriction, std::string{"The next-session volume inventory is incomplete; offline or unenumerated volumes may be missing."});
  const auto scopeText = configurationScriptScope(target);
  QVERIFY(scopeText.find(restriction) != std::string::npos);
  QVERIFY(scopeText.find("This configuration snapshot includes") == std::string::npos);

  // Invalid plans still throw consistently even when next.volumeInventoryComplete is false.
  ConfigurationPlan invalidPlan = plan;
  invalidPlan.changes.setOverlay.maximumSizeMb = 0;
  QVERIFY_THROWS_EXCEPTION(std::invalid_argument, (void)configurationTargetScript(invalidPlan));
  QVERIFY_THROWS_EXCEPTION(std::invalid_argument, (void)configurationScripts(invalidPlan));
}

void ConfigurationScriptTests::configurationScriptsMatchStandaloneChangeAndTargetScripts() {
  using namespace uwf;
  using namespace uwf::app;
  for (const bool completeNext : {true, false}) {
    ConfigurationPlan plan;
    plan.snapshot = maintenanceScriptSnapshot();
    plan.snapshot.current.filter.enabled = false;
    plan.snapshot.next.filter.enabled = false;
    plan.snapshot.next.volumeInventoryComplete = completeNext;
    plan.changes.setFilterEnabled = true;
    plan.changes.addFileExclusions[simulation::application::fixtureVolumeCName] = {"\\Shared\\Cache"};

    const auto combined = configurationScripts(plan);
    const auto standaloneChanges = configurationChangeScript(plan);
    const auto standaloneTarget = configurationTargetScript(plan);
    QCOMPARE(renderConfigurationScript(combined.changes), renderConfigurationScript(standaloneChanges));
    QCOMPARE(renderConfigurationScript(combined.target), renderConfigurationScript(standaloneTarget));
    QCOMPARE(combined.changes.exportSupported, standaloneChanges.exportSupported);
    QCOMPARE(combined.target.exportSupported, standaloneTarget.exportSupported);
    QCOMPARE(combined.changes.omissions, standaloneChanges.omissions);
    QCOMPARE(combined.target.omissions, standaloneTarget.omissions);
    QCOMPARE(combined.target.scope, ConfigurationScriptScope::NextConfiguration);
  }
}

void ConfigurationScriptTests::storageScriptPrefersFreshMaintenanceSnapshotAndFallsBackToGuidOnDriveConflict() {
  using namespace uwf;
  using namespace uwf::app;
  const std::string volumeA = "aaaaaaaa-1111-2222-3333-444444444444";
  const std::string volumeB = "bbbbbbbb-1111-2222-3333-444444444444";
  const auto makePlan = [&](const std::string& selectedVolume, const QString& letterA, const QString& letterB) {
    ConfigurationPlan plan;
    plan.snapshot = maintenanceScriptSnapshot();
    plan.snapshot.current.filter.enabled = false;
    plan.snapshot.next.filter.enabled = false;
    // Stale physicalVolumes retained across MainWindow Rebase still map volume A to D:.
    plan.physicalVolumes = {
        {"C:", simulation::application::fixtureVolumeCName, "NTFS", "System", 16ULL << 30, 8ULL << 30, core::VolumeSupport::Supported},
        {"D:", compat::volumePath(volumeA), "NTFS", "DataA", 16ULL << 30, 8ULL << 30, core::VolumeSupport::Supported},
    };
    plan.maintenance.storageVolume = QString::fromStdString(selectedVolume);
    auto& observed = plan.maintenanceSnapshot.emplace();
    observed.runtime.fullCommit = false;
    observed.runtime.hormEnabled = false;
    plan.policySnapshot.current.filterEnabled.setValue(false);
    plan.policySnapshot.next.overlayType.setValue(static_cast<int>(core::OverlayType::RAM));
    plan.policySnapshot.current.overlayType.setValue(static_cast<int>(core::OverlayType::RAM));
    plan.policySnapshot.next.flags.setValue(OverlayFlags{0});
    plan.policySnapshot.current.flags.setValue(OverlayFlags{0});
    observed.storage.maximumOverlaySize = plan.snapshot.next.overlay.maximumSizeMb;
    observed.storage.volumes = std::vector<OverlaySwapVolume>{
        {QString::fromStdString(volumeA), letterA, QStringLiteral("DataA"), 16ULL << 30, true, {}, {}},
        {QString::fromStdString(volumeB), letterB, QStringLiteral("DataB"), 16ULL << 30, true, {}, {}},
    };
    return plan;
  };

  // Volume A moved D: -> E: while volume B took D:. Maintenance snapshot is fresher than
  // stale physicalVolumes: selecting A exports E: (never stale D:), while selecting B
  // sees a cross-source ownership conflict on D: (A vs B) and falls back to B's GUID.
  const auto movedA = makePlan(volumeA, QStringLiteral("E:"), QStringLiteral("D:"));
  QCOMPARE(movedA.volumeDriveLetter(volumeA), std::string("E:"));
  QCOMPARE(movedA.volumeDriveLetter(volumeB), std::string{});
  for (const auto& script : {configurationChangeScript(movedA), configurationTargetScript(movedA)}) {
    const auto swap = std::ranges::find(script.commands, UwfmgrKind::VolumeCreateSwapfile, &UwfmgrCommand::kind);
    QVERIFY(swap != script.commands.end());
    QCOMPARE(swap->args, std::vector<std::string>{"E:"});
  }

  const auto conflictedB = makePlan(volumeB, QStringLiteral("E:"), QStringLiteral("D:"));
  for (const auto& script : {configurationChangeScript(conflictedB), configurationTargetScript(conflictedB)}) {
    const auto swap = std::ranges::find(script.commands, UwfmgrKind::VolumeCreateSwapfile, &UwfmgrCommand::kind);
    QVERIFY(swap != script.commands.end());
    QCOMPARE(swap->args, std::vector<std::string>{compat::volumePath(volumeB)});
  }

  // Volume A observed without a drive letter in the maintenance snapshot must not borrow stale D:.
  const auto unmountedA = makePlan(volumeA, QString{}, QStringLiteral("D:"));
  QCOMPARE(unmountedA.volumeDriveLetter(volumeA), std::string{});
  for (const auto& script : {configurationChangeScript(unmountedA), configurationTargetScript(unmountedA)}) {
    const auto swap = std::ranges::find(script.commands, UwfmgrKind::VolumeCreateSwapfile, &UwfmgrCommand::kind);
    QVERIFY(swap != script.commands.end());
    QCOMPARE(swap->args, std::vector<std::string>{compat::volumePath(volumeA)});
  }
}

}  // namespace
QTEST_APPLESS_MAIN(ConfigurationScriptTests)
#include "ConfigurationScriptTests.moc"
