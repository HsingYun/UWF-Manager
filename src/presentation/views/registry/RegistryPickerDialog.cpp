// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/views/registry/RegistryPickerDialog.h"

#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QItemSelectionModel>
#include <QLineEdit>
#include <QPersistentModelIndex>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QTableView>
#include <QTreeView>
#include <QVBoxLayout>
#include <memory>
#include <utility>

#include "application/identity/contracts/ObjectIdentity.h"
#include "presentation/appearance/I18n.h"
#include "presentation/controls/clipboard/ClipboardText.h"
#include "presentation/controls/feedback/ContentHintBox.h"
#include "presentation/controls/feedback/ContentState.h"
#include "presentation/controls/inputs/LinkButton.h"
#include "presentation/controls/layout/FlowLayout.h"
#include "presentation/controls/layout/Surface.h"
#include "presentation/controls/navigation/CommandMenu.h"
#include "presentation/controls/tables/ItemDelegate.h"
#include "presentation/controls/tables/TablePresentation.h"
#include "presentation/controls/text/TextLabel.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/design/theme/DesignSystem.h"
#include "presentation/dialogs/DialogAppearance.h"
#include "presentation/dialogs/DialogLayout.h"
#include "presentation/dialogs/ModalExecution.h"
#include "presentation/models/ItemRoles.h"

