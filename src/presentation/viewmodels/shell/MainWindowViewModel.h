// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QObject>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>

#include "application/diagnostics/contracts/DiagnosticReportTypes.h"
#include "application/enhanced/EnhancedModeSession.h"
#include "application/power/PowerCoordinator.h"
#include "application/staging/contracts/AutomaticCommitDisposition.h"
#include "application/staging/editing/FileStagingDraft.h"
#include "application/state/ApplicationStateSession.h"
#include "application/state/contracts/ApplicationStateSource.h"
#include "application/uwf/contracts/RuntimeWriteRestriction.h"
#include "presentation/viewmodels/common/AsyncTask.h"
#include "presentation/viewmodels/configuration/ApplyPlanViewModel.h"
#include "presentation/viewmodels/configuration/ConfigurationViewModel.h"
#include "presentation/viewmodels/settings/UserConfigExportViewModel.h"
#include "presentation/viewmodels/shell/EnhancedModeStatusPresenter.h"

namespace uwf::presentation {
class ViewModelFactory;
class FileStagingViewModel;
class EnhancedModeViewModel;
class OverlayFilesViewModel;
class ImportViewModel;
class OverlayMaintenanceViewModel;
class OverlayViewModel;
struct MainWindowDependencies {
  std::shared_ptr<app::FileStagingDraft> staging{};
  app::DriveResolver resolveDrive{};
  std::shared_ptr<const app::FileBrowser> files{};
  std::shared_ptr<ViewModelFactory> models{};
  std::unique_ptr<app::EnhancedModeSession> enhancedMode{};
  std::unique_ptr<app::PowerCoordinator> power{};
  uint32_t totalRamMb = 0;
  QString systemDrive{};
  std::function<void(bool, std::stop_token)> setServicingMode{};
};
class MainWindowViewModel final : public QObject {
  Q_OBJECT
 public:
  struct VolumePage {
    core::VolumeInfo volume;
    bool hostsRegistry = false;
    bool hasStaging = false;
    bool system = false;
    QString title, tooltip, icon;
    QString identity;
    std::shared_ptr<VolumeConfigurationViewModel> model;
  };
  struct InteractionState {
    bool refreshEnabled = false;
    bool configurationEnabled = false;
    bool reviewEnabled = false;
    bool powerEnabled = false;
    bool exitEnabled = true;
    bool enhancedModeEnabled = false;
    bool volumePagesEnabled = false;
    bool accessKnown = false;
    bool elevated = false;
    QString configurationHint, importHint, reviewHint, powerHint, shutdownHint, restartHint;
  };
  explicit MainWindowViewModel(app::ApplicationStateSource& source, MainWindowDependencies dependencies = {});
  ~MainWindowViewModel() override;
  [[nodiscard]] InteractionState interactionState() const;
  [[nodiscard]] std::shared_ptr<FileStagingViewModel> fileStagingModel(const std::shared_ptr<VolumeConfigurationViewModel>& volume) const;
  [[nodiscard]] std::shared_ptr<ApplyPlanViewModel> reviewConfiguration();
  void requestReview();
  [[nodiscard]] std::shared_ptr<ImportViewModel> importModel();
  [[nodiscard]] std::shared_ptr<UserConfigExportViewModel> userConfigExportModel() const;
  [[nodiscard]] std::shared_ptr<EnhancedModeViewModel> enhancedModeModel() const;
  [[nodiscard]] std::shared_ptr<OverlayFilesViewModel> overlayFilesModel(const core::VolumeInfo& volume) const;
  [[nodiscard]] const std::shared_ptr<OverlayViewModel>& overlay() const { return m_overlay; }
  [[nodiscard]] const std::shared_ptr<OverlayMaintenanceViewModel>& overlayMaintenance() const { return m_overlayMaintenance; }
  // Editing the staging list still requires its registry data to be durable.
  // Automatic execution separately decides whether each file should be skipped.
  [[nodiscard]] app::RuntimeWriteRestriction stagingEditingRestriction() const;
  [[nodiscard]] FileLocationProtection fileProtectionStatus(const QString& path, const std::optional<QString>& finalVolumePath = {}) const;
  [[nodiscard]] bool isFilePathProtected(const QString& path, const std::optional<QString>& finalVolumePath = {}) const;
  [[nodiscard]] QString runtimeModesText(bool compatibilityMode) const;
  [[nodiscard]] bool hasEnhancedMode() const { return m_enhancedMode && m_enhancedMode->available(); }
  [[nodiscard]] EnhancedModeStatusPresenter::IconTone enhancedModeIconTone() const {
    return m_enhancedMode ? m_enhancedMode->iconTone() : EnhancedModeStatusPresenter::IconTone::Default;
  }
  [[nodiscard]] bool hasCommittedState() const { return m_state.hasCommittedState(); }
  [[nodiscard]] bool uwfAvailable() const { return m_state.hasCommittedState() && m_state.snapshot().uwfAvailable; }
  [[nodiscard]] app::DiagnosticReportContext diagnosticContext(bool compatibilityMode) const;
  void safeShutdown();
  void safeRestart();
  void directRestart();
  [[nodiscard]] std::optional<bool> servicingMode(bool current) const;
  [[nodiscard]] bool servicingChangeAllowed(bool enabled, bool restart = false) const;
  [[nodiscard]] bool changingServicingMode() const { return m_changingServicing; }
  void changeServicingMode(bool enabled, bool restart = false);
  [[nodiscard]] const app::ApplicationStateSession& state() const { return m_state; }
  [[nodiscard]] const std::shared_ptr<ConfigurationViewModel>& configuration() const { return m_configuration; }
  [[nodiscard]] std::size_t pendingChangeCount() const;
  [[nodiscard]] std::vector<VolumePage> volumePages() const;
  void refresh();
  void refreshDiscardingChanges();
  void retranslate();
  [[nodiscard]] bool refreshing() const { return m_refreshScope != RefreshScope::Idle; }
  // All workspace views render the latest completed read from this owner.
  [[nodiscard]] std::optional<QString> workspaceDiagnostic() const;
  [[nodiscard]] bool applyingConfiguration() const {
    if (m_activeApply && m_activeApply->applying()) return true;
    const auto plan = m_applyPlan.lock();
    return plan && plan->applying();
  }
  [[nodiscard]] bool configurationWritesAllowed() const;
  [[nodiscard]] bool configurationReviewAllowed() const;
  [[nodiscard]] QString configurationWriteRestriction() const;
  // Window-wide interaction admission only. The selected volume and the live
  // execution boundary decide protection, HORM and ROM requirements per target.
  [[nodiscard]] bool maintenanceActionsAllowed() const;
  [[nodiscard]] QString maintenanceActionRestriction() const;
  [[nodiscard]] bool exitAllowed() const;
  [[nodiscard]] bool powerActionsAllowed() const;
  [[nodiscard]] bool directRestartAllowed() const;
  bool discardPendingChanges();
  void trackApplyPlan(std::shared_ptr<ApplyPlanViewModel> plan);
  void setExternalOperationActive(bool active);
  void setManualCommitActive(bool active);
  void requireReconciliation();
  void refreshEnhancedModeStatus();
  [[nodiscard]] const app::EnhancedModeStatus& enhancedModeStatus() const { return m_enhancedMode->status(); }
 signals:
  void stateCommitted(bool volumePagesReplaced);
  void pendingChanged();
  void refreshFailed(const std::string& reason);
  void servicingModeFinished(const QString& failure, bool restart);
  void reviewPrepared(std::shared_ptr<uwf::presentation::ApplyPlanViewModel> plan);
  void reviewFailed(const QString& reason);
  void interactionAvailabilityChanged();
  void configurationApplyingChanged(bool applying);
  void enhancedModeStatusChanged(const uwf::app::EnhancedModeStatus& status);
  void enhancedModeAppearanceChanged();

