// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/views/staging/FileStagingWidget.h"

#include <QAbstractProxyModel>
#include <QAction>
#include <QIcon>
#include <QItemSelectionModel>
#include <QLineEdit>
#include <QListView>
#include <QMenu>
#include <QPersistentModelIndex>
#include <QPointer>
#include <QPushButton>
#include <utility>

#include "presentation/appearance/I18n.h"
#include "presentation/controls/clipboard/ClipboardText.h"
#include "presentation/controls/navigation/CommandMenu.h"
#include "presentation/controls/pagination/PaginationBar.h"
#include "presentation/controls/tables/PathEntryListView.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/dialogs/Dialogs.h"
#include "presentation/dialogs/ModalExecution.h"
#include "presentation/models/ItemRoles.h"

namespace uwf::ui {
namespace {
QString formatSelectionDetail(const QModelIndexList& selected) {
  return selected.isEmpty()     ? QString()
         : selected.size() == 1 ? selected.constFirst().data(Qt::ToolTipRole).toString().simplified()
                                : I18n::tr("%1 selected").arg(selected.size());
}

QModelIndex mapToSourceIndex(QModelIndex index) {
  while (const auto* proxy = qobject_cast<const QAbstractProxyModel*>(index.model())) index = proxy->mapToSource(index);
  return index;
}
}  // namespace

FileStagingWidget::FileStagingWidget(std::shared_ptr<presentation::FileStagingViewModel> viewModel, dialogs::FileDialogProvider& fileDialogs, QWidget* parent)
    : QWidget(parent), m_viewModel(std::move(viewModel)), m_fileDialogs(fileDialogs) {
  setObjectName(QStringLiteral("fileStagingWidget"));
  m_entries = createPathEntryControls(*this, *m_viewModel, I18n::tr("Staged path"), I18n::tr("Status"));
  m_entries.list->setObjectName(QStringLiteral("stagingEntries"));
  I18n::bind(m_entries.filter, [target = m_entries.filter] { target->setPlaceholderText(I18n::tr("Search paths")); });
  I18n::bind(m_entries.add, [target = m_entries.add] { target->setText(I18n::tr("Add")); });
  auto* addMenu = new CommandMenu(m_entries.add);
  m_addFileAction = addMenu->addAction(QIcon(QStringLiteral(":/icons/file.svg")), QString{});
  I18n::bind(m_addFileAction, [target = m_addFileAction] { target->setText(I18n::tr("File…")); });
  m_addFileAction->setObjectName(QStringLiteral("stageFilesAction"));
  m_addDirectoryAction = addMenu->addAction(QIcon(QStringLiteral(":/icons/folder.svg")), QString{});
  I18n::bind(m_addDirectoryAction, [target = m_addDirectoryAction] { target->setText(I18n::tr("Folder…")); });
  m_addDirectoryAction->setObjectName(QStringLiteral("stageDirectoryAction"));
  addMenu->setToolTipsVisible(true);
  m_entries.add->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(m_entries.add, &QWidget::customContextMenuRequested, addMenu,
          [this, addMenu](const QPoint& position) { addMenu->popup(m_entries.add->mapToGlobal(position)); });
  connect(m_entries.add, &QPushButton::clicked, this, [this] {
    if (!m_viewModel->canAddEntries()) return;
    const QPointer self(this);
    auto items = m_fileDialogs.openItems(
        this,
        {I18n::tr("Add files or folders"), dialogs::dialogBasePath(m_viewModel->driveLetter()), {}, {dialogs::dialogBasePath(m_viewModel->driveLetter())}});
    if (!self) return;
    QList<app::FileStagingEntry> entries;
    entries.reserve(items.size());
    for (const auto& item : std::as_const(items)) entries.append({item.directory ? app::FileStagingKind::Directory : app::FileStagingKind::File, item.path});
    m_viewModel->addEntries(entries);
  });
  connect(m_addFileAction, &QAction::triggered, this, &FileStagingWidget::addFiles);
  connect(m_addDirectoryAction, &QAction::triggered, this, &FileStagingWidget::addDirectory);
  connect(m_entries.remove, &QPushButton::clicked, this, &FileStagingWidget::removeSelected);
  connect(m_entries.filter, &QLineEdit::textChanged, this, &FileStagingWidget::filterChanged);
  connect(m_entries.list->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] {
    renderState();
    emit selectionDetailChanged(formatSelectionDetail(m_entries.list->selectionModel()->selectedRows()));
  });
  connect(m_entries.list, &QListView::doubleClicked, this, &FileStagingWidget::copySelectedPath);