namespace uwf::ui {

bool RegistryPickerDialog::requestRejection() {
  m_viewModel->cancel();
  return true;
}

RegistryPickerDialog::RegistryPickerDialog(std::shared_ptr<presentation::RegistryPickerViewModel> model, const QString& title, QWidget* parent)
    : PanelDialog(parent), m_viewModel(std::move(model)) {
  setWindowTitle(title);
  buildUi();
  expandMachineRoot();
}

void RegistryPickerDialog::buildUi() {
  setDescription(supportsValueSelection() ? I18n::tr("Select a key to operate on its subtree, or a named value to operate on that value only.")
                                          : I18n::tr("Select the registry key to exclude from UWF protection, including its subkeys and values."));
  auto* frame = new DialogLayout(this, DialogContent::Scrollable, QSize(design::panelWidth, design::panelHeight), QSize(720, 500));
  auto* root = frame->body();
  root->setSpacing(16);
  buildAddressBar(root);
  buildBrowserSplitter(root);
  buildSelectionSummary(root, frame);
  refreshSelectionLabels();
}

void RegistryPickerDialog::buildAddressBar(QVBoxLayout* root) {
  auto* address = new QHBoxLayout();
  address->setSpacing(10);
  m_addressBar = new QLineEdit(this);
  m_addressBar->setObjectName(QStringLiteral("registryAddress"));
  m_addressBar->setLayoutDirection(Qt::LeftToRight);
  m_addressBar->setPlaceholderText(I18n::tr("Enter HKLM\\SOFTWARE\\… and press Enter to navigate"));
  m_addressBar->setFixedHeight(36);
  auto addressFont = m_addressBar->font();
  addressFont.setFamilies(DesignSystem::monospaceFamilies());
  addressFont.setPixelSize(12);
  m_addressBar->setFont(addressFont);
  auto* go = new QPushButton(QIcon(QStringLiteral(":/icons/arrow.svg")), {}, this);
  setButtonRole(go, ButtonRole::Quiet);
  go->setObjectName(QStringLiteral("registryGoButton"));
  setAccessibleLabel(go, I18n::tr("Navigate to registry path"));
  go->setToolTip(I18n::tr("Navigate to registry path"));
  go->setFixedSize(36, 36);
  auto* refresh = new QPushButton(QIcon(QStringLiteral(":/icons/refresh.svg")), {}, this);
  refresh->setObjectName(QStringLiteral("registryRefreshButton"));
  setButtonRole(refresh, ButtonRole::Quiet);
  setAccessibleLabel(refresh, I18n::tr("Refresh"));
  refresh->setToolTip(I18n::tr("Refresh"));
  refresh->setFixedSize(36, 36);
  connect(go, &QPushButton::clicked, this, &RegistryPickerDialog::onAddressBarReturnPressed);
  connect(refresh, &QPushButton::clicked, this, &RegistryPickerDialog::onRefresh);
  address->addWidget(m_addressBar, 1);
  address->addWidget(go);
  address->addWidget(refresh);
  root->addLayout(address);
  connect(m_addressBar, &QLineEdit::returnPressed, this, &RegistryPickerDialog::onAddressBarReturnPressed);
  connect(m_addressBar, &QLineEdit::textChanged, this, [this](const QString& text) {
    if (!(m_pendingRefreshRestore && m_pendingRefreshRestore->valueName && m_viewModel->accessError())) clearNavigationNotice();
    if (text.isEmpty()) {
      m_pendingRefreshRestore.reset();
      m_exactAddressLookup.clear();
      m_viewModel->cancelNavigation();
      m_tree->clearSelection();
      m_valueTable->clearSelection();
      refreshSelectionLabels();
      updateOkButton();
    }
  });
}

void RegistryPickerDialog::buildBrowserSplitter(QVBoxLayout* root) {
  auto* surface = new Surface(design::Color::Surface, this);
  surface->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Ignored);
  surface->setBorder(Qt::LeftEdge | Qt::TopEdge | Qt::RightEdge | Qt::BottomEdge, 6);
  surface->setClipContent(true);
  auto* surfaceLayout = new QHBoxLayout(surface);
  surfaceLayout->setContentsMargins(1, 1, 1, 1);
  surfaceLayout->setSpacing(0);
  auto* split = new QSplitter(Qt::Horizontal, surface);
  surface->setMinimumHeight(210);
  split->setChildrenCollapsible(false);
  m_tree = new QTreeView(split);
  m_tree->setObjectName(QStringLiteral("registryTree"));
  setThinScrollBar(m_tree->verticalScrollBar(), true);
  setThinScrollBar(m_tree->horizontalScrollBar(), true);
  setSoftSurface(m_tree, true);
  m_tree->setHeaderHidden(true);
  m_tree->setUniformRowHeights(true);
  m_tree->setIndentation(16);
  m_tree->setIconSize(QSize(16, 16));
  m_tree->setSelectionMode(QAbstractItemView::SingleSelection);
  m_tree->setMouseTracking(true);
  m_tree->setModel(m_viewModel.get());
  auto* treeDelegate = new ItemDelegate(m_tree);
  treeDelegate->setRowHeight(32);
  m_tree->setItemDelegate(treeDelegate);
  auto treeFont = m_tree->font();
  treeFont.setPixelSize(12);
  m_tree->setFont(treeFont);
  m_tree->setEditTriggers(QAbstractItemView::NoEditTriggers);
  m_tree->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(m_tree, &QWidget::customContextMenuRequested, this, [this](const QPoint& point) {
    const auto index = m_tree->indexAt(point);
    if (!index.isValid()) return;
    OwnedModal<CommandMenu> menu(this);
    const auto path = index.data(presentation::PathRole).toString();
    menu->addAction(QIcon(QStringLiteral(":/icons/copy.svg")), I18n::tr("Copy path"), menu.get(), [path] { static_cast<void>(writeClipboardText(path)); });
    const QPersistentModelIndex persistent(index);
    auto* expand = menu->addAction(QIcon(QStringLiteral(":/icons/chevron.svg")), m_tree->isExpanded(index) ? I18n::tr("Collapse") : I18n::tr("Expand"),
                                   menu.get(), [this, persistent] {
                                     if (persistent.isValid()) m_tree->setExpanded(persistent, !m_tree->isExpanded(persistent));
                                   });
    expand->setEnabled(m_viewModel->hasChildren(index));
    menu->exec(m_tree->viewport()->mapToGlobal(point));
  });
  connect(m_tree, &QTreeView::expanded, this, [this](const QModelIndex& index) {
    if (m_tree->isExpanded(index)) m_viewModel->loadChildren(index);
  });
  connect(m_tree->selectionModel(), &QItemSelectionModel::selectionChanged, this, &RegistryPickerDialog::onTreeSelectionChanged);
  connect(m_viewModel.get(), &presentation::RegistryPickerViewModel::rootsLoaded, this, &RegistryPickerDialog::expandMachineRoot);
  connect(m_viewModel.get(), &presentation::RegistryPickerViewModel::navigationStateChanged, this, &RegistryPickerDialog::updateOkButton);
  connect(m_viewModel.get(), &presentation::RegistryPickerViewModel::navigationFinished, this,
          [this](const presentation::RegistryPickerViewModel::NavigationResult& result) {
            using NavStatus = presentation::RegistryPickerViewModel::NavigationResult::Status;
            const auto& current = result.index;
            const QString lookup = std::exchange(m_exactAddressLookup, QString{});
            const bool restoringRefresh = m_pendingRefreshRestore.has_value();
            const bool accessFailedOnRestore = restoringRefresh && result.status == NavStatus::AccessFailed;
            if (!current.isValid() || !m_viewModel->flags(current).testFlag(Qt::ItemIsSelectable) || accessFailedOnRestore) {
              m_pendingRefreshRestore.reset();
              {
                const QScopedValueRollback applying(m_applyingNavigation, true);
                m_tree->selectionModel()->clear();
                if (m_valueTable) m_valueTable->selectionModel()->clear();
              }
              if (current.isValid()) {
                for (auto ancestor = current.parent(); ancestor.isValid(); ancestor = ancestor.parent()) m_tree->expand(ancestor);
                m_tree->scrollTo(current);
              }
              if (result.status == NavStatus::AccessFailed) {
                const QString target = !result.failedKey.isEmpty() ? result.failedKey : lookup;
                const QString detail = result.errorMessage.isEmpty() ? I18n::tr("Unable to access this registry key") : result.errorMessage;
                m_navigationNotice = target.isEmpty() ? I18n::tr("Failed to enumerate registry keys: %1").arg(detail)
                                                      : I18n::tr("Unable to access registry key %1: %2").arg(target, detail);
              } else if (result.status == NavStatus::Resolved && current.isValid() && !lookup.isEmpty()) {
                m_navigationNotice = I18n::tr("This registry key cannot be selected in this mode: %1").arg(current.data(presentation::PathRole).toString());
              } else if (!lookup.isEmpty()) {
                m_navigationNotice = I18n::tr("Registry key not found: %1").arg(lookup);
              } else if (restoringRefresh) {
                m_navigationNotice = I18n::tr("The previously selected registry key is no longer available.");
              }
              refreshSelectionLabels();
              updateOkButton();
              return;
            }
            const QString resolvedPath = current.data(presentation::PathRole).toString();
            if (m_pendingRefreshRestore && (!m_pendingRefreshRestore->valueName || !app::equalObjectNames(resolvedPath, m_pendingRefreshRestore->key)))
              m_pendingRefreshRestore.reset();
            m_navigationNotice.clear();
            for (auto ancestor = current.parent(); ancestor.isValid(); ancestor = ancestor.parent()) m_tree->expand(ancestor);
            {
              const QScopedValueRollback applying(m_applyingNavigation, true);
              m_tree->setCurrentIndex(current);
            }
            m_tree->scrollTo(current);
            syncAddressBar();
            refreshSelectionLabels();
            updateOkButton();
            tryRestoreRefreshedValue();
          });
  connect(m_viewModel.get(), &presentation::RegistryPickerViewModel::childrenLoadFailed, this,
          [this](const QModelIndex& index, const QString&) { m_tree->collapse(index); });
  split->addWidget(m_tree);
  m_details = new QStackedWidget(split);
  m_details->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Ignored);
  m_valueTable = new QTableView(m_details);
  m_valueTable->setObjectName(QStringLiteral("registryValues"));
  m_valueTable->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(m_valueTable, &QWidget::customContextMenuRequested, this, [this](const QPoint& point) {
    const auto index = m_valueTable->indexAt(point);
    if (!index.isValid()) return;
    OwnedModal<CommandMenu> menu(this);
    const auto name = index.siblingAtColumn(0).data().toString();
    menu->addAction(QIcon(QStringLiteral(":/icons/copy.svg")), I18n::tr("Copy name"), menu.get(), [name] { static_cast<void>(writeClipboardText(name)); });
    const auto path = currentKeyPath();
    menu->addAction(QIcon(QStringLiteral(":/icons/copy.svg")), I18n::tr("Copy path"), menu.get(), [path] { static_cast<void>(writeClipboardText(path)); });
    menu->exec(m_valueTable->viewport()->mapToGlobal(point));
  });
  m_valueTable->setModel(&m_viewModel->valueModel());
  configureReportTable(m_valueTable, {.selectionMode = supportsValueSelection() ? QAbstractItemView::SingleSelection : QAbstractItemView::NoSelection,
                                      .rowHeight = 38,
                                      .clearSelectionOnBlankClick = supportsValueSelection()});
  m_valueTable->setMouseTracking(true);
  auto* header = m_valueTable->horizontalHeader();
  header->setSectionResizeMode(QHeaderView::Interactive);
  header->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
  header->resizeSection(0, 145);
  header->resizeSection(1, 112);
  header->setStretchLastSection(true);
  connect(m_valueTable->selectionModel(), &QItemSelectionModel::selectionChanged, this, &RegistryPickerDialog::onValueSelectionChanged);
  m_valueTable->viewport()->setMouseTracking(true);
  m_details->addWidget(m_valueTable);
  m_accessError = new ContentState(m_details, ContentState::ScrollMode::SelfManaged);
  m_accessError->setObjectName(QStringLiteral("registryAccessError"));
  m_accessError->setText(I18n::tr("Unable to access this registry key"), I18n::tr("Choose another key, or check access permissions and try again."));
  m_accessError->setIcon(QIcon(QStringLiteral(":/icons/lock.svg")), design::Color::Danger);
  m_accessError->setAction(I18n::tr("Retry"), QIcon(QStringLiteral(":/icons/refresh.svg")));
  connect(m_accessError, &ContentState::actionRequested, this, &RegistryPickerDialog::onRefresh);
  auto* error = new QWidget(m_accessError);
  auto* errorLayout = new QVBoxLayout(error);
  errorLayout->setContentsMargins(0, 0, 0, 0);
  errorLayout->setSpacing(6);
  m_errorPath = new ContentHintBox(error);
  m_errorPath->setObjectName(QStringLiteral("registryAccessErrorPath"));
  m_errorPath->setLayoutDirection(Qt::LeftToRight);
  m_errorPath->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
  m_errorDetail = new ContentHintBox(error);
  m_errorDetail->setObjectName(QStringLiteral("registryAccessErrorDetail"));
  m_errorDetail->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
  errorLayout->addWidget(m_errorPath);
  errorLayout->addWidget(m_errorDetail);
  m_accessError->setDetails(error);
  m_details->addWidget(m_accessError);
  connect(m_viewModel.get(), &presentation::RegistryPickerViewModel::accessStateChanged, this, &RegistryPickerDialog::renderAccessState);
  renderAccessState();
  split->addWidget(m_details);
  split->setStretchFactor(0, 0);
  split->setStretchFactor(1, 1);
  split->setSizes({232, 798});
  surfaceLayout->addWidget(split);
  root->addWidget(surface, 1);
}

