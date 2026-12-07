// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/tables/TablePresentation.h"

#include <QEvent>
#include <QHeaderView>
#include <QMouseEvent>
#include <QPointer>
#include <QTableView>

#include "design/DesignTokens.h"
#include "presentation/controls/tables/ItemDelegate.h"

namespace uwf::ui {
namespace {
class BlankClickSelectionClearer final : public QObject {
 public:
  explicit BlankClickSelectionClearer(QTableView* table) : QObject(table), m_table(table), m_viewport(table->viewport()) {
    setObjectName(QStringLiteral("_uwfBlankClickSelectionClearer"));
    if (m_viewport) m_viewport->installEventFilter(this);
  }

 protected:
  bool eventFilter(QObject* object, QEvent* event) override {
    if (event->type() == QEvent::MouseButtonPress && m_table && object == m_viewport) {
      const auto* mouse = static_cast<QMouseEvent*>(event);
      if (mouse->button() == Qt::LeftButton && mouse->modifiers() == Qt::NoModifier && m_table->selectionMode() != QAbstractItemView::NoSelection &&
          !m_table->indexAt(mouse->position().toPoint()).isValid()) {
        m_table->clearSelection();
        m_table->setCurrentIndex({});
      }
    }
    return QObject::eventFilter(object, event);
  }

 private:
  QPointer<QTableView> m_table;
  QPointer<QWidget> m_viewport;
};
}  // namespace

void configureReportTable(QTableView* table, const ReportTableOptions& options) {
  table->setShowGrid(false);
  table->setFrameShape(QFrame::NoFrame);
  table->setEditTriggers(QAbstractItemView::NoEditTriggers);
  table->setSelectionBehavior(QAbstractItemView::SelectRows);
  table->setSelectionMode(options.selectionMode);
  table->setWordWrap(false);
  table->setTextElideMode(Qt::ElideRight);
  table->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
  table->setIconSize(options.iconSize);
  auto type = table->font();
  type.setPixelSize(13);
  table->setFont(type);
  table->verticalHeader()->hide();
  table->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
  if (options.rowHeight > 0) table->verticalHeader()->setDefaultSectionSize(options.rowHeight);
  table->horizontalHeader()->setFixedHeight(design::tableHeaderHeight);
  table->setItemDelegate(new ItemDelegate(table));
  auto* existingClearer = table->findChild<QObject*>(QStringLiteral("_uwfBlankClickSelectionClearer"), Qt::FindDirectChildrenOnly);
  if (options.clearSelectionOnBlankClick) {
    if (!existingClearer) new BlankClickSelectionClearer(table);
  } else {
    delete existingClearer;
  }
}
}  // namespace uwf::ui
