// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/tables/SelectionListView.h"

#include <QApplication>
#include <QMouseEvent>

namespace uwf::ui {
namespace {
bool hasSingleSelectedRow(const QItemSelectionModel* selection) {
  const auto ranges = selection->selection();
  if (ranges.isEmpty()) return false;
  int row = -1;
  for (const auto& range : ranges) {
    if (range.top() != range.bottom()) return false;
    if (row < 0)
      row = range.top();
    else if (row != range.top())
      return false;
  }
  return row >= 0;
}
}  // namespace

SelectionListView::SelectionListView(QWidget* parent) : QListView(parent) {
  setUniformItemSizes(true);
  setSelectionMode(QAbstractItemView::ExtendedSelection);
  setSelectionRectVisible(true);
  setMouseTracking(true);
  setEditTriggers(QAbstractItemView::NoEditTriggers);
  setDragEnabled(false);
}
void SelectionListView::mousePressEvent(QMouseEvent* event) {
  m_pressed = indexAt(event->position().toPoint());
  m_pressPosition = event->position().toPoint();
  m_dragged = false;
  const auto* selection = selectionModel();
  m_toggleOff = event->button() == Qt::LeftButton && event->modifiers() == Qt::NoModifier && selection && m_pressed.isValid() &&
                selection->isSelected(m_pressed) && hasSingleSelectedRow(selection);
  QListView::mousePressEvent(event);
}
void SelectionListView::mouseMoveEvent(QMouseEvent* event) {
  if ((event->position().toPoint() - m_pressPosition).manhattanLength() >= QApplication::startDragDistance()) m_dragged = true;
  QListView::mouseMoveEvent(event);
}
void SelectionListView::mouseReleaseEvent(QMouseEvent* event) {
  QListView::mouseReleaseEvent(event);
  if (event->button() == Qt::LeftButton && m_toggleOff && !m_dragged && m_pressed.isValid() && indexAt(event->position().toPoint()) == m_pressed) {
    if (auto* selection = selectionModel()) {
      selection->clearSelection();
      selection->setCurrentIndex({}, QItemSelectionModel::NoUpdate);
    }
  }
  m_toggleOff = false;
  m_pressed = QPersistentModelIndex();
}
}  // namespace uwf::ui
#include "moc_SelectionListView.cpp"