  m_entries.list->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(m_entries.list, &QListView::customContextMenuRequested, this, [this](const QPoint& position) {
    const auto index = m_entries.list->indexAt(position);
    if (!index.isValid()) return;
    if (!m_entries.list->selectionModel()->isSelected(index)) m_entries.list->selectionModel()->setCurrentIndex(index, QItemSelectionModel::ClearAndSelect);
    const QString path = index.data(presentation::PathRole).toString();
    const auto selectedRows = m_entries.list->selectionModel()->selectedRows();
    QStringList paths;
    paths.reserve(selectedRows.size());
    for (const auto& item : selectedRows) paths.append(item.data(presentation::PathRole).toString());
    OwnedModal<CommandMenu> menu(this);
    menu->setToolTipsVisible(true);
    auto* open = menu->addAction(QIcon(QStringLiteral(":/icons/folder.svg")), I18n::tr("Open containing folder"));
    connect(open, &QAction::triggered, this, [this, path] { emit revealFileRequested(path); });
    auto* copy = menu->addAction(QIcon(QStringLiteral(":/icons/copy.svg")), I18n::tr("Copy file path"));
    connect(copy, &QAction::triggered, this, [this, paths] {
      const QPointer self(this);
      if (writeClipboardText(paths.join(QStringLiteral("\r\n"))) == ClipboardWriteResult::Submitted && self) emit copiedToClipboard();
    });
    if (selectedRows.size() == 1) {
      const QPersistentModelIndex targetIndex(mapToSourceIndex(selectedRows.constFirst()));
      if (const auto initialDecision = m_viewModel->commitDecision(targetIndex); initialDecision.visible) {
        menu->addSeparator();
        auto* commit = menu->addAction(QIcon(QStringLiteral(":/icons/apply.svg")), QString{});
        commit->setObjectName(QStringLiteral("commitStagedEntryAction"));
        const auto syncCommitAction = [this, commit, targetIndex] {
          const auto selected = m_entries.list->selectionModel()->selectedRows();
          const bool stillSelected = selected.size() == 1 && mapToSourceIndex(selected.constFirst()) == targetIndex;
          const auto decision =
              stillSelected && targetIndex.isValid() ? m_viewModel->commitDecision(targetIndex) : presentation::FileStagingViewModel::CommitDecision{};
          if (decision.visible) {
            commit->setText(decision.directory ? I18n::tr("Commit folder changes to disk…") : I18n::tr("Commit file changes to disk…"));
          }
          commit->setEnabled(decision.allowed);
          commit->setToolTip(decision.restriction);
        };
        syncCommitAction();
        connect(m_viewModel.get(), &presentation::FileStagingViewModel::commitAvailabilityChanged, commit, syncCommitAction);
        connect(m_viewModel.get(), &presentation::FileStagingViewModel::entriesChanged, commit, syncCommitAction);
        connect(m_viewModel.get(), &presentation::FileStagingViewModel::storageUnavailable, commit, syncCommitAction);
        connect(m_viewModel.get(), &presentation::FileStagingViewModel::storageAvailabilityChanged, commit, syncCommitAction);
        connect(m_entries.list->selectionModel(), &QItemSelectionModel::selectionChanged, commit, syncCommitAction);
        connect(commit, &QAction::triggered, this, [this, targetIndex] {
          const auto selected = m_entries.list->selectionModel()->selectedRows();
          if (selected.size() == 1 && targetIndex.isValid() && mapToSourceIndex(selected.constFirst()) == targetIndex) m_viewModel->requestCommit(targetIndex);
        });
      }
    }
    menu->addSeparator();
    auto* remove = menu->addAction(QString{}, this, &FileStagingWidget::removeSelected);
    const auto syncRemoveAction = [this, remove] {
      const auto selected = m_entries.list->selectionModel()->selectedRows();
      const auto view = m_viewModel->controlsPresentation(!selected.isEmpty(), presentation::isRemovedSelection(selected));
      remove->setIcon(QIcon(view.restore ? QStringLiteral(":/icons/restart.svg") : QStringLiteral(":/icons/remove.svg")));
      remove->setText(view.removeLabel);
      remove->setEnabled(view.canRemove);
      remove->setToolTip(view.removeToolTip);
      setActionRole(remove, view.restore ? ButtonRole::Default : ButtonRole::Destructive);
    };
    syncRemoveAction();
    connect(m_viewModel.get(), &presentation::FileStagingViewModel::entriesChanged, remove, syncRemoveAction);
    connect(m_viewModel.get(), &presentation::FileStagingViewModel::storageUnavailable, remove, syncRemoveAction);
    connect(m_viewModel.get(), &presentation::FileStagingViewModel::modificationAvailabilityChanged, remove, syncRemoveAction);
    connect(m_viewModel.get(), &presentation::FileStagingViewModel::storageAvailabilityChanged, remove, syncRemoveAction);
    connect(m_viewModel.get(), &presentation::FileStagingViewModel::automaticCommitStateChanged, remove, syncRemoveAction);
    connect(m_entries.list->selectionModel(), &QItemSelectionModel::selectionChanged, remove, syncRemoveAction);
    menu->exec(m_entries.list->viewport()->mapToGlobal(position));
  });

