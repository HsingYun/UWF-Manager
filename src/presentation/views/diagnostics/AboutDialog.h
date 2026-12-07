// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

// Diagnostic collection and configuration export are supplied by the caller.

#include "presentation/dialogs/InformationDialog.h"
#include "presentation/viewmodels/settings/UserConfigExportViewModel.h"

class QPushButton;

namespace uwf::ui {

class AboutDialog : public InformationDialog {
  Q_OBJECT
 public:
  explicit AboutDialog(QWidget* parent = nullptr);
  void setConfigurationExportEnabled(bool enabled);
  void showConfigurationResult(const presentation::UserConfigExportViewModel::Result& result);

 signals:
  void systemInformationRequested();
  void configurationExportRequested();

 private:
  void buildUi();

  QPushButton* m_saveConfigButton = nullptr;
};

}  // namespace uwf::ui
