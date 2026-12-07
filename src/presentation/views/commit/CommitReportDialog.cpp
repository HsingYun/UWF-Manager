// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/views/commit/CommitReportDialog.h"

#include <QAction>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QIcon>
#include <QItemSelectionModel>
#include <QPushButton>
#include <QShortcut>
#include <QVBoxLayout>
#include <algorithm>

#include "presentation/appearance/I18n.h"
#include "presentation/controls/clipboard/ClipboardText.h"
#include "presentation/controls/feedback/ContentHintBox.h"
#include "presentation/controls/feedback/Notice.h"
#include "presentation/controls/layout/AlignedGraphic.h"
#include "presentation/controls/layout/Surface.h"
#include "presentation/controls/navigation/CommandMenu.h"
#include "presentation/controls/pagination/PaginationBar.h"
#include "presentation/controls/tables/PagedTableView.h"
#include "presentation/controls/tables/RecordInspector.h"
#include "presentation/controls/tables/TableText.h"
#include "presentation/controls/text/IconView.h"
#include "presentation/controls/text/TextLabel.h"
#include "presentation/dialogs/DialogLayout.h"
#include "presentation/dialogs/ModalExecution.h"
#include "presentation/dialogs/PanelDialog.h"
#include "presentation/models/PageProxyModel.h"
#include "presentation/views/commit/CommitResultSummary.h"