void RegistryPickerDialog::buildSelectionSummary(QVBoxLayout* root, DialogLayout* frame) {
  auto* selection = new Surface(design::Color::SurfaceSoft, this);
  selection->setBorder(Qt::LeftEdge | Qt::TopEdge | Qt::RightEdge | Qt::BottomEdge, 6);
  root->addWidget(selection);
  selection->setObjectName(QStringLiteral("registrySelection"));
  selection->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
  auto* selected = new QHBoxLayout(selection);
  selected->setContentsMargins(14, 12, 14, 12);
  selected->setSpacing(14);
  auto* selectionCaption = new TextLabel(I18n::tr("Current selection"), TextStyle::Caption, selection);
  selectionCaption->setColorRole(design::Color::Muted);
  selected->addWidget(selectionCaption, 0, Qt::AlignTop);
  auto* description = new QVBoxLayout();
  description->setSpacing(3);
  m_keyLabel = new TextLabel({}, TextStyle::Caption, selection);
  m_keyLabel->setObjectName(QStringLiteral("registrySelectionPath"));
  m_keyLabel->setElideMode(Qt::ElideMiddle);
  m_keyLabel->setVerticalReference(TextVerticalReference::FontMetrics);
  m_keyLabel->setColorRole(design::Color::Muted);
  auto keyFont = m_keyLabel->font();
  keyFont.setFamilies(DesignSystem::monospaceFamilies());
  m_keyLabel->setFont(keyFont);
  m_keyLabel->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(m_keyLabel, &QWidget::customContextMenuRequested, this, [this](const QPoint& point) {
    OwnedModal<CommandMenu> menu(m_keyLabel);
    auto* copy = menu->addAction(QIcon(QStringLiteral(":/icons/copy.svg")), I18n::tr("Copy path"));
    connect(copy, &QAction::triggered, menu.get(), [this] { static_cast<void>(writeClipboardText(currentKeyPath())); });
    menu->exec(m_keyLabel->mapToGlobal(point));
  });
  description->addWidget(m_keyLabel);
  auto* scopeHost = new QWidget(selection);
  auto* scope = new FlowLayout(scopeHost);
  scope->setContentsMargins(0, 0, 0, 0);
  scope->setSpacing(6);
  m_valueLabel = new TextLabel({}, TextStyle::Eyebrow, selection);
  m_valueLabel->setObjectName(QStringLiteral("registrySelectionScope"));
  m_valueLabel->setElideMode(Qt::ElideMiddle);
  m_valueLabel->setVerticalReference(TextVerticalReference::FontMetrics);
  m_valueLabel->setColorRole(design::Color::Faint);
  m_valueLabel->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(m_valueLabel, &QWidget::customContextMenuRequested, this, [this](const QPoint& point) {
    OwnedModal<CommandMenu> menu(m_valueLabel);
    auto* copy = menu->addAction(QIcon(QStringLiteral(":/icons/copy.svg")), I18n::tr("Copy selection"));
    connect(copy, &QAction::triggered, menu.get(), [this] {
      const auto value = currentValueName();
      static_cast<void>(writeClipboardText(currentKeyPath() + (value ? u'\n' + (value->isEmpty() ? I18n::tr("(Default)") : *value) : QString{})));
    });
    menu->exec(m_valueLabel->mapToGlobal(point));
  });
  scope->addWidget(m_valueLabel);
  m_wholeKey = createLinkButton(I18n::tr("Use the whole key, including all subkeys"), {}, selection, {.iconSize = 0, .fixedHeight = 30});
  connect(m_wholeKey, &QPushButton::clicked, m_valueTable, &QTableView::clearSelection);
  scope->addWidget(m_wholeKey);
  description->addWidget(scopeHost);
  selected->addLayout(description, 1);
  auto* buttons = new QDialogButtonBox(this);
  m_okBtn = buttons->addButton(supportsValueSelection() ? I18n::tr("Select this registry key") : I18n::tr("Add exclusion"), QDialogButtonBox::AcceptRole);
  buttons->addButton(I18n::tr("Cancel"), QDialogButtonBox::RejectRole);
  m_okBtn->setEnabled(false);
  setDialogAction(m_okBtn, DialogAction::Primary);
  connect(buttons, &QDialogButtonBox::accepted, this, [this] {
    m_viewModel->accept(currentKeyPath(), currentValueName());
    if (m_viewModel->selection()) accept();
  });
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  frame->setActions(buttons);
}

