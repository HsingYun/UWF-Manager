// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/viewmodels/shell/MainWindowViewModel.h"

#include <QPointer>
#include <QScopeGuard>
#include <QScopedValueRollback>
#include <QStringList>
#include <QTimer>
#include <algorithm>
#include <chrono>
#include <exception>
#include <tuple>
#include <utility>

#include "application/commit/FileProtectionStatus.h"
#include "application/configuration/contracts/ConfigurationPlan.h"
#include "application/diagnostics/DiagnosticReportService.h"
#include "application/staging/contracts/FileStagingTypes.h"
#include "application/staging/policy/AutomaticCommitPolicy.h"
#include "application/state/contracts/ApplicationStateSource.h"
#include "domain/uwf/model/VolumeIdentity.h"
#include "domain/uwf/policies/CommitPolicy.h"
#include "domain/uwf/policies/ConfigurationModePolicy.h"
#include "domain/uwf/policies/VolumePolicy.h"
#include "foundation/logging/Log.h"
#include "presentation/viewmodels/common/PresentationText.h"
#include "presentation/viewmodels/common/RuntimeWriteText.h"
#include "presentation/viewmodels/common/ViewModelFactory.h"
#include "presentation/viewmodels/configuration/ImportViewModel.h"
#include "presentation/viewmodels/enhanced/EnhancedModeViewModel.h"
#include "presentation/viewmodels/overlay/OverlayFilesViewModel.h"
#include "presentation/viewmodels/overlay/OverlayViewModel.h"
#include "presentation/viewmodels/staging/FileStagingViewModel.h"

