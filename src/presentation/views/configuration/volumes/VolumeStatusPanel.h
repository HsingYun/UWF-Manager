// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QWidget>
#include <memory>

#include "presentation/viewmodels/configuration/VolumeConfigurationViewModel.h"

class QComboBox;
class QLayout;

namespace uwf::ui {
class Notice;
class SwitchButton;
class TextLabel;

class VolumeStatusPanel : public QWidget {
  Q_OBJECT
 public:
  explicit VolumeStatusPanel(std::shared_ptr<presentation::VolumeConfigurationViewModel> model, QWidget* parent = nullptr);

  void setUnsupported(const QString& reason);
  // Adds a persistent warning without changing control availability.
  void setNotice(const QString& text);
  void setLayoutSize(const QSize& size);

 private:
  void renderEditor();
  void renderState() const;

  Notice* m_banner = nullptr;

  TextLabel* m_protectCur = nullptr;
  SwitchButton* m_protectNext = nullptr;
  QComboBox* m_bindNext = nullptr;

  std::shared_ptr<presentation::VolumeConfigurationViewModel> m_viewModel;
  // Retained across editor rendering.
  bool m_hasStickyNotice = false;
  QLayout* m_cardLayout = nullptr;
};

}  // namespace uwf::ui
