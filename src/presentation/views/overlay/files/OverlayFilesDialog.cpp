// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/views/overlay/files/OverlayFilesDialog.h"

#include <QDateTime>
#include <QDialogButtonBox>
#include <QDir>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QItemSelectionModel>
#include <QPointer>
#include <QPushButton>
#include <QShortcut>
#include <QStackedWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <limits>
#include <utility>

#include "presentation/appearance/I18n.h"
#include "presentation/controls/clipboard/ClipboardText.h"
#include "presentation/controls/feedback/ContentHintBox.h"
#include "presentation/controls/feedback/ContentState.h"
#include "presentation/controls/feedback/StatusBadge.h"
#include "presentation/controls/inputs/LinkButton.h"
#include "presentation/controls/layout/AlignedGraphic.h"
#include "presentation/controls/layout/FlexibleColumnLayout.h"
#include "presentation/controls/layout/Surface.h"
#include "presentation/controls/navigation/CommandMenu.h"
#include "presentation/controls/navigation/Disclosure.h"
#include "presentation/controls/pagination/PaginationBar.h"
#include "presentation/controls/tables/PagedTableView.h"
#include "presentation/controls/tables/RecordInspector.h"
#include "presentation/controls/text/IconView.h"
#include "presentation/controls/text/TextLabel.h"
#include "presentation/dialogs/DialogLayout.h"
#include "presentation/dialogs/Dialogs.h"
#include "presentation/dialogs/InformationDialog.h"
#include "presentation/dialogs/ModalExecution.h"
#include "presentation/models/ItemRoles.h"
#include "presentation/models/PageProxyModel.h"
#include "presentation/viewmodels/common/ByteFormat.h"

