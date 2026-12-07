// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QString>
#include <memory>

#include "application/configuration/contracts/ConfigurationPlan.h"
#include "application/staging/contracts/FileStagingEditing.h"
#include "presentation/viewmodels/registry/RegistryPickerMode.h"

namespace uwf::app {
class EnhancedModeActions;
class FileStagingConflictPolicy;
class FileStagingDraft;
class OverlayMaintenanceEditor;
}  // namespace uwf::app

namespace uwf::presentation {
class ApplyPlanViewModel;
class EnhancedModeViewModel;
class FileStagingViewModel;
class ImportViewModel;
class LogViewModel;
class OverlayFilesViewModel;
class OverlayMaintenanceViewModel;
class OverlayViewModel;
class RegistryPickerViewModel;
class SystemInformationViewModel;
class UserConfigExportViewModel;

class ViewModelFactory {
 public:
  virtual ~ViewModelFactory() = default;
  virtual std::shared_ptr<SystemInformationViewModel> systemInformation() = 0;
  virtual std::shared_ptr<ImportViewModel> importCommands() = 0;
  virtual std::shared_ptr<LogViewModel> log() = 0;
  virtual std::shared_ptr<UserConfigExportViewModel> userConfigExport() = 0;
  virtual std::shared_ptr<FileStagingViewModel> fileStaging(QString driveLetter, app::FileStagingDraft& draft,
                                                            app::FileStagingConflictPolicy* conflicts = nullptr, const app::FileStagingScope& scope = {}) = 0;
  virtual std::shared_ptr<ApplyPlanViewModel> applyPlan(app::ConfigurationPlan plan, std::shared_ptr<app::FileStagingDraft> staging = {}) = 0;
  virtual std::shared_ptr<EnhancedModeViewModel> enhancedMode(std::shared_ptr<app::EnhancedModeActions> actions) = 0;
  virtual std::shared_ptr<OverlayMaintenanceViewModel> overlayMaintenance(std::shared_ptr<app::OverlayMaintenanceEditor> = {}) { return {}; }
  virtual std::shared_ptr<OverlayViewModel> overlay() = 0;
  virtual std::shared_ptr<OverlayFilesViewModel> overlayFiles(const QString& driveLetter, const QString& volumeGuid) = 0;
  virtual std::shared_ptr<RegistryPickerViewModel> registryPicker(RegistryPickerMode mode) = 0;
};
}  // namespace uwf::presentation
