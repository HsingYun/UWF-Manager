// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QPersistentModelIndex>
#include <memory>
#include <optional>

#include "application/files/contracts/FileBrowser.h"
#include "presentation/dialogs/PanelDialog.h"

class QAbstractButton;
class QLineEdit;
class QListView;
class QPushButton;
class QStackedWidget;
class QTableView;
class QVBoxLayout;

namespace uwf::presentation {
class FilePickerViewModel;
}
namespace uwf::ui {
class DialogLayout;
class FilePickerState;
class SearchField;
class SelectBox;
class Surface;
class TextLabel;
class FilePickerDialog final : public PanelDialog {
  Q_OBJECT
 public:
  explicit FilePickerDialog(std::shared_ptr<presentation::FilePickerViewModel> model, const QString& title, QWidget* parent = nullptr);
  [[nodiscard]] QStringList selectedPaths() const;
  [[nodiscard]] QVector<app::FileBrowserEntry> selectedItems() const;

 protected:
  void changeEvent(QEvent* event) override;

 private:
  bool requestRejection() override;
  void syncDirectionalChrome();
  void buildNavigationToolbar(QVBoxLayout* body);
  void buildBrowserSurface(QVBoxLayout* body, bool folder);
  void buildSelectionFooter(QVBoxLayout* body, DialogLayout* frame, bool folder, bool saving, bool mixed);
  void bindModelAndShortcuts();
  [[nodiscard]] std::optional<QString> promptForName(const QString& title, const QString& accessibleName, const QString& initialText,
                                                     const QString& acceptText);
  void renderState();
  void renderSelection();
  void acceptSelection();
  void createDirectory();
  void renameEntry(const QPersistentModelIndex& index);
  std::shared_ptr<presentation::FilePickerViewModel> m_model;
  QLineEdit* m_address = nullptr;
  SearchField* m_search = nullptr;
  QLineEdit* m_name = nullptr;
  SelectBox* m_filter = nullptr;
  QTableView* m_table = nullptr;
  QStackedWidget* m_pages = nullptr;
  FilePickerState* m_state = nullptr;
  TextLabel* m_count = nullptr;
  QPushButton* m_accept = nullptr;
  QAbstractButton* m_back = nullptr;
  QAbstractButton* m_up = nullptr;
  QAbstractButton* m_newFolder = nullptr;
  QAbstractButton* m_refresh = nullptr;
  QListView* m_places = nullptr;
  Surface* m_placesSurface = nullptr;
  bool m_resetting = false;
  bool m_syncingQuery = false;
};
}  // namespace uwf::ui
