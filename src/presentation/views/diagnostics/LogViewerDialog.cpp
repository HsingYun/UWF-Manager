// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/views/diagnostics/LogViewerDialog.h"

#include <QAction>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QPointer>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QShortcut>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTableView>
#include <QVBoxLayout>
#include <QtMath>
#include <algorithm>
#include <array>
#include <utility>

#include "presentation/appearance/I18n.h"
#include "presentation/controls/clipboard/ClipboardText.h"
#include "presentation/controls/feedback/ContentHintBox.h"
#include "presentation/controls/feedback/ContentState.h"
#include "presentation/controls/inputs/SearchField.h"
#include "presentation/controls/inputs/SelectBox.h"
#include "presentation/controls/layout/FlexibleColumnLayout.h"
#include "presentation/controls/layout/Surface.h"
#include "presentation/controls/navigation/CommandMenu.h"
#include "presentation/controls/navigation/Disclosure.h"
#include "presentation/controls/pagination/PaginationBar.h"
#include "presentation/controls/tables/PagedTableView.h"
#include "presentation/controls/tables/RecordInspector.h"
#include "presentation/controls/tables/TableText.h"
#include "presentation/controls/text/TextLabel.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/design/theme/DesignSystem.h"
#include "presentation/dialogs/DialogLayout.h"
#include "presentation/dialogs/Dialogs.h"
#include "presentation/dialogs/ModalExecution.h"
#include "presentation/models/ItemRoles.h"
#include "presentation/models/PageProxyModel.h"
#include "presentation/viewmodels/common/ContentLoadState.h"