void RegistryPickerDialog::expandMachineRoot() {
  for (int row = 0; row < m_viewModel->rowCount(); ++row) {
    const auto index = m_viewModel->index(row, 0);
    if (index.data().toString() == QLatin1String("HKEY_LOCAL_MACHINE")) m_tree->expand(index);
  }
}

void RegistryPickerDialog::populateRootHives() {
  m_tree->clearSelection();
  m_viewModel->resetTree();
}

void RegistryPickerDialog::onRefresh() {
  const QString currentPath = currentKeyPath();
  auto currentValue = currentValueName();
  if (!currentValue && m_pendingRefreshRestore && m_pendingRefreshRestore->valueName && app::equalObjectNames(currentPath, m_pendingRefreshRestore->key))
    currentValue = m_pendingRefreshRestore->valueName;
  m_exactAddressLookup.clear();
  m_navigationNotice.clear();
  m_pendingRefreshRestore.reset();
  populateRootHives();
  if (!currentPath.isEmpty()) {
    m_pendingRefreshRestore = RefreshRestore{currentPath, currentValue};
    // Deletion mode and explicit value selections require exact restoration so
    // refresh never silently broadens a target to a parent key or whole subtree.
    const auto mode = (m_viewModel->mode() == Mode::DeleteValue || currentValue.has_value())
                          ? presentation::RegistryPickerViewModel::NavigationMode::Exact
                          : presentation::RegistryPickerViewModel::NavigationMode::FallbackToAncestor;
    navigateTo(currentPath, mode);
    updateOkButton();
  }
}