  connect(m_viewModel.get(), &presentation::FileStagingViewModel::entriesChanged, this, &FileStagingWidget::rebuild);
  connect(m_viewModel.get(), &presentation::FileStagingViewModel::storageUnavailable, this, &FileStagingWidget::renderState);
  connect(m_viewModel.get(), &presentation::FileStagingViewModel::warningRaised, this,
          [this](const QString& title, const QString& body) { dialogs::warning(this, title, body); });
  connect(m_viewModel.get(), &presentation::FileStagingViewModel::modificationAvailabilityChanged, this, &FileStagingWidget::renderState);
  connect(m_viewModel.get(), &presentation::FileStagingViewModel::storageAvailabilityChanged, this, &FileStagingWidget::renderState);
  connect(m_viewModel.get(), &presentation::FileStagingViewModel::enhancedModeAvailabilityChanged, this, &FileStagingWidget::enhancedModeAvailabilityChanged);
  connect(m_viewModel.get(), &presentation::FileStagingViewModel::automaticCommitStateChanged, this, &FileStagingWidget::renderState);
  connect(m_viewModel.get(), &presentation::FileStagingViewModel::commitFileRequested, this, &FileStagingWidget::commitFileRequested);
  renderState();
  m_viewModel->load();
  I18n::bind(this, [this] {
    m_entries.list->setHeading(I18n::tr("Staged path"));
    m_entries.list->setStatusHeading(I18n::tr("Status"));
    m_viewModel->retranslate();
    renderState();
    const auto selected = m_entries.list->selectionModel()->selectedRows();
    if (!selected.isEmpty()) emit selectionDetailChanged(formatSelectionDetail(selected));
  });
}

void FileStagingWidget::addFiles() {
  if (!m_viewModel->canAddEntries()) return;
  const QPointer self(this);
  auto paths = m_fileDialogs.openFiles(this, {I18n::tr("Select files for automatic commit"),
                                              dialogs::dialogBasePath(m_viewModel->driveLetter()),
                                              {},
                                              {dialogs::dialogBasePath(m_viewModel->driveLetter())}});
  if (!self) return;
  QList<app::FileStagingEntry> entries;
  entries.reserve(paths.size());
  for (const auto& path : std::as_const(paths)) entries.append({app::FileStagingKind::File, path});
  m_viewModel->addEntries(entries);
}

void FileStagingWidget::addDirectory() {
  if (!m_viewModel->canAddEntries()) return;
  const QPointer self(this);
  const QString path = m_fileDialogs.selectDirectory(this, {I18n::tr("Select a folder for automatic recursive commit"),
                                                            dialogs::dialogBasePath(m_viewModel->driveLetter()),
                                                            {},
                                                            {dialogs::dialogBasePath(m_viewModel->driveLetter())}});
  if (self && !path.isEmpty()) m_viewModel->addEntries({{app::FileStagingKind::Directory, path}});
}

void FileStagingWidget::removeSelected() {
  if (!m_viewModel->writable()) return;
  QStringList paths;
  auto selected = m_entries.list->selectionModel()->selectedRows();
  for (const auto& index : std::as_const(selected)) paths.append(index.data(presentation::PathRole).toString());
  const bool restore = presentation::isRemovedSelection(selected);
  if (restore) {
    if (m_viewModel->canAddEntries()) m_viewModel->restorePaths(paths);
  } else
    m_viewModel->removePaths(paths);
}

void FileStagingWidget::filterChanged(const QString& text) { m_entries.list->setFilterText(text.trimmed()); }

void FileStagingWidget::copySelectedPath(const QModelIndex& index) {
  if (!index.isValid()) return;
  const QString path = index.data(presentation::PathRole).toString();
  const QPointer self(this);
  if (writeClipboardText(path) == ClipboardWriteResult::Submitted && self) emit copiedToClipboard();
}

void FileStagingWidget::rebuild() {
  m_entries.list->clearSelection();
  m_entries.list->setCurrentIndex({});
  renderState();
  filterChanged(m_entries.filter->text());
}

void FileStagingWidget::renderState() {
  const auto selected = m_entries.list->selectionModel()->selectedRows();
  const auto view = m_viewModel->controlsPresentation(!selected.isEmpty(), presentation::isRemovedSelection(selected));
  m_entries.renderRemoval(view.restore, view.removeLabel);
  m_entries.add->setEnabled(view.canAdd);
  m_entries.remove->setEnabled(view.canRemove);
  m_addFileAction->setEnabled(view.canAdd);
  m_addDirectoryAction->setEnabled(view.canAdd);
  m_entries.filter->setEnabled(view.available);
  m_entries.list->setEnabled(view.available);
  m_entries.pagination->setSummary(view.summary);
  m_entries.add->setToolTip(view.addToolTip);
  m_addFileAction->setToolTip(view.addFileToolTip);
  m_addDirectoryAction->setToolTip(view.addDirectoryToolTip);
  m_entries.remove->setToolTip(view.removeToolTip);
  m_entries.list->viewport()->update();
}

}  // namespace uwf::ui

#include "moc_FileStagingWidget.cpp"
