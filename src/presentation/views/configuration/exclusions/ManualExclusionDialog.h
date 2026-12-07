// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QString>
#include <memory>
#include <optional>

#include "presentation/dialogs/PanelDialog.h"
#include "presentation/viewmodels/configuration/ExclusionListViewModel.h"

class QLineEdit;
class QPushButton;

namespace uwf::ui {
class TextLabel;

class ManualExclusionDialog final : public PanelDialog {
  Q_OBJECT

 public:
  explicit ManualExclusionDialog(std::shared_ptr<presentation::ExclusionListViewModel> model, QWidget* parent = nullptr);

  [[nodiscard]] QString path() const;
  [[nodiscard]] static std::optional<QString> prompt(std::shared_ptr<presentation::ExclusionListViewModel> model, QWidget* parent = nullptr);

 private:
  void updateValidation();
  [[nodiscard]] QString guidanceText() const;

  std::shared_ptr<presentation::ExclusionListViewModel> m_viewModel;
  QLineEdit* m_input = nullptr;
  TextLabel* m_target = nullptr;
  TextLabel* m_feedback = nullptr;
  QPushButton* m_accept = nullptr;
};

}  // namespace uwf::ui
