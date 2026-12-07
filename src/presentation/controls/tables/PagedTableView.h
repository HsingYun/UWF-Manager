// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QPointer>
#include <QTableView>

namespace uwf::presentation {
class PageProxyModel;
}
namespace uwf::ui {
class PagedViewController;
class PagedTableView final : public QTableView {
  Q_OBJECT
 public:
  PagedTableView(presentation::PageProxyModel& pages, int rowHeight, QWidget* parent = nullptr);
  ~PagedTableView() override;
  [[nodiscard]] QSize minimumSizeHint() const override;

 protected:
  void keyPressEvent(QKeyEvent* event) override;

 private:
  const int m_rowHeight;
  QPointer<PagedViewController> m_scrolling;
};
}  // namespace uwf::ui
