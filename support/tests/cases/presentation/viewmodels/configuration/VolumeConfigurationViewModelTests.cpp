// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QSignalSpy>
#include <QTest>
#include <algorithm>
#include <array>
#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "application/configuration/commands/UwfmgrCommandCodec.h"
#include "application/configuration/execution/ConfigurationExecutor.h"
#include "application/uwf/adapters/UwfConfigurationRepository.h"
#include "application/uwf/adapters/UwfReadState.h"
#include "cases/presentation/viewmodels/common/ViewModelStateFixture.h"
#include "presentation/viewmodels/configuration/ConfigurationViewModel.h"
#include "presentation/viewmodels/configuration/VolumeConfigurationViewModel.h"
#include "simulation/app/ConfigurationState.h"
#include "simulation/app/SimulatedUwf.h"
#include "simulation/uwf/FakeUwfBackend.h"
#include "support/app/ReadOnlyFileBrowserFixture.h"

namespace {
using namespace uwf;
using namespace uwf::test::viewmodels;

class VolumeConfigurationViewModelTests final : public QObject {
  Q_OBJECT
 private slots:
  void volumeEditsTrackOnlyChangesFromTheBaseline();
  void volumeBaselinesKeepCurrentOnlyAndMissingSemantics();
  void unletteredVolumesUseIdentityForProtectionAndKeepPathsReadOnly();
  void identicalSessionPatternsStayWithTheirOwnVolumeDespiteSavedDriveAliases();
  void unletteredProtectionAppliesByIdentityAndClearsOnlyAfterReadback();
  void unletteredProtectionRequiresValidIdentityAndRuntimeAdmission();
  void removedNextVolumeIsRecreatedThroughTheConfigurationBoundary_data();
  void removedNextVolumeIsRecreatedThroughTheConfigurationBoundary();
  void volumeCommitAvailability_data();
  void volumeCommitAvailability();
  void missingFileSystemExplainsUnavailableFileOperations();
  void capacityTextDistinguishesMissingValuesFromZero();
  void manualCommitRequiresConfirmedRuntimeCapability_data();
  void manualCommitRequiresConfirmedRuntimeCapability();
  void registrationNoticeFollowsPhysicalAdmission_data();
  void registrationNoticeFollowsPhysicalAdmission();
  void unknownCurrentProtectionShowsUnknownOverlayAndCommitHints();
};

void VolumeConfigurationViewModelTests::identicalSessionPatternsStayWithTheirOwnVolumeDespiteSavedDriveAliases() {
  const std::string firstId = "Volume{aaaaaaaa-1111-2222-3333-444444444444}";
  const std::string secondId = "Volume{bbbbbbbb-1111-2222-3333-444444444444}";
  presentation::ConfigurationViewModel configuration(8192);
  const auto a = configuration.addVolume({.driveLetter = "C:", .volumeName = firstId, .fileSystem = "NTFS", .label = {}}, false);
  const auto b = configuration.addVolume({.driveLetter = "D:", .volumeName = secondId, .fileSystem = "NTFS", .label = {}}, false);
  auto state = snapshot();
  state.current.volumes = {{firstId, "C:", true, core::VolumeBinding::VolumeId, std::string("C:")}};
  // The saved C: belongs to B's registration metadata. Its actual mount is D:.
  state.next.volumes = {{secondId, "C:", true, core::VolumeBinding::DriveLetter, std::string("D:")}};
  state.current.fileExclusions = {{firstId, {"\\Shared"}}};
  state.next.fileExclusions = {{secondId, {"\\Shared"}}};
  configuration.resetSnapshot(state);
  QCOMPARE(a->files()->draft().current(), QStringList{QStringLiteral("C:\\Shared")});
  QVERIFY(a->files()->draft().next().isEmpty());
  QVERIFY(b->files()->draft().current().isEmpty());
  QCOMPARE(b->files()->draft().next(), QStringList{QStringLiteral("D:\\Shared")});
  QCOMPARE(a->files()->rowCount(), 1);
  QCOMPARE(b->files()->rowCount(), 1);
  QCOMPARE(a->files()->index(0).data(presentation::BadgeRole).toInt(), static_cast<int>(presentation::ItemBadge::Remove));
  QCOMPARE(b->files()->index(0).data(presentation::BadgeRole).toInt(), static_cast<int>(presentation::ItemBadge::Add));
  const auto guidB = QString::fromStdString(compat::volumePath(secondId)) + QStringLiteral("Shared");
  QVERIFY(!a->files()->draft().equal(QStringLiteral("C:\\Shared"), guidB));
  QVERIFY(!b->files()->draft().equal(QStringLiteral("C:\\Shared"), guidB));
  QVERIFY(b->files()->draft().equal(QStringLiteral("D:\\Shared"), guidB));
  QVERIFY(b->editor()->files()->removeSelection({{guidB, std::nullopt}}));
  const auto pending = configuration.editSession().pendingChanges();
  QCOMPARE(pending.removeFileExclusions.size(), std::size_t{1});
  QCOMPARE(pending.removeFileExclusions.at(compat::normalizeVolumeId(secondId)), std::vector<std::string>{"D:\\Shared"});
}

void VolumeConfigurationViewModelTests::volumeEditsTrackOnlyChangesFromTheBaseline() {
  app::VolumeStatusEditor model;
  const core::VolumeRecord current{"Volume{A}", "C:", true, uwf::core::VolumeBinding::DriveLetter};
  const core::VolumeRecord next{"Volume{A}", "C:", false, uwf::core::VolumeBinding::VolumeId};
  model.reset({.current = &current, .next = &next});

  QVERIFY(!model.pendingProtection());
  QVERIFY(!model.pendingBinding());
  QVERIFY(!model.editProtection(false));
  QVERIFY(model.editProtection(true));
  QCOMPARE(model.pendingProtection(), std::optional<bool>(true));
  QVERIFY(model.editProtection(false));
  QVERIFY(!model.pendingProtection());

  QVERIFY(!model.editBinding(uwf::core::VolumeBinding::VolumeId));
  QVERIFY(model.editBinding(uwf::core::VolumeBinding::DriveLetter));
  QCOMPARE(model.pendingBinding(), std::optional<uwf::core::VolumeBinding>(uwf::core::VolumeBinding::DriveLetter));

  model.reset({});
  QVERIFY(!model.editProtection(true));
  QVERIFY(!model.pendingProtection());
  QVERIFY(!model.pendingBinding());
}

void VolumeConfigurationViewModelTests::volumeBaselinesKeepCurrentOnlyAndMissingSemantics() {
  app::VolumeStatusEditor model;
  QSignalSpy availability(&model, &app::VolumeStatusEditor::availabilityChanged);
  const core::VolumeRecord current{uwf::simulation::application::fixtureVolumeCName, "C:", true, uwf::core::VolumeBinding::VolumeId};
  model.reset({.current = &current});
  QCOMPARE(model.currentProtection(), std::optional<bool>{true});
  QVERIFY(!model.draft().protectedVolume());
  QVERIFY(!model.draft().hasConfiguration);
  QCOMPARE(model.draft().binding, core::VolumeBinding::DriveLetter);
  QVERIFY(!model.bindingEnabled());
  QVERIFY(!model.editBinding(uwf::core::VolumeBinding::VolumeId));
  QVERIFY(!model.editProtection(false));
  QVERIFY(!model.pendingProtection());
  QVERIFY(!model.pendingBinding());
  // Current membership alone does not establish permission to register again.
  QVERIFY(!model.editProtection(true));
  QVERIFY(!model.pendingProtection());
  QVERIFY(!model.bindingEnabled());
  model.reset({});
  QVERIFY(!model.pendingProtection());
  QVERIFY(!model.editProtection(true));
  QVERIFY(!model.draft().protectedVolume());
  model.setUnsupported();
  QCOMPARE(availability.count(), 3);
  QVERIFY(!model.controlsEnabled());
  model.setUnsupported();
  QCOMPARE(availability.count(), 3);
  QVERIFY(!model.editBinding(uwf::core::VolumeBinding::VolumeId));
}

void VolumeConfigurationViewModelTests::unletteredVolumesUseIdentityForProtectionAndKeepPathsReadOnly() {
  constexpr auto firstId = "Volume{AAAAAAAA-1111-2222-3333-444444444444}";
  constexpr auto secondId = "Volume{BBBBBBBB-1111-2222-3333-444444444444}";
  core::VolumeInfo first{.driveLetter = {}, .volumeName = firstId, .fileSystem = "NTFS", .label = {}};
  core::VolumeInfo second{.driveLetter = {}, .volumeName = "\\\\?\\Volume{bbbbbbbb-1111-2222-3333-444444444444}\\", .fileSystem = "NTFS", .label = {}};
  auto browser = std::make_shared<test::application::ReadOnlyFileBrowser>();
  presentation::ConfigurationViewModel configuration(8192, {}, {}, {}, browser);
  const auto a = configuration.addVolume(first, false);
  const auto b = configuration.addVolume(second, true);
  const auto addressed = configuration.addVolume(disk(), false);
  auto state = snapshot();
  state.current.volumes = {{secondId, "", false, core::VolumeBinding::VolumeId}, {firstId, "", true, core::VolumeBinding::VolumeId}};
  state.next.volumes = {{firstId, "", false, core::VolumeBinding::VolumeId}, {secondId, "", true, core::VolumeBinding::VolumeId}};
  state.current.fileExclusions[firstId] = {"\\First\\current.txt"};
  state.next.fileExclusions[firstId] = {"\\First\\next.txt"};
  state.current.fileExclusions[secondId] = {"\\Second\\current.txt"};
  state.next.fileExclusions[secondId] = {"\\Second\\next.txt"};
  configuration.resetSnapshot(state);
  QCOMPARE(a->status()->currentProtection(), std::optional<bool>{true});
  QVERIFY(!a->status()->draft().protectedVolume());
  QCOMPARE(b->status()->currentProtection(), std::optional<bool>{false});
  QVERIFY(b->status()->draft().protectedVolume());
  QCOMPARE(a->snapshotState().current->volumeName, std::string(firstId));
  QCOMPARE(b->snapshotState().current->volumeName, std::string(secondId));
  QVERIFY(a->volumeIdentity() != b->volumeIdentity());
  QCOMPARE(configuration.volume(a->volumeIdentity()), a);
  QCOMPARE(configuration.volume(b->volumeIdentity()), b);
  QVERIFY(!configuration.volume(QString{}));
  app::UwfmgrCommand emptyTarget;
  emptyTarget.kind = app::UwfmgrKind::VolumeProtect;
  emptyTarget.args = {""};
  (void)configuration.editSession().importCommands({emptyTarget});
  QVERIFY(configuration.editSession().pendingChanges().empty());
  const auto addressedPattern = [](const std::string& volume, const QString& pattern) { return app::paths::volumeFilePath({volume, pattern}); };
  QCOMPARE(a->files()->draft().current(), QStringList{addressedPattern(firstId, QStringLiteral("\\First\\current.txt"))});
  QCOMPARE(a->files()->draft().next(), QStringList{addressedPattern(firstId, QStringLiteral("\\First\\next.txt"))});
  QCOMPARE(b->files()->draft().current(), QStringList{addressedPattern(secondId, QStringLiteral("\\Second\\current.txt"))});
  QCOMPARE(b->files()->draft().next(), QStringList{addressedPattern(secondId, QStringLiteral("\\Second\\next.txt"))});
  QVERIFY(addressed->files()->canBrowseFiles());
  QVERIFY(addressed->editor()->files()->fileEntryKindOperation());
  for (const auto& model : {a, b}) {
    QVERIFY(!model->registry());
    QVERIFY(model->snapshotState().editable);
    QVERIFY(!model->editor()->files()->readOnly());
    QCOMPARE(model->files()->rowCount(), 2);
    QVERIFY(!model->files()->canBrowseFiles());
    QVERIFY(model->files()->canAdd());
    QVERIFY(!model->editor()->files()->fileEntryKindOperation());
    QVERIFY(model->files()->canRemoveSelection({model->files()->draft().next().front()}));
    QVERIFY(model->status()->controlsEnabled());
    QVERIFY(!model->status()->bindingEnabled());
    QCOMPARE(model->status()->draft().binding, core::VolumeBinding::VolumeId);
    QVERIFY(!model->status()->editBinding(core::VolumeBinding::DriveLetter));
    QVERIFY(!model->status()->pendingBinding());
    const bool baseline = model->status()->draft().protectedVolume();
    const auto current = model->status()->currentProtection();
    QVERIFY(model->editor()->importProtect(!baseline));
    const auto pending = configuration.editSession().pendingChanges();
    QCOMPARE(pending.volumeProtect.size(), std::size_t{1});
    QCOMPARE(pending.volumeProtect.at(model->volumeIdentity().toStdString()), !baseline);
    QVERIFY(!pending.volumeProtect.contains(std::string{}));
    QVERIFY(pending.volumeBindings.empty());
    QVERIFY(pending.addFileExclusions.empty());
    QVERIFY(pending.removeFileExclusions.empty());
    QCOMPARE(model->status()->currentProtection(), current);
    QVERIFY(model->editor()->importProtect(baseline));
    QVERIFY(configuration.editSession().pendingChanges().empty());
    QCOMPARE(model->editor()->importAddFileExclusion(QStringLiteral("C:\\hidden.txt")), app::ExclusionImportOutcome::RejectedNotOnVolume);
    QVERIFY(!model->commitAvailability().files);
    QVERIFY(!model->commitAvailability().registry);
    QVERIFY(!model->commitAvailability().overlay);
  }
  QVERIFY(browser->inspections.isEmpty());
  QVERIFY(configuration.editSession().pendingChanges().empty());
  // A missing Current record must not borrow another unlettered partition.
  state.current.volumes.erase(state.current.volumes.begin());
  configuration.resetSnapshot(state);
  QVERIFY(!b->snapshotState().current);
  QVERIFY(b->status()->draft().protectedVolume());
  QCOMPARE(a->status()->currentProtection(), std::optional<bool>{true});
}

void VolumeConfigurationViewModelTests::unletteredProtectionAppliesByIdentityAndClearsOnlyAfterReadback() {
  constexpr auto id = "aaaaaaaa-1111-2222-3333-444444444444";
  uwf::simulation::FakeUwfBackend::State initial;
  initial.runtime.host.physicalVolumes[id] = {true, true};
  const auto backend = std::make_shared<uwf::simulation::FakeUwfBackend>(std::move(initial));
  const auto system = uwf::simulation::makeSimulatedUwf(backend);
  (void)compat::call(*system, compat::AddVolume{id, {}});
  (void)compat::call(*system, compat::SetVolume{id, compat::VolumeProperty::Protected, true});
  backend->simulateRestart();
  QVERIFY(system->refreshState().succeeded());
  const auto before = backend->snapshot();
  const auto observed = app::publishedUwfSnapshot(system->state(), app::UwfCapability::Available, true, {});
  presentation::ConfigurationViewModel configuration(8192);
  const auto volume = configuration.addVolume({.driveLetter = {}, .volumeName = compat::volumePath(id), .fileSystem = {}, .label = {}}, false);
  configuration.resetSnapshot(observed);
  QVERIFY(volume->status()->controlsEnabled());
  QCOMPARE(volume->status()->currentProtection(), std::optional<bool>{true});
  QVERIFY(volume->status()->draft().protectedVolume());
  backend->clearTrace();
  QVERIFY(volume->editor()->importProtect(false));
  const auto changes = configuration.editSession().pendingChanges();
  QCOMPARE(changes.volumeProtect, (std::map<std::string, bool>{{id, false}}));
  QVERIFY(backend->trace().empty());
  QVERIFY(backend->snapshot() == before);
  const auto result = app::ConfigurationExecutor(app::uwfConfigurationRepository(system)).apply(app::planConfiguration(changes, observed));
  QCOMPARE(result.failedOperations(), 0);
  QCOMPARE(result.succeededOperations(), 1);
  QVERIFY(result.anyWriteConfirmed());
  // Executing the immutable plan does not pretend the editor has read it.
  QCOMPARE(volume->status()->pendingProtection(), std::optional<bool>{false});
  QVERIFY(backend->snapshot().current == before.current);
  const auto next = compat::call(*system, compat::GetVolumes{compat::Session::Next}).volumes;
  QCOMPARE(next.size(), std::size_t{1});
  QCOMPARE(next.front().id, std::string(id));
  QVERIFY(!next.front().protectedVolume);
  QVERIFY(!next.front().bindByDriveLetter);
  QCOMPARE(next.front().driveLetter, std::optional<std::string>{std::string{}});
  configuration.resetSnapshot(app::publishedUwfSnapshot(system->state(), app::UwfCapability::Available, true, {}));
  QVERIFY(configuration.editSession().pendingChanges().empty());
  QCOMPARE(volume->status()->currentProtection(), std::optional<bool>{true});
  QVERIFY(!volume->status()->draft().protectedVolume());
}

void VolumeConfigurationViewModelTests::unletteredProtectionRequiresValidIdentityAndRuntimeAdmission() {
  for (const bool available : {false, true})
    for (const bool elevated : {false, true})
      for (const bool horm : {false, true}) {
        presentation::ConfigurationViewModel configuration(8192);
        const auto volume = configuration.addVolume(
            {.driveLetter = {}, .volumeName = "Volume{aaaaaaaa-1111-2222-3333-444444444444}", .fileSystem = {}, .label = {}, .physical = {true, true}}, false);
        auto state = snapshot();
        state.uwfAvailable = available;
        state.elevated = elevated;
        state.runtime.hormEnabled = horm;
        configuration.resetSnapshot(state);
        const bool allowed = available && elevated && !horm;
        QCOMPARE(volume->status()->controlsEnabled(), allowed);
        QCOMPARE(volume->editor()->importProtect(true), allowed);
        QCOMPARE(configuration.editSession().pendingChanges().volumeProtect.size(), allowed ? std::size_t{1} : std::size_t{0});
        QVERIFY(!configuration.editSession().pendingChanges().volumeProtect.contains(std::string{}));
      }
  for (const auto& id : {std::string{}, std::string{"not-a-volume-guid"}}) {
    presentation::ConfigurationViewModel configuration(8192);
    const auto volume = configuration.addVolume({.driveLetter = {}, .volumeName = id, .fileSystem = {}, .label = {}}, false);
    configuration.resetSnapshot(snapshot());
    volume->status()->setControlsEnabled(true);
    QVERIFY(!volume->status()->controlsEnabled());
    QVERIFY(!volume->editor()->importProtect(true));
    QVERIFY(configuration.editSession().pendingChanges().empty());
  }
}

void VolumeConfigurationViewModelTests::removedNextVolumeIsRecreatedThroughTheConfigurationBoundary_data() {
  QTest::addColumn<bool>("currentFilter");
  QTest::addColumn<bool>("currentProtected");
  QTest::addColumn<bool>("currentBoundByDrive");
  QTest::addColumn<bool>("importCommand");
  QTest::addColumn<bool>("protect");
  for (const bool currentFilter : {false, true})
    for (const bool currentProtected : {false, true})
      for (const bool currentBoundByDrive : {false, true})
        for (const bool importCommand : {false, true})
          for (const bool protect : {false, true}) {
            const auto row = QStringLiteral("filter-%1-current-%2-binding-%3-%4-%5")
                                 .arg(currentFilter ? "on" : "off", currentProtected ? "protected" : "unprotected", currentBoundByDrive ? "drive" : "identity",
                                      importCommand ? "import" : "edit", protect ? "protect" : "unprotect");
            QTest::newRow(qUtf8Printable(row)) << currentFilter << currentProtected << currentBoundByDrive << importCommand << protect;
          }
}

void VolumeConfigurationViewModelTests::removedNextVolumeIsRecreatedThroughTheConfigurationBoundary() {
  QFETCH(bool, currentFilter);
  QFETCH(bool, currentProtected);
  QFETCH(bool, currentBoundByDrive);
  QFETCH(bool, importCommand);
  QFETCH(bool, protect);
  constexpr auto volumeId = "11111111-2222-3333-4444-555555555555";
  uwf::simulation::FakeUwfBackend::State initial;
  initial.runtime.host.physicalVolumes[volumeId] = {true, true};
  initial.runtime.host.fileMaintenancePrefixes[volumeId] = "C:";
  const auto backend = std::make_shared<uwf::simulation::FakeUwfBackend>(initial);
  const auto system = uwf::simulation::makeSimulatedUwf(backend);
  // Reach Current-only membership through public operations, rather than
  // seeding an arbitrary difference between the two configuration sessions.
  (void)compat::call(*system, compat::AddVolume{volumeId, "C:"});
  (void)compat::call(*system, compat::SetVolume{volumeId, compat::VolumeProperty::Protected, currentProtected});
  (void)compat::call(*system, compat::SetVolume{volumeId, compat::VolumeProperty::BindByDriveLetter, currentBoundByDrive});
  (void)compat::call(*system, compat::SetBoolean{compat::BooleanProperty::FilterEnabled, currentFilter});
  backend->simulateRestart();
  QVERIFY(system->refreshState().succeeded());
  const auto current = backend->snapshot().current;
  (void)compat::call(*system, compat::RemoveVolume{volumeId});
  const auto before = backend->snapshot();
  QVERIFY(before.current == current);
  QVERIFY(before.next.volumes.empty());
  backend->clearTrace();

  const auto baseline = app::publishedUwfSnapshot(system->state(), app::UwfCapability::Available, true, {});
  QCOMPARE(baseline.current.volumes.size(), std::size_t{1});
  QVERIFY(baseline.next.volumes.empty());
  presentation::ConfigurationViewModel configuration(0);
  auto physical = disk();
  physical.volumeName = "Volume{" + std::string(volumeId) + '}';
  const auto volume = configuration.addVolume(physical, false);
  configuration.resetSnapshot(baseline);
  const auto status = volume->status();
  QCOMPARE(status->currentProtection().value_or(false), currentProtected);
  QVERIFY(status->controlsEnabled());
  QVERIFY(!status->draft().hasConfiguration);
  QVERIFY(!status->draft().protectedVolume());
  QCOMPARE(status->draft().binding, core::VolumeBinding::DriveLetter);
  QVERIFY(!status->bindingEnabled());
  QVERIFY(!status->editBinding(uwf::core::VolumeBinding::VolumeId));
  QVERIFY(configuration.editSession().pendingChanges().empty());

  if (importCommand) {
    QList<app::UwfmgrCommand> commands;
    for (const auto& command : app::parseUwfmgrText(protect ? "uwfmgr volume protect C:" : "uwfmgr volume unprotect C:")) commands.append(command);
    const auto report = configuration.editSession().importCommands(commands);
    QCOMPARE(report.size(), 1);
    QCOMPARE(report.front().status, protect ? app::ImportResult::Status::Success : app::ImportResult::Status::Duplicate);
  } else {
    QCOMPARE(status->editProtection(protect), protect);
  }
  QCOMPARE(status->bindingEnabled(), protect);
  QVERIFY(!status->pendingBinding());
  QVERIFY(backend->snapshot() == before);
  const auto changes = configuration.editSession().pendingChanges();
  QCOMPARE(changes.volumeProtect.size(), protect ? std::size_t{1} : std::size_t{0});
  if (protect) QCOMPARE(changes.volumeProtect.at("C:"), true);
  QVERIFY(changes.volumeBindings.empty());
  const auto result = app::ConfigurationExecutor(app::uwfConfigurationRepository(system)).apply(app::planConfiguration(changes, baseline));
  QCOMPARE(result.failedOperations(), 0);
  QCOMPARE(result.anyWriteConfirmed(), protect);
  QCOMPARE(result.succeededOperations(), protect ? 1 : 0);

  auto expected = before;
  if (protect)
    expected.next.volumes.emplace(volumeId, uwf::simulation::FakeUwfBackend::VolumeConfiguration{
                                                .volume = {volumeId, "C:", true, true, std::nullopt}, .fileExclusions = {}, .swapfileSize = 0});
  QVERIFY(backend->snapshot() == expected);
  if (protect) {
    const auto next = compat::call(*system, compat::GetVolumes{compat::Session::Next}).volumes;
    QCOMPARE(next.size(), std::size_t{1});
    QCOMPARE(next.front().id, std::string(volumeId));
    QCOMPARE(next.front().driveLetter, std::optional<std::string>{"C:"});
    QVERIFY(next.front().protectedVolume);
    QVERIFY(next.front().bindByDriveLetter);
    QVERIFY(!next.front().commitPending.has_value());
    QVERIFY(compat::call(*system, compat::GetFileExclusions{volumeId, compat::Session::Next}).empty());
  }
  const auto trace = backend->trace();
  QCOMPARE(std::ranges::any_of(trace, [](const auto& entry) { return compat::isWrite(entry.request); }), protect);
  configuration.resetSnapshot(app::publishedUwfSnapshot(system->state(), app::UwfCapability::Available, true, {}));
  QCOMPARE(status->currentProtection().value_or(false), currentProtected);
  QCOMPARE(status->draft().hasConfiguration, protect);
  QCOMPARE(status->draft().protectedVolume(), protect);
  QCOMPARE(status->draft().binding, core::VolumeBinding::DriveLetter);
  QVERIFY(configuration.editSession().pendingChanges().empty());
}

void VolumeConfigurationViewModelTests::volumeCommitAvailability_data() {
  using Support = core::VolumeSupport;
  QTest::addColumn<Support>("support");
  QTest::addColumn<QString>("fileSystem");
  QTest::addColumn<bool>("fileOperations");
  QTest::addColumn<bool>("protection");
  QTest::addColumn<bool>("registryHost");
  QTest::addColumn<bool>("filter");
  QTest::addColumn<bool>("elevated");
  QTest::addColumn<bool>("protectedVolume");
  struct FileSystem {
    Support support;
    const char* name;
    bool files, protectable;
  };
  constexpr std::array systems{FileSystem{Support::Supported, "NTFS", true, true}, FileSystem{Support::Supported, "FAT32", true, true},
                               FileSystem{Support::FileSystemLimited, "exFAT", false, true}, FileSystem{Support::NotFixedLocalDisk, "NTFS", false, false},
                               FileSystem{Support::ExceedsMaxSize, "NTFS", false, false}};
  for (const auto& system : systems)
    for (const bool registryHost : {false, true})
      for (const bool filter : {false, true})
        for (const bool elevated : {false, true})
          for (const bool protectedVolume : {false, true}) {
            const auto name = QStringLiteral("%1-%2-host%3-filter%4-elevated%5-protected%6")
                                  .arg(system.name)
                                  .arg(static_cast<int>(system.support))
                                  .arg(registryHost)
                                  .arg(filter)
                                  .arg(elevated)
                                  .arg(protectedVolume);
            QTest::newRow(qUtf8Printable(name)) << system.support << QString::fromLatin1(system.name) << system.files << system.protectable << registryHost
                                                << filter << elevated << protectedVolume;
          }
}

void VolumeConfigurationViewModelTests::volumeCommitAvailability() {
  QFETCH(core::VolumeSupport, support);
  QFETCH(QString, fileSystem);
  QFETCH(bool, fileOperations);
  QFETCH(bool, protection);
  QFETCH(bool, registryHost);
  QFETCH(bool, filter);
  QFETCH(bool, elevated);
  QFETCH(bool, protectedVolume);
  auto volume = disk();
  volume.support = support;
  volume.fileSystem = fileSystem.toStdString();
  volume.freeBytes = 1ULL << 30;
  volume.totalBytes = 2ULL << 30;
  presentation::VolumeConfigurationViewModel model(std::make_shared<app::VolumeConfigurationEditor>(volume, registryHost));
  const auto initial = model.commitAvailability();
  QVERIFY(!initial.files && !initial.registry && !initial.overlay);
  auto current = snapshot();
  current.current.filter.enabled = filter;
  current.current.volumes[0].isProtected = protectedVolume;
  current.runtime.systemVolumeProtected = protectedVolume;
  current.elevated = elevated;
  model.editor()->applySnapshot(current);
  const auto available = model.commitAvailability();
  QCOMPARE(available.files, fileOperations && filter && elevated && protectedVolume);
  QCOMPARE(available.registry, registryHost && protection && filter && elevated && protectedVolume);
  QCOMPARE(available.menu, available.files || available.registry);
  QCOMPARE(available.overlay, protection && fileSystem == QStringLiteral("NTFS") && filter && elevated && protectedVolume);
  QVERIFY(!available.overlayHint.isEmpty());
  QVERIFY(!available.commitHint.isEmpty());
  QCOMPARE(model.capacityText(), fileSystem + QStringLiteral(" · 1 GB free / 2 GB"));
  QCOMPARE(presentation::volumeSupportText(support, volume.fileSystem).isEmpty(), support == core::VolumeSupport::Supported);
}

void VolumeConfigurationViewModelTests::missingFileSystemExplainsUnavailableFileOperations() {
  auto volume = disk();
  volume.support = core::VolumeSupport::FileSystemLimited;
  volume.fileSystem.clear();
  const auto fileHint = QStringLiteral("The file system could not be identified. File exclusions and per-file commits are temporarily unavailable.");
  const auto registryHint =
      QStringLiteral("You can still commit registry changes. Per-file commits are unavailable because the file system could not be identified.");
  QCOMPARE(presentation::volumeSupportText(volume.support, volume.fileSystem), fileHint);
  for (const bool hostsRegistry : {false, true}) {
    presentation::VolumeConfigurationViewModel model(std::make_shared<app::VolumeConfigurationEditor>(volume, hostsRegistry));
    model.editor()->applySnapshot(snapshot());
    const auto commits = model.commitAvailability();
    QVERIFY(!commits.files);
    QCOMPARE(commits.registry, hostsRegistry);
    QCOMPARE(commits.commitHint, hostsRegistry ? registryHint : fileHint);
  }
}

void VolumeConfigurationViewModelTests::capacityTextDistinguishesMissingValuesFromZero() {
  auto volume = disk();
  const auto capacity = [&] {
    return presentation::VolumeConfigurationViewModel(std::make_shared<app::VolumeConfigurationEditor>(volume, false)).capacityText();
  };
  volume.freeBytes.reset();
  QCOMPARE(capacity(), QStringLiteral("NTFS · — free / 512 GB"));
  volume.totalBytes.reset();
  QCOMPARE(capacity(), QStringLiteral("NTFS · — free / —"));
  volume.freeBytes = 0;
  QCOMPARE(capacity(), QStringLiteral("NTFS · 0 B free / —"));
}

void VolumeConfigurationViewModelTests::manualCommitRequiresConfirmedRuntimeCapability_data() {
  QTest::addColumn<int>("mode");
  QTest::addColumn<bool>("allowed");
  QTest::newRow("normal") << 0 << true;
  QTest::newRow("unknown-horm") << 1 << false;
  QTest::newRow("unknown-flags") << 2 << false;
  QTest::newRow("unknown-rom-disposition") << 3 << false;
  QTest::newRow("read-only-rom") << 4 << false;
  QTest::newRow("horm-active") << 5 << false;
  QTest::newRow("filter-transition") << 6 << true;
  QTest::newRow("horm-disabled-transition") << 7 << true;
  QTest::newRow("full-commit") << 8 << false;
}

void VolumeConfigurationViewModelTests::manualCommitRequiresConfirmedRuntimeCapability() {
  QFETCH(int, mode);
  QFETCH(bool, allowed);
  presentation::VolumeConfigurationViewModel model(std::make_shared<app::VolumeConfigurationEditor>(disk(), true));
  auto state = snapshot();
  state.current.filter.enabled = true;
  state.current.volumes[0].isProtected = true;
  state.runtime.systemVolumeProtected = true;
  state.runtime.hormEnabled = mode == 1 ? std::nullopt : std::optional{mode == 5};
  state.runtime.currentOverlayFlags = mode == 2 ? core::ObservedOverlayFlags::unknown() : core::ObservedOverlayFlags::observed(mode >= 3 ? 4u : 0u);
  state.runtime.romDisposition = mode == 3 ? std::nullopt : std::optional<std::uint32_t>{mode == 6 ? 1u : mode == 7 ? 3u : mode == 8 ? 4u : 0u};
  state.runtime.fullCommit = mode == 8;
  model.editor()->applySnapshot(state);
  const auto available = model.commitAvailability();
  QCOMPARE(available.files, allowed);
  QCOMPARE(available.registry, allowed);
  QCOMPARE(available.registryDeletion, allowed || mode == 8);
  QVERIFY(available.overlay);
  if (mode >= 1 && mode <= 3) QCOMPARE(available.commitHint, QStringLiteral("The commit or HORM state is unknown. Refresh before continuing."));
  if (mode == 8) {
    // ROM + FullCommit still permits direct registry deletion from the live hive.
    QCOMPARE(available.commitHint,
             QStringLiteral("Full volume commit mode is active; new changes are saved directly. Only registry deletion remains available."));
    QCOMPARE(available.registryDeletionHint, QStringLiteral("Delete and commit registry changes from the active hive. This cannot be undone."));
  }
  if (mode == 7) {
    // Automation pauses through the first restart; manual maintenance uses the
    // effective current capability instead of inheriting that pause.
    QVERIFY(model.status()->controlsEnabled());
  }
}

void VolumeConfigurationViewModelTests::registrationNoticeFollowsPhysicalAdmission_data() {
  QTest::addColumn<int>("physicalState");
  QTest::addColumn<bool>("registered");
  QTest::addColumn<bool>("limitedFileSystem");
  for (int state = 0; state < 4; ++state)
    for (const bool registered : {false, true})
      for (const bool limited : {false, true})
        QTest::newRow(qUtf8Printable(QStringLiteral("physical-%1/registered-%2/limited-%3").arg(state).arg(registered).arg(limited)))
            << state << registered << limited;
}
void VolumeConfigurationViewModelTests::registrationNoticeFollowsPhysicalAdmission() {
  QFETCH(int, physicalState);
  QFETCH(bool, registered);
  QFETCH(bool, limitedFileSystem);
  const core::PhysicalVolumeFacts facts[] = {{}, {false, {}}, {true, false}, {true, true}};
  auto physical = disk();
  physical.physical = facts[physicalState];
  if (limitedFileSystem) {
    physical.fileSystem = "exFAT";
    physical.support = core::VolumeSupport::FileSystemLimited;
  }
  presentation::VolumeConfigurationViewModel model(std::make_shared<app::VolumeConfigurationEditor>(physical, false));
  auto state = snapshot();
  state.current.volumes.clear();
  state.next.volumes.clear();
  state.runtime.systemVolumeProtected = false;
  if (registered) state.next.volumes.push_back({physical.volumeName, physical.driveLetter, true, core::VolumeBinding::DriveLetter});
  model.editor()->applySnapshot(state);
  const bool eligible = physicalState == 3;
  QCOMPARE(model.status()->controlsEnabled(), registered || eligible);
  QCOMPARE(model.runtimeNotice().isEmpty(), registered || eligible);
  if (!registered && physicalState == 2) QVERIFY(model.runtimeNotice().contains(QStringLiteral("storage bus")));
  if (!registered && physicalState == 0) QVERIFY(model.runtimeNotice().contains(QStringLiteral("could not be confirmed")));
  const auto capability = presentation::volumeSupportText(physical.support, physical.fileSystem);
  QCOMPARE(capability.isEmpty(), !limitedFileSystem);
  QVERIFY(!capability.contains(QStringLiteral("can be protected")));
  if (limitedFileSystem) {
    QVERIFY(capability.contains(QStringLiteral("exFAT")));
    QVERIFY(capability.contains(QStringLiteral("file exclusions and per-file commit are not supported")));
  }
}

void VolumeConfigurationViewModelTests::unknownCurrentProtectionShowsUnknownOverlayAndCommitHints() {
  constexpr auto dataGuid = "33333333-4444-5555-6666-777777777777";
  constexpr auto systemGuid = "11111111-2222-3333-4444-555555555555";
  const auto makeDisk = [](const std::string& drive, const std::string& guid, const std::string& fs, const core::VolumeSupport support) {
    core::VolumeInfo info;
    info.driveLetter = drive;
    info.volumeName = compat::volumePath(guid);
    info.fileSystem = fs;
    info.support = support;
    info.physical = {true, true};
    return info;
  };
  const QString expectedOverlayUnknown =
      QStringLiteral("The volume's current protection state could not be confirmed. Refresh before inspecting its overlay.");
  const QString expectedCommitUnknown = QStringLiteral("The volume's current protection state could not be confirmed. Refresh before committing changes.");

  // 1. NTFS data volume omitted from partial Current inventory.
  {
    const auto dataDisk = makeDisk("D:", dataGuid, "NTFS", core::VolumeSupport::Supported);
    presentation::VolumeConfigurationViewModel model(std::make_shared<app::VolumeConfigurationEditor>(dataDisk, false));
    auto state = snapshot();
    state.current.filter.enabled = true;
    state.current.volumeInventoryComplete = false;
    state.current.volumes.clear();
    state.runtime.hormEnabled = false;
    model.editor()->applySnapshot(state);

    const auto unknown = model.commitAvailability();
    QVERIFY(!unknown.overlay);
    QVERIFY(!unknown.files);
    QVERIFY(!unknown.registry);
    QCOMPARE(unknown.overlayHint, expectedOverlayUnknown);
    QCOMPARE(unknown.commitHint, expectedCommitUnknown);

    // Once absence is confirmed, hints revert to confirmed-unprotected wording.
    state.current.confirmedAbsentVolumes.insert(dataGuid);
    model.editor()->applySnapshot(state);
    const auto confirmedAbsent = model.commitAvailability();
    QVERIFY(!confirmedAbsent.overlay);
    QVERIFY(!confirmedAbsent.files);
    QCOMPARE(confirmedAbsent.overlayHint, QStringLiteral("This volume is not currently protected by UWF, so it has no overlay to inspect."));
    QCOMPARE(confirmedAbsent.commitHint, QStringLiteral("This volume is not currently protected by UWF; there are no file changes to commit."));
  }

  // 2. System NTFS volume (hosts registry) omitted from partial Current inventory.
  {
    const auto sysDisk = makeDisk("C:", systemGuid, "NTFS", core::VolumeSupport::Supported);
    presentation::VolumeConfigurationViewModel model(std::make_shared<app::VolumeConfigurationEditor>(sysDisk, true));
    auto state = snapshot();
    state.current.filter.enabled = true;
    state.current.volumeInventoryComplete = false;
    state.current.volumes.clear();
    state.runtime.hormEnabled = false;
    model.editor()->applySnapshot(state);

    const auto unknown = model.commitAvailability();
    QVERIFY(!unknown.overlay);
    QVERIFY(!unknown.files);
    QVERIFY(!unknown.registry);
    QCOMPARE(unknown.overlayHint, expectedOverlayUnknown);
    QCOMPARE(unknown.commitHint, expectedCommitUnknown);

    state.current.volumeInventoryComplete = true;
    model.editor()->applySnapshot(state);
    const auto confirmedAbsent = model.commitAvailability();
    QCOMPARE(confirmedAbsent.commitHint, QStringLiteral("The system volume is not currently protected by UWF; there are no registry changes to commit."));
  }

  // 3. FAT32 volume omitted from partial Current inventory still reports file-system limits.
  {
    const auto fatDisk = makeDisk("E:", dataGuid, "FAT32", core::VolumeSupport::FileSystemLimited);
    presentation::VolumeConfigurationViewModel model(std::make_shared<app::VolumeConfigurationEditor>(fatDisk, false));
    auto state = snapshot();
    state.current.filter.enabled = true;
    state.current.volumeInventoryComplete = false;
    state.current.volumes.clear();
    state.runtime.hormEnabled = false;
    model.editor()->applySnapshot(state);

    const auto limited = model.commitAvailability();
    QVERIFY(!limited.overlay);
    QVERIFY(!limited.files);
    QCOMPARE(limited.overlayHint, QStringLiteral("Overlay file listing is only supported on NTFS volumes."));
    QCOMPARE(limited.commitHint, QStringLiteral("Per-file commit is not supported on the FAT32 file system."));
  }
}

}  // namespace

QTEST_GUILESS_MAIN(VolumeConfigurationViewModelTests)
#include "VolumeConfigurationViewModelTests.moc"
