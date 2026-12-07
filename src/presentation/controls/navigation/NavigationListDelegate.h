// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QPointer>
#include <QStyledItemDelegate>

class QListView;

namespace uwf::ui {

// Renders grouped navigation sidebar rows with section headers, tinted icons, and stable hover highlights.
class NavigationListDelegate final : public QStyledItemDelegate {
  Q_OBJECT
 public:
  explicit NavigationListDelegate(QListView* view);
  [[nodiscard]] QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override;
  void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override;

 private:
  QPointer<QListView> m_view;
};

}  // namespace uwf::ui
