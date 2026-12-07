// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QCoreApplication>
#include <QPointer>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTest>
#include <QTranslator>
#include <array>
#include <atomic>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "application/overlay/HormEligibility.h"
#include "presentation/viewmodels/configuration/OverlayMaintenanceViewModel.h"
#include "presentation/viewmodels/configuration/VolumeConfigurationViewModel.h"
#include "support/app/WorkerGate.h"

namespace {
using namespace uwf;
class EmptyTranslator final : public QTranslator {
 public:
  bool isEmpty() const override { return false; }
  QString translate(const char*, const char*, const char*, int) const override { return QLatin1String(""); }
};
class MemoryMaintenance final : public app::OverlayMaintenanceActions {
 public:
  app::OverlayMaintenanceSnapshot state;
  std::shared_ptr<test::WorkerGate> gate;
  std::optional<app::OverlayMaintenanceSnapshot> delayedPayload;
  bool snapshotAvailable = true;
  mutable int snapshotCalls = 0;
  std::atomic_int reads{0}, writes{0};
  MemoryMaintenance() {
    state.policy.current.filterEnabled.setValue(true);
    state.runtime.fullCommit = false;
    state.runtime.hormEnabled = false;
    state.policy.current.overlayType.setValue(0);
    state.policy.current.flags.setValue(app::OverlayFlags{4});
    state.policy.next.flags.setValue(app::OverlayFlags{4});
    state.horm.hibernationAvailable = true;
    state.horm.allVolumesProtected = true;
    state.runtime.romDisposition = 0;
  }
  app::OverlayMaintenanceSnapshot observe(const std::stop_token stop) override {
    ++reads;
    const auto captured = delayedPayload;
    if (gate) gate->wait(stop);
    return captured.value_or(state);
  }
  std::optional<app::OverlayMaintenanceSnapshot> snapshot() const override {
    ++snapshotCalls;
    return snapshotAvailable ? std::optional{state} : std::nullopt;
  }
  app::OverlayMaintenanceResult fullCommit(std::stop_token) override {
    ++writes;
    state.runtime.fullCommit = true;
    return app::OverlayMaintenanceResult::confirmed(state);
  }
  app::OverlayMaintenanceResult createSwap(const QString&, std::stop_token) override {
    ++writes;
    return app::OverlayMaintenanceResult::confirmed(state);
  }
  app::OverlayMaintenanceResult setHorm(const bool enabled, std::stop_token) override {
    ++writes;
    state.runtime.hormEnabled = enabled;
    return app::OverlayMaintenanceResult::confirmed(state);
  }
};
class OverlayMaintenanceViewModelTests final : public QObject {
  Q_OBJECT
 private slots:
  void dialogsProjectTheCurrentObservationFromTheFirstSignal() {
    auto actions = std::make_shared<MemoryMaintenance>();
    auto source = std::make_shared<presentation::OverlayMaintenanceViewModel>(actions);
    source->setInteractionContext(true, false);
    const auto dialog = presentation::OverlayMaintenanceViewModel::editDraft(source);
    const auto check = [&] {
      if (dialog->busy() || !dialog->hasSnapshot()) return;
      QCOMPARE(dialog->hormDialogState().disabling, actions->state.runtime.hormEnabled.value());
      QCOMPARE(dialog->fullCommitDialogState().submitLabel,
               actions->state.readError.isEmpty() ? QStringLiteral("Add to draft") : QStringLiteral("Read state again"));
    };
    connect(dialog.get(), &presentation::OverlayMaintenanceViewModel::busyChanged, this, check);
    connect(dialog.get(), &presentation::OverlayMaintenanceViewModel::stateChanged, this, check);
    actions->state.readError = QStringLiteral("Partial observation");
    actions->state.runtime.hormEnabled = true;
    source->adoptPublishedState();
    QCOMPARE(dialog->fullCommitDialogState().submitLabel, QStringLiteral("Read state again"));
    actions->state.readError.clear();
    actions->state.runtime.hormEnabled = false;
    source->reconcileAppliedDraft({}, actions->state);
    QCOMPARE(dialog->fullCommitDialogState().submitLabel, QStringLiteral("Add to draft"));
  }
  void publishedAdoptionUsesTheProjectionFromTheFirstNotification() {
    auto actions = std::make_shared<MemoryMaintenance>();
    actions->state.horm.hibernationAvailable.reset();
    actions->state.horm.allVolumesProtected.reset();
    presentation::OverlayMaintenanceViewModel maintenance(actions);
    maintenance.setInteractionContext(true, false);
    QSignalSpy finished(&maintenance, &presentation::OverlayMaintenanceViewModel::refreshFinished);
    maintenance.adoptPublishedState();
    QVERIFY(maintenance.hasSnapshot());
    QVERIFY(!maintenance.busy());
    QVERIFY(maintenance.snapshot().readError.isEmpty());
    QVERIFY(!maintenance.snapshot().horm.hibernationCapabilities);
    QVERIFY(!maintenance.snapshot().storage.volumes.has_value());
    QVERIFY(maintenance.fullCommitState().available);
    QVERIFY(!maintenance.canSetHorm(true));
    QVERIFY(!maintenance.canCreateSwap());
    QCOMPARE(actions->snapshotCalls, 1);
    QCOMPARE(actions->reads.load(), 0);
    QCOMPARE(finished.count(), 1);
    QVERIFY(finished.front().front().toBool());
    actions->state.policy.current.flags.setValue(app::OverlayFlags{0});
    actions->state.policy.next.overlayType.setValue(1);
    maintenance.adoptPublishedState();
    QVERIFY(!maintenance.fullCommitState().available);
    QCOMPARE(maintenance.snapshot().policy.next.overlayType.observedValue(), std::optional<std::int64_t>{1});
    QCOMPARE(actions->snapshotCalls, 2);
    QCOMPARE(finished.count(), 2);
    QVERIFY(finished.back().front().toBool());
    QCoreApplication::processEvents();
    QCOMPARE(actions->reads.load(), 0);
    QCOMPARE(actions->writes.load(), 0);
  }
  void oneSharedReadInstallsHostFactsBeforeNotifyingDialogs() {
    auto actions = std::make_shared<MemoryMaintenance>();
    actions->gate = std::make_shared<test::WorkerGate>();
    auto source = std::make_shared<presentation::OverlayMaintenanceViewModel>(actions);
    const auto dialog = presentation::OverlayMaintenanceViewModel::editDraft(source);
    QSignalSpy ready(source.get(), &presentation::OverlayMaintenanceViewModel::observationReady);
    source->adoptPublishedState();
    QVERIFY(ready.isEmpty());
    actions->state.horm.hibernationAvailable = false;
    bool notified = false;
    connect(dialog.get(), &presentation::OverlayMaintenanceViewModel::busyChanged, this, [&] {
      if (dialog->busy()) return;
      notified = true;
      QCOMPARE(ready.count(), 1);
      QCOMPARE(dialog->snapshot().horm.hibernationAvailable, std::optional{false});
    });
    dialog->refresh();
    source->refresh();
    QTRY_COMPARE(actions->reads.load(), 1);
    QVERIFY(source->busy());
    QVERIFY(dialog->busy());
    actions->gate->release();
    QTRY_VERIFY(notified);
    QCOMPARE(actions->reads.load(), 1);
    source->adoptPublishedState();
    QCOMPARE(ready.count(), 1);
  }
  void anUnavailablePublishedProjectionDoesNotStartAnObservation() {
    auto actions = std::make_shared<MemoryMaintenance>();
    actions->snapshotAvailable = false;
    presentation::OverlayMaintenanceViewModel maintenance(actions);
    maintenance.setInteractionContext(true, false);
    QSignalSpy finished(&maintenance, &presentation::OverlayMaintenanceViewModel::refreshFinished);
    maintenance.adoptPublishedState();
    maintenance.adoptPublishedState();
    QCoreApplication::processEvents();
    QCOMPARE(actions->snapshotCalls, 2);
    QCOMPARE(actions->reads.load(), 0);
    QVERIFY(!maintenance.hasSnapshot());
    QVERIFY(!maintenance.busy());
    QVERIFY(!maintenance.fullCommitState().available);
    QVERIFY(finished.isEmpty());
    maintenance.refresh();
    QTRY_VERIFY(maintenance.hasSnapshot() && !maintenance.busy());
    QCOMPARE(actions->reads.load(), 1);
    QCOMPARE(actions->snapshotCalls, 3);
    QVERIFY(maintenance.fullCommitState().available);
    QCOMPARE(finished.count(), 1);
    QVERIFY(finished.front().front().toBool());
    actions->snapshotAvailable = true;
    maintenance.adoptPublishedState();
    QCOMPARE(actions->snapshotCalls, 4);
    QCOMPARE(actions->reads.load(), 1);
    QCOMPARE(actions->writes.load(), 0);
  }
  void globalCommitAvailabilityDoesNotDependOnTheCurrentVolumePage() {
    auto actions = std::make_shared<MemoryMaintenance>();
    auto maintenance = std::make_shared<presentation::OverlayMaintenanceViewModel>(actions);
    maintenance->setInteractionContext(true, false);
    maintenance->adoptPublishedState();
    QTRY_VERIFY(!maintenance->busy() && maintenance->hasSnapshot());
    QCOMPARE(actions->reads.load(), 0);
    QVERIFY(maintenance->fullCommitState().available);
    auto editor = std::make_shared<app::VolumeConfigurationEditor>(
        core::VolumeInfo{.driveLetter = {}, .volumeName = "Volume{11111111-2222-3333-4444-555555555555}", .fileSystem = {}, .label = {}}, false);
    presentation::VolumeConfigurationViewModel hidden(editor, maintenance);
    core::UwfSnapshot observed;
    observed.uwfAvailable = true;
    hidden.editor()->applySnapshot(observed);
    const auto state = hidden.commitAvailability();
    QVERIFY(state.fullCommit.available);
    QVERIFY(state.menu);
    QVERIFY(!state.files);
    QVERIFY(!state.registry);
    QVERIFY(maintenance->stageFullCommit());
    QVERIFY(hidden.commitAvailability().removeFullCommitDraft);
    hidden.setCommitContext({false, {}, QStringLiteral("Refresh failed")});
    QVERIFY(!hidden.commitAvailability().menu);
    hidden.removeFullCommitDraft();
    QVERIFY(maintenance->fullCommitState().pending);
    hidden.setCommitContext({});
    hidden.removeFullCommitDraft();
    QVERIFY(!maintenance->fullCommitState().pending);
    maintenance->setInteractionContext(true, true);
    QVERIFY(!hidden.commitAvailability().menu);
  }
  void aPublishedAdoptionDuringObservationCannotBeLost_data() {
    QTest::addColumn<bool>("requestAdoption");
    QTest::newRow("published-notification-while-busy") << true;
    QTest::newRow("write-finishes-before-notification") << false;
  }
  void aPublishedAdoptionDuringObservationCannotBeLost() {
    QFETCH(bool, requestAdoption);
    auto actions = std::make_shared<MemoryMaintenance>();
    actions->state.policy.next.overlayType.setValue(0);
    actions->state.policy.next.flags.setValue(app::OverlayFlags{4});
    actions->state.horm.hibernationError = QStringLiteral("Host capability detail retained");
    actions->delayedPayload = actions->state;
    auto gate = actions->gate = std::make_shared<test::WorkerGate>();
    const auto release = qScopeGuard([gate] { gate->release(); });
    presentation::OverlayMaintenanceViewModel model(actions);
    model.refresh();
    QTRY_COMPARE(gate->started.load(), 1);
    QVERIFY(model.busy());
    actions->state.policy.next.overlayType.setValue(1);
    actions->state.policy.next.flags.setValue(app::OverlayFlags{1});
    QSignalSpy finished(&model, &presentation::OverlayMaintenanceViewModel::refreshFinished);
    if (requestAdoption) {
      model.adoptPublishedState();
      QVERIFY(model.busy());
      QVERIFY(finished.isEmpty());
      QCOMPARE(model.snapshot().policy.next.overlayType.observedValue(), std::optional<std::int64_t>{1});
    }
    QCOMPARE(actions->snapshotCalls, requestAdoption ? 1 : 0);
    gate->release();
    QTRY_VERIFY(!model.busy());
    QCOMPARE(model.snapshot().policy.next.overlayType.observedValue(), std::optional<std::int64_t>{1});
    QCOMPARE(model.snapshot().policy.next.flags.observedValue()->raw, std::uint32_t{1});
    QCOMPARE(model.snapshot().horm.hibernationError, QStringLiteral("Host capability detail retained"));
    QCOMPARE(actions->snapshotCalls, requestAdoption ? 2 : 1);
    QCOMPARE(finished.count(), 1);
    QCOMPARE(actions->reads.load(), 1);
  }
  void aFailedHostRefreshIsNotHiddenByTheLatestPublishedConfiguration() {
    auto actions = std::make_shared<MemoryMaintenance>();
    actions->delayedPayload = actions->state;
    actions->delayedPayload->readError = QStringLiteral("Physical host detail read failed");
    presentation::OverlayMaintenanceViewModel model(actions);
    QSignalSpy finished(&model, &presentation::OverlayMaintenanceViewModel::refreshFinished);
    model.refresh();
    QTRY_COMPARE(finished.count(), 1);
    QVERIFY(!finished.front().front().toBool());
    QVERIFY(model.snapshot().readError.contains(QStringLiteral("Physical host detail read failed")));
  }
  void translatedReasonsCannotEnableMaintenanceControls() {
    auto actions = std::make_shared<MemoryMaintenance>();
    actions->state.storage.systemVolumeId = QStringLiteral("volume-c");
    actions->state.storage.volumes = std::vector<app::OverlaySwapVolume>{{QStringLiteral("volume-c"), QStringLiteral("C:"), {}, 0, true, 0, 0}};
    presentation::OverlayMaintenanceViewModel model(actions);
    model.setInteractionContext(false, false);
    model.refresh();
    QTRY_VERIFY(!model.busy());
    QVERIFY(model.hasSnapshot());
    QVERIFY(!model.panelState().protectReason.isEmpty());
    EmptyTranslator translator;
    QVERIFY(QCoreApplication::installTranslator(&translator));
    const auto removeTranslator = qScopeGuard([&] { QCoreApplication::removeTranslator(&translator); });
    const auto panel = model.panelState();
    QVERIFY(panel.protectReason.isEmpty());
    QVERIFY(panel.unprotectReason.isEmpty());
    QVERIFY(!panel.protectEnabled);
    QVERIFY(!panel.unprotectEnabled);
    QVERIFY(!panel.manageProtectionEnabled);
    const auto storage = model.storageDialogState();
    QCOMPARE(storage.selectedIndex, 0);
    QVERIFY(!storage.selectionEnabled);
    QVERIFY(!storage.dialog.submitEnabled);
    const auto horm = model.hormDialogState();
    QVERIFY(!horm.protectEnabled);
    QVERIFY(!horm.dialog.submitEnabled);
    QCOMPARE(actions->writes.load(), 0);
  }
  void storageDialogSelectionUsesTheDraftThenObservedHostThenSystemVolume_data() {
    QTest::addColumn<QString>("draft");
    QTest::addColumn<QString>("host");
    QTest::addColumn<QString>("system");
    QTest::addColumn<QString>("expected");
    QTest::newRow("draft") << QStringLiteral("volume-d") << QStringLiteral("volume-c") << QStringLiteral("volume-c") << QStringLiteral("volume-d");
    QTest::newRow("observed-host") << QString{} << QStringLiteral("volume-d") << QStringLiteral("volume-c") << QStringLiteral("volume-d");
    QTest::newRow("system-identity") << QString{} << QString{} << QStringLiteral("volume-c") << QStringLiteral("volume-c");
    QTest::newRow("system-letter") << QString{} << QString{} << QString{} << QStringLiteral("volume-c");
  }
  void storageDialogSelectionUsesTheDraftThenObservedHostThenSystemVolume() {
    QFETCH(QString, draft);
    QFETCH(QString, host);
    QFETCH(QString, system);
    QFETCH(QString, expected);
    auto actions = std::make_shared<MemoryMaintenance>();
    actions->state.policy.current.filterEnabled.setValue(false);
    actions->state.storage.systemDrive = QStringLiteral("C:");
    if (!system.isEmpty()) actions->state.storage.systemVolumeId = system;
    if (!host.isEmpty()) actions->state.storage.next.volumeId = host;
    actions->state.storage.volumes = std::vector<app::OverlaySwapVolume>{{QStringLiteral("volume-d"), QStringLiteral("D:"), {}, 0, true, 0, 0},
                                                                         {QStringLiteral("volume-c"), QStringLiteral("C:"), {}, 0, true, 0, 0}};
    auto source = std::make_shared<presentation::OverlayMaintenanceViewModel>(actions);
    source->setInteractionContext(true, false);
    source->reconcileAppliedDraft({}, actions->state);
    if (!draft.isEmpty()) QVERIFY(source->stageStorageLocation(draft));
    const auto edit = presentation::OverlayMaintenanceViewModel::editDraft(source);
    const auto state = edit->storageDialogState();
    QVERIFY(state.selectedIndex >= 0);
    QCOMPARE(state.volumes.at(static_cast<std::size_t>(state.selectedIndex)).id, expected);
    QCOMPARE(state.volumes.front().id, QStringLiteral("volume-c"));
    QVERIFY(state.dialog.submitEnabled);
    QCOMPARE(actions->writes.load(), 0);
  }
  void storageSelectionBelongsToOneDialogAndSurvivesNewObservations() {
    auto actions = std::make_shared<MemoryMaintenance>();
    actions->state.policy.current.filterEnabled.setValue(false);
    actions->state.storage.systemVolumeId = QStringLiteral("volume-c");
    actions->state.storage.volumes = std::vector<app::OverlaySwapVolume>{{QStringLiteral("volume-c"), QStringLiteral("C:"), {}, 0, true, 0, 0},
                                                                         {QStringLiteral("volume-d"), QStringLiteral("D:"), {}, 0, true, 0, 0}};
    auto source = std::make_shared<presentation::OverlayMaintenanceViewModel>(actions);
    source->setInteractionContext(true, false);
    source->reconcileAppliedDraft({}, actions->state);
    const auto first = presentation::OverlayMaintenanceViewModel::editDraft(source);
    const auto second = presentation::OverlayMaintenanceViewModel::editDraft(source);
    const auto selected = QStringLiteral("volume-d");
    QCOMPARE(first->storageDialogState(selected).selectedVolume, QStringLiteral("D:"));
    QCOMPARE(second->storageDialogState().selectedVolume, QStringLiteral("C:"));
    QVERIFY(!source->hasPendingChanges());
    auto observed = actions->state;
    observed.storage.volumes->back().eligible = false;
    source->reconcileAppliedDraft({}, observed);
    QCOMPARE(first->storageDialogState(selected).selectedIndex, -1);
    QVERIFY(!first->storageDialogState(selected).dialog.submitEnabled);
    source->reconcileAppliedDraft({}, actions->state);
    QCOMPARE(first->storageDialogState(selected).selectedVolume, QStringLiteral("D:"));
    QVERIFY(first->submitStorageDraft(selected));
    QCOMPARE(source->draft().storageVolume, std::optional{QStringLiteral("volume-d")});
    QCOMPARE(actions->writes.load(), 0);
  }
  void hormDialogCanUndoThePendingIntent_data() {
    QTest::addColumn<bool>("active");
    QTest::newRow("undo-enable") << false;
    QTest::newRow("undo-disable") << true;
  }
  void hormDialogCanUndoThePendingIntent() {
    QFETCH(bool, active);
    auto actions = std::make_shared<MemoryMaintenance>();
    actions->state.runtime.hormEnabled = active;
    auto source = std::make_shared<presentation::OverlayMaintenanceViewModel>(actions);
    source->setInteractionContext(true, false);
    source->reconcileAppliedDraft({}, actions->state);
    QVERIFY(source->stageHorm(!active));
    const auto edit = presentation::OverlayMaintenanceViewModel::editDraft(source);
    QVERIFY(edit->hormDialogState().pendingRemoval);
    QCOMPARE(edit->hormDialogState().dialog.submitLabel, QStringLiteral("Remove from draft"));
    QVERIFY(edit->hormDialogState().dialog.submitEnabled);
    QVERIFY(edit->submitHormDraft());
    QVERIFY(!source->draft().hormEnabled);
    QCOMPARE(source->hormActive(), active);
    QCOMPARE(actions->writes.load(), 0);
  }
  void hormDialogAcceptsProtectionWithoutInventingAHormEnableRequest() {
    auto actions = std::make_shared<MemoryMaintenance>();
    actions->state.policy.next.flags.setValue(app::OverlayFlags{0});
    actions->state.policy.current.flags.setValue(app::OverlayFlags{0});
    actions->state.horm.allVolumesProtected = false;
    actions->state.bulkProtection.protectAll.satisfied = false;
    auto source = std::make_shared<presentation::OverlayMaintenanceViewModel>(actions);
    source->setInteractionContext(true, false);
    source->reconcileAppliedDraft({}, actions->state);
    auto edit = presentation::OverlayMaintenanceViewModel::editDraft(source);
    QVERIFY(edit->hormDialogState().protectionVisible);
    QVERIFY(edit->hormDialogState().protectEnabled);
    QVERIFY(!edit->hormDialogState().dialog.submitEnabled);
    QVERIFY(edit->stageAllVolumesProtection(true));
    QVERIFY(edit->hormDialogState().protectionPendingVisible);
    QVERIFY(edit->hormDialogState().dialog.submitEnabled);
    QVERIFY(!edit->hormDialogState().protectEnabled);
    QVERIFY(!source->hasPendingChanges());
    edit.reset();
    QVERIFY(!source->hasPendingChanges());
    edit = presentation::OverlayMaintenanceViewModel::editDraft(source);
    QVERIFY(edit->stageAllVolumesProtection(true));
    QVERIFY(edit->submitHormDraft());
    QCOMPARE(source->draft().allVolumesProtected, std::optional<bool>{true});
    QVERIFY(!source->draft().hormEnabled);
    QVERIFY(!source->canSetHorm(true));
    QCOMPARE(actions->writes.load(), 0);
  }
  void dialogReadFailureRequiresAnotherReadBeforeAcceptingTheSelection() {
    auto actions = std::make_shared<MemoryMaintenance>();
    actions->state.policy.current.filterEnabled.setValue(false);
    actions->state.storage.systemVolumeId = QStringLiteral("volume-c");
    actions->state.storage.volumes = std::vector<app::OverlaySwapVolume>{{QStringLiteral("volume-c"), QStringLiteral("C:"), {}, 0, true, 0, 0}};
    auto source = std::make_shared<presentation::OverlayMaintenanceViewModel>(actions);
    source->setInteractionContext(true, false);
    source->reconcileAppliedDraft({}, actions->state);
    const auto edit = presentation::OverlayMaintenanceViewModel::editDraft(source);
    const auto selected = QStringLiteral("volume-c");
    const auto ready = actions->state;
    actions->state.policy.current.filterEnabled.setValue({});
    actions->state.runtime.hormEnabled.reset();
    actions->state.readError = QStringLiteral("Read failed");
    edit->refresh();
    QTRY_VERIFY(!edit->busy());
    QCOMPARE(edit->storageDialogState(selected).dialog.submitLabel, QCoreApplication::translate("uwf", "Read state again"));
    QCOMPARE(edit->storageDialogState(selected).dialog.feedbackTone, presentation::OverlayMaintenanceViewModel::DialogFeedbackTone::Error);
    QVERIFY(!edit->storageDialogState(selected).selectionEnabled);
    actions->state = ready;
    QVERIFY(!edit->submitStorageDraft(selected));
    QVERIFY(!source->hasPendingChanges());
    QTRY_VERIFY(!edit->busy());
    QVERIFY(edit->storageDialogState(selected).selectionEnabled);
    QCOMPARE(edit->storageDialogState(selected).selectedVolume, QStringLiteral("C:"));
    QCOMPARE(actions->writes.load(), 0);
  }
  void blockedVolumeRowsKeepIdentitySeparateFromDisplayNames_data() {
    QTest::addColumn<QString>("name");
    QTest::newRow("no-mount-name") << QString{};
    QTest::newRow("drive-letter") << QStringLiteral("D:");
    QTest::newRow("directory-with-braces") << QStringLiteral("Z:\\Mounted{cache}");
    QTest::newRow("volume-shaped-name") << QStringLiteral("Volume{display-name}");
  }
  void blockedVolumeRowsKeepIdentitySeparateFromDisplayNames() {
    QFETCH(QString, name);
    const auto id = QStringLiteral("11111111-1111-1111-1111-111111111111");
    auto actions = std::make_shared<MemoryMaintenance>();
    actions->state.horm.blockedVolumes = {{id, name}};
    presentation::OverlayMaintenanceViewModel model(actions);
    model.refresh();
    QTRY_VERIFY(!model.busy());
    const auto rows = model.hormBlockedVolumes();
    QCOMPARE(rows.size(), std::size_t{1});
    QCOMPARE(rows.front().volumeId, id);
    QCOMPARE(rows.front().displayName, name.isEmpty() ? QCoreApplication::translate("uwf", "Partition") : name);
    QCOMPARE(model.snapshot().horm.blockedVolumes.front().name, name);
    QCOMPARE(actions->writes.load(), 0);
  }
  void synchronousNotificationsMayReleaseTheLastOwner_data() {
    QTest::addColumn<int>("boundary");
    QTest::newRow("refresh-busy") << 0;
    QTest::newRow("refresh-state") << 1;
    QTest::newRow("completion-busy") << 2;
    QTest::newRow("completion-state") << 3;
    QTest::newRow("draft-pending") << 4;
    QTest::newRow("reconcile-busy") << 5;
  }
  void synchronousNotificationsMayReleaseTheLastOwner() {
    QFETCH(int, boundary);
    auto actions = std::make_shared<MemoryMaintenance>();
    auto owner = std::make_unique<presentation::OverlayMaintenanceViewModel>(actions);
    owner->setInteractionContext(true, false);
    const QPointer alive(owner.get());
    if (boundary == 4) {
      connect(owner.get(), &presentation::OverlayMaintenanceViewModel::pendingChanged, this, [&] { owner.reset(); });
      app::OverlayMaintenanceChanges draft;
      draft.hormEnabled = true;
      owner->replaceDraft(draft);
    } else if (boundary == 5) {
      actions->gate = std::make_shared<test::WorkerGate>();
      owner->refresh();
      connect(owner.get(), &presentation::OverlayMaintenanceViewModel::busyChanged, this, [&] { owner.reset(); });
      owner->reconcileAppliedDraft({}, actions->state);
    } else {
      if (boundary == 0 || boundary == 2)
        connect(owner.get(), &presentation::OverlayMaintenanceViewModel::busyChanged, this, [&] {
          if (owner && owner->busy() == (boundary == 0)) owner.reset();
        });
      else
        connect(owner.get(), &presentation::OverlayMaintenanceViewModel::stateChanged, this, [&] {
          if (owner && owner->busy() == (boundary == 1)) owner.reset();
        });
      owner->refresh();
    }
    QTRY_VERIFY(!alive);
  }
  void reconciliationCommitsBeforeBusyObserversAndKeepsPendingNotification() {
    auto actions = std::make_shared<MemoryMaintenance>();
    actions->gate = std::make_shared<test::WorkerGate>();
    presentation::OverlayMaintenanceViewModel model(actions);
    app::OverlayMaintenanceChanges draft;
    draft.hormEnabled = true;
    model.replaceDraft(draft);
    model.refresh();
    QSignalSpy pending(&model, &presentation::OverlayMaintenanceViewModel::pendingChanged);
    QSignalSpy finished(&model, &presentation::OverlayMaintenanceViewModel::refreshFinished);
    bool restarted = false;
    connect(&model, &presentation::OverlayMaintenanceViewModel::busyChanged, &model, [&] {
      if (model.busy() || std::exchange(restarted, true)) return;
      QVERIFY(model.hasSnapshot());
      QCOMPARE(model.snapshot().runtime.hormEnabled, std::optional<bool>{true});
      QVERIFY(!model.hasPendingChanges());
      model.refresh();
    });
    auto observed = actions->state;
    observed.runtime.hormEnabled = true;
    model.reconcileAppliedDraft(draft, observed);
    QVERIFY(restarted);
    QVERIFY(model.busy());
    QCOMPARE(pending.size(), 1);
    QCOMPARE(finished.size(), 0);
    actions->gate->release();
    QTRY_VERIFY(!model.busy());
    QCOMPARE(finished.size(), 1);
  }
  void failedObservationsCannotSatisfyHormPrerequisites_data() {
    QTest::addColumn<int>("field");
    QTest::newRow("filter-enabled") << 0;
    QTest::newRow("overlay-type") << 1;
    QTest::newRow("overlay-flags") << 2;
  }
  void failedObservationsCannotSatisfyHormPrerequisites() {
    QFETCH(int, field);
    auto actions = std::make_shared<MemoryMaintenance>();
    auto& current = actions->state.policy.current;
    if (field == 0)
      current.filterEnabled = app::PolicyObservation<bool>::failed({});
    else if (field == 1)
      current.overlayType = app::PolicyObservation<std::int64_t>::failed({});
    else
      current.flags = app::PolicyObservation<app::OverlayFlags>::failed({});
    presentation::OverlayMaintenanceViewModel model(actions);
    model.setInteractionContext(true, false);
    model.adoptPublishedState();
    const auto eligibility = model.hormEligibility(true);
    QCOMPARE(eligibility.issue, app::HormIssue::PrerequisitesUnknown);
    QVERIFY(!eligibility.requirements[field == 0 ? 0 : 1].has_value());
    QVERIFY(!model.canSetHorm(true));
  }
  void hormEnableReportsKnownFailuresBeforeUnavailableRuntimePrerequisites() {
    auto actions = std::make_shared<MemoryMaintenance>();
    auto state = actions->state;
    state.policy.current.filterEnabled.setValue(false);
    state.runtime.romDisposition.reset();
    state.horm.allVolumesProtected.reset();
    const auto disabled = app::evaluateHormEligibility(state, true);
    QCOMPARE(disabled.issue, app::HormIssue::FilterDisabled);
    QCOMPARE(disabled.blockingRequirement, std::optional{app::HormRequirement::FilterEnabled});
    QVERIFY(disabled.checklistCoversIssue());
    QVERIFY(app::evaluateHormEligibility(state, false).allowed());
    state.runtime.hormEnabled = true;
    QVERIFY(app::evaluateHormEligibility(state, true).allowed());

    state.runtime.hormEnabled = false;
    state.policy.current.filterEnabled.setValue(true);
    state.policy.current.overlayType.setValue(1);
    QCOMPARE(app::evaluateHormEligibility(state, true).issue, app::HormIssue::OverlayNotRam);
    state.policy.current.overlayType.setValue(0);
    state.policy.current.flags.setValue(app::OverlayFlags{0});
    QCOMPARE(app::evaluateHormEligibility(state, true).issue, app::HormIssue::ConfigurationIncompatible);
    state.policy.current.flags.setValue(app::OverlayFlags{4});
    state.horm.hibernationAvailable = false;
    QCOMPARE(app::evaluateHormEligibility(state, true).issue, app::HormIssue::HibernationUnavailable);
    state.horm.hibernationAvailable = true;
    state.horm.allVolumesProtected = true;
    QCOMPARE(app::evaluateHormEligibility(state, true).issue, app::HormIssue::PrerequisitesUnknown);

    // FullCommit observed solely via control-device disposition bit reports FullCommitActive.
    state.runtime.fullCommit.reset();
    state.runtime.romDisposition = core::RomDispositionFlags::FullCommit;
    QCOMPARE(app::evaluateHormEligibility(state, true).issue, app::HormIssue::FullCommitActive);
    state.runtime.romDisposition.reset();

    // Explicit Failed observation on OverlayPolicySnapshot::current.flags downgrades
    // a stale Unsupported flag state back to fail-closed Unknown, while preserving Observed.
    app::OverlayPolicySnapshot failedPolicy;
    failedPolicy.current.flags = app::PolicyObservation<app::OverlayFlags>::failed({.message = "rpc down"});
    core::IndividualCommitState unsupportedRuntime;
    unsupportedRuntime.overlayFlags = core::ObservedOverlayFlags::unsupported();
    QVERIFY(failedPolicy.currentCommitState(unsupportedRuntime).overlayFlags.isUnknown());
    core::IndividualCommitState observedRuntime;
    observedRuntime.overlayFlags = core::ObservedOverlayFlags::observed(core::OverlayFlags::ReadOnlyMedia);
    QCOMPARE(failedPolicy.currentCommitState(observedRuntime).overlayFlags, core::ObservedOverlayFlags::observed(core::OverlayFlags::ReadOnlyMedia));

    presentation::OverlayMaintenanceViewModel model(actions);
    model.setInteractionContext(true, false);
    state.policy.current.filterEnabled.setValue(false);
    state.horm.allVolumesProtected.reset();
    model.reconcileAppliedDraft({}, state);
    QVERIFY(model.hormDisabledReason(true).contains(QStringLiteral("Enable UWF and restart")));
  }
  void hormEligibilityAndChecklistShareTheCompleteObservedStateSpace() {
    auto actions = std::make_shared<MemoryMaintenance>();
    presentation::OverlayMaintenanceViewModel model(actions);
    model.setInteractionContext(true, false);
    const std::array<std::optional<bool>, 3> booleans{std::nullopt, false, true};
    const std::array<std::optional<std::int64_t>, 4> types{std::nullopt, -1, 0, 1};
    const std::array<std::optional<std::uint32_t>, 3> dispositions{std::nullopt, 0, 1};
    std::vector<std::optional<std::uint32_t>> flagWords{std::nullopt};
    for (std::uint32_t flags = 0; flags != 16; ++flags) flagWords.push_back(flags);
    for (unsigned bit = 4; bit != 32; ++bit) flagWords.push_back(app::OverlayFlags::ReadOnlyMedia | (std::uint32_t{1} << bit));
    for (const auto filter : booleans)
      for (const auto type : types)
        for (const auto flags : flagWords)
          for (const auto hibernation : booleans)
            for (const auto protection : booleans)
              for (const auto disposition : dispositions) {
                auto state = actions->state;
                state.policy.current.filterEnabled.setValue(filter);
                state.policy.current.overlayType.setValue(type);
                state.policy.current.flags.setValue(flags ? std::optional{app::OverlayFlags{*flags}} : std::nullopt);
                state.horm.hibernationAvailable = hibernation;
                state.horm.allVolumesProtected = protection;
                state.runtime.romDisposition = disposition;
                const auto eligibility = app::evaluateHormEligibility(state, true);
                const bool expected =
                    filter == true && type == 0 && flags == app::OverlayFlags::ReadOnlyMedia && hibernation == true && protection == true && disposition == 0;
                QCOMPARE(eligibility.allowed(), expected);
                if (eligibility.checklistCoversIssue()) {
                  QVERIFY(!eligibility.allowed());
                  const auto observed = eligibility.requirements[static_cast<std::size_t>(*eligibility.blockingRequirement)];
                  if (eligibility.issue == app::HormIssue::PrerequisitesUnknown)
                    QVERIFY(!observed.has_value());
                  else
                    QCOMPARE(observed, std::optional{false});
                }
                model.reconcileAppliedDraft({}, state);
                QCOMPARE(model.canSetHorm(true), expected);
                QCOMPARE(model.hormDisabledReason(true).isEmpty(), expected);
                QCOMPARE(model.hormEligibility(true).requirements, eligibility.requirements);
                QVERIFY(app::evaluateHormEligibility(state, false).allowed());
                state.runtime.hormEnabled = true;
                QVERIFY(app::evaluateHormEligibility(state, true).allowed());
              }
  }