void RegistryPickerDialog::syncAddressBar() {
  const QString key = currentKeyPath();
  // Programmatic address updates do not trigger keyboard navigation.
  if (!key.isEmpty() && m_addressBar->text() != key) {
    const QSignalBlocker block(m_addressBar);
    m_addressBar->setText(key);
  }
}

void RegistryPickerDialog::onTreeSelectionChanged() {
  if (!m_applyingNavigation) {
    m_pendingRefreshRestore.reset();
    m_exactAddressLookup.clear();
    m_navigationNotice.clear();
    m_viewModel->cancelNavigation();
  }
  syncAddressBar();
  refreshValueTable(currentKeyPath());
  refreshSelectionLabels();
  updateOkButton();
}

void RegistryPickerDialog::onValueSelectionChanged() {
  if (!m_applyingNavigation) m_pendingRefreshRestore.reset();
  refreshSelectionLabels();
  updateOkButton();
}

void RegistryPickerDialog::clearNavigationNotice() {
  if (m_navigationNotice.isEmpty()) return;
  m_navigationNotice.clear();
  refreshSelectionLabels();
}

void RegistryPickerDialog::tryRestoreRefreshedValue() {
  if (!m_pendingRefreshRestore || !m_pendingRefreshRestore->valueName || m_viewModel->navigating() || m_viewModel->valuesLoading()) return;
  if (!app::equalObjectNames(currentKeyPath(), m_pendingRefreshRestore->key)) {
    m_pendingRefreshRestore.reset();
    updateOkButton();
    return;
  }
  if (const auto& error = m_viewModel->accessError()) {
    // Keep the tree selection, error details, and Retry action intact while
    // retaining m_pendingRefreshRestore so OK stays disabled (never broadening
    // to whole-key selection) and Retry can re-attempt restoring the exact value.
    const QString target = error->key.isEmpty() ? m_pendingRefreshRestore->key : error->key;
    const QString detail = error->message.isEmpty() ? I18n::tr("Unable to access this registry key") : error->message;
    m_navigationNotice = I18n::tr("Unable to access registry key %1: %2").arg(target, detail);
    refreshSelectionLabels();
    updateOkButton();
    return;
  }
  const auto restore = std::exchange(m_pendingRefreshRestore, std::nullopt);
  const auto& values = m_viewModel->valueModel();
  for (int row = 0; row < values.rowCount(); ++row) {
    const auto index = values.index(row, 0);
    if (!index.flags().testFlag(Qt::ItemIsSelectable)) continue;
    if (app::equalObjectNames(index.data(presentation::RegistryValueModel::NameRole).toString(), *restore->valueName)) {
      m_navigationNotice.clear();
      const QScopedValueRollback applying(m_applyingNavigation, true);
      m_valueTable->selectRow(row);
      m_valueTable->scrollTo(index);
      return;
    }
  }
  {
    const QScopedValueRollback applying(m_applyingNavigation, true);
    m_tree->selectionModel()->clear();
    if (m_valueTable) m_valueTable->selectionModel()->clear();
  }
  m_navigationNotice = I18n::tr("The previously selected registry value is no longer available.");
  refreshSelectionLabels();
  updateOkButton();
}