namespace uwf::ui {
OverlayFilesDialog::OverlayFilesDialog(std::shared_ptr<presentation::OverlayFilesViewModel> model, dialogs::FileDialogProvider& fileDialogs, QWidget* parent)
    : PanelDialog(parent),
      m_fileDialogs(fileDialogs),
      m_viewModel(std::move(model)),
      m_pages(new presentation::PageProxyModel(this)),
      m_content(new QStackedWidget(this)),
      m_records(new QWidget(m_content)),
      m_state(new ContentState(m_content, ContentState::ScrollMode::HostManaged)) {
  setWindowTitle(I18n::tr("View overlay"));
  setDescription(I18n::tr("View the file diagnostic snapshot for %1.").arg(m_viewModel->driveLetter()));
  auto* frame = new DialogLayout(this, DialogContent::Scrollable, QSize(1096, 754), QSize(720, 500));
  frame->body()->addWidget(m_content, 1);
  m_content->addWidget(m_records);
  m_content->addWidget(m_state);
  auto* body = new FlexibleColumnLayout(m_records);
  body->setContentsMargins(0, 0, 0, 0);
  body->setSpacing(15);
  auto* toolbar = new QHBoxLayout();
  toolbar->setSpacing(8);
  toolbar->addWidget(new IconView(QIcon(QStringLiteral(":/icons/disk.svg")), 17, design::Color::Muted, m_records));
  auto* disk = new TextLabel({}, TextStyle::Body, m_records);
  I18n::bind(disk, [this, disk] { disk->setText(I18n::tr("Local disk (%1)").arg(m_viewModel->driveLetter())); });
  toolbar->addWidget(disk);
  toolbar->addStretch();
  auto* badge = new StatusBadge(m_records);
  badge->setText(I18n::tr("Diagnostic snapshot"));
  I18n::bind(badge, [badge] { badge->setText(I18n::tr("Diagnostic snapshot")); });
  toolbar->addWidget(badge);
  body->addLayout(toolbar);
  auto* note = new QHBoxLayout();
  note->setSpacing(9);
  auto* warning =
      new TextLabel(I18n::tr("The list may omit files or include files already committed. Do not use it as a commit list."), TextStyle::Caption, m_records);
  warning->setWordWrap(true);
  warning->setObjectName(QStringLiteral("overlayDiagnosticHint"));
  I18n::bind(warning, [warning] { warning->setText(I18n::tr("The list may omit files or include files already committed. Do not use it as a commit list.")); });
  warning->setColorRole(design::Color::Muted);
  warning->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);
  auto* warningIcon = new IconView(QIcon(QStringLiteral(":/icons/info.svg")), 17, design::Color::Muted, m_records);
  warningIcon->setObjectName(QStringLiteral("overlayDiagnosticHintIcon"));
  note->addWidget(new AlignedGraphic(warningIcon, warning, m_records));
  note->addWidget(warning);
  auto* scope = createLinkButton(I18n::tr("Snapshot details"), {}, m_records, {.fixedHeight = 20});
  I18n::bind(scope, [scope] { scope->setText(I18n::tr("Snapshot details")); });
  note->addWidget(scope, 0, Qt::AlignTop);
  note->addStretch();
  connect(scope, &QPushButton::clicked, this, &OverlayFilesDialog::showSnapshotScope);
  body->addLayout(note);
  m_pages->setSourceModel(m_viewModel.get());
  auto* tableHost = new Surface(design::Color::Surface, m_records);
  tableHost->setBorder(Qt::LeftEdge | Qt::TopEdge | Qt::RightEdge | Qt::BottomEdge, 6);
  tableHost->setClipContent(true);
  auto* tableLayout = new QVBoxLayout(tableHost);
  tableLayout->setContentsMargins(1, 1, 1, 1);
  m_table = new PagedTableView(*m_pages, design::overlayRowHeight, tableHost);
  m_table->setObjectName(QStringLiteral("overlayFilesTable"));
  m_table->setIconSize({17, 17});
  m_table->setSelectionMode(QAbstractItemView::SingleSelection);
  m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
  m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Interactive);
  m_table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Interactive);
  m_table->setColumnWidth(1, 98);
  m_table->setColumnWidth(2, 92);
  tableLayout->addWidget(m_table);
  body->addWidget(tableHost, 1);
  m_inspector = new RecordInspector({}, 2, m_records);
  auto* reveal = m_inspector->addAction(I18n::tr("Open containing folder"), QIcon(QStringLiteral(":/icons/folder.svg")));
  I18n::bind(reveal, [reveal] { reveal->setText(I18n::tr("Open containing folder")); });
  m_commitButton = m_inspector->addAction(I18n::tr("Commit changes…"), QIcon(QStringLiteral(":/icons/apply.svg")));
  m_commitButton->setObjectName(QStringLiteral("overlayCommitButton"));
  m_selectedPath = m_inspector->textView();
  m_selectedPath->setObjectName(QStringLiteral("overlaySelectedPath"));
  body->addWidget(m_inspector);
  body->setPagedDetails(tableHost, m_table, m_inspector, design::overlayRowHeight);
  m_pagination = new PaginationBar(*m_pages, m_records, TextStyle::Caption);
  body->addWidget(m_pagination);

  auto* details = new Disclosure(I18n::tr("Error details and suggestions"), m_state);
  details->setObjectName(QStringLiteral("overlayErrorDisclosure"));
  auto* errorContent = new QWidget(details);
  auto* errorLayout = new FlexibleColumnLayout(errorContent);
  errorLayout->setContentsMargins(0, 12, 0, 0);
  errorLayout->setSpacing(10);
  m_errorHint = new TextLabel({}, TextStyle::Caption, errorContent);
  m_errorHint->setObjectName(QStringLiteral("overlayErrorHint"));
  m_errorHint->setWordWrap(true);
  m_errorHint->setColorRole(design::Color::Muted);
  m_errorHint->setLineHeight(1.7);
  errorLayout->addWidget(m_errorHint);
  m_errorText = new ContentHintBox(errorContent);
  m_errorText->setObjectName(QStringLiteral("overlayErrorDetails"));
  m_errorText->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
  auto errorFont = m_errorText->font();
  errorFont.setPixelSize(12);
  m_errorText->setFont(errorFont);
  m_errorText->setLineHeight(20.4);
  errorLayout->addWidget(m_errorText);
  details->setContent(errorContent);
  m_state->setDetails(details);
  m_errorDisclosure = details;
  auto* leading = new QDialogButtonBox(this);
  m_refreshButton = leading->addButton(I18n::tr("Refresh"), QDialogButtonBox::ActionRole);
  m_refreshButton->setObjectName(QStringLiteral("overlayRefreshButton"));
  m_refreshButton->setIcon(QIcon(QStringLiteral(":/icons/refresh.svg")));
  m_exportButton = leading->addButton(I18n::tr("Export list"), QDialogButtonBox::ActionRole);
  m_exportButton->setIcon(QIcon(QStringLiteral(":/icons/export.svg")));
  auto* trailing = new QDialogButtonBox(this);
  auto* close = trailing->addButton(I18n::tr("Close"), QDialogButtonBox::RejectRole);
  close->setDefault(true);
  frame->setActions(trailing, leading);
  connect(trailing, &QDialogButtonBox::rejected, this, &QDialog::reject);
  connect(this, &QDialog::finished, m_viewModel.get(), &presentation::OverlayFilesViewModel::cancelLoading);
  const auto reload = [this] {
    if (!m_viewModel->loading() && m_viewModel->reloadAllowed()) m_viewModel->startLoading();
  };
  connect(m_refreshButton, &QPushButton::clicked, this, reload);
  auto* refreshShortcut = new QShortcut(QKeySequence(Qt::Key_F5), this);
  connect(refreshShortcut, &QShortcut::activated, this, reload);
  connect(m_exportButton, &QPushButton::clicked, this, &OverlayFilesDialog::onExportClicked);
  connect(m_viewModel.get(), &presentation::OverlayFilesViewModel::exportStarted, this, [this] { m_exportButton->setEnabled(false); });
  connect(m_viewModel.get(), &presentation::OverlayFilesViewModel::exportFinished, this, [this](const QString& path, qsizetype count, const QString& error) {
    m_exportButton->setEnabled(m_viewModel->canExport());
    if (!error.isEmpty()) {
      dialogs::warning(this, I18n::tr("Export failed"), error);
      return;
    }
    dialogs::information(this, I18n::tr("Export finished"),
                         I18n::tr("Saved %n entry(s) to:\n%1", nullptr, static_cast<int>(std::min<qsizetype>(count, std::numeric_limits<int>::max())))
                             .arg(QDir::toNativeSeparators(path)));
  });
  connect(reveal, &QPushButton::clicked, this, [this] { openContainingFolder(m_table->currentIndex().data(presentation::PathRole).toString()); });
  connect(m_commitButton, &QPushButton::clicked, this, [this] { m_viewModel->requestCommit(m_table->currentIndex().data(presentation::PathRole).toString()); });
  connect(m_viewModel.get(), &presentation::OverlayFilesViewModel::commitFileRequested, this, &OverlayFilesDialog::commitFileRequested);
  connect(m_viewModel.get(), &presentation::OverlayFilesViewModel::commitAvailabilityChanged, this, &OverlayFilesDialog::renderSelection);
  connect(m_table->selectionModel(), &QItemSelectionModel::currentChanged, this, [this] { renderSelection(); });
  m_table->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(m_table, &QWidget::customContextMenuRequested, this, &OverlayFilesDialog::onContextMenu);
  connect(m_viewModel.get(), &presentation::OverlayFilesViewModel::loadingStarted, this, &OverlayFilesDialog::renderPage);
  connect(m_viewModel.get(), &presentation::OverlayFilesViewModel::loadingStopped, this, &OverlayFilesDialog::renderPage);
  connect(m_viewModel.get(), &presentation::OverlayFilesViewModel::entriesLoaded, this, [this] {
    if (!m_table->currentIndex().isValid() && m_pages->rowCount() > 0) m_table->selectRow(0);
  });
  connect(m_state, &ContentState::actionRequested, this, [this] {
    if (m_viewModel->loading())
      m_viewModel->cancelLoading();
    else if (m_viewModel->reloadAllowed())
      m_viewModel->startLoading();
  });
  m_viewModel->startLoading();
  I18n::bind(this, [this, close] {
    setWindowTitle(I18n::tr("View overlay"));
    setDescription(I18n::tr("View the file diagnostic snapshot for %1.").arg(m_viewModel->driveLetter()));
    m_commitButton->setText(I18n::tr("Commit changes…"));
    m_refreshButton->setText(I18n::tr("Refresh"));
    m_exportButton->setText(I18n::tr("Export list"));
    close->setText(I18n::tr("Close"));
    m_errorDisclosure->toggleButton()->setText(I18n::tr("Error details and suggestions"));
    m_viewModel->retranslate();
    renderPage();
  });
}
OverlayFilesDialog::~OverlayFilesDialog() = default;

