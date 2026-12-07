// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/tables/RecyclingListView.h"

#include <QHash>
#include <QResizeEvent>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QShowEvent>
#include <QStyledItemDelegate>
#include <QTimer>
#include <algorithm>
#include <utility>

#include "presentation/design/theme/DesignProperties.h"

namespace uwf::ui {
class RecyclingListView::RowLayout final : public QStyledItemDelegate {
 public:
  RowLayout(RecyclingListView::Measure measure, QListView* view) : QStyledItemDelegate(view), m_measure(std::move(measure)), m_view(view) {}
  QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex& index) const override {
    const int width = m_view->viewport()->width();
    if (width != m_width) {
      m_sizes.clear();
      m_width = width;
    }
    const int row = index.row();
    if (const auto found = m_sizes.constFind(row); found != m_sizes.cend()) return found.value();
    const auto size = m_measure(index, width);
    m_sizes.insert(row, size);
    return size;
  }
  void invalidate() { m_sizes.clear(); }
  void invalidateRow(const int row) {
    if (row >= 0) m_sizes.remove(row);
  }
  void invalidateRange(const int firstRow, const int lastRow) {
    if (firstRow < 0 || lastRow < firstRow || static_cast<qsizetype>(lastRow - firstRow + 1) >= m_sizes.size()) {
      m_sizes.clear();
      return;
    }
    for (int row = firstRow; row <= lastRow; ++row) m_sizes.remove(row);
  }
  void paint(QPainter*, const QStyleOptionViewItem&, const QModelIndex&) const override {}

 private:
  RecyclingListView::Measure m_measure;
  QListView* m_view;
  mutable int m_width = -1;
  mutable QHash<int, QSize> m_sizes;
};