void RegistryPickerDialog::refreshValueTable(const QString& keyPath) {
  if (!m_valueTable) return;
  m_viewModel->loadValues(keyPath);
}

void RegistryPickerDialog::renderAccessState() {
  const auto& error = m_viewModel->accessError();
  if (!error) {
    m_errorPath->clear();
    m_errorDetail->clear();
    m_details->setCurrentWidget(m_valueTable);
  } else {
    if (m_errorPath->toPlainText() != error->key) m_errorPath->setPlainText(error->key);
    const QString detail =
        (error->operation == presentation::RegistryPickerViewModel::AccessError::Operation::Keys ? I18n::tr("Failed to enumerate registry keys: %1")
                                                                                                 : I18n::tr("Failed to read registry values: %1"))
            .arg(error->message);
    if (m_errorDetail->toPlainText() != detail) m_errorDetail->setPlainText(detail);
    m_details->setCurrentWidget(m_accessError);
  }
  tryRestoreRefreshedValue();
  updateOkButton();
}

void RegistryPickerDialog::onAddressBarReturnPressed() {
  const QString raw = m_addressBar->text();
  if (raw.isEmpty()) return;
  m_pendingRefreshRestore.reset();
  m_navigationNotice.clear();
  m_exactAddressLookup = raw;
  navigateTo(raw, presentation::RegistryPickerViewModel::NavigationMode::Exact);
}