namespace uwf::ui {
void showCommitReport(QWidget* parent, const QList<presentation::CommitReportRow>& rows, const app::CommitOperation operation,
                      const presentation::CommitCompletion completion) {
  presentation::CommitReportViewModel model(rows, operation, completion);
  const auto counts = model.counts();
  OwnedModal<PanelDialog> dialog(parent);
  dialog->setObjectName(QStringLiteral("commitReportDialog"));
  dialog->setWindowTitle(model.outcome().title);
  dialog->setDescription(I18n::tr("Review the result for each target."));
  auto* frame = new DialogLayout(dialog.get(), DialogContent::Scrollable, QSize(design::panelWidth, design::panelHeight), QSize(720, 500));
  auto* body = frame->body();
  body->setSpacing(16);
  body->addWidget(new CommitResultSummary(counts.succeeded, counts.failed, dialog.get()));
  if (model.descriptionWarning()) {
    auto* notice = new Notice(dialog.get());
    notice->setTone(Notice::Tone::Warning);
    notice->setText(model.description());
    body->addWidget(notice);
  } else {
    auto* note = new QWidget(dialog.get());
    auto* row = new QHBoxLayout(note);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(9);
    auto* icon = new IconView(QIcon(QStringLiteral(":/icons/info.svg")), 17, design::Color::Muted, note);
    auto* text = new TextLabel(model.description(), TextStyle::Caption, note);
    text->setWordWrap(true);
    text->setColorRole(design::Color::Muted);
    row->addWidget(new AlignedGraphic(icon, text, note));
    row->addWidget(text, 1);
    body->addWidget(note);
  }
  auto* pages = new presentation::PageProxyModel(dialog.get());
  pages->setSourceModel(&model);
  auto* surface = new Surface(design::Color::Surface, dialog.get());
  surface->setBorder(Qt::LeftEdge | Qt::TopEdge | Qt::RightEdge | Qt::BottomEdge, 6);
  surface->setClipContent(true);
  auto* tableLayout = new QVBoxLayout(surface);
  tableLayout->setContentsMargins(1, 1, 1, 1);
  auto* table = new PagedTableView(*pages, design::reportRowHeight, surface);
  table->setObjectName(QStringLiteral("commitReportTable"));
  auto* header = table->horizontalHeader();
  for (int column = 0; column < model.columnCount(); ++column) header->setSectionResizeMode(column, QHeaderView::Interactive);
  const auto cellWidth = [table](const QString& text) { return table->fontMetrics().horizontalAdvance(text) + 28; };
  table->setColumnWidth(0,
                        std::max({100, cellWidth(I18n::tr("Succeeded")) + 21, cellWidth(I18n::tr("Failed")) + 21, cellWidth(I18n::tr("Not processed")) + 21}));
  header->setSectionResizeMode(1, QHeaderView::Stretch);
  if (model.showExistence()) {
    table->setColumnWidth(2, std::max(80, cellWidth(model.headers()[2])));
    table->setColumnWidth(3, std::max(80, cellWidth(model.headers()[3])));
  }
  table->setColumnWidth(model.columnCount() - 2, 112);
  table->setColumnWidth(model.columnCount() - 1, model.showExistence() ? 180 : 300);
  tableLayout->addWidget(table);
  body->addWidget(surface, 1);
  auto* inspector = new RecordInspector(I18n::tr("Item details"), 2, dialog.get());
  inspector->textView()->setObjectName(QStringLiteral("commitReportDetails"));
  auto* copyRow = inspector->addAction(I18n::tr("Copy"), QIcon(QStringLiteral(":/icons/copy.svg")));
  copyRow->setObjectName(QStringLiteral("commitReportCopyRowButton"));
  const auto updateSelection = [&] {
    if (!table->currentIndex().isValid() && pages->rowCount() > 0) table->selectRow(0);
    const auto source = pages->mapToSource(table->currentIndex());
    inspector->setText(model.details(source.row()));
    copyRow->setEnabled(source.isValid());
  };
  QObject::connect(table->selectionModel(), &QItemSelectionModel::currentChanged, dialog.get(), updateSelection);
  QObject::connect(pages, &presentation::PageProxyModel::pageChanged, dialog.get(), updateSelection);
  QObject::connect(copyRow, &QPushButton::clicked, dialog.get(),
                   [&] { static_cast<void>(writeClipboardText(model.details(pages->mapToSource(table->currentIndex()).row()))); });
  body->addWidget(inspector);
  body->setPagedDetails(surface, table, inspector, design::reportRowHeight);
  auto* pagination = new PaginationBar(*pages, dialog.get(), TextStyle::Caption);
  const int rowCount = model.rowCount();
  pagination->setSummary(I18n::tr("%n item(s)", nullptr, rowCount));
  body->addWidget(pagination);
  updateSelection();
  const auto copyAll = [&] { static_cast<void>(writeClipboardText(model.allRowsToText())); };
  auto* shortcut = new QShortcut(QKeySequence::Copy, table);
  shortcut->setContext(Qt::WidgetShortcut);
  QObject::connect(shortcut, &QShortcut::activated, table, [table] {
    const auto text = tableSelectionToText(table);
    if (!text.isEmpty()) static_cast<void>(writeClipboardText(text));
  });
  table->setContextMenuPolicy(Qt::CustomContextMenu);
  QObject::connect(table, &QWidget::customContextMenuRequested, dialog.get(), [&](const QPoint& point) {
    OwnedModal<CommandMenu> menu(table);
    auto* selected = menu->addAction(QIcon(QStringLiteral(":/icons/copy.svg")), I18n::tr("Copy selected rows"));
    selected->setEnabled(table->selectionModel()->hasSelection());
    auto* all = menu->addAction(QIcon(QStringLiteral(":/icons/file.svg")), I18n::tr("Copy all"));
    QObject::connect(selected, &QAction::triggered, menu.get(), [table] { static_cast<void>(writeClipboardText(tableSelectionToText(table))); });
    QObject::connect(all, &QAction::triggered, menu.get(), copyAll);
    menu->exec(table->viewport()->mapToGlobal(point));
  });
  auto* leading = new QDialogButtonBox(dialog.get());
  auto* copy = leading->addButton(I18n::tr("Copy all"), QDialogButtonBox::ActionRole);
  copy->setObjectName(QStringLiteral("commitReportCopyAllButton"));
  copy->setEnabled(model.rowCount() > 0);
  copy->setIcon(QIcon(QStringLiteral(":/icons/copy.svg")));
  QObject::connect(copy, &QPushButton::clicked, dialog.get(), copyAll);
  auto* trailing = new QDialogButtonBox(dialog.get());
  auto* done = trailing->addButton(I18n::tr("Done"), QDialogButtonBox::RejectRole);
  done->setDefault(true);
  QObject::connect(done, &QPushButton::clicked, dialog.get(), &QDialog::reject);
  frame->setActions(trailing, leading);
  dialog->exec();
}
}  // namespace uwf::ui