RecyclingListView::RecyclingListView(const int kindRole, Factory factory, Bind bind, Measure measure, QWidget* parent)
    : QListView(parent), m_kindRole(kindRole), m_factory(std::move(factory)), m_bind(std::move(bind)), m_rowLayout(new RowLayout(std::move(measure), this)) {
  setItemDelegate(m_rowLayout);
  setLayoutMode(QListView::Batched);
  setBatchSize(64);
  setResizeMode(QListView::Fixed);
  setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
  setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  setSelectionMode(QAbstractItemView::NoSelection);
  setContextMenuPolicy(Qt::NoContextMenu);
  setEditTriggers(QAbstractItemView::NoEditTriggers);
  setFrameShape(QFrame::NoFrame);
  setTransparentSurface(this, true);
  m_syncTimer.setSingleShot(true);
  connect(&m_syncTimer, &QTimer::timeout, this, &RecyclingListView::synchronize);
}
void RecyclingListView::clearSlots() {
  for (auto& slot : m_slots) {
    slot.index = QPersistentModelIndex();
    slot.widget->hide();
  }
}
bool RecyclingListView::needsRelayoutForWidth() const {
  return model() && model()->rowCount(rootIndex()) > 0 && viewport()->width() > 0 && m_laidOutWidth >= 0 && viewport()->width() != m_laidOutWidth;
}
void RecyclingListView::scheduleSynchronize() {
  if (!isVisible() || m_syncTimer.isActive()) return;
  m_syncTimer.start(0);
}
void RecyclingListView::setModel(QAbstractItemModel* source) {
  if (source == model()) return;
  for (const auto& connection : std::as_const(m_connections)) disconnect(connection);
  m_connections.clear();
  m_syncTimer.stop();
  m_laidOutWidth = -1;
  m_rowLayout->invalidate();
  clearSlots();
  QListView::setModel(source);
  if (source) {
    const auto invalidate = [this] {
      m_laidOutWidth = -1;
      m_rowLayout->invalidate();
    };
    m_connections.append(connect(source, &QAbstractItemModel::rowsAboutToBeInserted, this, invalidate));
    m_connections.append(connect(source, &QAbstractItemModel::rowsAboutToBeRemoved, this, invalidate));
    m_connections.append(connect(source, &QAbstractItemModel::rowsAboutToBeMoved, this, invalidate));
    m_connections.append(connect(source, &QAbstractItemModel::rowsMoved, this, [this] {
      m_laidOutWidth = -1;
      m_rowLayout->invalidate();
      scheduleSynchronize();
    }));
    m_connections.append(connect(source, &QAbstractItemModel::rowsRemoved, this, [this] {
      m_laidOutWidth = -1;
      m_rowLayout->invalidate();
      if (!model() || model()->rowCount(rootIndex()) <= 0) clearSlots();
      scheduleSynchronize();
    }));
    m_connections.append(connect(source, &QAbstractItemModel::layoutAboutToBeChanged, this, invalidate));
    m_connections.append(connect(source, &QAbstractItemModel::layoutChanged, this, [this] {
      m_laidOutWidth = -1;
      m_rowLayout->invalidate();
      scheduleSynchronize();
    }));
    m_connections.append(connect(source, &QAbstractItemModel::modelAboutToBeReset, this, [this] {
      m_laidOutWidth = -1;
      m_rowLayout->invalidate();
      clearSlots();
    }));
    m_connections.append(connect(source, &QObject::destroyed, this, [this] {
      m_connections.clear();
      m_syncTimer.stop();
      m_laidOutWidth = -1;
      m_rowLayout->invalidate();
      clearSlots();
    }));
    if (isVisible()) scheduleSynchronize();
  }
}
void RecyclingListView::doItemsLayout() {
  const int width = viewport()->width();
  m_laidOutWidth = model() && model()->rowCount(rootIndex()) > 0 ? std::max(0, width) : -1;
  {
    const QScopedValueRollback layingOut(m_layingOut, true);
    QListView::doItemsLayout();
  }
  if (!m_relayouting && isVisible()) {
    if (needsRelayoutForWidth())
      relayoutKeepingPosition();
    else
      scheduleSynchronize();
  }
}
void RecyclingListView::refreshRowSizes() {
  m_rowLayout->invalidate();
  relayoutKeepingPosition();
}
void RecyclingListView::refreshRowSize(const QModelIndex& index) {
  if (index.isValid())
    m_rowLayout->invalidateRow(index.row());
  else
    m_rowLayout->invalidate();
  relayoutKeepingPosition();
}
void RecyclingListView::relayoutKeepingPosition() {
  if (!isVisible()) {
    m_laidOutWidth = -1;
    scheduleDelayedItemsLayout();
    return;
  }
  const QPersistentModelIndex anchor(m_laidOutWidth >= 0 ? firstVisibleIndex() : QModelIndex{});
  const int offset = anchor.isValid() ? visualRect(anchor).top() : 0;
  relayoutKeepingPosition(anchor, offset, verticalScrollBar()->value());
}
void RecyclingListView::relayoutKeepingPosition(const QPersistentModelIndex& anchor, const int offset, const int fallbackPosition) {
  if (!isVisible()) {
    m_laidOutWidth = -1;
    scheduleDelayedItemsLayout();
    return;
  }
  if (m_relayouting) return;
  {
    const QScopedValueRollback relayouting(m_relayouting, true);
    const auto mode = layoutMode();
    // Reflow cached row sizes in one pass. Resetting to the first batch would
    // temporarily shrink the scroll range and clamp a distant current position.
    setLayoutMode(QListView::SinglePass);
    for (int pass = 0; pass < 2; ++pass) {
      doItemsLayout();
      if (m_laidOutWidth < 0 || viewport()->width() == m_laidOutWidth) break;
    }
    setLayoutMode(mode);
    const int position = anchor.isValid() ? verticalScrollBar()->value() + visualRect(anchor).top() - offset : fallbackPosition;
    verticalScrollBar()->setValue(position);
  }
  synchronize();
  viewport()->update();
}
void RecyclingListView::showEvent(QShowEvent* event) {
  QListView::showEvent(event);
  if (needsRelayoutForWidth())
    relayoutKeepingPosition();
  else
    synchronize();
}
void RecyclingListView::changeEvent(QEvent* event) {
  QListView::changeEvent(event);
  const auto type = event->type();
  if (type == QEvent::FontChange || type == QEvent::StyleChange || type == QEvent::LayoutDirectionChange || type == QEvent::LanguageChange) {
    refreshRowSizes();
  }
}
void RecyclingListView::resizeEvent(QResizeEvent* event) {
  const QPersistentModelIndex anchor(isVisible() && m_laidOutWidth >= 0 && state() != ExpandingState ? firstVisibleIndex() : QModelIndex{});
  const int offset = anchor.isValid() ? visualRect(anchor).top() : 0;
  const int position = verticalScrollBar()->value();
  {
    const QScopedValueRollback relayouting(m_relayouting, true);
    QListView::resizeEvent(event);
  }
  if (!isVisible()) {
    if (m_laidOutWidth >= 0 && viewport()->width() != m_laidOutWidth) {
      m_laidOutWidth = -1;
      scheduleDelayedItemsLayout();
    }
    return;
  }
  if (needsRelayoutForWidth())
    relayoutKeepingPosition(anchor, offset, position);
  else
    synchronize();
}
void RecyclingListView::scrollContentsBy(const int dx, const int dy) {
  QListView::scrollContentsBy(dx, dy);
  if (!m_relayouting) synchronize();
}
void RecyclingListView::updateGeometries() {
  QListView::updateGeometries();
  if (!isVisible() || m_relayouting || m_layingOut) return;
  if (needsRelayoutForWidth()) {
    relayoutKeepingPosition();
    return;
  }
  synchronize();
}
void RecyclingListView::dataChanged(const QModelIndex& topLeft, const QModelIndex& bottomRight, const QList<int>& roles) {
  const int startRow = topLeft.isValid() ? topLeft.row() : 0;
  const int endRow = bottomRight.isValid() ? bottomRight.row() : (model() ? model()->rowCount(rootIndex()) - 1 : -1);
  for (auto& slot : m_slots) {
    if (!slot.index.isValid() || slot.index.row() < startRow || slot.index.row() > endRow) continue;
    if (slot.index.data(m_kindRole).toInt() == slot.kind) {
      m_bind(slot.widget, slot.index);
    } else {
      slot.index = QPersistentModelIndex();
      slot.widget->hide();
    }
  }
  m_rowLayout->invalidateRange(startRow, endRow);
  if (!isVisible() || m_laidOutWidth < 0) {
    m_laidOutWidth = -1;
    QListView::dataChanged(topLeft, bottomRight, roles);
    return;
  }
  const QPersistentModelIndex anchor(firstVisibleIndex());
  const int offset = anchor.isValid() ? visualRect(anchor).top() : 0;
  const int fallback = verticalScrollBar()->value();
  QListView::dataChanged(topLeft, bottomRight, roles);
  relayoutKeepingPosition(anchor, offset, fallback);
}
void RecyclingListView::rowsInserted(const QModelIndex& parent, const int start, const int end) {
  QListView::rowsInserted(parent, start, end);
  scheduleSynchronize();
}
void RecyclingListView::reset() {
  m_laidOutWidth = -1;
  m_rowLayout->invalidate();
  clearSlots();
  QListView::reset();
  scheduleSynchronize();
}
QModelIndex RecyclingListView::firstVisibleIndex() const {
  const auto* source = model();
  if (!source) return {};
  const int rows = source->rowCount(rootIndex());
  if (rows <= 0 || viewport()->height() <= 0) return {};
  if (const auto hit = indexAt(QPoint(viewport()->width() / 2, 0)); hit.isValid()) return hit;
  int low = 0;
  int high = rows;
  while (low < high) {
    const int mid = low + (high - low) / 2;
    int probe = mid;
    while (probe < high && isRowHidden(probe)) ++probe;
    if (probe >= high) {
      high = mid;
      continue;
    }
    const auto bounds = visualRect(source->index(probe, modelColumn(), rootIndex()));
    if (!bounds.isValid() || bounds.bottom() >= 0)
      high = mid;
    else
      low = probe + 1;
  }
  for (int row = low; row < rows; ++row) {
    if (isRowHidden(row)) continue;
    const auto candidate = source->index(row, modelColumn(), rootIndex());
    const auto bounds = visualRect(candidate);
    if (!bounds.isValid() || bounds.top() >= viewport()->height()) return {};
    if (bounds.bottom() >= 0) return candidate;
  }
  return {};
}
void RecyclingListView::synchronize() {
  m_syncTimer.stop();
  if (!model()) {
    clearSlots();
    return;
  }
  if (m_synchronizing || !isVisible()) return;
  if (model()->rowCount(rootIndex()) <= 0) {
    clearSlots();
    return;
  }
  executeDelayedItemsLayout();
  m_syncTimer.stop();
  if (m_synchronizing || !model() || !isVisible()) return;
  const QScopedValueRollback synchronizing(m_synchronizing, true);
  const auto first = firstVisibleIndex();
  QList<QModelIndex> visible;
  if (first.isValid()) {
    const int rows = model()->rowCount(rootIndex());
    for (int row = first.row(); row < rows; ++row) {
      if (isRowHidden(row)) continue;
      const auto index = model()->index(row, modelColumn(), rootIndex());
      const auto bounds = visualRect(index);
      if (!bounds.isValid() || bounds.top() >= viewport()->height()) break;
      if (bounds.bottom() >= 0) visible.append(index);
    }
  }
  for (auto& slot : m_slots) {
    if (slot.index.isValid() && visible.contains(slot.index)) continue;
    slot.index = QPersistentModelIndex();
    slot.widget->hide();
  }
  for (const auto& index : std::as_const(visible)) {
    auto slot = std::find_if(m_slots.begin(), m_slots.end(), [&](const auto& candidate) { return candidate.index == index; });
    if (slot == m_slots.end()) {
      const int kind = index.data(m_kindRole).toInt();
      slot = std::find_if(m_slots.begin(), m_slots.end(), [&](const auto& candidate) { return !candidate.index.isValid() && candidate.kind == kind; });
      if (slot == m_slots.end()) {
        m_slots.append({m_factory(kind, viewport()), kind, {}});
        slot = std::prev(m_slots.end());
      }
      slot->index = index;
      m_bind(slot->widget, index);
    }
    slot->widget->setGeometry(visualRect(index));
    slot->widget->show();
  }
}
}  // namespace uwf::ui
#include "moc_RecyclingListView.cpp"