void RegistryPickerDialog::navigateTo(const QString& keyPath, const presentation::RegistryPickerViewModel::NavigationMode mode) {
  m_viewModel->navigateTo(keyPath, mode);
}

void RegistryPickerDialog::refreshSelectionLabels() {
  const QString key = currentKeyPath();
  m_keyLabel->setText(key.isEmpty() ? I18n::tr("No registry key selected") : key);
  m_keyLabel->setToolTip(key);
  const auto value = currentValueName();
  const bool selectedValue = supportsValueSelection() && value.has_value();
  const bool restoreBlockedByError = m_pendingRefreshRestore && m_pendingRefreshRestore->valueName && m_viewModel->accessError();
  const bool showNotice = (key.isEmpty() || restoreBlockedByError) && !m_navigationNotice.isEmpty();
  const QString scope = showNotice                  ? m_navigationNotice
                        : key.isEmpty()             ? I18n::tr("Select an available subkey")
                        : !supportsValueSelection() ? I18n::tr("Global registry exclusion · includes subkeys")
                        : selectedValue
                            ? value->isEmpty() ? I18n::tr("Default value · this value only") : I18n::tr("Named value: %1 · this value only").arg(*value)
                            : I18n::tr("Whole key and all subkeys · recursive");
  m_valueLabel->setColorRole(showNotice ? design::Color::Warning : design::Color::Faint);
  m_valueLabel->setText(scope);
  m_valueLabel->setToolTip(scope);
  m_wholeKey->setVisible(selectedValue);
  if (supportsValueSelection()) m_okBtn->setText(selectedValue ? I18n::tr("Select this registry value") : I18n::tr("Select this registry key"));
}

void RegistryPickerDialog::updateOkButton() {
  if (!m_okBtn) return;
  if (m_pendingRefreshRestore && m_pendingRefreshRestore->valueName) {
    m_okBtn->setEnabled(false);
    return;
  }
  m_okBtn->setEnabled(m_viewModel->canAccept(currentKeyPath(), currentValueName()));
}

QString RegistryPickerDialog::currentKeyPath() const {
  const auto indexes = m_tree->selectionModel()->selectedRows();
  return indexes.isEmpty() ? QString{} : indexes.front().data(presentation::PathRole).toString();
}

std::optional<QString> RegistryPickerDialog::currentValueName() const {
  if (!supportsValueSelection() || !m_valueTable) return {};
  const auto indexes = m_valueTable->selectionModel()->selectedRows();
  return indexes.isEmpty() ? std::nullopt : std::optional{indexes.front().data(presentation::RegistryValueModel::NameRole).toString()};
}

void RegistryPickerDialog::setAvailabilityChecker(AvailabilityChecker checker) {
  m_viewModel->setAvailabilityChecker(std::move(checker));
  // Availability changes require rebuilding node flags and expansion placeholders.
  populateRootHives();
  updateOkButton();
}

void RegistryPickerDialog::preselectKey(const QString& key) {
  if (key.isEmpty()) return;
  m_pendingRefreshRestore.reset();
  m_exactAddressLookup.clear();
  m_navigationNotice.clear();
  m_addressBar->setText(key);
  navigateTo(key);
}

std::optional<RegistryPickerDialog::Result> RegistryPickerDialog::pick(std::shared_ptr<presentation::RegistryPickerViewModel> model, const QString& title,
                                                                       QWidget* parent, AvailabilityChecker checker, const QString& preselectKey) {
  OwnedModal<RegistryPickerDialog> dlg(std::move(model), title, parent);
  if (checker) dlg->setAvailabilityChecker(std::move(checker));
  if (!preselectKey.isEmpty()) dlg->preselectKey(preselectKey);
  if (dlg->exec() != QDialog::Accepted || !dlg) return std::nullopt;
  return dlg->selection();
}

}  // namespace uwf::ui

#include "moc_RegistryPickerDialog.cpp"
