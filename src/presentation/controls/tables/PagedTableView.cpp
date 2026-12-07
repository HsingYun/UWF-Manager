// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/tables/PagedTableView.h"

#include <QKeyEvent>
#include <algorithm>

#include "design/DesignTokens.h"
#include "presentation/controls/tables/PagedViewController.h"
#include "presentation/controls/tables/TablePresentation.h"
#include "presentation/design/controls/ItemViewGeometry.h"
#include "presentation/models/PageProxyModel.h"

namespace uwf::ui {
PagedTableView::PagedTableView(presentation::PageProxyModel& pages, const int rowHeight, QWidget* parent)
    : QTableView(parent), m_rowHeight(std::max(1, rowHeight)) {
  setModel(&pages);
  configureReportTable(this, {QAbstractItemView::ExtendedSelection, m_rowHeight});
  setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  m_scrolling = new PagedViewController(this, pages, m_rowHeight);
}
PagedTableView::~PagedTableView() { delete m_scrolling.data(); }
QSize PagedTableView::minimumSizeHint() const {
  auto minimum = QTableView::minimumSizeHint();
  minimum.setHeight(minimumItemViewHeight(*this, m_rowHeight, design::tableHeaderHeight + m_rowHeight));
  return minimum;
}
void PagedTableView::keyPressEvent(QKeyEvent* event) {
  QTableView::keyPressEvent(event);
  // Qt emits activated(), then ignores Enter for a read-only table. Keep the
  // key in this view so a parent dialog cannot also trigger its default action.
  if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) event->accept();
}
}  // namespace uwf::ui
#include "moc_PagedTableView.cpp"