namespace uwf::presentation {
namespace {
std::vector<std::string> currentSessionFileExclusions(const core::SessionSnapshot& currentSession, const std::string& volumeId) {
  if (const auto* record = core::findVolumeConfiguration(currentSession, volumeId)) {
    if (const auto found = currentSession.fileExclusions.find(record->volumeName); found != currentSession.fileExclusions.end()) return found->second;
    if (const auto foundNormalized = currentSession.fileExclusions.find(volumeId); foundNormalized != currentSession.fileExclusions.end())
      return foundNormalized->second;
    if (const auto foundPath = currentSession.fileExclusions.find(core::volumePath(volumeId)); foundPath != currentSession.fileExclusions.end())
      return foundPath->second;
  }
  return {};
}
}  // namespace
MainWindowViewModel::MainWindowViewModel(app::ApplicationStateSource& source, MainWindowDependencies dependencies)
    : m_systemDrive(std::move(dependencies.systemDrive)),
      m_resolveDrive(std::move(dependencies.resolveDrive)),
      m_files(std::move(dependencies.files)),
      m_stateSource(source),
      m_staging(std::move(dependencies.staging)),
      m_models(std::move(dependencies.models)),
      m_enhancedMode(std::make_unique<EnhancedModeStatusPresenter>(std::move(dependencies.enhancedMode))),
      m_power(std::move(dependencies.power)),
      m_setServicingMode(std::move(dependencies.setServicingMode)) {
  if (m_staging) connect(m_staging.get(), &app::FileStagingDraft::changed, this, &MainWindowViewModel::refreshStagingConstraints);
  if (m_staging)
    connect(m_staging.get(), &app::FileStagingDraft::busyChanged, this, [this] {
      if (!m_resettingDrafts) publishInteractionAvailability();
    });
  connect(m_enhancedMode.get(), &EnhancedModeStatusPresenter::statusChanged, this, &MainWindowViewModel::enhancedModeStatusChanged);
  connect(m_enhancedMode.get(), &EnhancedModeStatusPresenter::appearanceChanged, this, &MainWindowViewModel::enhancedModeAppearanceChanged);
  connect(m_enhancedMode.get(), &EnhancedModeStatusPresenter::operationAvailabilityChanged, this, &MainWindowViewModel::publishInteractionAvailability);

  m_configuration = std::make_shared<ConfigurationViewModel>(
      dependencies.totalRamMb,
      [this, staging = m_staging] {
        return staging && !staging->observedEntries().isEmpty() &&
               (!m_state.hasCommittedState() || m_state.overlayPolicy().supportsNextExclusionDurability(m_state.snapshot()));
      },
      m_systemDrive, m_resolveDrive, m_files, nullptr, m_maintenanceEditor);
  m_configuration->setEditingAllowed(configurationWritesAllowed());
  m_configuration->setCommitContext({maintenanceActionsAllowed(), maintenanceActionRestriction(), workspaceDiagnostic()});
  connect(m_configuration.get(), &ConfigurationViewModel::pendingChanged, this, &MainWindowViewModel::publishPendingChanged);

  if (m_models) {
    m_overlay = m_models->overlay();
    if (m_overlay) {
      connect(m_overlay.get(), &OverlayViewModel::usageChanged, this,
              [this](const app::OverlayUsageState& state) { m_configuration->global()->applyUsageState(state); });
      connect(this, &MainWindowViewModel::stateCommitted, m_overlay.get(),
              [this] { m_overlay->applySnapshot(m_state.snapshot(), m_state.overlayUsageSampled(), m_state.overlayUsageError()); });
    }
    m_overlayMaintenance = m_models->overlayMaintenance(m_maintenanceEditor);
    if (m_overlayMaintenance) {
      connect(m_overlayMaintenance.get(), &OverlayMaintenanceViewModel::observationReady, this, [this] {
        if (!m_state.hasCommittedState()) return;
        m_rebasePending = true;
        if (!refreshing() && !operationActive()) publishInteractionAvailability();
      });
      // Read progress belongs to the maintenance dialog. Only observed admission
      // changes affect the window; starting the same read must not redraw it.
      const auto admission = [this] { return std::tuple{m_overlayMaintenance->hasSnapshot(), runtimeRestriction(false), m_overlayMaintenance->hormActive()}; };
      connect(m_overlayMaintenance.get(), &OverlayMaintenanceViewModel::stateChanged, this, [this, admission, previous = admission()]() mutable {
        const auto current = admission();
        if (current == previous) return;
        previous = current;
        if (!refreshing() && !m_resettingDrafts) publishInteractionAvailability();
      });
      connect(m_overlayMaintenance.get(), &OverlayMaintenanceViewModel::pendingChanged, this, [this] {
        if (!refreshing() && !m_resettingDrafts) publishInteractionAvailability();
      });
    }
  }
  if (m_power) {
    connect(m_power.get(), &app::PowerCoordinator::activeChanged, this, &MainWindowViewModel::setExternalOperationActive);
    m_power->setSuspended(operationActive());
    m_externalOperationActive = m_power->active();
  }
}
MainWindowViewModel::~MainWindowViewModel() {
  if (m_activeApply) disconnect(m_activeApply.get(), nullptr, this, nullptr);
  if (const auto plan = m_applyPlan.lock()) disconnect(plan.get(), nullptr, this, nullptr);
  m_activeApply.reset();
  m_refresh.cancel();
  if (m_refreshScope == RefreshScope::WithStaging && m_staging) {
    disconnect(m_staging.get(), nullptr, this, nullptr);
    m_staging->setBusy(false);
  }
  if (m_power) disconnect(m_power.get(), nullptr, this, nullptr);
  m_power.reset();
  if (m_enhancedMode) disconnect(m_enhancedMode.get(), nullptr, this, nullptr);
  m_enhancedMode.reset();
}
MainWindowViewModel::InteractionState MainWindowViewModel::interactionState() const {
  InteractionState view;
  view.refreshEnabled = !refreshing() && !operationActive();
  view.configurationEnabled = configurationWritesAllowed();
  view.reviewEnabled = configurationReviewAllowed();
  view.powerEnabled = powerActionsAllowed();
  view.powerHint = directRestartRestriction();
  view.shutdownHint = view.powerHint.isEmpty() ? PresentationText::tr("Shut down safely, even when the UWF overlay is full.") : view.powerHint;
  view.restartHint = view.powerHint.isEmpty() ? PresentationText::tr("Restart safely, even when the UWF overlay is full.") : view.powerHint;
  view.exitEnabled = exitAllowed();
  view.accessKnown = m_state.hasCommittedState();
  view.elevated = view.accessKnown && m_state.snapshot().elevated;
  view.enhancedModeEnabled = hasEnhancedMode() && !m_refreshFailure && !operationActive() && (!view.accessKnown || view.elevated);
  view.volumePagesEnabled = !m_state.reconciliationRequired() && !refreshing() && !operationActive();
  view.configurationHint = configurationWriteRestriction();
  view.importHint = view.configurationHint.isEmpty()
                        ? PresentationText::tr("Import uwfmgr commands into the draft. Changes are written only after confirmation in Review and apply.")
                        : view.configurationHint;
  view.reviewHint = view.reviewEnabled ? PresentationText::tr("Review all pending changes and apply them in one batch.") : view.configurationHint;
  return view;
}
std::shared_ptr<FileStagingViewModel> MainWindowViewModel::fileStagingModel(const std::shared_ptr<VolumeConfigurationViewModel>& volume) const {
  if (!m_models || !m_staging || !volume || volume->driveLetter().isEmpty()) return {};
  app::FileStagingScope scope;
  for (const auto& page : volumePages()) {
    if (!page.hasStaging) continue;
    const auto drive = QString::fromStdString(page.volume.driveLetter);
    scope.managedDrives.append(drive);
    if (scope.fallbackDrive.isEmpty() || page.hostsRegistry) scope.fallbackDrive = drive;
  }
  auto model = m_models->fileStaging(volume->driveLetter(), *m_staging, &volume->fileConflicts(), scope);
  if (!model) return {};
  const auto disable = [target = model.get()] {
    auto availability = target->availability();
    availability.readOnly = true;
    availability.commit = {};
    target->setAvailability(availability);
  };
  // The staging editor borrows the draft and this volume's conflict policy.
  // Keep both alive for as long as this model can receive draft notifications.
  const auto update = [window = QPointer(this), volume, staging = m_staging, target = model.get(), disable] {
    static_cast<void>(staging);
    if (!window) {
      disable();
      return;
    }
    const auto& snapshot = window->state().snapshot();
    const auto buildCommitAvailability = [&] {
      FileStagingViewModel::CommitAvailability result;
      const auto makeVolumeCommit = [&](const VolumeConfigurationViewModel& targetVolume) {
        const auto volumeCommits = targetVolume.commitAvailability();
        const auto volumeId = core::volumeIdentity(targetVolume.volume().volumeName);
        return FileStagingViewModel::VolumeCommitState{
            .allowed = volumeCommits.files,
            .restriction = volumeCommits.files ? QString{} : volumeCommits.commitHint,
            .fileExclusions = volumeId.empty() ? std::vector<std::string>{} : currentSessionFileExclusions(snapshot.current, volumeId),
            .driveLetter = targetVolume.driveLetter()};
      };
      result.page = makeVolumeCommit(*volume);
      if (window->workspaceDiagnostic().has_value() || !window->hasCommittedState() || !snapshot.uwfAvailable) {
        result.globalRestriction = PresentationText::tr("UWF is currently unavailable");
      } else if (!window->maintenanceActionsAllowed()) {
        result.globalRestriction = window->maintenanceActionRestriction();
      } else if (!snapshot.current.filter.enabled) {
        result.globalRestriction =
            PresentationText::tr("The UWF filter is currently disabled; no overlay changes have been accumulated, so there is nothing to commit.");
      }
      result.unknownVolumeRestriction =
          !result.globalRestriction.isEmpty() ? result.globalRestriction
          : snapshot.current.volumeInventoryComplete
              ? PresentationText::tr("This volume is not currently protected by UWF; there are no file changes to commit.")
              : PresentationText::tr("The volume's current protection state could not be confirmed. Refresh before committing changes.");
      result.unresolvedTargetRestriction =
          !result.globalRestriction.isEmpty()
              ? result.globalRestriction
              : PresentationText::tr("The volume's current protection state could not be confirmed. Refresh before committing changes.");
      std::map<std::string, FileStagingViewModel::VolumeCommitState> volumes;
      if (const auto& configuration = window->m_configuration) {
        for (const auto& candidate : configuration->volumes()) {
          if (!candidate) continue;
          const auto id = core::volumeIdentity(candidate->volume().volumeName);
          if (id.empty()) continue;
          volumes.insert_or_assign(id, makeVolumeCommit(*candidate));
        }
      }
      result.volumes = std::move(volumes);
      return result;
    };
    target->setAvailability({.readOnly = !window->configurationWritesAllowed(),
                             .enhancedModeAvailable = window->enhancedModeStatus().serviceContractSatisfied(),
                             .editingRestriction = window->stagingEditingRestriction(),
                             .automaticCommit =
                                 [&] {
                                   app::AutomaticCommitSummary summary;
                                   summary.include(window->automaticCommitDisposition(core::sessionVolumeProtection(snapshot.current, volume->volume()),
                                                                                      core::sessionVolumeProtection(snapshot.next, volume->volume())));
                                   return summary;
                                 }(),
                             .automaticCommitVolumes =
                                 [&] {
                                   FileStagingViewModel::AutomaticCommitVolumes volumes;
                                   volumes.unregistered =
                                       window->automaticCommitDisposition(snapshot.current.volumeInventoryComplete ? std::optional{false} : std::nullopt,
                                                                          snapshot.next.volumeInventoryComplete ? std::optional{false} : std::nullopt);
                                   const auto recordIdentity = [&](const std::string& raw) {
                                     const auto id = core::volumeIdentity(raw);
                                     if (id.empty() || volumes.dispositions.contains(id)) return;
                                     volumes.dispositions.emplace(id, window->automaticCommitDisposition(core::sessionVolumeProtection(snapshot.current, id),
                                                                                                         core::sessionVolumeProtection(snapshot.next, id)));
                                   };
                                   for (const auto* session : {&snapshot.current, &snapshot.next}) {
                                     for (const auto& record : session->volumes) recordIdentity(record.volumeName);
                                     for (const auto& absentId : session->confirmedAbsentVolumes) recordIdentity(absentId);
                                   }
                                   return volumes;
                                 }(),
                             .additionsAllowed = volume->supportsFileOperations(),
                             .commit = buildCommitAvailability()});
  };
  connect(this, &MainWindowViewModel::stateCommitted, model.get(), update);
  connect(this, &MainWindowViewModel::interactionAvailabilityChanged, model.get(), update);
  connect(this, &MainWindowViewModel::enhancedModeStatusChanged, model.get(), update);
  connect(this, &MainWindowViewModel::enhancedModeAppearanceChanged, model.get(), update);
  connect(volume.get(), &VolumeConfigurationViewModel::stateChanged, model.get(), update);
  connect(this, &QObject::destroyed, model.get(), disable);
  update();
  return model;
}
std::shared_ptr<ApplyPlanViewModel> MainWindowViewModel::reviewConfiguration() {
  if (!m_models || !configurationReviewAllowed() || !m_configuration) return {};
  auto plan = app::reviewApplicationConfiguration(
      {.changes = m_configuration->pendingConfiguration(),
       .snapshot = m_state.snapshot(),
       .policy = m_state.overlayPolicy(),
       .staging = m_staging ? std::optional{m_staging->reviewSnapshot()} : std::nullopt,
       .maintenanceSnapshot = m_overlayMaintenance && m_overlayMaintenance->hasSnapshot() ? std::optional{m_overlayMaintenance->snapshot()} : std::nullopt,
       .physicalVolumes = m_state.volumes()});
  auto model = m_models->applyPlan(std::move(plan), m_staging);
  trackApplyPlan(model);
  return model;
}
void MainWindowViewModel::requestReview() {
  if (!m_models || !configurationReviewAllowed() || !m_configuration) return;
  if (m_staging && !m_staging->hasObservedBaseline()) {
    m_reviewRequested = true;
    refreshImpl(ReadPurpose::Review);
  } else {
    publishReview();
  }
}
void MainWindowViewModel::publishReview() {
  try {
    if (auto plan = reviewConfiguration()) emit reviewPrepared(std::move(plan));
  } catch (const std::exception& error) {
    emit reviewFailed(QString::fromUtf8(error.what()));
  } catch (...) {
    emit reviewFailed(PresentationText::tr("Unavailable"));
  }
}
std::shared_ptr<EnhancedModeViewModel> MainWindowViewModel::enhancedModeModel() const {
  if (!m_models || !hasEnhancedMode() || operationActive()) return {};
  auto model = m_models->enhancedMode(m_enhancedMode->sharedActions());
  model->setWriteRestriction(registryWriteRestriction());
  updateAutomaticCommitSummary(*model);
  const auto update = [self = QPointer(this), target = QPointer(model.get())] {
    if (!self || !target) return;
    target->setWriteRestriction(self->registryWriteRestriction());
    if (self && target) self->updateAutomaticCommitSummary(*target);
  };
  connect(this, &MainWindowViewModel::interactionAvailabilityChanged, model.get(), update);
  connect(this, &MainWindowViewModel::pendingChanged, model.get(), update);
  return model;
}
std::shared_ptr<OverlayFilesViewModel> MainWindowViewModel::overlayFilesModel(const core::VolumeInfo& volume) const {
  if (!m_models) return {};
  auto model = m_models->overlayFiles(QString::fromStdString(volume.driveLetter), QString::fromStdString(volume.volumeName));
  const auto update = [this, target = model.get(), identity = app::VolumeConfigurationEditor::volumeIdentity(volume),
                       volumeId = core::normalizeVolumeId(volume.volumeName)] {
    const auto current = m_configuration->volume(identity);
    if (current && current->driveLetter() == target->driveLetter()) {
      const auto availability = current->commitAvailability();
      target->setCommitAvailability(availability.files, availability.commitHint);
    } else {
      target->setCommitAvailability(false);
    }
    target->setFileExclusions(currentSessionFileExclusions(m_state.snapshot().current, volumeId));
  };
  connect(this, &MainWindowViewModel::stateCommitted, model.get(), update);
  connect(this, &MainWindowViewModel::interactionAvailabilityChanged, model.get(), update);
  connect(this, &QObject::destroyed, model.get(), [target = model.get()] {
    target->setCommitAvailability(false);
    target->setFileExclusions({});
  });
  update();
  return model;
}
void MainWindowViewModel::updateAutomaticCommitSummary(EnhancedModeViewModel& model) const {
  if (!m_state.hasCommittedState() || m_refreshFailure || m_state.reconciliationRequired() || !m_state.snapshot().uwfAvailable ||
      (m_staging && !m_staging->storageAvailable())) {
    model.setAutomaticCommitSummary({app::AutomaticCommitDisposition::Unavailable});
    return;
  }
  const auto& snapshot = m_state.snapshot();
  app::AutomaticCommitSummary summary;
  const auto inspectVolume = [&](const std::optional<bool> currentProtected, const std::optional<bool> nextProtected) {
    summary.include(automaticCommitDisposition(currentProtected, nextProtected));
  };
  // The saved baseline drives shutdown, independently of unapplied list edits.
  // Its bindings were resolved when the list was observed; this projection does no I/O.
  const auto entries = m_staging ? m_staging->baseline() : QList<app::FileStagingEntry>{};
  if (!entries.isEmpty()) {
    for (const auto& entry : entries) {
      if (!entry.fileTarget) {
        summary.include(app::AutomaticCommitDisposition::Unavailable);
        continue;
      }
      inspectVolume(core::sessionVolumeProtection(snapshot.current, entry.fileTarget->volumeId, m_state.volumes()),
                    core::sessionVolumeProtection(snapshot.next, entry.fileTarget->volumeId, m_state.volumes()));
    }
  } else if (!snapshot.current.volumes.empty()) {
    // With no saved targets, describe the current protected volumes to keep the
    // feature's status meaningful before the user adds a staging entry.
    for (const auto& current : snapshot.current.volumes) inspectVolume(current.isProtected, core::sessionVolumeProtection(snapshot.next, current.volumeName));
  } else {
    inspectVolume(snapshot.current.volumeInventoryComplete ? std::optional{false} : std::nullopt,
                  snapshot.next.volumeInventoryComplete ? std::optional{false} : std::nullopt);
  }
  model.setAutomaticCommitSummary(summary);
}
app::AutomaticCommitDisposition MainWindowViewModel::automaticCommitDisposition(const std::optional<bool> currentProtected,
                                                                                const std::optional<bool> nextProtected) const {
  if (!m_state.hasCommittedState() || m_refreshFailure || m_state.reconciliationRequired() || !m_state.snapshot().uwfAvailable)
    return app::AutomaticCommitDisposition::Unavailable;
  return app::automaticFileCommitDisposition({m_state.overlayPolicy(), core::configurationModeState(m_state.snapshot()).runtime}, currentProtected,
                                             nextProtected);
}
std::shared_ptr<ImportViewModel> MainWindowViewModel::importModel() {
  if (!m_models || !m_configuration || !configurationWritesAllowed()) return {};
  const auto models = m_models;
  const QPointer self(this);
  auto model = models->importCommands();
  if (!self || !model) return {};
  auto* importer = model.get();
  importer->setImportSource([self] { return self && self->m_configuration ? self->m_configuration->prepareImport() : app::ImportOperation{}; });
  const auto updateReview = [self, importer] { importer->setReviewAllowed(self && self->configurationReviewAllowed() && self->pendingChangeCount() > 0); };
  connect(this, &MainWindowViewModel::pendingChanged, importer, updateReview);
  connect(this, &MainWindowViewModel::interactionAvailabilityChanged, importer, updateReview);
  updateReview();
  if (!self) return {};
  if (const auto maintenance = m_overlayMaintenance) {
    const auto update = [self, importer] {
      importer->setPreparing(!self || self->m_overlayMaintenance->busy() || self->refreshing() || self->m_rebasePending);
    };
    connect(maintenance.get(), &OverlayMaintenanceViewModel::busyChanged, importer, update);
    connect(this, &MainWindowViewModel::interactionAvailabilityChanged, importer, update);
    update();
    if (!self) return {};
    maintenance->refresh();
  }
  if (!self) return {};
  return model;
}
std::shared_ptr<UserConfigExportViewModel> MainWindowViewModel::userConfigExportModel() const {
  if (!m_models) return {};
  auto exporter = m_models->userConfigExport();
  if (!exporter) return {};
  exporter->setLocationProtectionResolver([self = QPointer(this)](const QString& path, const std::optional<QString>& finalVolumePath) {
    return self ? self->fileProtectionStatus(path, finalVolumePath) : FileLocationProtection::NotProtected;
  });
  return exporter;
}
std::optional<app::UwfCapability> MainWindowViewModel::observedUwfCapability() const {
  if (m_state.hasCommittedState()) return m_state.snapshot().uwfAvailable ? app::UwfCapability::Available : app::UwfCapability::Unavailable;
  return m_stateSource.observedUwfCapability();
}
app::DiagnosticReportContext MainWindowViewModel::diagnosticContext(const bool compatibilityMode) const {
  return app::DiagnosticReportService::capture({.capability = observedUwfCapability(),
                                                .snapshot = m_state.hasCommittedState() ? &m_state.snapshot() : nullptr,
                                                .enhancedMode = hasEnhancedMode() ? &m_enhancedMode->status() : nullptr,
                                                .compatibilityMode = compatibilityMode,
                                                .liveUsage = m_overlay ? &m_overlay->usage() : nullptr,
                                                .refreshFailure = m_refreshFailure ? std::optional{QString::fromStdString(*m_refreshFailure)} : std::nullopt});
}
void MainWindowViewModel::safeShutdown() {
  if (m_power && powerActionsAllowed()) m_power->safeShutdown();
}
void MainWindowViewModel::safeRestart() {
  if (m_power && powerActionsAllowed()) m_power->safeRestart();
}
void MainWindowViewModel::directRestart() {
  if (m_power && directRestartAllowed()) m_power->directRestart();
}
std::optional<bool> MainWindowViewModel::servicingMode(const bool current) const {
  if (!uwfAvailable() || m_refreshFailure) return {};
  const auto& snapshot = m_state.snapshot();
  return (current ? snapshot.current : snapshot.next).servicingEnabled;
}

bool MainWindowViewModel::servicingChangeAllowed(const bool enabled, const bool restart) const {
  const auto next = servicingMode(false);
  return m_setServicingMode && maintenanceActionsAllowed() && next && *next != enabled && (!restart || (enabled && m_power && pendingChangeCount() == 0));
}

void MainWindowViewModel::changeServicingMode(const bool enabled, const bool restart) {
  if (!servicingChangeAllowed(enabled, restart)) return;
  m_changingServicing = true;
  const QPointer guard(this);
  publishInteractionAvailability();
  if (!guard) return;
  m_servicingTask.start(
      [write = m_setServicingMode, enabled](std::stop_token stop) {
        write(enabled, stop);
        return std::monostate{};
      },
      [this, enabled, restart](AsyncResult<std::monostate> result) {
        QString failure;
        if (const auto* error = std::get_if<std::exception_ptr>(&result)) {
          try {
            std::rethrow_exception(*error);
          } catch (const std::exception& exception) {
            failure = QString::fromUtf8(exception.what());
          } catch (...) {
            failure = PresentationText::tr("Unavailable");
          }
          UWF_LOG_E("servicing") << "transition failed: enable=" << enabled << " error=" << failure.toStdString();
        } else {
          UWF_LOG_I("servicing") << "next-session transition confirmed: enable=" << enabled;
        }
        const bool restartRequested = restart && std::holds_alternative<std::monostate>(result);
        const QPointer guard(this);
        m_changingServicing = false;
        // Reconcile even after errors because the provider may have changed state.
        m_state.requireReconciliation();
        refresh();
        if (guard) emit servicingModeFinished(failure, restartRequested);
      });
}

std::size_t MainWindowViewModel::pendingChangeCount() const {
  if (!m_configuration || !m_state.hasCommittedState()) return 0;
  return app::pendingConfigurationCount(m_configuration->pendingConfiguration(), m_state.snapshot(), m_staging ? m_staging->editSnapshot() : std::nullopt,
                                        &m_state.overlayPolicy());
}
void MainWindowViewModel::publishPendingChanged() {
  if (!m_resettingDrafts) {
    if (m_overlayMaintenance)
      m_overlayMaintenance->setInteractionContext(m_state.hasCommittedState() && m_state.snapshot().elevated,
                                                  refreshing() || operationActive() || m_state.reconciliationRequired());
    emit pendingChanged();
  }
}
void MainWindowViewModel::refreshStagingConstraints() {
  {
    const QScopedValueRollback resetting(m_resettingDrafts, true);
    if (m_configuration) {
      if (m_staging && m_staging->hasObservedBaseline()) {
        try {
          m_configuration->setStagedEntries(m_staging->observedEntries());
        } catch (const std::exception& error) {
          UWF_LOG_W("staging") << "file staging constraints unavailable: " << error.what();
        }
      }
      m_configuration->refreshStagingConstraints();
    }
  }
  publishPendingChanged();
}
std::vector<MainWindowViewModel::VolumePage> MainWindowViewModel::volumePages() const {
  const QString& systemDrive = m_systemDrive;
  auto volumes = m_state.volumes();
  const auto identity = [](const auto& volume) { return app::VolumeConfigurationEditor::volumeIdentity(volume); };
  const auto& snapshot = m_state.snapshot();
  const auto hiddenProtected = [&](const core::VolumeInfo& volume) {
    const auto matches = [&](const auto& session) {
      return std::ranges::any_of(session.volumes, [&](const auto& record) {
        return record.isProtected && !record.volumeName.empty() && QString::fromStdString(core::volumeIdentity(record.volumeName)) == identity(volume);
      });
    };
    return matches(snapshot.current) || matches(snapshot.next);
  };
  std::erase_if(volumes, [&](const auto& volume) { return volume.driveLetter.empty() && !hiddenProtected(volume); });
  // Logical disk inventory omits hidden partitions. UWF's Current and Next
  // memberships independently keep their protected identities discoverable.
  for (const auto* session : {&snapshot.current, &snapshot.next})
    for (const auto& record : session->volumes) {
      if (!core::volumeMountDriveLetter(record).empty() || !record.isProtected || record.volumeName.empty()) continue;
      core::VolumeInfo hidden{.driveLetter = {}, .volumeName = record.volumeName, .fileSystem = {}, .label = {}};
      if (std::ranges::none_of(volumes, [&](const auto& volume) { return identity(volume) == identity(hidden); })) volumes.push_back(std::move(hidden));
    }
  std::stable_sort(volumes.begin(), volumes.end(), [&](const auto& left, const auto& right) {
    if (left.driveLetter.empty() != right.driveLetter.empty()) return !left.driveLetter.empty();
    return left.driveLetter.empty() && identity(left) < identity(right);
  });
  std::optional<std::size_t> registryHost;
  for (std::size_t i = 0; i < volumes.size(); ++i)
    if (!systemDrive.isEmpty() && QString::fromStdString(volumes[i].driveLetter).compare(systemDrive, Qt::CaseInsensitive) == 0) {
      registryHost = i;
      break;
    }
  std::vector<VolumePage> result;
  result.reserve(volumes.size());
  for (std::size_t i = 0; i < volumes.size(); ++i) {
    const auto& volume = volumes[i];
    VolumePage page;
    page.volume = volume;
    page.identity = identity(volume);
    page.hostsRegistry = registryHost && i == *registryHost;
    page.hasStaging = !volume.driveLetter.empty() && observedUwfCapability() == app::UwfCapability::Available &&
                      (core::supportsFileOverlayOperations(volume.support) || page.hostsRegistry);
    const auto letter = QString::fromStdString(volume.driveLetter);
    if (m_configuration) page.model = m_configuration->volume(page.identity);
    page.system = !letter.isEmpty() && !systemDrive.isEmpty() && letter.compare(systemDrive, Qt::CaseInsensitive) == 0;
    const bool registered = core::findVolumeConfiguration(snapshot.next, volume) != nullptr;
    const auto registrationNotice = registered ? QString{} : volumeRegistrationText(volume);
    const bool protectable = core::supportsVolumeProtection(volume.support) && registrationNotice.isEmpty();
    page.icon = !protectable  ? QStringLiteral(":/icons/disk_off.svg")
                : page.system ? QStringLiteral(":/icons/disk_system.svg")
                              : QStringLiteral(":/icons/disk.svg");
    page.title = letter;
    if (letter.isEmpty()) {
      page.title = PresentationText::tr("Partition");
      page.tooltip = page.title + u'\n' + QString::fromStdString(volume.volumeName);
      result.push_back(std::move(page));
      continue;
    }
    const auto extra = page.hostsRegistry ? PresentationText::tr(" (Also manages global registry exclusions.)") : QString{};
    page.tooltip = !registrationNotice.isEmpty() ? registrationNotice + extra
                   : protectable && volume.support != core::VolumeSupport::FileSystemLimited
                       ? PresentationText::tr("Switch to protection settings, file exclusions, and file staging for volume %1.%2").arg(letter, extra)
                       : volumeSupportText(volume.support, volume.fileSystem) + extra;
    result.push_back(std::move(page));
  }
  return result;
}
void MainWindowViewModel::resetConfiguration(const app::ConfigurationEditSession::SnapshotMode mode) {
  if (!m_configuration || !m_state.hasCommittedState()) return;
  const auto configuration = m_configuration;
  const auto snapshot = m_state.snapshot();
  const auto policy = m_state.overlayPolicy();
  const QPointer guard(this);
  if (mode != app::ConfigurationEditSession::SnapshotMode::Rebase) {
    const auto pages = volumePages();
    configuration->clearVolumes();
    if (!guard) return;
    for (const auto& page : pages) {
      configuration->addVolume(page.volume, page.hostsRegistry, m_overlayMaintenance);
      if (!guard) return;
    }
  }
  configuration->resetSnapshot(snapshot, policy, mode, {.project = !m_overlay, .sampled = m_state.overlayUsageSampled(), .error = m_state.overlayUsageError()});
  if (guard) {
    refreshStagingConstraints();
    if (guard) configuration->setEditingAllowed(configurationWritesAllowed());
  }
}
bool MainWindowViewModel::discardPendingChanges() {
  if (operationActive()) return false;
  {
    const QScopedValueRollback resetting(m_resettingDrafts, true);
    // Discard restores the last observed baseline; only a refresh observes storage.
    // An unknown baseline must be reconciled before either draft is discarded.
    if (m_staging && (m_staging->changes() || m_staging->reconciliationRequired())) m_staging->discardChanges();
    if (m_configuration && m_state.hasCommittedState()) {
      m_configuration->discardChanges(m_state.snapshot(), m_state.overlayPolicy());
      m_configuration->setEditingAllowed(configurationWritesAllowed());
    }
  }
  publishPendingChanged();
  return true;
}
bool MainWindowViewModel::configurationWritesAllowed() const {
  return runtimeRestriction(false) == app::RuntimeWriteRestriction::None && !operationActive() && !refreshing() && m_state.configurationWritesAllowed();
}
bool MainWindowViewModel::configurationReviewAllowed() const {
  const bool ready = !operationActive() && !refreshing() && m_state.hasCommittedState() && m_state.snapshot().uwfAvailable && m_state.snapshot().elevated &&
                     !m_state.reconciliationRequired();
  if (!ready) return false;
  if (configurationWritesAllowed()) return true;
  if (!m_overlayMaintenance || !m_configuration || (m_staging && m_staging->changes())) return false;
  return m_configuration->pendingConfiguration().onlyDisablesHorm() && (m_overlayMaintenance->hormActive() || m_state.hormEnabled() == true);
}
app::RuntimeWriteRestriction MainWindowViewModel::runtimeRestriction(const bool includeApplicationHorm) const {
  if (m_overlayMaintenance) {
    if (m_overlayMaintenance->hormActive()) return app::RuntimeWriteRestriction::HormActive;
    if (m_overlayMaintenance->hasSnapshot() && !m_overlayMaintenance->snapshot().runtime.hormEnabled.has_value())
      return app::RuntimeWriteRestriction::HormUnknown;
  }
  // Window-wide maintenance admission leaves application HORM to each target;
  // configuration and automatic saving also honor the application observation.
  if (includeApplicationHorm && !core::hormAllowsChanges(m_state.hormEnabled())) return app::RuntimeWriteRestriction::HormActive;
  return app::RuntimeWriteRestriction::None;
}
QString MainWindowViewModel::configurationWriteRestriction() const { return configurationWritesAllowed() ? QString{} : writeRestriction(true); }
FileLocationProtection MainWindowViewModel::fileProtectionStatus(const QString& path, const std::optional<QString>& finalVolumePath) const {
  if (!m_state.hasCommittedState()) return FileLocationProtection::NotProtected;
  return app::fileLocationProtection(m_state.snapshot(), m_state.overlayPolicy(), m_state.volumes(), path, finalVolumePath);
}
bool MainWindowViewModel::isFilePathProtected(const QString& path, const std::optional<QString>& finalVolumePath) const {
  return fileProtectionStatus(path, finalVolumePath) != FileLocationProtection::NotProtected;
}
QString MainWindowViewModel::runtimeModesText(const bool compatibilityMode) const {
  if (!m_state.hasCommittedState() || !m_state.snapshot().uwfAvailable) return {};
  QStringList modes;
  const auto& snapshot = m_state.snapshot();
  if (snapshot.current.filter.enabled) {
    const auto& policy = m_state.overlayPolicy();
    const auto runtime = policy.currentCommitState(core::configurationModeState(snapshot).runtime);
    if (runtime.hormEnabled == true)
      modes.append(QStringLiteral("HORM"));
    else if (core::effectiveReadOnlyMedia(runtime) == true)
      modes.append(PresentationText::tr("Read-only ROM"));
    if (const auto* current = policy.current.flags.valuePtr()) {
      if (current->passthrough()) modes.append(PresentationText::tr("Freespace Passthrough"));
      if (current->persistent() && snapshot.current.overlay.type == core::OverlayType::Disk) modes.append(PresentationText::tr("Persistent Overlay"));
    }
  }
  if (compatibilityMode) modes.append(PresentationText::tr("Compatibility mode"));
  return modes.join(QStringLiteral(" · "));
}
bool MainWindowViewModel::maintenanceActionsAllowed() const {
  return !operationActive() && !refreshing() && m_state.hasCommittedState() && m_state.snapshot().uwfAvailable && m_state.snapshot().elevated &&
         !m_state.reconciliationRequired();
}
QString MainWindowViewModel::maintenanceActionRestriction() const { return maintenanceActionsAllowed() ? QString{} : writeRestriction(false); }
QString MainWindowViewModel::writeRestriction(const bool configuration) const {
  if (m_refreshFailure) return QString::fromStdString(*m_refreshFailure);
  const auto runtime = runtimeRestriction(configuration);
  if (runtime != app::RuntimeWriteRestriction::None) return runtimeWriteRestrictionText(runtime);
  if (operationActive() || refreshing()) return PresentationText::tr("Please wait for the operation to finish.");
  if (m_state.reconciliationRequired()) return PresentationText::tr("Some changes may already have been written. Refresh the system state before retrying.");
  if (!m_state.hasCommittedState() || !m_state.snapshot().uwfAvailable) return PresentationText::tr("UWF is currently unavailable");
  if (!m_state.snapshot().elevated) return PresentationText::tr("Administrator privileges are required; the overlay configuration is read-only.");
  return {};
}

bool MainWindowViewModel::directRestartAllowed() const {
  return m_state.hasCommittedState() && !m_refreshFailure && !operationActive() && m_state.snapshot().elevated && m_state.snapshot().uwfAvailable;
}
bool MainWindowViewModel::powerActionsAllowed() const { return directRestartAllowed(); }
QString MainWindowViewModel::directRestartRestriction() const {
  if (directRestartAllowed()) return {};
  if (m_refreshFailure) return QString::fromStdString(*m_refreshFailure);
  if (operationActive()) return PresentationText::tr("Please wait for the operation to finish.");
  if (!m_state.hasCommittedState() || !m_state.snapshot().uwfAvailable) return PresentationText::tr("UWF is currently unavailable");
  return PresentationText::tr("Administrator privileges are required.");
}
bool MainWindowViewModel::exitAllowed() const { return !operationActive(); }
app::RuntimeWriteRestriction MainWindowViewModel::registryWriteRestriction() const {
  if (m_refreshFailure) return app::RuntimeWriteRestriction::StateUnavailable;
  if (m_state.hasCommittedState() && !m_state.snapshot().uwfAvailable) return app::RuntimeWriteRestriction::None;
  const auto runtime = runtimeRestriction(true);
  if (runtime != app::RuntimeWriteRestriction::None) return runtime;
  if (!m_state.hasCommittedState()) return app::RuntimeWriteRestriction::None;
  switch (core::registryWriteDisposition(m_state.overlayPolicy().configurationModeState(m_state.snapshot()))) {
    case core::RegistryWriteDisposition::Direct:
    case core::RegistryWriteDisposition::RequiresCommit:
      return app::RuntimeWriteRestriction::None;
    case core::RegistryWriteDisposition::HormActive:
      return app::RuntimeWriteRestriction::HormActive;
    case core::RegistryWriteDisposition::ReadOnlyMediaActive:
      return app::RuntimeWriteRestriction::ReadOnlyMediaActive;
    case core::RegistryWriteDisposition::Unknown:
      return app::RuntimeWriteRestriction::StateUnavailable;
  }
  return app::RuntimeWriteRestriction::StateUnavailable;
}
app::RuntimeWriteRestriction MainWindowViewModel::stagingEditingRestriction() const {
  const auto base = registryWriteRestriction();
  if (base != app::RuntimeWriteRestriction::None || !m_state.hasCommittedState() || !m_state.snapshot().uwfAvailable) return base;
  return app::hasStagingRegistryExclusionConflict(m_state.snapshot(), m_state.overlayPolicy()) ? app::RuntimeWriteRestriction::StagingExclusionConflict
                                                                                               : app::RuntimeWriteRestriction::None;
}
bool MainWindowViewModel::syncInteractionState() {
  const QPointer guard(this);
  if (m_power) m_power->setSuspended(operationActive());
  if (m_overlayMaintenance)
    m_overlayMaintenance->setInteractionContext(m_state.hasCommittedState() && m_state.snapshot().elevated,
                                                refreshing() || operationActive() || m_state.reconciliationRequired());
  if (!guard) return false;
  if (m_configuration) {
    m_configuration->setEditingAllowed(configurationWritesAllowed());
    if (!guard) return false;
    m_configuration->setCommitContext({maintenanceActionsAllowed(), maintenanceActionRestriction(), workspaceDiagnostic()});
    if (!guard) return false;
  }
  if (const auto plan = m_activeApply ? m_activeApply : m_applyPlan.lock()) {
    const auto directRestriction = directRestartRestriction();
    plan->setInteractionAvailability({.apply = configurationWritesAllowed() || (plan->onlyDisablesHorm() && configurationReviewAllowed()),
                                      .safeRestart = powerActionsAllowed(),
                                      .directRestart = directRestartAllowed(),
                                      .safeRestartRestriction = directRestriction,
                                      .directRestartRestriction = directRestriction});
  }
  return static_cast<bool>(guard);
}
void MainWindowViewModel::publishInteractionAvailability() {
  if (m_rebasePending && !refreshing() && !operationActive()) {
    m_rebasePending = false;
    refreshImpl(ReadPurpose::Rebase);
    return;
  }
  if (syncInteractionState()) emit interactionAvailabilityChanged();
}
void MainWindowViewModel::setExternalOperationActive(const bool active) {
  if (m_externalOperationActive == active) return;
  m_externalOperationActive = active;
  publishInteractionAvailability();
}
void MainWindowViewModel::setManualCommitActive(const bool active) {
  if (m_manualCommitActive == active) return;
  m_manualCommitActive = active;
  publishInteractionAvailability();
}
void MainWindowViewModel::trackApplyPlan(std::shared_ptr<ApplyPlanViewModel> plan) {
  if (operationActive()) return;
  if (const auto previous = m_applyPlan.lock()) disconnect(previous.get(), nullptr, this, nullptr);
  m_applyPlan = plan;
  m_activeApply = plan && plan->applying() ? plan : nullptr;
  if (!plan) {
    publishInteractionAvailability();
    return;
  }
  const std::weak_ptr<ApplyPlanViewModel> trackedWeak = plan;
  connect(plan.get(), &ApplyPlanViewModel::applyingChanged, this, [this, trackedWeak] {
    const QPointer guard(this);
    const auto tracked = trackedWeak.lock();
    if (!tracked) return;
    if (tracked->applying()) {
      m_activeApply = tracked;
    } else {
      m_activeApply.reset();
      if (m_configuration) m_configuration->reconcileApplied(tracked->configurationChanges(), tracked->result());
      if (!guard) return;
      if (tracked->result().reconciliationRequired()) QTimer::singleShot(0, this, &MainWindowViewModel::refreshPublishedState);
    }
    publishInteractionAvailability();
    if (guard) emit configurationApplyingChanged(applyingConfiguration());
  });
  connect(plan.get(), &ApplyPlanViewModel::reconciliationRequired, this, [this] { requireReconciliation(); });
  publishInteractionAvailability();
}
void MainWindowViewModel::requireReconciliation() {
  m_state.requireReconciliation();
  publishInteractionAvailability();
}
std::optional<QString> MainWindowViewModel::workspaceDiagnostic() const {
  // The latest read failure takes precedence over the retained snapshot's capability diagnostic.
  if (m_refreshFailure) return m_refreshFailure->empty() ? PresentationText::tr("UWF namespace is not available") : QString::fromStdString(*m_refreshFailure);
  if (m_state.hasCommittedState() && !m_state.snapshot().uwfAvailable) {
    const auto& reason = m_state.snapshot().unavailableReason;
    return reason.empty() ? PresentationText::tr("UWF namespace is not available") : QString::fromStdString(reason);
  }
  return std::nullopt;
}
void MainWindowViewModel::refresh() { refreshImpl(ReadPurpose::Refresh); }
void MainWindowViewModel::refreshDiscardingChanges() { refreshImpl(ReadPurpose::Discard); }
void MainWindowViewModel::refreshPublishedState() { refreshImpl(ReadPurpose::Reconcile); }
void MainWindowViewModel::refreshImpl(const ReadPurpose purpose) {
  if ((refreshing() && m_resettingDrafts) || applyingConfiguration() || m_changingServicing || m_externalOperationActive || m_manualCommitActive ||
      (m_enhancedMode && m_enhancedMode->operationInProgress()) || (m_staging && m_staging->busy() && m_refreshScope != RefreshScope::WithStaging))
    return;
  if (purpose != ReadPurpose::Review && purpose != ReadPurpose::Rebase) m_reviewRequested = false;
  m_refresh.cancel();
  UWF_LOG_D("ui") << "state refresh started";
  const auto t0 = std::chrono::steady_clock::now();
  const QPointer guard(this);
  const auto staging = m_staging;
  const auto stagingRevision = staging ? staging->revision() : 0;
  bool discardStaging = false;
  app::FileStagingDraft::ReadOperation stagingRead;
  if (staging && purpose != ReadPurpose::Rebase) {
    const bool changed = staging->changes().has_value();
    // Only actual staging intent or an unknown write baseline makes discarding
    // depend on this read. Optional staging failures do not invalidate system facts.
    discardStaging = purpose == ReadPurpose::Discard && (changed || staging->reconciliationRequired());
    const bool needsReconcileRead = purpose != ReadPurpose::Reconcile || !staging->hasObservedBaseline() || staging->reconciliationRequired();
    if (needsReconcileRead &&
        (purpose == ReadPurpose::Discard || purpose == ReadPurpose::Review || staging->reconciliationRequired() || !staging->storageAvailable() || !changed))
      stagingRead = staging->prepareRead({}, purpose == ReadPurpose::Review || (!discardStaging && (staging->reconciliationRequired() || changed)));
  }
  const bool liveRead = purpose == ReadPurpose::Refresh || purpose == ReadPurpose::Discard;
  app::ApplicationStateSource::ReadOperation read;
  try {
    if (purpose != ReadPurpose::Review) {
      read = liveRead ? m_stateSource.readOperation() : m_stateSource.publishedOperation();
    }
  } catch (...) {
    const auto failure = std::current_exception();
    read = [failure](std::stop_token) -> app::ApplicationState { std::rethrow_exception(failure); };
  }
  if (!guard) return;
  struct RefreshResult {
    std::optional<app::ApplicationState> state;
    std::exception_ptr stateFailure;
    std::optional<app::FileStagingDraft::ReadResult> staging;
    std::exception_ptr stagingFailure;
  };
  const bool readingStaging = static_cast<bool>(stagingRead);
  const bool alreadyRefreshing = refreshing();
  m_refreshScope = readingStaging ? RefreshScope::WithStaging : RefreshScope::StateOnly;
  m_refresh.start(
      [read = std::move(read), stagingRead = std::move(stagingRead)](const std::stop_token stop) {
        RefreshResult result;
        if (read) {
          try {
            result.state = read(stop);
          } catch (...) {
            result.stateFailure = std::current_exception();
          }
        }
        if (stagingRead) {
          try {
            result.staging = stagingRead(stop);
          } catch (...) {
            result.stagingFailure = std::current_exception();
          }
        }
        return result;
      },
      [this, t0, staging, stagingRevision, purpose, liveRead, discardStaging](AsyncResult<RefreshResult> completed) {
        RefreshResult result;
        if (auto* value = std::get_if<RefreshResult>(&completed))
          result = std::move(*value);
        else
          result.stateFailure = std::get<std::exception_ptr>(completed);
        std::optional<std::string> failure;
        if (result.stateFailure) {
          try {
            std::rethrow_exception(result.stateFailure);
          } catch (const std::exception& error) {
            failure = error.what();
          } catch (...) {
            failure = "unknown application state read failure";
          }
          UWF_LOG_W("ui") << "state refresh failed: committedState=retained error=" << *failure;
        }
        // Interaction changes and retries retain read failures until a replacement snapshot commits.
        if (failure) {
          m_refreshFailure = failure;
          m_state.requireReconciliation();
        }
        const QPointer guard(this);
        m_resettingDrafts = true;
        const auto releaseRefresh = [guard, staging] {
          if (!guard) return;
          guard->m_resettingDrafts = false;
          if (std::exchange(guard->m_refreshScope, RefreshScope::Idle) == RefreshScope::WithStaging && staging->busy())
            staging->setBusy(false);
          else
            guard->publishInteractionAvailability();
        };
        auto finish = qScopeGuard(releaseRefresh);
        std::optional<QString> stagingFailure;
        if (result.stagingFailure) {
          try {
            std::rethrow_exception(result.stagingFailure);
          } catch (const std::exception& error) {
            stagingFailure = QString::fromUtf8(error.what());
          } catch (...) {
            stagingFailure = PresentationText::tr("Unavailable");
          }
        } else if (result.staging && staging->revision() != stagingRevision) {
          stagingFailure = PresentationText::tr("The file staging draft changed after this plan was opened. Review a new plan.");
        }
        const bool commitState = purpose != ReadPurpose::Review && !failure && (!discardStaging || !stagingFailure);
        const char* const refreshSource = !liveRead ? "published" : (result.state && result.state->servedFromStartupCache ? "startup-cache" : "live");
        if (commitState) {
          if (purpose == ReadPurpose::Rebase) {
            m_state.adoptPublishedConfiguration(std::move(*result.state));
          } else {
            m_state.commit(std::move(*result.state));
            m_refreshFailure.reset();
          }
        }
        if (result.stagingFailure)
          staging->acceptReadFailure(stagingRevision, *stagingFailure);
        else if (result.staging && !stagingFailure && (!discardStaging || !failure))
          staging->acceptRead(stagingRevision, std::move(*result.staging));
        if (!guard) return;
        if (commitState) {
          if (staging && staging->reconciliationRequired()) m_state.requireReconciliation();
          if (m_overlayMaintenance && purpose != ReadPurpose::Rebase) m_overlayMaintenance->adoptPublishedState();
          if (!guard) return;
          using Mode = app::ConfigurationEditSession::SnapshotMode;
          resetConfiguration(purpose == ReadPurpose::Rebase ? Mode::Rebase : purpose == ReadPurpose::Discard ? Mode::Discard : Mode::Refresh);
        } else if (failure && m_configuration && !m_state.hasCommittedState()) {
          m_configuration->global()->setAvailable(false);
        }
        if (!guard) return;
        finish.dismiss();
        const auto completedScope = std::exchange(m_refreshScope, RefreshScope::Idle);
        // Clear staging busyness before emitting stateCommitted so newly created
        // FileStagingWidgets observe an idle draft, while keeping m_resettingDrafts
        // active so interactionAvailabilityChanged still emits after stateCommitted.
        if (completedScope == RefreshScope::WithStaging && staging && staging->busy()) staging->setBusy(false);
        if (!guard) return;
        m_resettingDrafts = false;
        if (commitState) {
          const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
          UWF_LOG_I("ui") << "state refresh completed: source=" << refreshSource << " disks=" << m_state.volumes().size()
                          << " uwfAvailable=" << m_state.snapshot().uwfAvailable << " currentVolumes=" << m_state.snapshot().current.volumes.size()
                          << " nextVolumes=" << m_state.snapshot().next.volumes.size() << " elapsedMs=" << elapsedMs;
          // Synchronize child interaction state before publishing stateCommitted so observers
          // never see torn commit/editing context on newly built pages, while keeping
          // interactionAvailabilityChanged ordered after stateCommitted.
          if (!syncInteractionState()) return;
          emit stateCommitted(purpose != ReadPurpose::Rebase);
          if (!guard) return;
        }
        publishInteractionAvailability();
        if (!guard) return;
        publishPendingChanged();
        if (!guard) return;
        if (m_reviewRequested) {
          if (stagingFailure || failure) {
            m_reviewRequested = false;
            emit reviewFailed(stagingFailure ? *stagingFailure : QString::fromStdString(*failure));
          } else if (!refreshing() && !m_rebasePending) {
            m_reviewRequested = false;
            publishReview();
          }
          if (!guard) return;
        }
        if (purpose == ReadPurpose::Review) return;
        if (discardStaging && stagingFailure) {
          emit refreshFailed(stagingFailure->toStdString());
          return;
        }
        if (failure) {
          emit refreshFailed(*failure);
          return;
        }
      });
  if (staging && staging->busy() != readingStaging)
    staging->setBusy(readingStaging);
  else if (!alreadyRefreshing)
    publishInteractionAvailability();
}
void MainWindowViewModel::retranslate() {
  const QPointer guard(this);
  if (m_configuration) m_configuration->retranslate();
  if (guard) publishInteractionAvailability();
}
void MainWindowViewModel::refreshEnhancedModeStatus() {
  if (m_enhancedMode) m_enhancedMode->refresh();
}
}  // namespace uwf::presentation

#include "moc_MainWindowViewModel.cpp"
