// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <memory>

#include "presentation/dialogs/PanelDialog.h"
#include "presentation/viewmodels/overlay/OverlayFilesViewModel.h"
class QStackedWidget;
class QPushButton;

namespace uwf::presentation {
class PageProxyModel;
}
namespace uwf::ui {
namespace dialogs {
class FileDialogProvider;
}
class ContentHintBox;
class ContentState;
class Disclosure;
class PagedTableView;
class PaginationBar;
class RecordInspector;
class TextLabel;
class OverlayFilesDialog final : public PanelDialog {
  Q_OBJECT
 public:
  OverlayFilesDialog(std::shared_ptr<presentation::OverlayFilesViewModel> model, dialogs::FileDialogProvider& fileDialogs, QWidget* parent = nullptr);
  ~OverlayFilesDialog() override;
  [[nodiscard]] const QString& driveLetter() const { return m_viewModel->driveLetter(); }
 signals:
  void revealFileRequested(const QString& path);
  void commitFileRequested(const QString& absolutePath, const std::optional<uwf::app::FileCommitTarget>& fileTarget = {});

 private:
  void onContextMenu(const QPoint& pos);
  void onExportClicked();
  void showSnapshotScope();
  void renderPage();
  void renderSelection();
  void openContainingFolder(const QString& path);
  dialogs::FileDialogProvider& m_fileDialogs;
  std::shared_ptr<presentation::OverlayFilesViewModel> m_viewModel;
  presentation::PageProxyModel* m_pages = nullptr;
  QStackedWidget* m_content = nullptr;
  QWidget* m_records = nullptr;
  ContentState* m_state = nullptr;
  PagedTableView* m_table = nullptr;
  PaginationBar* m_pagination = nullptr;
  Disclosure* m_errorDisclosure = nullptr;
  TextLabel* m_errorHint = nullptr;
  ContentHintBox* m_errorText = nullptr;
  ContentHintBox* m_selectedPath = nullptr;
  RecordInspector* m_inspector = nullptr;
  QPushButton* m_refreshButton = nullptr;
  QPushButton* m_exportButton = nullptr;
  QPushButton* m_commitButton = nullptr;
};
}  // namespace uwf::ui
