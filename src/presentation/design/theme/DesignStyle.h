// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QIcon>
#include <QProxyStyle>

namespace uwf::ui {
class DesignStyle final : public QProxyStyle {
 public:
  DesignStyle();
  using QProxyStyle::polish;
  using QProxyStyle::unpolish;
  void polish(QWidget* widget) override;
  void unpolish(QWidget* widget) override;
  void polish(QPalette& palette) override;
  void drawPrimitive(PrimitiveElement element, const QStyleOption* option, QPainter* painter, const QWidget* widget = nullptr) const override;
  void drawControl(ControlElement element, const QStyleOption* option, QPainter* painter, const QWidget* widget = nullptr) const override;
  void drawComplexControl(ComplexControl control, const QStyleOptionComplex* option, QPainter* painter, const QWidget* widget = nullptr) const override;
  [[nodiscard]] QSize sizeFromContents(ContentsType type, const QStyleOption* option, const QSize& size, const QWidget* widget = nullptr) const override;
  [[nodiscard]] int pixelMetric(PixelMetric metric, const QStyleOption* option = nullptr, const QWidget* widget = nullptr) const override;
  [[nodiscard]] int styleHint(StyleHint hint, const QStyleOption* option = nullptr, const QWidget* widget = nullptr,
                              QStyleHintReturn* result = nullptr) const override;
  [[nodiscard]] QRect subControlRect(ComplexControl control, const QStyleOptionComplex* option, SubControl sub, const QWidget* widget = nullptr) const override;
  [[nodiscard]] QRect subElementRect(SubElement element, const QStyleOption* option, const QWidget* widget = nullptr) const override;
  [[nodiscard]] QIcon standardIcon(StandardPixmap standardIcon, const QStyleOption* option = nullptr, const QWidget* widget = nullptr) const override;

 protected:
  bool eventFilter(QObject* object, QEvent* event) override;

 private:
  const QIcon m_lineEditClear{QStringLiteral(":/icons/close.svg")};
  const QIcon m_scrollUp{QStringLiteral(":/icons/scroll_up.svg")};
  const QIcon m_scrollDown{QStringLiteral(":/icons/scroll_down.svg")};
  const QIcon m_scrollLeft{QStringLiteral(":/icons/scroll_left.svg")};
  const QIcon m_scrollRight{QStringLiteral(":/icons/scroll_right.svg")};
};
}  // namespace uwf::ui
