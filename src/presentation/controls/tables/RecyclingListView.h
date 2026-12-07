// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QListView>
#include <QPersistentModelIndex>
#include <QTimer>
#include <functional>

namespace uwf::ui {
// Native batched item layout, with a bounded pool of interactive row widgets.
// Data stays in the source model; only visible rows own live controls.
class RecyclingListView final : public QListView {
  Q_OBJECT
 public:
  using Factory = std::function<QWidget*(int, QWidget*)>;
  using Bind = std::function<void(QWidget*, const QModelIndex&)>;
  using Measure = std::function<QSize(const QModelIndex&, int)>;
  RecyclingListView(int kindRole, Factory factory, Bind bind, Measure measure, QWidget* parent = nullptr);
  void setModel(QAbstractItemModel* model) override;
  void doItemsLayout() override;
  void refreshRowSizes();
  void refreshRowSize(const QModelIndex& index);

 protected:
  void showEvent(QShowEvent* event) override;
  void changeEvent(QEvent* event) override;
  void scrollContentsBy(int dx, int dy) override;
  void resizeEvent(QResizeEvent* event) override;
  void updateGeometries() override;
  void dataChanged(const QModelIndex& topLeft, const QModelIndex& bottomRight, const QList<int>& roles = {}) override;
  void rowsInserted(const QModelIndex& parent, int start, int end) override;
  void reset() override;

 private:
  class RowLayout;
  void clearSlots();
  void scheduleSynchronize();
  void synchronize();
  void relayoutKeepingPosition();
  void relayoutKeepingPosition(const QPersistentModelIndex& anchor, int offset, int fallbackPosition);
  [[nodiscard]] bool needsRelayoutForWidth() const;
  [[nodiscard]] QModelIndex firstVisibleIndex() const;
  struct Slot {
    QWidget* widget;
    int kind;
    QPersistentModelIndex index;
  };
  int m_kindRole;
  Factory m_factory;
  Bind m_bind;
  RowLayout* m_rowLayout = nullptr;
  QList<Slot> m_slots;
  QList<QMetaObject::Connection> m_connections;
  QTimer m_syncTimer;
  int m_laidOutWidth = -1;
  bool m_synchronizing = false;
  bool m_layingOut = false;
  bool m_relayouting = false;
};
}  // namespace uwf::ui