  void storagePresentationPreservesTypedFailuresAndRawDiagnostics() {
    const std::array issues{app::OverlayStorageIssue::ObservationUnavailable, app::OverlayStorageIssue::OverlayTypeUnknown,
                            app::OverlayStorageIssue::MarkerUnavailable, app::OverlayStorageIssue::MultipleHosts,
                            app::OverlayStorageIssue::SystemDriveUnavailable};
    for (const auto issue : issues) {
      app::OverlayStorageLocation location;
      location.issue = issue;
      const auto message = presentation::OverlayMaintenanceViewModel::storageLocationError(location);
      QVERIFY(!message.isEmpty());
      location.diagnostics = QStringLiteral("Provider: 0x80041001 (verbatim)");
      QCOMPARE(presentation::OverlayMaintenanceViewModel::storageLocationError(location), message + u'\n' + location.diagnostics);
    }
  }

  void bulkStatusDisplaysEitherConfirmedDirection_data() {
    QTest::addColumn<std::optional<bool>>("protectedNext");
    QTest::addColumn<std::optional<bool>>("unprotectedNext");
    QTest::addColumn<QString>("status");
    const std::optional<bool> knownTrue{true}, knownFalse{false}, unknown;
    QTest::newRow("protected-without-registration-inventory") << knownTrue << unknown << QStringLiteral("Next startup: all volumes protected");
    QTest::newRow("unprotected-without-physical-inventory") << unknown << knownTrue << QStringLiteral("Next startup: all volumes unprotected");
    QTest::newRow("mixed") << knownFalse << knownFalse << QStringLiteral("Next startup: individual volume settings");
    QTest::newRow("unprotected-unknown") << knownFalse << unknown << QStringLiteral("State unknown");
    QTest::newRow("protected-unknown") << unknown << knownFalse << QStringLiteral("State unknown");
    QTest::newRow("both-unknown") << unknown << unknown << QStringLiteral("State unknown");
  }
  void bulkStatusDisplaysEitherConfirmedDirection() {
    QFETCH(std::optional<bool>, protectedNext);
    QFETCH(std::optional<bool>, unprotectedNext);
    QFETCH(QString, status);
    auto actions = std::make_shared<MemoryMaintenance>();
    actions->state.bulkProtection.protectAll.satisfied = protectedNext;
    actions->state.bulkProtection.unprotectAll.satisfied = unprotectedNext;
    presentation::OverlayMaintenanceViewModel model(actions);
    model.reconcileAppliedDraft({}, actions->state);
    QCOMPARE(model.panelState().protectionStatus, status);
  }
  void bulkProtectionRequiresConfirmedConfigurationPersistence() {
    using EditIssue = app::OverlayMaintenanceEditor::EditIssue;
    using Restriction = app::OverlayMaintenanceEditor::Restriction;
    struct Case {
      const char* name;
      std::optional<bool> filter, protectedSystem;
      std::optional<std::uint32_t> flags, disposition;
      bool fullCommit;
      Restriction restriction;
    };
    const std::array cases{
        Case{"normal", true, true, 0, 0, false, {}},
        Case{"flags-unknown", true, true, {}, 0, false, EditIssue::ProtectionUnknown},
        Case{"filter-unknown", {}, true, 0, 0, false, EditIssue::ProtectionUnknown},
        Case{"system-protection-unknown-in-ROM", true, {}, 4, 0, false, EditIssue::ProtectionUnknown},
        Case{"disposition-unknown-in-ROM", true, true, 4, {}, false, EditIssue::ProtectionUnknown},
        Case{"filter-off-needs-no-ROM-facts", false, true, {}, {}, false, {}},
        Case{"unprotected-system-needs-no-ROM-facts", true, false, {}, {}, false, {}},
        Case{"ordinary-ROM", true, true, 4, 0, false, EditIssue::ConfigurationNotPersistent},
        Case{"FullCommit-direct-future-writes", true, true, 4, 4, true, {}},
        Case{"HORM-disabled-disposition-three", true, true, 4, 3, false, {}},
    };
    for (const auto& item : cases) {
      auto actions = std::make_shared<MemoryMaintenance>();
      auto& state = actions->state;
      state.policy.current.filterEnabled.setValue(item.filter);
      state.systemVolumeProtected = item.protectedSystem;
      state.policy.current.flags.setValue(item.flags ? std::optional{app::OverlayFlags{*item.flags}} : std::nullopt);
      state.runtime.romDisposition = item.disposition;
      state.runtime.fullCommit = item.fullCommit;
      state.bulkProtection.protectAll.satisfied = state.bulkProtection.unprotectAll.satisfied = false;
      presentation::OverlayMaintenanceViewModel model(actions);
      model.setInteractionContext(true, false);
      model.reconcileAppliedDraft({}, state);
      const bool allowed = item.restriction.empty();
      const auto panel = model.panelState();
      QVERIFY2(panel.protectEnabled == allowed, item.name);
      QVERIFY2(panel.unprotectEnabled == allowed, item.name);
      QVERIFY2(panel.manageProtectionEnabled == allowed, item.name);
      QVERIFY2(panel.protectReason.isEmpty() == allowed, item.name);
      QVERIFY2(panel.unprotectReason.isEmpty() == allowed, item.name);
      for (const bool protect : {false, true}) {
        QVERIFY2(model.editor()->allVolumesProtectionRestriction(protect) == item.restriction, item.name);
        QVERIFY2(model.stageAllVolumesProtection(protect) == allowed, item.name);
        QVERIFY2(model.hasPendingChanges() == allowed, item.name);
        model.discardDraft();
      }
      QCOMPARE(actions->writes.load(), 0);
    }
    // WMI-only host (OverlayFlags unsupported) on active protected system volume blocks
    // bulk protection edits with ConfigurationPersistenceUnverifiable instead of allowing volatile writes.
    {
      auto actions = std::make_shared<MemoryMaintenance>();
      auto& state = actions->state;
      state.policy.current.filterEnabled.setValue(true);
      state.systemVolumeProtected = true;
      state.policy.current.flags = app::PolicyObservation<app::OverlayFlags>::unsupported();
      state.runtime.hormEnabled = false;
      state.runtime.romDisposition = 0;
      state.runtime.fullCommit = false;
      state.bulkProtection.protectAll.satisfied = state.bulkProtection.unprotectAll.satisfied = false;
      presentation::OverlayMaintenanceViewModel model(actions);
      model.setInteractionContext(true, false);
      model.reconcileAppliedDraft({}, state);
      const auto panel = model.panelState();
      QVERIFY(!panel.protectEnabled);
      QVERIFY(!panel.unprotectEnabled);
      QVERIFY(panel.protectReason.contains(QStringLiteral("Read-Only Media mode cannot be verified")));
      for (const bool protect : {false, true}) {
        QCOMPARE(model.editor()->allVolumesProtectionRestriction(protect), Restriction{EditIssue::ConfigurationPersistenceUnverifiable});
        QVERIFY(!model.stageAllVolumesProtection(protect));
      }
      QCOMPARE(actions->writes.load(), 0);
    }
  }
  void bulkProtectionIsOneReversibleDraftAndDoesNotChangeCurrentReadiness() {
    auto actions = std::make_shared<MemoryMaintenance>();
    actions->state.policy.next.flags.setValue(app::OverlayFlags{0});
    actions->state.policy.current.flags.setValue(app::OverlayFlags{0});
    actions->state.horm.allVolumesProtected = false;
    actions->state.bulkProtection.protectAll.satisfied = false;
    actions->state.bulkProtection.unprotectAll.satisfied = false;
    presentation::OverlayMaintenanceViewModel model(actions);
    model.setInteractionContext(true, false);
    model.refresh();
    QTRY_VERIFY(!model.busy());
    QVERIFY(model.stageAllVolumesProtection(true));
    QCOMPARE(model.pendingCount(), std::size_t{1});
    QCOMPARE(model.draft().allVolumesProtected, std::optional<bool>{true});
    QVERIFY(!model.canSetHorm(true));
    const auto origin = model.draft();
    QVERIFY(model.stageAllVolumesProtection(false));
    QCOMPARE(model.pendingCount(), std::size_t{1});
    QCOMPARE(model.draft().allVolumesProtected, std::optional<bool>{false});
    model.replaceDraft(origin);
    QCOMPARE(model.draft().allVolumesProtected, std::optional<bool>{true});
    model.refresh();
    QTRY_VERIFY(!model.busy());
    QVERIFY(model.draft().allVolumesProtected.has_value());
    auto observed = actions->state;
    observed.bulkProtection.protectAll.satisfied = true;
    observed.bulkProtection.unprotectAll.satisfied = false;
    model.reconcileAppliedDraft({.allVolumesProtected = true}, observed);
    QVERIFY(!model.hasPendingChanges());
    QVERIFY(!model.canSetHorm(true));
    QCOMPARE(model.snapshot().horm.allVolumesProtected, std::optional<bool>{false});
    QCOMPARE(actions->writes.load(), 0);
  }
  void aConfirmedBulkReceiptMayHaveLaterPerVolumeExceptions() {
    auto actions = std::make_shared<MemoryMaintenance>();
    actions->state.policy.next.flags.setValue(app::OverlayFlags{0});
    actions->state.policy.current.flags.setValue(app::OverlayFlags{0});
    actions->state.bulkProtection.protectAll.satisfied = false;
    actions->state.bulkProtection.unprotectAll.satisfied = false;
    presentation::OverlayMaintenanceViewModel model(actions);
    model.setInteractionContext(true, false);
    model.refresh();
    QTRY_VERIFY(!model.busy());
    QVERIFY(model.stageAllVolumesProtection(false));
    model.reconcileAppliedDraft({.allVolumesProtected = false}, actions->state);
    QVERIFY(!model.hasPendingChanges());
    auto observed = actions->state;
    observed.bulkProtection.unprotectAll.satisfied = true;
    model.reconcileAppliedDraft({.allVolumesProtected = false}, observed);
    QVERIFY(!model.hasPendingChanges());
    QCOMPARE(actions->writes.load(), 0);
  }
  void anEarlierReadCannotOverwriteAppliedReadback() {
    auto actions = std::make_shared<MemoryMaintenance>();
    actions->state.policy.next.flags.setValue(app::OverlayFlags{0});
    actions->state.policy.current.flags.setValue(app::OverlayFlags{0});
    presentation::OverlayMaintenanceViewModel model(actions);
    model.setInteractionContext(true, false);
    model.refresh();
    QTRY_VERIFY(!model.busy());
    QVERIFY(model.stageAllVolumesProtection(true));
    auto gate = actions->gate = std::make_shared<test::WorkerGate>();
    model.refresh();
    QTRY_COMPARE(gate->started.load(), 1);
    auto observed = actions->state;
    observed.bulkProtection.protectAll.satisfied = true;
    observed.bulkProtection.unprotectAll.satisfied = false;
    model.reconcileAppliedDraft({.allVolumesProtected = true}, observed);
    QVERIFY(!model.busy());
    gate->release();
    QTRY_COMPARE(gate->finished.load(), 1);
    QTest::qWait(30);
    QCOMPARE(model.snapshot().bulkProtection.protectAll.satisfied, std::optional<bool>{true});
    QVERIFY(!model.hasPendingChanges());
  }
  void hibernationReasonsDistinguishFullAndReducedFiles() {
    auto actions = std::make_shared<MemoryMaintenance>();
    presentation::OverlayMaintenanceViewModel model(actions);
    model.setInteractionContext(true, false);
    const auto verify = [&](app::OverlayHibernationCapabilities capabilities, const QString& expected) {
      actions->state.horm.hibernationCapabilities = capabilities;
      actions->state.horm.hibernationAvailable = capabilities.available();
      model.refresh();
      QTRY_VERIFY(!model.busy());
      QCOMPARE(model.hibernationStateText(), expected);
      QCOMPARE(model.canSetHorm(true), capabilities.available());
    };
    verify({false, true, app::HibernationFileType::Full}, QStringLiteral("Hibernation is not supported"));
    verify({true, false, app::HibernationFileType::None}, QStringLiteral("Hibernation is not enabled"));
    verify({true, true, app::HibernationFileType::Reduced}, QStringLiteral("Fast startup only"));
    verify({true, true, app::HibernationFileType::Full}, QStringLiteral("Met"));
  }
  void fullCommitStaysADraftUntilTheProcessStateIsObserved() {
    auto actions = std::make_shared<MemoryMaintenance>();
    presentation::OverlayMaintenanceViewModel model(actions);
    model.setInteractionContext(true, false);
    model.refresh();
    QTRY_VERIFY(!model.busy());
    QSignalSpy pending(&model, &presentation::OverlayMaintenanceViewModel::pendingChanged);
    QVERIFY(model.stageFullCommit());
    QVERIFY(model.stageFullCommit());
    QCOMPARE(pending.size(), 1);
    QCOMPARE(model.pendingCount(), std::size_t{1});
    QCOMPARE(model.snapshot().runtime.fullCommit, std::optional<bool>{false});
    QCOMPARE(model.fullCommitLabel(), QStringLiteral("Full volume commit (pending apply)"));
    QCOMPARE(actions->writes.load(), 0);
    model.refresh();
    QTRY_VERIFY(!model.busy());
    QVERIFY(model.draft().fullCommit);
    QVERIFY(model.unstageFullCommit());
    QVERIFY(!model.hasPendingChanges());
    QVERIFY(model.stageFullCommit());

    // A returned task can leave a mode enabled until restart; the bit is not progress.
    auto observed = actions->state;
    observed.runtime.fullCommit = true;
    model.reconcileAppliedDraft({.fullCommit = true}, observed);
    QVERIFY(!model.hasPendingChanges());
    QVERIFY(!model.busy());
    QCOMPARE(model.fullCommitLabel(), QStringLiteral("Full volume commit mode (enabled until restart)"));
    QVERIFY(model.runtimeNotice());
    QCOMPARE(model.runtimeNotice()->text,
             QStringLiteral("Full volume commit mode remains enabled until restart. New changes are saved directly. Individual commits remain unavailable."));
    QVERIFY(!model.fullCommitDialogState().submitVisible);
    QVERIFY(!model.canFullCommit());
    QVERIFY(!model.stageFullCommit());
    model.refresh();
    QTRY_VERIFY(!model.busy());
    QCOMPARE(model.snapshot().runtime.fullCommit, std::optional<bool>{true});
    QCOMPARE(model.fullCommitLabel(), QStringLiteral("Full volume commit mode (enabled until restart)"));
    QVERIFY(model.runtimeNotice());
    QCOMPARE(actions->writes.load(), 0);
  }
  void unknownHormAndPrerequisitesPreventStagingUntilVerified() {
    auto actions = std::make_shared<MemoryMaintenance>();
    actions->state.runtime.hormEnabled.reset();
    presentation::OverlayMaintenanceViewModel model(actions);
    model.setInteractionContext(true, false);
    model.refresh();
    QTRY_VERIFY(!model.busy());
    QVERIFY(!model.canSetHorm(true));
    QVERIFY(!model.stageHorm(true));
    QVERIFY(!model.canFullCommit());
    actions->state.runtime.hormEnabled = false;
    actions->state.policy.current.flags.setValue({});
    actions->state.policy.current.overlayType.setValue({});
    model.refresh();
    QTRY_VERIFY(!model.busy());
    QVERIFY(!model.canSetHorm(true));
    QVERIFY(!model.stageHorm(true));
    actions->state.policy.current.flags.setValue(app::OverlayFlags{4});
    actions->state.policy.current.overlayType.setValue(0);
    model.refresh();
    QTRY_VERIFY(!model.busy());
    QVERIFY(model.canSetHorm(true));
    QVERIFY(model.stageHorm(true));
    QCOMPARE(model.draft().hormEnabled, std::optional<bool>{true});
    QVERIFY(!model.hormActive());
    QCOMPARE(actions->writes.load(), 0);
    model.refresh();
    QTRY_VERIFY(!model.busy());
    QVERIFY(model.draft().hormEnabled.has_value());
    QVERIFY(model.stageHorm(false));  // Return to the observed value: undo draft.
    QVERIFY(!model.hasPendingChanges());
    QVERIFY(model.stageHorm(true));
    auto observed = actions->state;
    observed.runtime.hormEnabled = true;
    model.reconcileAppliedDraft({.hormEnabled = true}, observed);
    QVERIFY(model.hormActive());
    QVERIFY(!model.hasPendingChanges());
    QCOMPARE(actions->writes.load(), 0);
  }
  void disablingHormRemainsPendingAndDoesNotReleaseTheCurrentLock() {
    auto actions = std::make_shared<MemoryMaintenance>();
    actions->state.runtime.hormEnabled = true;
    actions->state.policy.current.filterEnabled.setValue(false);
    actions->state.policy.current.overlayType.setValue(1);
    actions->state.policy.current.flags.setValue(app::OverlayFlags{0});
    actions->state.horm.hibernationAvailable = false;
    actions->state.horm.allVolumesProtected = false;
    actions->state.runtime.romDisposition.reset();
    presentation::OverlayMaintenanceViewModel model(actions);
    model.setInteractionContext(true, false);
    model.refresh();
    QTRY_VERIFY(!model.busy());
    QVERIFY(model.canSetHorm(false));
    QVERIFY(model.stageHorm(false));
    QVERIFY(model.hormActive());
    QVERIFY(!model.restartRequired());
    QCOMPARE(model.draft().hormEnabled, std::optional<bool>{false});
    QCOMPARE(actions->writes.load(), 0);
    auto observed = actions->state;
    observed.runtime.hormEnabled = false;
    model.reconcileAppliedDraft({.hormEnabled = false}, observed);
    QVERIFY(!model.hormActive());
    QVERIFY(model.restartRequired());
    QVERIFY(!model.hasPendingChanges());
    actions->state = observed;
    actions->state.policy.current.filterEnabled.setValue(true);
    actions->state.policy.current.overlayType.setValue(0);
    actions->state.policy.current.flags.setValue(app::OverlayFlags{4});
    model.refresh();
    QTRY_VERIFY(!model.busy());
    QVERIFY(!model.canFullCommit());
    QVERIFY(!model.canSetHorm(true));
  }
  void ordinaryDraftsDoNotPreventStagingAndDiscardNeverWrites() {
    auto actions = std::make_shared<MemoryMaintenance>();
    auto gate = actions->gate = std::make_shared<test::WorkerGate>();
    presentation::OverlayMaintenanceViewModel model(actions);
    model.setInteractionContext(true, false);
    model.refresh();
    QTRY_COMPARE(gate->started.load(), 1);
    QVERIFY(model.busy());
    model.refresh();
    QVERIFY(!model.stageFullCommit());
    QVERIFY(!model.stageHorm(true));
    QCOMPARE(actions->reads.load(), 1);
    gate->release();
    QTRY_VERIFY(!model.busy());
    QVERIFY(model.canFullCommit());
    QVERIFY(model.canSetHorm(true));
    QVERIFY(model.stageFullCommit());
    QVERIFY(model.stageHorm(true));
    QCOMPARE(model.pendingCount(), std::size_t{2});
    const auto saved = model.draft();
    model.discardDraft();
    QVERIFY(!model.hasPendingChanges());
    model.replaceDraft(saved);
    QVERIFY(model.draft() == saved);
    QCOMPARE(model.snapshot().runtime.fullCommit, std::optional<bool>{false});
    QVERIFY(!model.hormActive());
    QCOMPARE(actions->writes.load(), 0);
  }
  void enableRequiresEveryReadOnlyPrerequisiteKnownAndReady_data() {
    QTest::addColumn<int>("condition");
    QTest::addColumn<bool>("unknown");
    QTest::addColumn<quint32>("value");
    const std::array<quint32, 6> incompatible{0, 1, 5, 0, 0, 1};
    for (int condition = 0; condition != 6; ++condition) {
      QTest::newRow(qPrintable(QStringLiteral("condition-%1-unreadable").arg(condition))) << condition << true << quint32{0};
      QTest::newRow(qPrintable(QStringLiteral("condition-%1-not-ready").arg(condition)))
          << condition << false << incompatible[static_cast<std::size_t>(condition)];
    }
    for (const quint32 disposition : {quint32{2}, quint32{3}, quint32{8}, quint32{0x80000000}})
      QTest::newRow(qPrintable(QStringLiteral("nonidle-disposition-%1").arg(disposition))) << 5 << false << disposition;
  }
  void enableRequiresEveryReadOnlyPrerequisiteKnownAndReady() {
    QFETCH(int, condition);
    QFETCH(bool, unknown);
    QFETCH(quint32, value);
    auto actions = std::make_shared<MemoryMaintenance>();
    const auto ready = actions->state;
    switch (condition) {
      case 0:
        actions->state.policy.current.filterEnabled.setValue(unknown ? std::nullopt : std::optional<bool>{value != 0});
        break;
      case 1:
        actions->state.policy.current.overlayType.setValue(unknown ? std::nullopt : std::optional<std::int64_t>{value});
        break;
      case 2:
        actions->state.policy.current.flags.setValue(unknown ? std::nullopt : std::optional<app::OverlayFlags>{app::OverlayFlags{value}});
        break;
      case 3:
        actions->state.horm.hibernationAvailable = unknown ? std::nullopt : std::optional<bool>{value != 0};
        break;
      case 4:
        actions->state.horm.allVolumesProtected = unknown ? std::nullopt : std::optional<bool>{value != 0};
        break;
      case 5:
        actions->state.runtime.romDisposition = unknown ? std::nullopt : std::optional<std::uint32_t>{value};
        break;
    }
    // False only excludes Full Commit's bit. Dispositions1/2/3 and opaque
    // nonzero bits still prohibit preparation for HORM.
    QCOMPARE(actions->state.runtime.fullCommit, std::optional<bool>{false});
    presentation::OverlayMaintenanceViewModel model(actions);
    model.setInteractionContext(true, false);
    model.refresh();
    QTRY_VERIFY(!model.busy());
    QVERIFY(!model.canSetHorm(true));
    QVERIFY(!model.hormDisabledReason(true).isEmpty());
    QVERIFY(!model.stageHorm(true));
    QVERIFY(model.canSetHorm(false));
    QVERIFY(!model.hasPendingChanges());
    QCOMPARE(actions->writes.load(), 0);
    actions->state = ready;
    model.refresh();
    QTRY_VERIFY(!model.busy());
    QVERIFY(model.canSetHorm(true));
    QVERIFY(model.stageHorm(true));
    QCOMPARE(actions->writes.load(), 0);
  }
  void selectingTheSameStorageHostRemainsAnExplicitIntentUntilConfirmedReadback() {
    auto actions = std::make_shared<MemoryMaintenance>();
    actions->state.policy.current.filterEnabled.setValue(false);
    actions->state.policy.next.overlayType.setValue(1);
    actions->state.storage.maximumOverlaySize = 0;  // Can be corrected in the combined draft.
    actions->state.storage.volumes = std::vector<app::OverlaySwapVolume>{{QStringLiteral("host-a"), QStringLiteral("C:"), {}, 0, true, 1, 1},
                                                                         {QStringLiteral("host-b"), QStringLiteral("D:"), {}, 0, true, 0, 0}};
    presentation::OverlayMaintenanceViewModel model(actions);
    model.setInteractionContext(true, false);
    model.refresh();
    QTRY_VERIFY(!model.busy());
    QVERIFY(model.stageStorageLocation(QStringLiteral("host-a")));
    QCOMPARE(model.pendingCount(), std::size_t{1});
    model.refresh();
    QTRY_VERIFY(!model.busy());
    QVERIFY(model.draft().storageVolume.has_value());

    auto observed = actions->state;
    model.reconcileAppliedDraft({}, observed);  // An unrelated receipt cannot clear this intent.
    QVERIFY(model.draft().storageVolume.has_value());
    observed.policy.next.overlayType.setValue(0);
    model.reconcileAppliedDraft({.storageVolume = QStringLiteral("host-a")}, observed);
    QVERIFY(model.draft().storageVolume.has_value());
    observed.policy.next.overlayType.setValue(1);
    (*observed.storage.volumes)[0].nextMarker = 0;
    model.reconcileAppliedDraft({.storageVolume = QStringLiteral("host-a")}, observed);
    QVERIFY(model.draft().storageVolume.has_value());
    // Dual non-zero storage markers violate exclusive-host verification and must not confirm the draft.
    (*observed.storage.volumes)[0].nextMarker = 1;
    (*observed.storage.volumes)[1].currentMarker = 1;
    (*observed.storage.volumes)[1].nextMarker = 1;
    model.reconcileAppliedDraft({.storageVolume = QStringLiteral("host-a")}, observed);
    QVERIFY(model.draft().storageVolume.has_value());
    QVERIFY(!model.swapRestartRequired());
    (*observed.storage.volumes)[1].currentMarker = 0;
    (*observed.storage.volumes)[1].nextMarker = 0;
    model.reconcileAppliedDraft({.storageVolume = QStringLiteral("host-a")}, observed);
    QVERIFY(!model.hasPendingChanges());
    QVERIFY(model.swapRestartRequired());
    QCOMPARE(actions->writes.load(), 0);
  }
  void confirmationDoesNotDiscardANewerStorageIntent() {
    auto actions = std::make_shared<MemoryMaintenance>();
    actions->state.policy.current.filterEnabled.setValue(false);
    actions->state.policy.next.overlayType.setValue(1);
    actions->state.storage.volumes = std::vector<app::OverlaySwapVolume>{{QStringLiteral("host-a"), QStringLiteral("C:"), {}, 0, true, 0, 0},
                                                                         {QStringLiteral("host-b"), QStringLiteral("D:"), {}, 0, true, 0, 0}};
    presentation::OverlayMaintenanceViewModel model(actions);
    model.setInteractionContext(true, false);
    model.refresh();
    QTRY_VERIFY(!model.busy());
    QVERIFY(model.stageStorageLocation(QStringLiteral("host-a")));
    QVERIFY(model.stageStorageLocation(QStringLiteral("host-b")));
    auto observed = actions->state;
    (*observed.storage.volumes)[0].nextMarker = 1;
    model.reconcileAppliedDraft({.storageVolume = QStringLiteral("host-a")}, observed);
    QCOMPARE(model.draft().storageVolume, std::optional<QString>{QStringLiteral("host-b")});
    model.discardDraft();
    QCOMPARE(actions->writes.load(), 0);
  }
  void failedWorkflowReadbackDoesNotClearDraftOnRefresh_data() {
    QTest::addColumn<bool>("horm");
    QTest::newRow("storage-partial-marker-match") << false;
    QTest::newRow("horm-disable-partial-flag-match") << true;
  }
  void failedWorkflowReadbackDoesNotClearDraftOnRefresh() {
    QFETCH(bool, horm);
    auto actions = std::make_shared<MemoryMaintenance>();
    actions->state.runtime.hormEnabled = horm;
    if (!horm) {
      actions->state.policy.current.filterEnabled.setValue(false);
      actions->state.policy.next.overlayType.setValue(0);
      actions->state.storage.volumes = std::vector<app::OverlaySwapVolume>{{QStringLiteral("host-a"), QStringLiteral("D:"), {}, 0, true, 0, 0}};
    }
    presentation::OverlayMaintenanceViewModel model(actions);
    model.setInteractionContext(true, false);
    model.refresh();
    QTRY_VERIFY(!model.busy());
    QVERIFY(horm ? model.stageHorm(false) : model.stageStorageLocation(QStringLiteral("host-a")));
    const auto requested = model.draft();
    auto observed = actions->state;
    if (horm)
      observed.runtime.hormEnabled = false;
    else {
      observed.policy.next.overlayType.setValue(1);
      observed.storage.volumes->front().nextMarker = 1;
    }
    const auto failed = app::OverlayMaintenanceResult::failed(
        observed, {app::OperationFailure{app::OperationFailureKind::Failed, app::WriteEffect::Uncertain, {}}, std::nullopt,
                   QStringLiteral("Workflow failed after dispatch")});
    QVERIFY(!failed.succeeded());
    // MainWindow passes only successful operation intents as confirmed. A
    // failed step can still supply its matching, diagnostically useful state.
    model.reconcileAppliedDraft({}, failed.snapshot);
    QCOMPARE(model.draft(), requested);
    actions->state = observed;
    for (int refresh = 0; refresh != 2; ++refresh) {
      model.refresh();
      QTRY_VERIFY(!model.busy());
      QCOMPARE(model.draft(), requested);
      QCOMPARE(model.pendingCount(), std::size_t{1});
    }
    if (horm) QVERIFY(model.restartRequired());
    QCOMPARE(actions->writes.load(), 0);
    model.reconcileAppliedDraft(requested, observed);
    QVERIFY(!model.hasPendingChanges());
  }
  void observingStartedFullCommitStillRemovesItsDraftAndPreventsRepeats() {
    for (const bool viaDispositionBit : {false, true}) {
      auto actions = std::make_shared<MemoryMaintenance>();
      presentation::OverlayMaintenanceViewModel model(actions);
      model.setInteractionContext(true, false);
      model.refresh();
      QTRY_VERIFY(!model.busy());
      QVERIFY(model.stageFullCommit());
      if (viaDispositionBit) {
        actions->state.runtime.fullCommit.reset();
        actions->state.runtime.romDisposition = core::RomDispositionFlags::FullCommit;
      } else {
        actions->state.runtime.fullCommit = true;
      }
      model.refresh();
      QTRY_VERIFY(!model.busy());
      QVERIFY(!model.draft().fullCommit);
      QVERIFY(!model.canFullCommit());
      QVERIFY(!model.stageFullCommit());
      QVERIFY(!model.canSetHorm(true));
      QVERIFY(!model.fullCommitDialogState().submitVisible);
      // Full Commit cannot be undone without restart: a later idle read keeps the session latch.
      actions->state.runtime.fullCommit = false;
      actions->state.runtime.romDisposition = 0;
      model.refresh();
      QTRY_VERIFY(!model.busy());
      QVERIFY(!model.canFullCommit());
      QVERIFY(!model.canSetHorm(true));
      QCOMPARE(actions->writes.load(), 0);
    }
    // On hosts where FullCommit is proven Unsupported (e.g. WMI-only), fullCommitDialogState
    // must NOT treat nullopt runtime.fullCommit as a transient reread condition.
    {
      auto actions = std::make_shared<MemoryMaintenance>();
      actions->state.capabilities.fullCommit.support = app::OverlayMaintenanceSupport::Unsupported;
      actions->state.runtime.fullCommit.reset();
      presentation::OverlayMaintenanceViewModel model(actions);
      model.setInteractionContext(true, false);
      model.refresh();
      QTRY_VERIFY(!model.busy());
      const auto dialog = model.fullCommitDialogState();
      QVERIFY(!dialog.submitEnabled);
      QCOMPARE(dialog.submitLabel, QStringLiteral("Add to draft"));
      QVERIFY(dialog.feedbackVisible);

      // When observation itself fails on an Unsupported host, reread remains enabled.
      actions->state.readError = QStringLiteral("Observation failed");
      model.refresh();
      QTRY_VERIFY(!model.busy());
      const auto failedDialog = model.fullCommitDialogState();
      QVERIFY(failedDialog.submitEnabled);
      QCOMPARE(failedDialog.submitLabel, QStringLiteral("Read state again"));
    }
  }
  void nextRomDoesNotBecomeCurrentRom() {
    auto actions = std::make_shared<MemoryMaintenance>();
    actions->state.policy.current.flags.setValue(app::OverlayFlags{0});
    presentation::OverlayMaintenanceViewModel model(actions);
    model.setInteractionContext(true, false);
    model.refresh();
    QTRY_VERIFY(!model.busy());
    QVERIFY(!model.currentRomLoaded());
    QVERIFY(!model.stageFullCommit());
    QCOMPARE(actions->writes.load(), 0);
  }
  void submitHormDraftStagesHormWhenObservedProtectionAlreadySatisfied() {
    auto actions = std::make_shared<MemoryMaintenance>();
    actions->state.policy.current.filterEnabled.setValue(true);
    actions->state.policy.current.flags.setValue(app::OverlayFlags{4});
    actions->state.policy.next.flags.setValue(app::OverlayFlags{4});
    actions->state.systemVolumeProtected = false;
    actions->state.runtime.hormEnabled = false;
    actions->state.horm.hibernationAvailable = true;
    actions->state.horm.allVolumesProtected = true;
    actions->state.bulkProtection.protectAll.satisfied = true;
    actions->state.bulkProtection.protectAll.targetVolumes = std::vector<QString>{QStringLiteral("11111111-1111-1111-1111-111111111111")};
    auto source = std::make_shared<presentation::OverlayMaintenanceViewModel>(actions);
    source->setInteractionContext(true, false);
    source->refresh();
    QTRY_VERIFY(!source->busy());
    const auto dialog = presentation::OverlayMaintenanceViewModel::editDraft(source);
    // Stage allVolumesProtected even though observed allVolumesProtected is already true.
    QVERIFY(dialog->stageAllVolumesProtection(true));
    const auto state = dialog->hormDialogState();
    QVERIFY(!state.protectionVisible);
    QCOMPARE(state.dialog.submitLabel, QStringLiteral("Add to draft"));
    QVERIFY(state.dialog.submitEnabled);
    QVERIFY(dialog->submitHormDraft());
    QCOMPARE(source->draft().hormEnabled, std::optional<bool>{true});
    QCOMPARE(actions->writes.load(), 0);
  }
  void refreshingExistingSnapshotKeepsObservedPanelAndDialogStateVisible() {
    auto actions = std::make_shared<MemoryMaintenance>();
    actions->state.policy.current.filterEnabled.setValue(true);
    actions->state.policy.current.flags.setValue(app::OverlayFlags{0});
    actions->state.policy.next.flags.setValue(app::OverlayFlags{0});
    actions->state.horm.allVolumesProtected = false;
    actions->state.bulkProtection.protectAll.satisfied = false;
    actions->state.bulkProtection.unprotectAll.satisfied = false;
    actions->state.storage.volumes = std::vector<app::OverlaySwapVolume>{{QStringLiteral("volume-c"), QStringLiteral("C:"), {}, 0, true, 0, 0}};
    actions->state.horm.blockedVolumes = {{QStringLiteral("11111111-1111-1111-1111-111111111111"), QStringLiteral("D:")}};
    actions->gate = std::make_shared<test::WorkerGate>();
    const auto release = qScopeGuard([gate = actions->gate] { gate->release(); });
    auto source = std::make_shared<presentation::OverlayMaintenanceViewModel>(actions);
    source->setInteractionContext(true, false);
    // Cold refresh without any snapshot shows loading placeholders everywhere.
    source->refresh();
    QTRY_COMPARE(actions->gate->started.load(), 1);
    QVERIFY(source->busy() && !source->hasSnapshot() && !source->hasObservedDetails());
    QCOMPARE(source->panelState().storageStatus, QCoreApplication::translate("uwf", "Reading state…"));
    QCOMPARE(source->panelState().protectionStatus, QCoreApplication::translate("uwf", "Reading state…"));
    // Adopted published state without detailed host observation shows real published
    // panel summaries, while child maintenance dialogs keep their loading presentation
    // until the first full observation completes.
    source->adoptPublishedState();
    QVERIFY(source->hasSnapshot() && !source->hasObservedDetails());
    QVERIFY(source->panelState().storageStatus != QCoreApplication::translate("uwf", "Reading state…"));
    const auto coldHorm = source->hormDialogState();
    QVERIFY(coldHorm.dialog.activityVisible);
    QVERIFY(!coldHorm.dialog.feedbackVisible);
    QVERIFY(!coldHorm.blockersVisible);
    QVERIFY(!coldHorm.protectionVisible);
    QCOMPARE(coldHorm.dialog.submitLabel, QCoreApplication::translate("uwf", "Processing…"));
    const auto coldStorage = source->storageDialogState();
    QVERIFY(coldStorage.dialog.activityVisible);
    QVERIFY(!coldStorage.dialog.feedbackVisible);
    actions->gate->release();
    QTRY_VERIFY(!source->busy() && source->hasSnapshot() && source->hasObservedDetails());
    const auto steadyPanel = source->panelState();
    const auto steadyStorage = source->storageDialogState();
    const auto steadyHorm = source->hormDialogState();
    QVERIFY(!steadyStorage.dialog.feedback.isEmpty());
    QVERIFY(steadyHorm.blockersVisible && steadyHorm.protectionVisible);
    // Subsequent refresh keeps observed text, layout, and button labels steady while disabling actions.
    actions->gate = std::make_shared<test::WorkerGate>();
    const auto releaseSecond = qScopeGuard([gate = actions->gate] { gate->release(); });
    const auto child = presentation::OverlayMaintenanceViewModel::editDraft(source);
    child->refresh();
    QTRY_COMPARE(actions->gate->started.load(), 1);
    QVERIFY(source->busy() && source->hasSnapshot() && source->hasObservedDetails());
    const auto refreshingPanel = source->panelState();
    QCOMPARE(refreshingPanel.storageStatus, steadyPanel.storageStatus);
    QCOMPARE(refreshingPanel.hormStatus, steadyPanel.hormStatus);
    QCOMPARE(refreshingPanel.protectionStatus, steadyPanel.protectionStatus);
    QVERIFY(!refreshingPanel.manageProtectionEnabled);
    const auto refreshingStorage = child->storageDialogState();
    QVERIFY(!refreshingStorage.dialog.activityVisible);
    QVERIFY(refreshingStorage.dialog.feedbackVisible);
    QCOMPARE(refreshingStorage.dialog.feedback, steadyStorage.dialog.feedback);
    QCOMPARE(refreshingStorage.dialog.submitLabel, steadyStorage.dialog.submitLabel);
    QVERIFY(!refreshingStorage.dialog.submitEnabled);
    QVERIFY(!refreshingStorage.selectionEnabled);
    const auto refreshingHorm = child->hormDialogState();
    QVERIFY(!refreshingHorm.dialog.activityVisible);
    QVERIFY(refreshingHorm.dialog.feedbackVisible);
    QCOMPARE(refreshingHorm.dialog.feedback, steadyHorm.dialog.feedback);
    QCOMPARE(refreshingHorm.dialog.submitLabel, steadyHorm.dialog.submitLabel);
    QVERIFY(refreshingHorm.blockersVisible);
    QVERIFY(refreshingHorm.protectionVisible);
    QVERIFY(!refreshingHorm.protectEnabled);
    QVERIFY(!refreshingHorm.dialog.submitEnabled);
    actions->gate->release();
    QTRY_VERIFY(!source->busy());
  }
};
}  // namespace
QTEST_GUILESS_MAIN(OverlayMaintenanceViewModelTests)
#include "OverlayMaintenanceViewModelTests.moc"
