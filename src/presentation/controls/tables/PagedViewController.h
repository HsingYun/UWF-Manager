// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QObject>
#include <QPointer>
#include <QTimer>
class QAbstractItemView;
class QScrollBar;
class QWidget;

namespace uwf::presentation {
class PageProxyModel;
}
namespace uwf::ui {
class PagedWindowLayout;
// The concrete view owns its controller as a member so event filtering ends
// before Qt starts destroying the item view and its scroll area.
class PagedViewController final : public QObject {
  Q_OBJECT
 public:
  PagedViewController(QAbstractItemView* view, presentation::PageProxyModel& pages, int rowHeight);
  ~PagedViewController() override;
  void updateGeometry();
  [[nodiscard]] QAbstractItemView* view() const { return m_view; }
  [[nodiscard]] int rowHeight() const { return m_rowHeight; }
  [[nodiscard]] int availableViewportHeight() const;

 protected:
  bool eventFilter(QObject* object, QEvent* event) override;

 private:
  void syncPage();
  void syncOverlay();
  void showOverlay();
  void raiseOverlay();
  [[nodiscard]] QRect overlayGeometry() const;
  void useItemScrolling();
  void beginDrag();
  QPointer<QAbstractItemView> m_view;
  QPointer<QWidget> m_viewport;
  QPointer<QScrollBar> m_horizontalBar;
  QPointer<PagedWindowLayout> m_windowLayout;
  QPointer<presentation::PageProxyModel> m_pages;
  QPointer<QScrollBar> m_overlay;
  QMetaObject::Connection m_overlayValueConnection;
  QTimer m_idle;
  int m_rowHeight;
  bool m_changingMode = false;
  bool m_updatingGeometry = false;
  bool m_edgeHovered = false;
  bool m_overlayHovered = false;
};
}  // namespace uwf::ui