void OverlayFilesDialog::showSnapshotScope() {
  OwnedModal<InformationDialog> dialog(this);
  dialog->setObjectName(QStringLiteral("overlaySnapshotScopeDialog"));
  dialog->setWindowTitle(I18n::tr("Overlay snapshot scope"));
  dialog->setHeaderStyle(DialogWindow::HeaderStyle::Message);
  auto* frame = new DialogLayout(dialog.get(), DialogContent::Scrollable, QSize(design::messageWidth, 0));
  auto* body = frame->body();
  body->setSpacing(16);
  auto* introduction =
      new TextLabel(I18n::tr("This list is for diagnostics only. It cannot determine which files must be committed."), TextStyle::Description, dialog.get());
  introduction->setWordWrap(true);
  introduction->setColorRole(design::Color::Muted);
  body->addWidget(introduction);
  const auto addNote = [&](const QString& title, const QString& explanation) {
    auto* group = new QWidget(dialog.get());
    auto* layout = new QVBoxLayout(group);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);
    auto* heading = new TextLabel(title, TextStyle::Section, group);
    heading->setWordWrap(true);
    layout->addWidget(heading);
    auto* detail = new TextLabel(explanation, TextStyle::Caption, group);
    detail->setWordWrap(true);
    detail->setColorRole(design::Color::Muted);
    layout->addWidget(detail);
    body->addWidget(group);
  };
  addNote(I18n::tr("NTFS volumes only"), I18n::tr("Large overlays may load slowly or fail because of insufficient resources."));
  addNote(I18n::tr("Small files may be missing"), I18n::tr("Files smaller than the disk cluster size (typically 4 KB) may not appear in the list."));
  addNote(I18n::tr("Does not indicate pending commits"),
          I18n::tr("Files already committed, excluded paths, and items affected by other operations may also appear."));
  body->addSpacing(16);
  auto* buttons = new QDialogButtonBox(dialog.get());
  auto* close = buttons->addButton(I18n::tr("Close"), QDialogButtonBox::RejectRole);
  close->setDefault(true);
  close->setFocus();
  connect(close, &QPushButton::clicked, dialog.get(), &QDialog::reject);
  frame->setActions(buttons);
  dialog->exec();
}

