// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QString>
#include <QTabWidget>

namespace uwf::ui {
class TabView final : public QTabWidget {
  Q_OBJECT
 public:
  enum class Kind { Pages, Volumes, Entries };
  enum class PageHeightMode { Default, CurrentPage, TallestPage };
  explicit TabView(QWidget* parent = nullptr);
  void setKind(Kind kind);
  void setTabCount(int index, int count);
  [[nodiscard]] int tabCount(int index) const;
  void setTabIndicator(int index, const QString& iconResource, const QString& hint);
  [[nodiscard]] QString tabIndicator(int index) const;
  void setCompact(bool compact);
  void setPageHeightMode(PageHeightMode mode);
  [[nodiscard]] PageHeightMode pageHeightMode() const { return m_pageHeightMode; }
  [[nodiscard]] QSize sizeHint() const override;
  [[nodiscard]] QSize minimumSizeHint() const override;
  [[nodiscard]] bool hasHeightForWidth() const override;
  [[nodiscard]] int heightForWidth(int width) const override;

 protected:
  void paintEvent(QPaintEvent* event) override;
  void tabInserted(int index) override;

 private:
  [[nodiscard]] int tabStripHeight() const;
  void preservePageScroll(QWidget* page, bool syncExisting);
  PageHeightMode m_pageHeightMode = PageHeightMode::Default;
};
}  // namespace uwf::ui
