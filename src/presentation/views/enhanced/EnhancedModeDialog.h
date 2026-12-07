// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QString>
#include <array>

#include "presentation/dialogs/PanelDialog.h"
#include "presentation/viewmodels/enhanced/EnhancedModeViewModel.h"

class QPushButton;

namespace uwf::ui {

class ContentHintBox;
class Notice;
class StatusBadge;
class TextLabel;

class EnhancedModeDialog final : public PanelDialog {
  Q_OBJECT
 public:
  EnhancedModeDialog(std::shared_ptr<presentation::EnhancedModeViewModel> viewModel, QWidget* parent = nullptr);

 private:
  void render();
  void renderOperationFeedback();

  std::shared_ptr<presentation::EnhancedModeViewModel> m_viewModel;
  StatusBadge* m_statusBadge = nullptr;
  TextLabel* m_serviceValue = nullptr;
  TextLabel* m_stagingValue = nullptr;
  TextLabel* m_stagingDescription = nullptr;
  QWidget* m_fallbackHint = nullptr;
  ContentHintBox* m_serviceDetails = nullptr;
  QWidget* m_serviceFacts = nullptr;
  std::array<ContentHintBox*, 5> m_serviceValues{};
  Notice* m_issueNotice = nullptr;
  Notice* m_detailNotice = nullptr;
  QPushButton* m_changeButton = nullptr;
  QPushButton* m_removeButton = nullptr;
};

}  // namespace uwf::ui
