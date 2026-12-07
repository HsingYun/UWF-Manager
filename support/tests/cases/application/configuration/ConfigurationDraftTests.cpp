// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QPointer>
#include <QTest>
#include <limits>
#include <memory>
#include <optional>
#include <string>

#include "application/configuration/editing/ConfigurationDraft.h"
#include "application/configuration/editing/ConfigurationEditSession.h"
#include "application/configuration/editing/GlobalConfigurationEditor.h"
#include "application/configuration/exclusions/ExclusionDraft.h"
#include "application/configuration/volumes/VolumeConfigurationEditor.h"
#include "application/staging/contracts/FileStagingTypes.h"
#include "application/state/ApplicationStateSession.h"
#include "domain/uwf/policies/UwfConstraints.h"

namespace {

class ConfigurationDraftTests final : public QObject {
  Q_OBJECT

 private slots:
  void modeAdmissionKeepsFilterExitSeparateFromOrdinaryConfiguration() {
    using namespace uwf;
    constexpr auto id = "11111111-2222-3333-4444-555555555555";
    const core::VolumeInfo physical{"C:", std::string("Volume{") + id + "}", "NTFS", "System", 1000, 500, core::VolumeSupport::Supported, {true, true}};
    struct Case {
      const char* name;
      bool filter, systemProtected;
      std::uint32_t disposition;
      bool fullCommit, ordinary, thresholds;
    };
    const Case cases[] = {
        {"protected-ROM", true, true, 0, false, false, false},
        {"unprotected-system-ROM", true, false, 0, false, true, true},
        {"filter-off", false, true, 0, false, true, true},
        {"HORM-disabled-same-boot", true, true, 3, false, true, true},
        {"FullCommit-future-writes", true, true, 4, true, true, true},
    };
    for (const auto& item : cases) {
      app::ConfigurationEditSession session(8192, QStringLiteral("C:"));
      const auto volume = session.editVolume(physical, true);
      core::UwfSnapshot state;
      state.uwfAvailable = state.elevated = true;
      state.current.filter.enabled = item.filter;
      state.current.overlay = {.type = core::OverlayType::RAM, .maximumSizeMb = 2048, .warningThresholdMb = 64, .criticalThresholdMb = 512};
      state.current.volumes = {{physical.volumeName, "C:", item.systemProtected, core::VolumeBinding::VolumeId}};
      state.next = state.current;
      state.next.filter.enabled = true;
      state.next.volumes[0].isProtected = true;
      state.runtime.hormEnabled = false;
      state.runtime.currentOverlayFlags = uwf::core::ObservedOverlayFlags::observed(4);
      state.runtime.systemVolumeProtected = item.systemProtected;
      state.runtime.romDisposition = item.disposition;
      state.runtime.fullCommit = item.fullCommit;
      app::OverlayPolicySnapshot policy;
      policy.transportAvailable = true;
      policy.current.filterEnabled = app::PolicyObservation<bool>::available(item.filter);
      policy.current.overlayType = app::PolicyObservation<std::int64_t>::available(0);
      policy.current.flags = app::PolicyObservation<app::OverlayFlags>::available(app::OverlayFlags{4});
      policy.next = policy.current;
      policy.next.filterEnabled = app::PolicyObservation<bool>::available(true);
      session.resetSnapshot(state, policy);
      const auto global = session.globalEditor();
      QVERIFY2(global->editingAllowed(), item.name);
      global->editFilterEnabled(false);
      QCOMPARE(global->pendingFilterEnabled(), std::optional{false});
      QVERIFY2(volume->status()->controlsEnabled() == item.ordinary, item.name);
      QVERIFY2(volume->files()->readOnly() == !item.ordinary, item.name);
      QVERIFY2(session.registryEditor()->readOnly() == !item.ordinary, item.name);
      QVERIFY2(global->thresholdEditingAllowed() == item.thresholds, item.name);
      global->editWarningThreshold(128);
      QCOMPARE(global->pendingOverlay().warningThresholdMb.has_value(), item.thresholds);
      QCOMPARE(volume->status()->editProtection(false), item.ordinary);
      QCOMPARE(session.registryEditor()->importAdd(QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\Example")) == app::ExclusionImportOutcome::Applied,
               item.ordinary);
    }
  }
  void editorNotificationsMayReleaseTheOwner_data() {
    QTest::addColumn<QString>("operation");
    for (const auto* operation :
         {"global-reset", "global-edit", "status-reset", "status-unsupported", "status-protection-state", "status-protection-availability", "status-binding",
          "exclusion-baseline", "exclusion-restoration", "exclusion-probe-refresh", "exclusion-probe-remove", "exclusion-probe-import"})
      QTest::newRow(operation) << QString::fromLatin1(operation);
  }
  void editorNotificationsMayReleaseTheOwner() {
    QFETCH(QString, operation);
    using namespace uwf;
    if (operation.startsWith(QStringLiteral("global-"))) {
      auto owner = std::make_unique<app::GlobalConfigurationEditor>();
      owner->reset({});
      if (operation == QStringLiteral("global-reset")) owner->setAvailable(false);
      QPointer lifetime(owner.get());
      const auto release = [&] { owner.reset(); };
      if (operation == QStringLiteral("global-reset"))
        connect(owner.get(), &app::GlobalConfigurationEditor::availabilityChanged, this, release);
      else
        connect(owner.get(), &app::GlobalConfigurationEditor::stateChanged, this, release);
      if (operation == QStringLiteral("global-reset"))
        owner->reset({});
      else
        owner->editFilterEnabled(true);
      QVERIFY(!lifetime);
      return;
    }
    if (operation.startsWith(QStringLiteral("status-"))) {
      auto owner = std::make_unique<app::VolumeStatusEditor>();
      const core::VolumeRecord record{"Volume{11111111-2222-3333-4444-555555555555}", "C:", false, core::VolumeBinding::DriveLetter};
      const core::VolumeInfo physical{"C:", record.volumeName, "NTFS", {}, 1000, 500, core::VolumeSupport::Supported, {true, true}};
      const bool protection = operation.startsWith(QStringLiteral("status-protection"));
      owner->reset({.current = &record, .next = protection ? nullptr : &record, .available = true, .physical = &physical});
      QPointer lifetime(owner.get());
      const auto release = [&] { owner.reset(); };
      if (operation == QStringLiteral("status-protection-availability"))
        connect(owner.get(), &app::VolumeStatusEditor::availabilityChanged, this, release);
      else
        connect(owner.get(), &app::VolumeStatusEditor::stateChanged, this, release);
      if (operation == QStringLiteral("status-reset"))
        owner->reset({.current = &record, .next = &record});
      else if (operation == QStringLiteral("status-unsupported"))
        owner->setUnsupported();
      else if (protection)
        QVERIFY(owner->editProtection(true));
      else
        QVERIFY(owner->editBinding(core::VolumeBinding::VolumeId));
      QVERIFY(!lifetime);
      return;
    }
    auto owner = std::make_unique<app::ExclusionEditor>(app::ExclusionEditor::Kind::Registry);
    const auto root = QString::fromLatin1(app::kFileStagingRegistryRoot.data(), static_cast<qsizetype>(app::kFileStagingRegistryRoot.size()));
    owner->setBaseline({}, {root});
    QPointer lifetime(owner.get());
    const auto release = [&] { owner.reset(); };
    if (operation == QStringLiteral("exclusion-baseline")) {
      connect(owner.get(), &app::ExclusionEditor::baselineChanged, this, release);
      owner->setBaseline({}, {});
    } else if (operation == QStringLiteral("exclusion-restoration")) {
      QVERIFY(owner->removeSelection({{root, {}}}));
      connect(owner.get(), &app::ExclusionEditor::stateChanged, this, release);
      owner->setFileStagingDataProbe([] { return true; });
    } else {
      bool armed = false;
      owner->setFileStagingDataProbe([&] {
        if (armed) release();
        return false;
      });
      armed = true;
      if (operation == QStringLiteral("exclusion-probe-refresh"))
        owner->refreshFileStagingConstraints();
      else if (operation == QStringLiteral("exclusion-probe-remove"))
        QVERIFY(!owner->removeSelection({{root, {}}}));
      else
        QCOMPARE(owner->importRemove(root), app::ExclusionImportOutcome::RejectedReadOnly);
    }
    QVERIFY(!lifetime);
  }
  void volumePublicationsExposeOneCompleteObservation_data() {
    QTest::addColumn<QString>("operation");
    QTest::addColumn<QString>("notification");
    QTest::addColumn<bool>("releaseOwner");
    for (const auto* operation : {"snapshot", "admission"}) {
      const QStringList notifications =
          std::string_view(operation) == "snapshot"
              ? QStringList{"status-state",   "status-availability", "files-baseline",     "files-state",           "files-pending", "registry-baseline",
                            "registry-state", "registry-pending",    "files-availability", "registry-availability", "facade"}
              : QStringList{"status-availability", "files-availability", "registry-availability", "facade"};
      for (const auto& notification : notifications)
        for (const bool release : {false, true})
          QTest::newRow(qUtf8Printable(
              QStringLiteral("%1/%2/%3").arg(QString::fromLatin1(operation), notification, release ? QStringLiteral("release") : QStringLiteral("reenter"))))
              << QString::fromLatin1(operation) << notification << release;
    }
  }
  void volumePublicationsExposeOneCompleteObservation() {
    QFETCH(QString, operation);
    QFETCH(QString, notification);
    QFETCH(bool, releaseOwner);
    using namespace uwf;
    const std::string volumeName = "Volume{11111111-2222-3333-4444-555555555555}";
    const core::VolumeInfo physical{"C:", volumeName, "NTFS", "System", 1000, 500, core::VolumeSupport::Supported};
    auto owner = std::make_unique<app::VolumeConfigurationEditor>(physical, true);
    QPointer lifetime(owner.get());
    QPointer status(owner->status().get());
    QPointer files(owner->files().get());
    QPointer registry(owner->registry().get());
    core::UwfSnapshot first;
    first.uwfAvailable = true;
    first.elevated = operation == QStringLiteral("admission");
    first.runtime.hormEnabled = false;
    first.current.volumes = {{volumeName, "C:", true, core::VolumeBinding::DriveLetter}};
    first.next = first.current;
    first.next.fileExclusions[volumeName] = {"\\First"};
    first.next.registryExclusions = {"HKLM\\SOFTWARE\\First"};
    auto latest = first;
    latest.elevated = true;
    latest.next.fileExclusions[volumeName] = {"\\Latest"};
    latest.next.registryExclusions = {"HKLM\\SOFTWARE\\Latest"};
    if (operation == QStringLiteral("admission")) owner->applySnapshot(first);
    bool observed = false;
    const auto receive = [&] {
      if (std::exchange(observed, true)) return;
      QCOMPARE(files->draft().next(), QStringList{QStringLiteral("C:\\First")});
      QCOMPARE(registry->draft().next(), QStringList{QStringLiteral("HKLM\\SOFTWARE\\First")});
      QVERIFY(!status->controlsEnabled());
      QVERIFY(files->readOnly());
      QVERIFY(registry->readOnly());
      if (releaseOwner)
        owner.reset();
      else if (operation == QStringLiteral("snapshot"))
        owner->applySnapshot(latest);
      else
        owner->setEditingAllowed(true);
    };
    if (notification == QStringLiteral("status-state"))
      connect(status, &app::VolumeStatusEditor::stateChanged, this, receive);
    else if (notification == QStringLiteral("status-availability"))
      connect(status, &app::VolumeStatusEditor::availabilityChanged, this, receive);
    else if (notification == QStringLiteral("files-baseline"))
      connect(files, &app::ExclusionEditor::baselineChanged, this, receive);
    else if (notification == QStringLiteral("files-state"))
      connect(files, &app::ExclusionEditor::stateChanged, this, receive);
    else if (notification == QStringLiteral("files-pending"))
      connect(files, &app::ExclusionEditor::pendingChanged, this, receive);
    else if (notification == QStringLiteral("registry-baseline"))
      connect(registry, &app::ExclusionEditor::baselineChanged, this, receive);
    else if (notification == QStringLiteral("registry-state"))
      connect(registry, &app::ExclusionEditor::stateChanged, this, receive);
    else if (notification == QStringLiteral("registry-pending"))
      connect(registry, &app::ExclusionEditor::pendingChanged, this, receive);
    else if (notification == QStringLiteral("files-availability"))
      connect(files, &app::ExclusionEditor::editingAvailabilityChanged, this, receive);
    else if (notification == QStringLiteral("registry-availability"))
      connect(registry, &app::ExclusionEditor::editingAvailabilityChanged, this, receive);
    else
      connect(owner.get(), &app::VolumeConfigurationEditor::stateChanged, this, receive);
    if (operation == QStringLiteral("snapshot"))
      owner->applySnapshot(first);
    else
      owner->setEditingAllowed(false);
    QVERIFY(observed);
    if (releaseOwner) {
      QVERIFY(!lifetime);
      QVERIFY(!status);
      QVERIFY(!files);
      QVERIFY(!registry);
    } else {
      QVERIFY(status->controlsEnabled());
      QVERIFY(!files->readOnly());
      QVERIFY(!registry->readOnly());
      QCOMPARE(files->draft().next(), QStringList{operation == QStringLiteral("snapshot") ? QStringLiteral("C:\\Latest") : QStringLiteral("C:\\First")});
      QCOMPARE(registry->draft().next(),
               QStringList{operation == QStringLiteral("snapshot") ? QStringLiteral("HKLM\\SOFTWARE\\Latest") : QStringLiteral("HKLM\\SOFTWARE\\First")});
    }
  }

  void capacityEditingUsesWritableBoundsWithoutRepairingObservedZero() {
    using namespace uwf;
    app::GlobalConfigurationEditor editor;
    core::SessionSnapshot next;
    next.overlay = {.type = core::OverlayType::RAM, .maximumSizeMb = 0};
    editor.reset(next);
    QCOMPARE(editor.draft().overlay.maximumSizeMb, uint32_t{0});
    QCOMPARE(editor.maximumRange().minimum, uint32_t{0});
    QVERIFY(editor.pendingOverlay().empty());
    editor.editWarningThreshold(0);
    QCOMPARE(editor.draft().overlay.maximumSizeMb, uint32_t{0});
    QVERIFY(editor.pendingOverlay().empty());
    editor.editMaximumSize(1);
    QCOMPARE(editor.pendingOverlay().maximumSizeMb, std::optional<uint32_t>{1});
    next.overlay.maximumSizeMb = 2048;
    editor.reset(next);
    editor.editMaximumSize(0);
    QCOMPARE(editor.draft().overlay.maximumSizeMb, uint32_t{1});
    next.overlay.type = core::OverlayType::Disk;
    editor.reset(next);
    editor.editMaximumSize(0);
    QCOMPARE(editor.draft().overlay.maximumSizeMb, uint32_t{1024});
  }
  void editSessionProjectsFieldIntentAndVolumeBoundaries();
  void editSessionAccumulatesRepeatedVolumeEntries();
  void exclusionDraftReversesEditsWithoutChangingTheBaseline();
  void applicationStateSessionPreservesReferencesAndReconciliationGates();
  void diskStorageStagingEnforcesDiskMinimumCapacityOnGlobalEditor();
  void unstagingDiskStorageClampsUserEditedRamCapacityBackToTotalRam();
  void importingClampedWarningThresholdClearsCachedWarningAcrossCriticalRaise();
};

void ConfigurationDraftTests::editSessionProjectsFieldIntentAndVolumeBoundaries() {
  uwf::app::GlobalConfigurationDraft global;
  global.baselineFilter.enabled = true;
  global.filterEnabled = true;
  global.baselineOverlay = {.type = uwf::core::OverlayType::RAM, .maximumSizeMb = 4096, .warningThresholdMb = 1000, .criticalThresholdMb = 3000};
  global.overlay = global.baselineOverlay;
  QVERIFY(!global.pendingFilterEnabled());
  QVERIFY(global.pendingOverlay().empty());
  global.overlay.maximumSizeMb = 8192;
  global.overlay.warningThresholdMb = 0;
  const auto overlay = global.pendingOverlay();
  QVERIFY(!overlay.type);
  QCOMPARE(overlay.maximumSizeMb, std::optional<uint32_t>{8192});
  QCOMPARE(overlay.warningThresholdMb, std::optional<uint32_t>{0});
  QVERIFY(!overlay.criticalThresholdMb);

  uwf::app::ConfigurationEditSession session;
  session.global()->draft = global;
  session.global()->registry.tscal.pendingNext = false;
  uwf::core::VolumeInfo volume;
  volume.driveLetter = "C:";
  const auto first = session.addVolume(volume);
  first->draft.hasTarget = true;
  first->draft.baselineProtected = true;
  first->draft.requestedProtection = false;
  QVERIFY(first->files.add(QStringLiteral("\\Data")));
  volume.driveLetter = "D:";
  volume.support = uwf::core::VolumeSupport::NotFixedLocalDisk;
  const auto unsupported = session.addVolume(volume);
  unsupported->draft = first->draft;
  unsupported->files = first->files;
  volume.driveLetter = "E:";
  volume.support = uwf::core::VolumeSupport::Supported;
  session.addVolume(volume);
  const auto changes = session.pendingChanges();
  QCOMPARE(changes.volumeProtect.size(), std::size_t{1});
  QCOMPARE(changes.volumeProtect.at("C:"), false);
  QCOMPARE(changes.addFileExclusions.size(), std::size_t{1});
  QCOMPARE(changes.addFileExclusions.at("C:"), (std::vector<std::string>{R"(C:\Data)"}));
  QVERIFY(!changes.removeFileExclusions.contains("E:"));
  QCOMPARE(changes.setPersistTSCAL, std::optional<bool>{false});
  QCOMPARE(changes.count(), std::size_t{5});
  session.global()->available = false;
  const auto unavailable = session.pendingChanges();
  QVERIFY(unavailable.setOverlay.empty());
  QVERIFY(!unavailable.setPersistTSCAL);
  QCOMPARE(unavailable.volumeProtect, changes.volumeProtect);
  QCOMPARE(unavailable.addFileExclusions, changes.addFileExclusions);
  const auto ram = uwf::app::overlaySizeBounds(uwf::core::OverlayType::RAM, 8192, std::numeric_limits<uint32_t>::max());
  QCOMPARE(ram.minimum, uint32_t{1});
  QCOMPARE(ram.maximum, uint32_t{8192});
  const auto disk = uwf::app::overlaySizeBounds(uwf::core::OverlayType::Disk, 8192, std::numeric_limits<uint32_t>::max());
  QCOMPARE(disk.minimum, uint32_t{1024});
  QCOMPARE(disk.maximum, uwf::core::kDiskOverlayMaxSizeMb);
  const auto ramWithStorage = uwf::app::overlaySizeBounds(uwf::core::OverlayType::RAM, 8192, std::numeric_limits<uint32_t>::max(), true);
  QCOMPARE(ramWithStorage.minimum, uint32_t{1});
  QCOMPARE(ramWithStorage.maximum, uwf::core::kDiskOverlayMaxSizeMb);
  QCOMPARE(uwf::app::strictThresholdUpper(1), uint32_t{0});
}

void ConfigurationDraftTests::editSessionAccumulatesRepeatedVolumeEntries() {
  uwf::app::ConfigurationEditSession session;
  // This fixture has no global snapshot; only volume exclusions are pending.
  session.global()->available = false;
  uwf::core::VolumeInfo volume;
  volume.driveLetter = "C:";
  const auto first = session.addVolume(volume);
  first->files.setBaseline({}, {QStringLiteral("\\OldFirst")});
  QVERIFY(first->files.add(QStringLiteral("\\First")));
  QVERIFY(first->files.remove(QStringLiteral("\\OldFirst")));
  const auto second = session.addVolume(volume);
  second->files.setBaseline({}, {QStringLiteral("\\OldSecond"), QStringLiteral("\\OldFirst")});
  QVERIFY(second->files.add(QStringLiteral("\\Second")));
  QVERIFY(second->files.add(QStringLiteral("\\First")));
  QVERIFY(second->files.remove(QStringLiteral("\\OldSecond")));
  QVERIFY(second->files.remove(QStringLiteral("\\OldFirst")));
  session.addVolume(volume);
  volume.support = uwf::core::VolumeSupport::NotFixedLocalDisk;
  const auto unsupported = session.addVolume(volume);
  unsupported->files = first->files;

  const auto changes = session.pendingChanges();
  QCOMPARE(changes.addFileExclusions.size(), std::size_t{1});
  QCOMPARE(changes.removeFileExclusions.size(), std::size_t{1});
  QCOMPARE(changes.addFileExclusions.at("C:"), (std::vector<std::string>{R"(C:\First)", R"(C:\Second)"}));
  QCOMPARE(changes.removeFileExclusions.at("C:"), (std::vector<std::string>{R"(C:\OldFirst)", R"(C:\OldSecond)"}));
  QCOMPARE(changes.count(), std::size_t{4});
}

void ConfigurationDraftTests::exclusionDraftReversesEditsWithoutChangingTheBaseline() {
  uwf::app::ExclusionDraft draft;
  draft.setBaseline({QStringLiteral("\\Current")}, {QStringLiteral("\\Data")});
  QVERIFY(!draft.add(QStringLiteral("\\data")));
  QVERIFY(draft.remove(QStringLiteral("\\DATA")));
  QVERIFY(draft.add(QStringLiteral("\\data")));
  QVERIFY(draft.removed().isEmpty());
  QVERIFY(draft.add(QStringLiteral("\\New")));
  QVERIFY(draft.remove(QStringLiteral("\\new")));
  QVERIFY(draft.added().isEmpty());
  QCOMPARE(draft.next(), QStringList{QStringLiteral("\\Data")});
  draft.domainSecretKey.baseNext = true;
  draft.cancelOrDisablePersistence(draft.domainSecretKey);
  QCOMPARE(draft.domainSecretKey.pendingNext, std::optional<bool>{false});
  draft.setPersistence(draft.domainSecretKey, true);
  QVERIFY(!draft.domainSecretKey.pendingNext);
  draft.setPersistence(draft.tscal, true);
  QCOMPARE(draft.tscal.pendingNext, std::optional<bool>{true});
  draft.reset();
  QVERIFY(!draft.tscal.pendingNext);
  QCOMPARE(draft.current(), QStringList{QStringLiteral("\\Current")});
}

void ConfigurationDraftTests::applicationStateSessionPreservesReferencesAndReconciliationGates() {
  uwf::app::ApplicationStateSession session;
  const auto* boundSnapshot = &session.snapshot();
  QVERIFY(!session.hasCommittedState());
  QVERIFY(!session.configurationWritesAllowed());
  uwf::app::ApplicationState state;
  state.snapshot.uwfAvailable = true;
  state.snapshot.elevated = true;
  state.snapshot.next.overlay.maximumSizeMb = 4096;
  session.commit(std::move(state));
  QCOMPARE(&session.snapshot(), boundSnapshot);
  QVERIFY(session.configurationWritesAllowed());
  session.requireReconciliation();
  QVERIFY(session.reconciliationRequired());
  QVERIFY(!session.configurationWritesAllowed());
  QCOMPARE(boundSnapshot->next.overlay.maximumSizeMb, uint32_t{4096});
  uwf::app::ApplicationState unavailable;
  session.commit(std::move(unavailable));
  QCOMPARE(&session.snapshot(), boundSnapshot);
  QVERIFY(session.hasCommittedState());
  QVERIFY(!session.reconciliationRequired());
  QVERIFY(!session.configurationWritesAllowed());
}

void ConfigurationDraftTests::diskStorageStagingEnforcesDiskMinimumCapacityOnGlobalEditor() {
  // Staging Disk storage (CreateSwapfile) on a sub-GiB RAM baseline lifts the
  // RAM ceiling to kDiskOverlayMaxSizeMb while preserving CreateSwapfile's
  // 1..kDiskOverlayMaxSizeMb capacity contract (no 1024 MB floor until Disk
  // overlay type is explicitly selected).
  uwf::app::GlobalConfigurationEditor editor(4096);
  uwf::core::SessionSnapshot baseline;
  baseline.overlay = {uwf::core::OverlayType::RAM, 512, 128, 256};
  editor.reset(baseline);
  QCOMPARE(editor.maximumRange().minimum, uint32_t{1});
  QCOMPARE(editor.maximumRange().maximum, uint32_t{4096});
  editor.setDiskStorageStaged(true);
  QVERIFY(editor.pendingOverlay().empty());
  QCOMPARE(editor.maximumRange().minimum, uint32_t{1});
  QCOMPARE(editor.maximumRange().maximum, uwf::core::kDiskOverlayMaxSizeMb);

  // Sub-GiB size edits remain legal under RAM + storageVolume and are not
  // rewritten when unrelated controls normalize later.
  editor.editMaximumSize(768);
  QCOMPARE(editor.draft().overlay.maximumSizeMb, uint32_t{768});
  editor.editWarningThreshold(100);
  QCOMPARE(editor.draft().overlay.maximumSizeMb, uint32_t{768});

  // Values above RAM are allowed up to kDiskOverlayMaxSizeMb, and values above
  // kDiskOverlayMaxSizeMb are clamped to the signed-DWORD disk ceiling.
  editor.editMaximumSize(8192);
  QCOMPARE(editor.draft().overlay.maximumSizeMb, uint32_t{8192});
  editor.editMaximumSize(int64_t{uwf::core::kDiskOverlayMaxSizeMb} + 1);
  QCOMPARE(editor.draft().overlay.maximumSizeMb, uwf::core::kDiskOverlayMaxSizeMb);

  // Import preserves sub-GiB RAM + storageVolume without clobbering 768 -> 1024.
  editor.reset(baseline);
  editor.setDiskStorageStaged(true);
  QCOMPARE(editor.importOverlayMaxMb(768).outcome, uwf::app::GlobalEditOutcome::Applied);
  editor.finishImport();
  QCOMPARE(editor.draft().overlay.maximumSizeMb, uint32_t{768});
  QCOMPARE(editor.pendingOverlay().maximumSizeMb, std::optional<uint32_t>{768});

  // Explicitly switching overlay type to Disk enforces 1024..kDiskOverlayMaxSizeMb.
  editor.editOverlayType(uwf::core::OverlayType::Disk);
  QCOMPARE(editor.draft().overlay.maximumSizeMb, uint32_t{1024});
  QCOMPARE(editor.maximumRange().minimum, uint32_t{1024});
  QCOMPARE(editor.maximumRange().maximum, uwf::core::kDiskOverlayMaxSizeMb);
}

void ConfigurationDraftTests::unstagingDiskStorageClampsUserEditedRamCapacityBackToTotalRam() {
  uwf::app::GlobalConfigurationEditor editor(8192);
  uwf::core::SessionSnapshot baseline;
  baseline.overlay = {uwf::core::OverlayType::RAM, 2048, 512, 1024};
  editor.reset(baseline);

  editor.setDiskStorageStaged(true);
  editor.editMaximumSize(16384);
  QCOMPARE(editor.draft().overlay.maximumSizeMb, uint32_t{16384});

  int pendingSignals = 0;
  connect(&editor, &uwf::app::GlobalConfigurationEditor::pendingChanged, this, [&] { ++pendingSignals; });
  editor.setDiskStorageStaged(false);
  QCOMPARE(editor.draft().overlay.maximumSizeMb, uint32_t{8192});
  QCOMPARE(editor.maximumRange().maximum, uint32_t{8192});
  QCOMPARE(editor.pendingOverlay().maximumSizeMb, std::optional<uint32_t>{8192});
  QCOMPARE(pendingSignals, 1);

  // An unedited observed baseline above total RAM stays untouched across stage/unstage.
  baseline.overlay.maximumSizeMb = 16384;
  editor.reset(baseline);
  editor.setDiskStorageStaged(true);
  editor.setDiskStorageStaged(false);
  QCOMPARE(editor.draft().overlay.maximumSizeMb, uint32_t{16384});
  QVERIFY(editor.pendingOverlay().empty());
}

void ConfigurationDraftTests::importingClampedWarningThresholdClearsCachedWarningAcrossCriticalRaise() {
  uwf::app::GlobalConfigurationEditor editor(4096);
  uwf::core::SessionSnapshot baseline;
  baseline.overlay = {uwf::core::OverlayType::RAM, 2048, 80, 100};
  editor.reset(baseline);

  // Lowering critical to 60 clamps warning to 59 and caches 80.
  editor.editCriticalThreshold(60);
  QCOMPARE(editor.draft().overlay.warningThresholdMb, uint32_t{59});

  // A rejected import (read-only) must not clear the cached warning threshold.
  editor.setControlsEnabled(false);
  QCOMPARE(editor.importOverlayWarnMb(59).outcome, uwf::app::GlobalEditOutcome::Rejected);
  editor.setControlsEnabled(true);
  editor.editCriticalThreshold(100);
  QCOMPARE(editor.draft().overlay.warningThresholdMb, uint32_t{80});

  // A matching import while thresholds are restricted (ROM active, editingAllowed() == true)
  // returns Unchanged and must also preserve the cached warning threshold.
  editor.editCriticalThreshold(60);
  QCOMPARE(editor.draft().overlay.warningThresholdMb, uint32_t{59});
  uwf::core::ConfigurationModeState romMode;
  romMode.filterEnabled = true;
  romMode.systemVolumeProtected = true;
  romMode.runtime.hormEnabled = false;
  romMode.runtime.overlayFlags = uwf::core::ObservedOverlayFlags::observed(uwf::core::OverlayFlags::ReadOnlyMedia);
  romMode.runtime.romDisposition = 0;
  romMode.runtime.fullCommit = false;
  editor.setMode(romMode);
  QVERIFY(editor.editingAllowed());
  QVERIFY(!editor.thresholdEditingAllowed());
  QCOMPARE(editor.importOverlayWarnMb(59).outcome, uwf::app::GlobalEditOutcome::Unchanged);
  editor.setMode({false, {}, {}});
  QVERIFY(editor.thresholdEditingAllowed());
  editor.editCriticalThreshold(100);
  QCOMPARE(editor.draft().overlay.warningThresholdMb, uint32_t{80});

  // Re-clamp to 59, then explicitly import warning=59 (Unchanged) and critical=100:
  // finishImport() and later critical edits must keep warning at 59.
  editor.editCriticalThreshold(60);
  QCOMPARE(editor.draft().overlay.warningThresholdMb, uint32_t{59});
  QCOMPARE(editor.importOverlayWarnMb(59).outcome, uwf::app::GlobalEditOutcome::Unchanged);
  QCOMPARE(editor.importOverlayCritMb(100).outcome, uwf::app::GlobalEditOutcome::Applied);
  editor.finishImport();
  QCOMPARE(editor.draft().overlay.warningThresholdMb, uint32_t{59});
  QCOMPARE(editor.draft().overlay.criticalThresholdMb, uint32_t{100});
  QCOMPARE(editor.pendingOverlay().warningThresholdMb, std::optional<uint32_t>{59});
  QVERIFY(!editor.pendingOverlay().criticalThresholdMb.has_value());

  editor.editCriticalThreshold(120);
  QCOMPARE(editor.draft().overlay.warningThresholdMb, uint32_t{59});
}

}  // namespace

QTEST_APPLESS_MAIN(ConfigurationDraftTests)

#include "ConfigurationDraftTests.moc"