void OverlayFilesDialog::onContextMenu(const QPoint& pos) {
  const auto index = m_table->indexAt(pos);
  if (!index.isValid()) return;
  m_table->selectRow(index.row());
  const auto path = index.data(presentation::PathRole).toString();
  OwnedModal<CommandMenu> menu(this);
  auto* reveal = menu->addAction(QIcon(QStringLiteral(":/icons/folder.svg")), I18n::tr("Open containing folder"));
  connect(reveal, &QAction::triggered, this, [this, path] { openContainingFolder(path); });
  menu->addAction(QIcon(QStringLiteral(":/icons/copy.svg")), I18n::tr("Copy file path"), menu.get(), [path] { static_cast<void>(writeClipboardText(path)); });
  const auto initialDecision = m_viewModel->commitDecision(path);
  if (!initialDecision.diagnosticOnly) {
    menu->addSeparator();
    auto* commit = menu->addAction(QIcon(QStringLiteral(":/icons/apply.svg")), index.data(presentation::DirectoryRole).toBool()
                                                                                   ? I18n::tr("Commit folder changes to disk…")
                                                                                   : I18n::tr("Commit file changes to disk…"));
    const auto applyDecision = [commit](const presentation::OverlayFilesViewModel::CommitDecision& decision) {
      commit->setEnabled(decision.allowed);
      commit->setToolTip(decision.restriction);
    };
    applyDecision(initialDecision);
    connect(m_viewModel.get(), &presentation::OverlayFilesViewModel::commitAvailabilityChanged, commit,
            [this, path, applyDecision] { applyDecision(m_viewModel->commitDecision(path)); });
    connect(commit, &QAction::triggered, this, [this, path] { m_viewModel->requestCommit(path); });
  }
  menu->exec(m_table->viewport()->mapToGlobal(pos));
}
void OverlayFilesDialog::openContainingFolder(const QString& path) {
  if (!path.isEmpty()) emit revealFileRequested(path);
}
void OverlayFilesDialog::onExportClicked() {
  if (m_viewModel->rowCount() == 0) return;

  const QString letter = m_viewModel->driveLetter().left(1);
  const QString stamp = QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss");
  const QString suggested = QString("overlay-files-%1-%2.txt").arg(letter, stamp);

  const QPointer self(this);
  const QString path =
      m_fileDialogs.saveFile(this, {I18n::tr("Export overlay file list"), QDir::home().filePath(suggested), I18n::tr("Text files (*.txt);;All files (*)")});
  if (self && !path.isEmpty()) m_viewModel->exportFile(path);
}

