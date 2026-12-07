// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/models/PageProxyModel.h"

#include <QPointer>
#include <utility>

namespace uwf::presentation {
PageProxyModel::PageProxyModel(QObject* parent) : QSortFilterProxyModel(parent) { setDynamicSortFilter(false); }
void PageProxyModel::setSourceModel(QAbstractItemModel* source) {
  ++m_navigationGeneration;
  for (const auto& connection : std::as_const(m_sourceConnections)) disconnect(connection);
  m_sourceConnections.clear();
  if (source) {
    // Clamp the active page before QSortFilterProxyModel's own reset handler
    // queries filterAcceptsRow(), avoiding an intermediate empty-page pass.
    m_sourceConnections.append(connect(source, &QAbstractItemModel::modelReset, this, [this] { m_pager.clamp(totalRows()); }));
  }
  QSortFilterProxyModel::setSourceModel(source);
  if (source) {
    // QSortFilterProxyModel::_q_sourceReset already re-filters with the clamped page.
    m_sourceConnections.append(connect(source, &QAbstractItemModel::modelReset, this, [this] {
      ++m_navigationGeneration;
      emit pageChanged();
    }));
    m_sourceConnections.append(connect(source, &QAbstractItemModel::rowsInserted, this, &PageProxyModel::refresh));
    m_sourceConnections.append(connect(source, &QAbstractItemModel::rowsRemoved, this, &PageProxyModel::refresh));
    m_sourceConnections.append(connect(source, &QObject::destroyed, this, [this] {
      ++m_navigationGeneration;
      m_pager.clamp(0);
      // A common parent may already be destroying its views.
      // Notify only if the proxy survives that destruction.
      QMetaObject::invokeMethod(this, &PageProxyModel::refresh, Qt::QueuedConnection);
    }));
  }
  selectPage(m_pager.currentPage);
}
int PageProxyModel::totalRows() const { return sourceModel() ? sourceModel()->rowCount() : 0; }
bool PageProxyModel::filterAcceptsRow(int row, const QModelIndex& parent) const {
  return !parent.isValid() && (m_continuous || (row >= m_pager.pageStart() && row < m_pager.pageEnd(totalRows())));
}
void PageProxyModel::setContinuous(const bool continuous) {
  if (m_continuous == continuous) return;
  ++m_navigationGeneration;
  beginFilterChange();
  m_continuous = continuous;
  endFilterChange(Direction::Rows);
  emit pageChanged();
}
void PageProxyModel::syncScrollPosition(const int firstRow, const bool atEnd) {
  const int lastPage = std::max(0, m_pager.pageCount(totalRows()) - 1);
  const int page = atEnd ? lastPage : std::clamp(std::max(0, firstRow) / m_pager.pageSize, 0, lastPage);
  if (m_pager.currentPage == page) return;
  ++m_navigationGeneration;
  m_pager.currentPage = page;
  m_pager.clamp(totalRows());
  emit pageChanged();
}
void PageProxyModel::selectPage(int page) {
  const auto generation = ++m_navigationGeneration;
  if (m_continuous) {
    m_pager.currentPage = page;
    m_pager.clamp(totalRows());
    const QPointer self(this);
    // Page observers may navigate again; only the latest request publishes a scroll target.
    emit pageChanged();
    if (self && m_navigationGeneration == generation && m_continuous) emit pageNavigationRequested(m_pager.pageStart());
    return;
  }
  beginFilterChange();
  m_pager.currentPage = page;
  m_pager.clamp(totalRows());
  endFilterChange(Direction::Rows);
  emit pageChanged();
}
void PageProxyModel::refresh() {
  if (m_continuous) {
    ++m_navigationGeneration;
    m_pager.clamp(totalRows());
    emit pageChanged();
    return;
  }
  selectPage(m_pager.currentPage);
}
void PageProxyModel::setPageSize(int size) {
  if (m_pager.pageSize == std::max(1, size)) return;
  if (m_continuous) {
    m_pager.setPageSize(size);
    m_pager.clamp(totalRows());
    emit pageChanged();
    return;
  }
  beginFilterChange();
  m_pager.setPageSize(size);
  m_pager.clamp(totalRows());
  endFilterChange(Direction::Rows);
  emit pageChanged();
}
void PageProxyModel::goFirst() { selectPage(0); }
void PageProxyModel::goPrevious() { selectPage(std::max(0, m_pager.currentPage - 1)); }
void PageProxyModel::goNext() { selectPage(m_pager.currentPage + 1); }
void PageProxyModel::goLast() { selectPage(m_pager.pageCount(totalRows()) - 1); }
void PageProxyModel::goToPage(const int page) { selectPage(page); }
}  // namespace uwf::presentation

#include "moc_PageProxyModel.cpp"
