// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QString>
#include <QWidget>
#include <memory>

#include "presentation/controls/tables/PathEntryControls.h"
#include "presentation/viewmodels/configuration/ExclusionListViewModel.h"

class QModelIndex;
class QAction;

namespace uwf::ui {

namespace dialogs {
class FileDialogProvider;
}

class ExclusionListWidget : public QWidget {
  Q_OBJECT
 public:
  [[nodiscard]] QWidget* commandWidget() const { return m_entries.commands; }
  using Kind = presentation::ExclusionListViewModel::Kind;
  // The widget shares ownership of model; fileDialogs is borrowed and must
  // remain alive for the widget's lifetime.
  ExclusionListWidget(std::shared_ptr<presentation::ExclusionListViewModel> model, dialogs::FileDialogProvider& fileDialogs, QWidget* parent = nullptr);
  [[nodiscard]] presentation::ExclusionListViewModel& viewModel() const { return *m_viewModel; }

  void setReadOnly(bool ro);

 public slots:
  void addSelectedPath(const QString& selectedPath);
 signals:
  void revealFileRequested(const QString& path);
  void selectionDetailChanged(const QString& detail);
  void registryPickerRequested();
  void copiedToClipboard();
  // The host executes the requested file commit.
  void commitFileRequested(const QString& absPath);

 private slots:
  void onAddBrowse();
  void onAddRegistry();
  void onAddManualPath();
  void onRemove();
  void onFilterChanged(const QString& text);
  void onItemDoubleClicked(const QModelIndex& index);

 private:
  void addSelectedPaths(const QStringList& paths);
  void handleAddResult(const presentation::ExclusionListViewModel::AddPathsResult& result);
  void rebuild();

  // File entries resolve to absolute paths; registry entries retain their full key paths.
  [[nodiscard]] QString entryFullPath(const QModelIndex& index) const;
  void renderState();

  void copyPathToClipboard(const QString& path);

  // Stages enablement or reverses pending disablement of a persistence option.
  void enablePersistFlag(presentation::ExclusionListViewModel::PersistenceItem item);

  void updateAddMenuState();

  [[nodiscard]] QVector<presentation::ExclusionListViewModel::Selection> selectedEntries() const;
  void updateRemoveButtonState();

  std::shared_ptr<presentation::ExclusionListViewModel> m_viewModel;
  Kind m_kind;
  dialogs::FileDialogProvider& m_fileDialogs;

  PathEntryControls m_entries;
  QAction* m_addBrowseAct = nullptr;
  QAction* m_addManualAct = nullptr;
  QAction* m_addDomainSecretAct = nullptr;
  QAction* m_addTscalAct = nullptr;
};

}  // namespace uwf::ui