void OverlayFilesDialog::renderPage() {
  using presentation::ContentLoadState;
  const auto state = m_viewModel->loadState();
  const bool loading = state == ContentLoadState::Loading;
  const bool failed = state == ContentLoadState::Failed;
  const bool reloadAllowed = m_viewModel->reloadAllowed();
  const bool ready = state == ContentLoadState::Ready && m_viewModel->rowCount() > 0;
  m_content->setCurrentWidget(ready ? m_records : static_cast<QWidget*>(m_state));
  m_refreshButton->setVisible(reloadAllowed);
  m_refreshButton->setEnabled(!loading && reloadAllowed);
  m_exportButton->setEnabled(m_viewModel->canExport());
  m_state->setLoading(loading);
  m_state->setText(loading                               ? I18n::tr("Reading overlay")
                   : failed                              ? I18n::tr("Unable to read the overlay right now")
                   : state == ContentLoadState::Canceled ? I18n::tr("Reading canceled")
                                                         : I18n::tr("No overlay files found"),
                   failed && !reloadAllowed ? m_viewModel->errorHint()
                   : loading                ? I18n::tr("Reading a large overlay can take longer. You can cancel at any time.")
                   : failed ? I18n::tr("The UWF provider could not complete enumeration. This can occur with a large overlay or insufficient system resources.")
                   : state == ContentLoadState::Canceled ? I18n::tr("Read again to retrieve a diagnostic snapshot.")
                                                         : I18n::tr("An empty diagnostic snapshot does not mean that the overlay contains no changes."));
  m_state->setIcon(QIcon(failed ? QStringLiteral(":/icons/status_error.svg") : QStringLiteral(":/icons/disk.svg")),
                   failed ? design::Color::Danger : design::Color::Faint);
  m_state->setAction(loading         ? I18n::tr("Cancel reading")
                     : reloadAllowed ? I18n::tr("Read again")
                                     : QString{},
                     loading ? QIcon{} : QIcon(QStringLiteral(":/icons/refresh.svg")));
  m_errorDisclosure->setVisible(failed);
  m_errorHint->setText(m_viewModel->errorHint());
  m_errorHint->setVisible(!m_viewModel->errorHint().isEmpty());
  if (m_errorText->toPlainText() != m_viewModel->errorDetail()) m_errorText->setPlainText(m_viewModel->errorDetail());
  const int count = m_pages->totalRows();
  m_pagination->setSummary(I18n::tr("%n item(s) · %1", nullptr, count).arg(presentation::formatBytes(m_viewModel->totalBytes())));
  renderSelection();
}
void OverlayFilesDialog::renderSelection() {
  const auto index = m_table->currentIndex();
  m_inspector->setTitle(index.data(presentation::DirectoryRole).toBool() ? I18n::tr("Selected folder") : I18n::tr("Selected file"));
  const auto path = index.data(presentation::PathRole).toString();
  if (m_selectedPath->toPlainText() != path) m_selectedPath->setPlainText(path);
  const auto decision = index.isValid() ? m_viewModel->commitDecision(path) : presentation::OverlayFilesViewModel::CommitDecision{};
  m_commitButton->setVisible(index.isValid() && !decision.diagnosticOnly);
  m_commitButton->setEnabled(decision.allowed);
  m_commitButton->setToolTip(decision.restriction);
  m_inspector->setNote(index.isValid() ? decision.restriction : QString{});
}
}  // namespace uwf::ui
#include "moc_OverlayFilesDialog.cpp"
