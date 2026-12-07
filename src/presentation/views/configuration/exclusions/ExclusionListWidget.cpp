// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/views/configuration/exclusions/ExclusionListWidget.h"

#include <QAction>
#include <QIcon>
#include <QItemSelectionModel>
#include <QLineEdit>
#include <QListView>
#include <QMenu>
#include <QModelIndex>
#include <QPointer>
#include <QPushButton>
#include <utility>

#include "application/configuration/exclusions/ExclusionEditor.h"
#include "application/identity/contracts/ObjectIdentity.h"
#include "presentation/appearance/I18n.h"
#include "presentation/controls/clipboard/ClipboardText.h"
#include "presentation/controls/navigation/CommandMenu.h"
#include "presentation/controls/pagination/PaginationBar.h"
#include "presentation/controls/tables/PathEntryListView.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/dialogs/Dialogs.h"
#include "presentation/dialogs/ModalExecution.h"
#include "presentation/models/ItemRoles.h"
#include "presentation/views/configuration/exclusions/ManualExclusionDialog.h"

namespace uwf::ui {
namespace {
QString formatSelectionDetail(const QModelIndexList& selected) {
  return selected.isEmpty()     ? QString()
         : selected.size() == 1 ? selected.constFirst().data(Qt::ToolTipRole).toString().simplified()
                                : I18n::tr("%1 selected").arg(selected.size());
}
}  // namespace

ExclusionListWidget::ExclusionListWidget(std::shared_ptr<presentation::ExclusionListViewModel> model, dialogs::FileDialogProvider& fileDialogs, QWidget* parent)
    : QWidget(parent), m_viewModel(std::move(model)), m_kind(m_viewModel->kind()), m_fileDialogs(fileDialogs) {
  const Kind kind = m_kind;
  m_entries = createPathEntryControls(*this, *m_viewModel, kind == Kind::File ? I18n::tr("File or folder") : I18n::tr("Registry key or persistence setting"),
                                      I18n::tr("Status"));
  m_entries.list->setObjectName(QStringLiteral("exclusionList"));
  I18n::bind(m_entries.filter, [target = m_entries.filter] { target->setPlaceholderText(I18n::tr("Search paths")); });
  I18n::bind(m_entries.add, [target = m_entries.add] { target->setText(I18n::tr("Add")); });

  auto* addMenu = new CommandMenu(m_entries.add);
  addMenu->setToolTipsVisible(true);
  if (kind == Kind::File) {
    m_addBrowseAct = addMenu->addAction(QIcon(QStringLiteral(":/icons/folder.svg")), QString{});
    m_addBrowseAct->setObjectName(QStringLiteral("addBrowseExclusionAction"));
    I18n::bind(m_addBrowseAct, [target = m_addBrowseAct] { target->setText(I18n::tr("Files or folders…")); });
    m_addManualAct = addMenu->addAction(QIcon(QStringLiteral(":/icons/code.svg")), QString{});
    m_addManualAct->setObjectName(QStringLiteral("addManualExclusionAction"));
    I18n::bind(m_addManualAct, [target = m_addManualAct] { target->setText(I18n::tr("Enter path…")); });
    connect(m_addBrowseAct, &QAction::triggered, this, &ExclusionListWidget::onAddBrowse);
    connect(m_addManualAct, &QAction::triggered, this, &ExclusionListWidget::onAddManualPath);
  } else {
    const QString dskName = I18n::tr("Domain Secret Key persistence");
    const QString tscalName = I18n::tr("Terminal Services license persistence");
    // Global persistence options share the exclusion list interaction as synthetic rows.
    m_addBrowseAct = addMenu->addAction(QIcon(QStringLiteral(":/icons/registry.svg")), QString{});
    m_addBrowseAct->setObjectName(QStringLiteral("addBrowseExclusionAction"));
    I18n::bind(m_addBrowseAct, [target = m_addBrowseAct] { target->setText(I18n::tr("Registry key…")); });
    m_addManualAct = addMenu->addAction(QIcon(QStringLiteral(":/icons/code.svg")), QString{});
    m_addManualAct->setObjectName(QStringLiteral("addManualExclusionAction"));
    I18n::bind(m_addManualAct, [target = m_addManualAct] { target->setText(I18n::tr("Enter path…")); });
    addMenu->addSeparator();
    m_addDomainSecretAct = addMenu->addAction(QIcon(QStringLiteral(":/icons/key.svg")), dskName);
    m_addDomainSecretAct->setObjectName(QStringLiteral("addDomainSecretAction"));
    I18n::bind(m_addDomainSecretAct, [target = m_addDomainSecretAct] {
      target->setToolTip(I18n::tr("Persist the domain secret key (machine account password) across UWF sessions."));
    });
    m_addTscalAct = addMenu->addAction(QIcon(QStringLiteral(":/icons/license.svg")), tscalName);
    m_addTscalAct->setObjectName(QStringLiteral("addTscalAction"));
    I18n::bind(m_addTscalAct,
               [target = m_addTscalAct] { target->setToolTip(I18n::tr("Persist Terminal Services client access licenses across UWF sessions.")); });
    connect(m_addBrowseAct, &QAction::triggered, this, &ExclusionListWidget::onAddRegistry);
    connect(m_addManualAct, &QAction::triggered, this, &ExclusionListWidget::onAddManualPath);
    connect(m_addDomainSecretAct, &QAction::triggered, this,
            [this] { enablePersistFlag(presentation::ExclusionListViewModel::PersistenceItem::DomainSecretKey); });
    connect(m_addTscalAct, &QAction::triggered, this, [this] { enablePersistFlag(presentation::ExclusionListViewModel::PersistenceItem::Tscal); });
  }
  m_entries.add->setMenu(addMenu);
  connect(addMenu, &QMenu::aboutToShow, this, &ExclusionListWidget::renderState);

  connect(m_viewModel.get(), &presentation::ExclusionListViewModel::stateChanged, this, &ExclusionListWidget::rebuild);
  connect(m_viewModel.get(), &presentation::ExclusionListViewModel::editingAvailabilityChanged, this, &ExclusionListWidget::renderState);
  connect(m_viewModel.get(), &presentation::ExclusionListViewModel::removalAvailabilityChanged, this, &ExclusionListWidget::renderState);

  connect(m_entries.remove, &QPushButton::clicked, this, &ExclusionListWidget::onRemove);
  connect(m_entries.filter, &QLineEdit::textChanged, this, &ExclusionListWidget::onFilterChanged);
  connect(m_entries.list->selectionModel(), &QItemSelectionModel::selectionChanged, this, &ExclusionListWidget::renderState);
  connect(m_entries.list->selectionModel(), &QItemSelectionModel::selectionChanged, this,
          [this] { emit selectionDetailChanged(formatSelectionDetail(m_entries.list->selectionModel()->selectedRows())); });
  connect(m_entries.list, &QListView::doubleClicked, this, &ExclusionListWidget::onItemDoubleClicked);

  m_entries.list->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(m_entries.list, &QListView::customContextMenuRequested, this, [this](const QPoint& pos) {
    const auto index = m_entries.list->indexAt(pos);
    if (!index.isValid()) return;
    // Preserve a multi-selection when opening a menu on one of its members.
    if (!m_entries.list->selectionModel()->isSelected(index)) m_entries.list->selectionModel()->setCurrentIndex(index, QItemSelectionModel::ClearAndSelect);
    const QString full = entryFullPath(index);
    QStringList paths;
    for (auto indexes = m_entries.list->selectionModel()->selectedRows(); const auto& selected : std::as_const(indexes)) paths.append(entryFullPath(selected));

    OwnedModal<CommandMenu> menu(this);
    menu->setToolTipsVisible(true);

    if (m_kind == Kind::File) {
      const QString rel = index.data(presentation::PathRole).toString();
      auto* openAct = menu->addAction(QIcon(QStringLiteral(":/icons/folder.svg")), I18n::tr("Open containing folder"));
      openAct->setEnabled(m_viewModel->canBrowseFiles());
      connect(openAct, &QAction::triggered, this, [this, full] {
        if (m_viewModel->canBrowseFiles()) emit revealFileRequested(full);
      });

      auto* copyAct = menu->addAction(QIcon(QStringLiteral(":/icons/copy.svg")), I18n::tr("Copy file path"));
      connect(copyAct, &QAction::triggered, this, [this, paths]() { copyPathToClipboard(paths.join(QStringLiteral("\r\n"))); });

      if (paths.size() == 1 && m_viewModel->fileCommitState(rel).visible) {
        menu->addSeparator();
        auto* commitAct = menu->addAction(QIcon(QStringLiteral(":/icons/apply.svg")), QString{});
        const auto updateAvailability = [this, commitAct, rel] {
          const auto state = m_viewModel->fileCommitState(rel);
          commitAct->setVisible(state.visible);
          commitAct->setEnabled(state.enabled);
          commitAct->setText(state.kind == app::ExclusionEditor::FileEntryKind::Directory ? I18n::tr("Commit folder changes to disk…")
                                                                                          : I18n::tr("Commit file changes to disk…"));
          commitAct->setToolTip(m_viewModel->commitRestriction());
        };
        updateAvailability();
        connect(m_viewModel.get(), &presentation::ExclusionListViewModel::commitAvailabilityChanged, commitAct, updateAvailability);
        connect(m_viewModel.get(), &presentation::ExclusionListViewModel::stateChanged, commitAct, updateAvailability);
        connect(commitAct, &QAction::triggered, this, [this, full, rel]() {
          if (m_viewModel->fileCommitState(rel).enabled) emit commitFileRequested(full);
        });
      }
    } else if (!paths.contains(QString{})) {
      auto* copyAct = menu->addAction(QIcon(QStringLiteral(":/icons/copy.svg")), I18n::tr("Copy registry path"));
      connect(copyAct, &QAction::triggered, this, [this, paths]() { copyPathToClipboard(paths.join(QStringLiteral("\r\n"))); });
    }

    if (!menu->actions().isEmpty()) menu->addSeparator();
    auto* remove = menu->addAction(QString{}, menu.get(), [this] { onRemove(); });
    const auto syncRemoveAction = [this, remove] {
      const auto selected = m_entries.list->selectionModel()->selectedRows();
      const auto view = m_viewModel->removalPresentation(selected, selectedEntries());
      remove->setIcon(QIcon(view.restore ? QStringLiteral(":/icons/restart.svg") : QStringLiteral(":/icons/remove.svg")));
      remove->setText(view.label);
      remove->setEnabled(view.enabled);
      remove->setToolTip(view.toolTip);
      setActionRole(remove, view.restore ? ButtonRole::Default : ButtonRole::Destructive);
    };
    syncRemoveAction();
    connect(m_viewModel.get(), &presentation::ExclusionListViewModel::stateChanged, remove, syncRemoveAction);
    connect(m_viewModel.get(), &presentation::ExclusionListViewModel::editingAvailabilityChanged, remove, syncRemoveAction);
    connect(m_viewModel.get(), &presentation::ExclusionListViewModel::removalAvailabilityChanged, remove, syncRemoveAction);
    connect(m_entries.list->selectionModel(), &QItemSelectionModel::selectionChanged, remove, syncRemoveAction);
    menu->exec(m_entries.list->viewport()->mapToGlobal(pos));
  });
  I18n::bind(this, [this] {
    m_viewModel->retranslate();
    m_entries.list->setHeading(m_kind == Kind::File ? I18n::tr("File or folder") : I18n::tr("Registry key or persistence setting"));
    m_entries.list->setStatusHeading(I18n::tr("Status"));
    if (m_addDomainSecretAct) m_addDomainSecretAct->setText(I18n::tr("Domain Secret Key persistence"));
    if (m_addTscalAct) m_addTscalAct->setText(I18n::tr("Terminal Services license persistence"));
    renderState();
    const auto selected = m_entries.list->selectionModel()->selectedRows();
    if (!selected.isEmpty()) emit selectionDetailChanged(formatSelectionDetail(selected));
  });
}

QString ExclusionListWidget::entryFullPath(const QModelIndex& index) const {
  return m_viewModel->absoluteFilePath(index.data(presentation::PathRole).toString());
}

void ExclusionListWidget::copyPathToClipboard(const QString& path) {
  if (path.isEmpty()) return;
  const QPointer self(this);
  if (writeClipboardText(path) == ClipboardWriteResult::Submitted && self) emit copiedToClipboard();
}

void ExclusionListWidget::onItemDoubleClicked(const QModelIndex& index) {
  if (!index.isValid()) return;
  copyPathToClipboard(entryFullPath(index));
}

void ExclusionListWidget::setReadOnly(bool value) { m_viewModel->setReadOnly(value); }

void ExclusionListWidget::renderState() {
  m_entries.filter->setEnabled(true);
  m_entries.list->setEnabled(true);
  const int count = m_viewModel->rowCount();
  m_entries.pagination->setSummary(I18n::tr("%n item(s)", nullptr, count));
  m_entries.add->setEnabled(m_viewModel->canAdd());
  m_entries.add->setToolTip(m_viewModel->additionHint());
  updateAddMenuState();
  updateRemoveButtonState();
}

void ExclusionListWidget::onFilterChanged(const QString& text) { m_entries.list->setFilterText(text.trimmed()); }

void ExclusionListWidget::onAddBrowse() {
  if (!m_viewModel->canAdd() || !m_viewModel->canBrowseFiles()) return;
  const QPointer self(this);
  const auto items = m_fileDialogs.openItems(
      this, {I18n::tr("Add files or folders"), dialogs::dialogBasePath(m_viewModel->driveLetter()), {}, {dialogs::dialogBasePath(m_viewModel->driveLetter())}});
  if (!self) return;
  QStringList paths;
  paths.reserve(items.size());
  for (const auto& item : items) paths.append(item.path);
  addSelectedPaths(paths);
}

void ExclusionListWidget::onAddRegistry() {
  if (!m_viewModel->canAdd()) return;
  emit registryPickerRequested();
}

void ExclusionListWidget::onAddManualPath() {
  if (!m_viewModel->canAdd()) return;
  const QPointer self(this);
  const auto model = m_viewModel;
  const auto entered = ManualExclusionDialog::prompt(model, this);
  if (!self || !entered) return;
  const auto result = model->addManualPath(*entered);
  if (!self) return;
  handleAddResult(result);
}

void ExclusionListWidget::addSelectedPath(const QString& selectedPath) { addSelectedPaths({selectedPath}); }

void ExclusionListWidget::addSelectedPaths(const QStringList& paths) {
  const QPointer self(this);
  const auto model = m_viewModel;
  const auto result = model->addSelectedPaths(paths);
  if (!self) return;
  handleAddResult(result);
}

void ExclusionListWidget::handleAddResult(const presentation::ExclusionListViewModel::AddPathsResult& result) {
  if (!result.warningBody.isEmpty()) {
    dialogs::warning(this, result.warningTitle, result.warningBody);
    return;
  }
  if (!result.addedAny && !result.duplicateDetail.isEmpty()) {
    if (!result.duplicateTarget.isEmpty()) {
      if (const auto* listModel = m_entries.list->model()) {
        for (int row = 0; row < listModel->rowCount(); ++row) {
          const auto index = listModel->index(row, 0);
          if (app::equalObjectNames(entryFullPath(index), result.duplicateTarget) ||
              app::equalObjectNames(index.data(presentation::PathRole).toString(), result.duplicateTarget)) {
            m_entries.list->selectionModel()->setCurrentIndex(index, QItemSelectionModel::ClearAndSelect);
            m_entries.list->scrollTo(index);
            break;
          }
        }
      }
    }
    emit selectionDetailChanged(result.duplicateDetail);
  }
}

void ExclusionListWidget::onRemove() {
  const auto indexes = m_entries.list->selectionModel()->selectedRows();
  const auto selection = selectedEntries();
  const auto action = m_viewModel->removalAction(indexes, selection);
  const bool restore = action != presentation::ExclusionListViewModel::RemovalAction::Remove;
  if (!(restore ? m_viewModel->restoreSelection(selection) : m_viewModel->removeSelection(selection))) {
    renderState();
    if (restore)
      dialogs::warning(
          this, action == presentation::ExclusionListViewModel::RemovalAction::UndoRemoval ? I18n::tr("Undo removal") : I18n::tr("Restore for next session"),
          m_viewModel->restorationRestriction(selection));
  }
}

QVector<presentation::ExclusionListViewModel::Selection> ExclusionListWidget::selectedEntries() const {
  QVector<presentation::ExclusionListViewModel::Selection> selection;
  for (auto indexes = m_entries.list->selectionModel()->selectedRows(); const auto& index : std::as_const(indexes)) {
    const QString path = index.data(presentation::PathRole).toString();
    std::optional<presentation::ExclusionListViewModel::PersistenceItem> persistence;
    const auto value = index.data(presentation::PersistenceRole);
    if (value.isValid()) persistence = static_cast<presentation::ExclusionListViewModel::PersistenceItem>(value.toInt());
    selection.append({path, persistence});
  }
  return selection;
}

void ExclusionListWidget::rebuild() {
  m_entries.list->clearSelection();
  m_entries.list->setCurrentIndex({});
  m_entries.list->viewport()->update();
  onFilterChanged(m_entries.filter->text());
  renderState();
}

void ExclusionListWidget::enablePersistFlag(presentation::ExclusionListViewModel::PersistenceItem item) { m_viewModel->enablePersistence(item); }

void ExclusionListWidget::updateAddMenuState() {
  const bool canAdd = m_viewModel->canAdd();
  if (m_addBrowseAct) {
    if (m_kind == Kind::File) {
      const bool canBrowse = m_viewModel->canBrowseFiles();
      m_addBrowseAct->setEnabled(canAdd && canBrowse);
      m_addBrowseAct->setToolTip(!canAdd      ? m_viewModel->additionHint()
                                 : !canBrowse ? I18n::tr("Browsing requires a drive letter. Enter a volume-relative path instead.")
                                              : I18n::tr("Browse and select files or folders to add to the exclusion list."));
    } else {
      m_addBrowseAct->setEnabled(canAdd);
      m_addBrowseAct->setToolTip(canAdd ? I18n::tr("Browse and select a registry key to add to the exclusion list.") : m_viewModel->additionHint());
    }
  }
  if (m_addManualAct) {
    m_addManualAct->setEnabled(canAdd);
    m_addManualAct->setToolTip(!canAdd                ? m_viewModel->additionHint()
                               : m_kind == Kind::File ? I18n::tr("Enter a file or folder path to add to the exclusion list.")
                                                      : I18n::tr("Enter a registry key path to add to the exclusion list."));
  }
  if (m_addDomainSecretAct)
    m_addDomainSecretAct->setEnabled(m_viewModel->canEnablePersistence(presentation::ExclusionListViewModel::PersistenceItem::DomainSecretKey));
  if (m_addTscalAct) m_addTscalAct->setEnabled(m_viewModel->canEnablePersistence(presentation::ExclusionListViewModel::PersistenceItem::Tscal));
}

void ExclusionListWidget::updateRemoveButtonState() {
  if (!m_entries.remove) return;
  const auto selected = m_entries.list->selectionModel()->selectedRows();
  const auto view = m_viewModel->removalPresentation(selected, selectedEntries());
  m_entries.remove->setEnabled(view.enabled);
  m_entries.renderRemoval(view.restore, view.label);
  m_entries.remove->setToolTip(view.toolTip);
}

}  // namespace uwf::ui

#include "moc_ExclusionListWidget.cpp"