namespace uwf::ui {
namespace {
ContentHintBox* detailText(QWidget* parent, const int pixels, const qreal lineHeight) {
  auto* text = new ContentHintBox(parent);
  auto type = text->font();
  type.setFamilies(DesignSystem::monospaceFamilies());
  type.setPixelSize(pixels);
  text->setFont(type);
  text->setLineHeight(lineHeight);
  text->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
  return text;
}
}  // namespace
LogViewerDialog::LogViewerDialog(std::shared_ptr<presentation::LogViewModel> model, QWidget* parent)
    : PanelDialog(parent),
      m_viewModel(std::move(model)),
      m_pages(new presentation::PageProxyModel(this)),
      m_content(new QStackedWidget(this)),
      m_records(new QWidget(m_content)),
      m_table(nullptr),
      m_tableHost(new Surface(design::Color::Surface, m_records)),
      m_inspector(new RecordInspector(I18n::tr("Message details"), 3, m_records)),
      m_state(new ContentState(m_content, ContentState::ScrollMode::HostManaged)),
      m_empty(new ContentState(m_records, ContentState::ScrollMode::HostManaged)),
      m_errorDetails(detailText(m_state, 12, 12 * 1.95)),
      m_details(m_inspector->textView()),
      m_errorDisclosure(nullptr),
      m_level(new SelectBox(m_records)),
      m_search(new SearchField(m_records)),
      m_pagination(new PaginationBar(*m_pages, m_records, TextStyle::Caption)),
      m_copy(nullptr),
      m_refresh(nullptr),
      m_copyAll(nullptr),
      m_clear(nullptr) {
  setWindowTitle(I18n::tr("Log"));
  setDescription(I18n::tr("View application records and diagnostic information."));
  auto* frame = new DialogLayout(this, DialogContent::Scrollable, QSize(1096, 754), QSize(720, 500));
  frame->body()->addWidget(m_content, 1);
  m_content->addWidget(m_records);
  m_content->addWidget(m_state);
  auto* records = new FlexibleColumnLayout(m_records);
  records->setContentsMargins(0, 0, 0, 0);
  records->setSpacing(15);
  auto* toolbar = new QHBoxLayout();
  toolbar->setSpacing(10);
  m_level->setObjectName(QStringLiteral("logLevelFilter"));
  setAccessibleLabel(m_level, I18n::tr("Log level"));
  const std::array levels{
      std::pair{I18n::tr("All levels"), presentation::LogLevelFilter::All}, std::pair{I18n::tr("Error"), presentation::LogLevelFilter::Error},
      std::pair{I18n::tr("Warning"), presentation::LogLevelFilter::Warning}, std::pair{I18n::tr("Information"), presentation::LogLevelFilter::Information},
      std::pair{I18n::tr("Debug"), presentation::LogLevelFilter::Debug}};
  for (const auto& [label, level] : levels) m_level->addItem(label, static_cast<int>(level));
  m_level->setMinimumWidth(112);
  m_level->setFixedHeight(34);
  m_level->setCurrentIndex(m_level->findData(static_cast<int>(m_viewModel->levelFilter())));
  toolbar->addWidget(m_level);
  auto* session = new TextLabel(I18n::tr("Current run"), TextStyle::Caption, m_records);
  session->setColorRole(design::Color::Faint);
  toolbar->addWidget(session);
  toolbar->addStretch();
  m_search->setObjectName(QStringLiteral("logSearch"));
  m_search->setPlaceholderText(I18n::tr("Search messages or modules"));
  setAccessibleLabel(m_search, I18n::tr("Search logs"));
  m_search->setFixedSize(235, 34);
  m_search->setText(m_viewModel->query());
  toolbar->addWidget(m_search);
  records->addLayout(toolbar);

  m_pages->setSourceModel(m_viewModel->filteredModel());
  m_table = new PagedTableView(*m_pages, design::logRowHeight, m_tableHost);
  m_table->setObjectName(QStringLiteral("logTable"));
  auto* header = m_table->horizontalHeader();
  for (int column = 0; column < 3; ++column) header->setSectionResizeMode(column, QHeaderView::Interactive);
  header->setSectionResizeMode(3, QHeaderView::Stretch);
  m_table->setColumnWidth(0, 112);
  int levelWidth = 82;
  for (const auto& [label, level] : levels)
    if (level != presentation::LogLevelFilter::All) levelWidth = std::max(levelWidth, qCeil(TextLabel::measureLineSize(label, m_table->font()).width()) + 49);
  m_table->setColumnWidth(1, levelWidth);
  m_table->setColumnWidth(2, 92);
  m_tableHost->setBorder(Qt::LeftEdge | Qt::TopEdge | Qt::RightEdge | Qt::BottomEdge, 6);
  m_tableHost->setClipContent(true);
  auto* tableLayout = new QVBoxLayout(m_tableHost);
  tableLayout->setContentsMargins(1, 1, 1, 1);
  tableLayout->addWidget(m_table);
  records->addWidget(m_tableHost, 1);
  records->addWidget(m_empty, 1);

  m_copy = m_inspector->addAction(I18n::tr("Copy"), QIcon(QStringLiteral(":/icons/copy.svg")));
  m_copy->setObjectName(QStringLiteral("copyLogEntry"));
  m_details->setObjectName(QStringLiteral("logMessageDetails"));
  records->addWidget(m_inspector);
  records->setPagedDetails(m_tableHost, m_table, m_inspector, design::logRowHeight);
  records->addWidget(m_pagination);

  auto* failure = new Disclosure(I18n::tr("Error details"), m_state);
  auto* errorSurface = new Surface(design::Color::Surface, failure);
  errorSurface->setBorder(Qt::LeftEdge | Qt::TopEdge | Qt::RightEdge | Qt::BottomEdge, 5);
  auto* errorLayout = new QVBoxLayout(errorSurface);
  errorLayout->setContentsMargins(19, 15, 19, 15);
  errorLayout->addWidget(m_errorDetails);
  failure->setContent(errorSurface);
  m_errorDisclosure = failure;
  m_state->setDetails(failure);

  auto* leading = new QDialogButtonBox(this);
  m_refresh = leading->addButton(I18n::tr("Refresh"), QDialogButtonBox::ActionRole);
  m_refresh->setIcon(QIcon(QStringLiteral(":/icons/refresh.svg")));
  m_copyAll = leading->addButton(I18n::tr("Copy all"), QDialogButtonBox::ActionRole);
  m_copyAll->setIcon(QIcon(QStringLiteral(":/icons/copy.svg")));
  m_clear = leading->addButton(I18n::tr("Clear…"), QDialogButtonBox::ActionRole);
  m_clear->setIcon(QIcon(QStringLiteral(":/icons/trash.svg")));
  setButtonRole(m_clear, ButtonRole::DangerQuiet);
  auto* trailing = new QDialogButtonBox(this);
  auto* close = trailing->addButton(I18n::tr("Close"), QDialogButtonBox::RejectRole);
  close->setDefault(true);
  frame->setActions(trailing, leading);

  connect(m_level, &QComboBox::currentIndexChanged, this, [this] {
    m_viewModel->setLevelFilter(static_cast<presentation::LogLevelFilter>(m_level->currentData().toInt()));
    m_pages->goFirst();
    render();
  });
  connect(m_search, &QLineEdit::textChanged, this, [this](const QString& text) {
    if (m_syncingFilters) return;
    m_viewModel->setQuery(text);
    m_pages->goFirst();
    render();
  });
  connect(m_pages, &presentation::PageProxyModel::pageChanged, this, &LogViewerDialog::updatePagination);
  connect(m_table->selectionModel(), &QItemSelectionModel::currentChanged, this, [this] { updateSelection(); });
  connect(m_copy, &QPushButton::clicked, this, [this] {
    const auto index = m_table->currentIndex();
    if (!index.isValid()) return;
    QStringList cells;
    for (int column = 0; column < m_table->model()->columnCount(); ++column)
      cells.append(index.siblingAtColumn(column).data(presentation::FullTextRole).toString());
    static_cast<void>(writeClipboardText(cells.join(u'\t')));
  });
  connect(m_refresh, &QPushButton::clicked, this, [this] {
    if (const auto index = m_table->currentIndex(); index.isValid()) {
      m_preservedRecord = presentation::LogViewModel::LogRow{
          index.siblingAtColumn(0).data(presentation::FullTextRole).toString(), index.siblingAtColumn(1).data(presentation::FullTextRole).toString(),
          index.siblingAtColumn(2).data(presentation::FullTextRole).toString(), index.siblingAtColumn(3).data(presentation::FullTextRole).toString()};
    } else {
      m_preservedRecord.reset();
    }
    m_viewModel->reload();
  });
  connect(m_state, &ContentState::actionRequested, this, [this] {
    if (m_viewModel->loading())
      m_viewModel->cancelLoading();
    else {
      m_preservedRecord.reset();
      m_viewModel->reload();
    }
  });
  connect(m_empty, &ContentState::actionRequested, this, [this] {
    {
      const QSignalBlocker blockLevel(m_level);
      const QScopedValueRollback<bool> syncing(m_syncingFilters, true);
      m_level->setCurrentIndex(0);
      m_search->clear();
    }
    m_viewModel->clearFilters();
    m_pages->goFirst();
    render();
  });
  connect(m_copyAll, &QPushButton::clicked, this, [this] { static_cast<void>(writeClipboardText(m_viewModel->allRowsToText())); });
  connect(m_clear, &QPushButton::clicked, this, [this] {
    const QPointer self(this);
    if (dialogs::confirm(this,
                         {I18n::tr("Clear logs?"), I18n::tr("The current log records will be cleared and cannot be restored."), I18n::tr("Clear logs")}) &&
        self) {
      m_preservedRecord.reset();
      m_viewModel->clear();
    }
  });
  connect(trailing, &QDialogButtonBox::rejected, this, &QDialog::reject);
  connect(this, &QDialog::finished, m_viewModel.get(), &presentation::LogViewModel::cancelLoading);
  connect(m_viewModel.get(), &presentation::LogViewModel::loadingStarted, this, &LogViewerDialog::render);
  connect(m_viewModel.get(), &presentation::LogViewModel::loadFailed, this, [this] { render(); });
  connect(m_viewModel.get(), &presentation::LogViewModel::loadingCanceled, this, &LogViewerDialog::render);
  connect(m_viewModel.get(), &presentation::LogViewModel::loadingFinished, this, [this] {
    if (const auto target = std::exchange(m_preservedRecord, std::nullopt)) {
      const auto* filtered = m_viewModel->filteredModel();
      int matchRow = -1;
      for (int row = filtered->rowCount() - 1; row >= 0; --row) {
        if (filtered->index(row, 0).data(presentation::FullTextRole).toString() == (*target)[0] &&
            filtered->index(row, 1).data(presentation::FullTextRole).toString() == (*target)[1] &&
            filtered->index(row, 2).data(presentation::FullTextRole).toString() == (*target)[2] &&
            filtered->index(row, 3).data(presentation::FullTextRole).toString() == (*target)[3]) {
          matchRow = row;
          break;
        }
      }
      if (matchRow >= 0) {
        m_pages->goToPage(matchRow / m_pages->pager().pageSize);
        if (const auto proxyIndex = m_pages->mapFromSource(filtered->index(matchRow, 0)); proxyIndex.isValid()) {
          m_table->selectRow(proxyIndex.row());
          m_table->scrollTo(proxyIndex);
        }
      } else {
        m_pages->goLast();
      }
    } else {
      m_pages->goLast();
    }
    render();
  });
  auto* copyShortcut = new QShortcut(QKeySequence::Copy, m_table);
  copyShortcut->setContext(Qt::WidgetShortcut);
  connect(copyShortcut, &QShortcut::activated, m_table, [this] {
    const auto text = tableSelectionToText(m_table);
    if (!text.isEmpty()) static_cast<void>(writeClipboardText(text));
  });
  m_table->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(m_table, &QWidget::customContextMenuRequested, this, [this](const QPoint& position) {
    OwnedModal<CommandMenu> menu(m_table);
    auto* selected = menu->addAction(QIcon(QStringLiteral(":/icons/copy.svg")), I18n::tr("Copy selected rows"));
    selected->setEnabled(m_table->selectionModel()->hasSelection());
    auto* page = menu->addAction(QIcon(QStringLiteral(":/icons/file.svg")), I18n::tr("Copy current page"));
    menu->addAction(QIcon(QStringLiteral(":/icons/log.svg")), I18n::tr("Copy all logs"), menu.get(),
                    [this] { static_cast<void>(writeClipboardText(m_viewModel->allRowsToText())); });
    connect(selected, &QAction::triggered, menu.get(), [this] { static_cast<void>(writeClipboardText(tableSelectionToText(m_table))); });
    connect(page, &QAction::triggered, menu.get(), [this] {
      static_cast<void>(writeClipboardText(tableRowsToText(m_table, m_pages->pager().pageStart(), m_pages->pager().pageEnd(m_pages->totalRows()))));
    });
    menu->exec(m_table->viewport()->mapToGlobal(position));
  });
  m_viewModel->reload();
}
void LogViewerDialog::render() {
  using presentation::ContentLoadState;
  const auto state = m_viewModel->loadState();
  const bool loading = state == ContentLoadState::Loading;
  const bool failed = state == ContentLoadState::Failed;
  m_content->setCurrentWidget(loading || failed ? static_cast<QWidget*>(m_state) : m_records);
  m_refresh->setEnabled(!loading);
  const bool hasLogs = !loading && !failed && m_viewModel->rowCount() > 0;
  m_copyAll->setEnabled(hasLogs);
  m_clear->setEnabled(hasLogs);
  const bool hasRows = hasLogs && m_pages->totalRows() > 0;
  m_state->setLoading(loading);
  m_state->setText(loading ? I18n::tr("Reading logs") : I18n::tr("Unable to read logs"),
                   loading ? I18n::tr("Records from the current run will appear here when reading is complete.")
                           : I18n::tr("Log reading failed. Try reading again or check the error details below."));
  m_state->setIcon(QIcon(QStringLiteral(":/icons/status_error.svg")), design::Color::Danger);
  m_state->setAction(loading  ? I18n::tr("Cancel reading")
                     : failed ? I18n::tr("Read again")
                              : QString{},
                     failed ? QIcon(QStringLiteral(":/icons/refresh.svg")) : QIcon{});
  m_errorDisclosure->setVisible(failed);
  if (const auto errorText = m_viewModel->errorText(); m_errorDetails->toPlainText() != errorText) m_errorDetails->setPlainText(errorText);
  m_tableHost->setVisible(hasRows);
  m_inspector->setVisible(hasRows);
  m_empty->setVisible(!hasRows);
  const bool filtered = !m_viewModel->query().isEmpty() || m_viewModel->levelFilter() != presentation::LogLevelFilter::All;
  m_empty->setText(filtered ? I18n::tr("No matching logs") : I18n::tr("No logs yet"),
                   filtered ? I18n::tr("Try another keyword or log level.") : I18n::tr("New records will appear after refreshing."));
  m_empty->setIcon(QIcon(QStringLiteral(":/icons/log.svg")));
  m_empty->setAction(filtered ? I18n::tr("Clear filters") : QString{});
  updatePagination();
  updateSelection();
}
void LogViewerDialog::updatePagination() {
  const int visibleCount = m_pages->totalRows();
  QString summary = I18n::tr("%n record(s)", nullptr, visibleCount);
  if (!m_viewModel->query().isEmpty() || m_viewModel->levelFilter() != presentation::LogLevelFilter::All)
    summary = I18n::tr("%n record(s) · %1 total", nullptr, visibleCount).arg(m_viewModel->rowCount());
  m_pagination->setSummary(summary);
}
void LogViewerDialog::updateSelection() {
  if (!m_table->currentIndex().isValid() && m_pages->rowCount() > 0) m_table->selectRow(0);
  const auto index = m_table->currentIndex();
  m_copy->setEnabled(index.isValid());
  if (!index.isValid()) {
    m_inspector->setMetadata({});
    m_details->clear();
    return;
  }
  m_inspector->setMetadata(QStringLiteral("%1 · %2").arg(index.siblingAtColumn(0).data(presentation::FullTextRole).toString(),
                                                         index.siblingAtColumn(2).data(presentation::FullTextRole).toString()));
  if (const auto message = index.siblingAtColumn(3).data(presentation::FullTextRole).toString(); m_details->toPlainText() != message)
    m_details->setPlainText(message);
}
}  // namespace uwf::ui
#include "moc_LogViewerDialog.cpp"
