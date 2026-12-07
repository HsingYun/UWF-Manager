// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QList>
#include <memory>
#include <optional>
#include <vector>

#include "presentation/dialogs/PanelDialog.h"
#include "presentation/viewmodels/configuration/OverlayMaintenanceViewModel.h"

class QComboBox;
class QResizeEvent;
class QGridLayout;
class QHBoxLayout;

namespace uwf::ui {
class BusyIndicator;
class DialogLayout;
class Notice;
class TextLabel;

// Shared presentation chrome only. The view model owns observation and draft
// eligibility; accepted plans own execution. No dialog accesses a provider.
class OverlayMaintenanceDialog : public PanelDialog {
 public:
  using Model = presentation::OverlayMaintenanceViewModel;

 protected:
  struct ChromeMetrics {
    int widePadding = 28;
    int wideTopMargin = 26;
    int actionHeight = 72;
  };
  OverlayMaintenanceDialog(std::shared_ptr<Model> model, QWidget* parent);
  OverlayMaintenanceDialog(std::shared_ptr<Model> model, QWidget* parent, ChromeMetrics chrome);
  void finishBody();
  void renderDialogState(const Model::DialogState& state);
  void resizeEvent(QResizeEvent* event) override;
  std::shared_ptr<Model> m_model;
  DialogLayout* m_frame = nullptr;
  Notice* m_feedback = nullptr;
  QWidget* m_activity = nullptr;
  TextLabel* m_activityText = nullptr;
  ChromeMetrics m_chrome;
  int m_layoutProfile = -1;
  QPushButton* m_cancel = nullptr;
  QPushButton* m_submit = nullptr;
  QHBoxLayout* m_leadingActions = nullptr;
};

class FullCommitDialog final : public OverlayMaintenanceDialog {
  Q_OBJECT
 public:
  explicit FullCommitDialog(std::shared_ptr<Model> model, QWidget* parent = nullptr);

 private:
  void render();
};

class SwapDialog final : public OverlayMaintenanceDialog {
  Q_OBJECT
 public:
  explicit SwapDialog(std::shared_ptr<Model> model, QWidget* parent = nullptr);

 private:
  void render();
  QComboBox* m_volumes = nullptr;
  TextLabel* m_filter = nullptr;
  TextLabel* m_currentType = nullptr;
  TextLabel* m_target = nullptr;
  TextLabel* m_nextType = nullptr;
  TextLabel* m_capacity = nullptr;
  TextLabel* m_previousHost = nullptr;
  QWidget* m_statusGap = nullptr;
  QPushButton* m_removeDraft = nullptr;
  std::vector<Model::StorageVolumeRow> m_renderedVolumes;
  std::optional<QString> m_selectedVolume;
  bool m_volumesInitialized = false;
};

class HormDialog final : public OverlayMaintenanceDialog {
  Q_OBJECT
 public:
  explicit HormDialog(std::shared_ptr<Model> model, QWidget* parent = nullptr);

 private:
  void render();
  TextLabel* m_effect = nullptr;
  QWidget* m_effectHost = nullptr;
  QWidget* m_blockers = nullptr;
  QGridLayout* m_blockerRows = nullptr;
  QWidget* m_checklist = nullptr;
  QPushButton* m_protectAll = nullptr;
  TextLabel* m_protectionPending = nullptr;
  QList<TextLabel*> m_requirementLabels;
  QList<TextLabel*> m_requirementStates;
  QList<class IconView*> m_requirementIcons;
  std::vector<Model::BlockedVolumeRow> m_renderedBlockedVolumes;
  bool m_blockersInitialized = false;
};
}  // namespace uwf::ui
