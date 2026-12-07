// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/tables/ResponsiveTableView.h"

#include <QEvent>
#include <QHeaderView>
#include <QKeyEvent>
#include <QShowEvent>
#include <algorithm>
#include <utility>

#include "presentation/controls/tables/TablePresentation.h"

namespace uwf::ui {
ResponsiveTableView::ResponsiveTableView(QVector<Column> columns, QWidget* parent) : QTableView(parent), m_columns(std::move(columns)) {
  configureReportTable(this);
  horizontalHeader()->setSectionResizeMode(QHeaderView::Fixed);
  viewport()->installEventFilter(this);
}
void ResponsiveTableView::setModel(QAbstractItemModel* model) {
  QTableView::setModel(model);
  updateColumns();
}
bool ResponsiveTableView::eventFilter(QObject* object, QEvent* event) {
  if (object == viewport() && event->type() == QEvent::Resize) updateColumns();
  return QTableView::eventFilter(object, event);
}
void ResponsiveTableView::showEvent(QShowEvent* event) {
  QTableView::showEvent(event);
  updateColumns();
}
void ResponsiveTableView::keyPressEvent(QKeyEvent* event) {
  QTableView::keyPressEvent(event);
  // Qt emits activated(), then ignores Enter for a read-only table. Keep the
  // key in this view so a parent dialog cannot also trigger its default action.
  if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) event->accept();
}
void ResponsiveTableView::updateColumns() {
  if (!model() || m_columns.isEmpty()) return;
  const int count = std::min(static_cast<int>(m_columns.size()), model()->columnCount());
  int available = viewport()->width();
  int reserved = 0;
  for (int column = 0; column < count; ++column) reserved += m_columns[column].minimum;
  available = std::max(available, reserved);
  int remaining = reserved;
  int used = 0;
  for (int column = 0; column < count; ++column) {
    const auto& spec = m_columns[column];
    remaining -= spec.minimum;
    const int preferred = column == count - 1 ? available - used : spec.fraction > 0 ? qRound(available * spec.fraction) : spec.minimum;
    const int width = std::clamp(preferred, spec.minimum, available - used - remaining);
    if (columnWidth(column) != width) setColumnWidth(column, width);
    used += width;
  }
}
}  // namespace uwf::ui
#include "moc_ResponsiveTableView.cpp"