 private:
  [[nodiscard]] bool operationActive() const {
    return applyingConfiguration() || m_changingServicing || m_externalOperationActive || m_manualCommitActive || (m_staging && m_staging->busy()) ||
           (m_enhancedMode && m_enhancedMode->operationInProgress());
  }
  [[nodiscard]] app::RuntimeWriteRestriction runtimeRestriction(bool includeApplicationHorm) const;
  [[nodiscard]] app::RuntimeWriteRestriction registryWriteRestriction() const;
  [[nodiscard]] app::AutomaticCommitDisposition automaticCommitDisposition(std::optional<bool> currentProtected, std::optional<bool> nextProtected) const;
  [[nodiscard]] QString writeRestriction(bool configuration) const;
  [[nodiscard]] QString directRestartRestriction() const;
  void refreshPublishedState();
  enum class ReadPurpose { Refresh, Discard, Review, Reconcile, Rebase };
  void refreshImpl(ReadPurpose purpose);
  void publishReview();
  void resetConfiguration(app::ConfigurationEditSession::SnapshotMode mode);
  void refreshStagingConstraints();
  void updateAutomaticCommitSummary(EnhancedModeViewModel& model) const;
  void publishPendingChanged();
  bool syncInteractionState();
  void publishInteractionAvailability();
  QString m_systemDrive;
  app::DriveResolver m_resolveDrive;
  std::shared_ptr<const app::FileBrowser> m_files;
  [[nodiscard]] std::optional<app::UwfCapability> observedUwfCapability() const;
  app::ApplicationStateSource& m_stateSource;
  app::ApplicationStateSession m_state;
  AsyncTask m_refresh;
  enum class RefreshScope { Idle, StateOnly, WithStaging };
  RefreshScope m_refreshScope = RefreshScope::Idle;
  bool m_rebasePending = false;
  bool m_reviewRequested = false;
  std::optional<std::string> m_refreshFailure;
  // Review presentation stays weak so closing an unstarted/finished dialog frees
  // its view model, while any in-flight write execution is strongly owned by this
  // session until completion and reconciliation finish.
  std::weak_ptr<ApplyPlanViewModel> m_applyPlan;
  std::shared_ptr<ApplyPlanViewModel> m_activeApply;
  bool m_externalOperationActive = false;
  bool m_manualCommitActive = false;
  std::shared_ptr<app::OverlayMaintenanceEditor> m_maintenanceEditor = std::make_shared<app::OverlayMaintenanceEditor>();
  std::shared_ptr<ConfigurationViewModel> m_configuration;
  std::shared_ptr<app::FileStagingDraft> m_staging;
  std::shared_ptr<ViewModelFactory> m_models;
  std::shared_ptr<OverlayViewModel> m_overlay;
  std::shared_ptr<OverlayMaintenanceViewModel> m_overlayMaintenance;
  // Power releases its borrowed enhanced-mode controls before the presenter's session.
  std::unique_ptr<EnhancedModeStatusPresenter> m_enhancedMode;
  std::unique_ptr<app::PowerCoordinator> m_power;
  std::function<void(bool, std::stop_token)> m_setServicingMode;
  AsyncTask m_servicingTask;
  bool m_changingServicing = false;
  bool m_resettingDrafts = false;
};
}  // namespace uwf::presentation
