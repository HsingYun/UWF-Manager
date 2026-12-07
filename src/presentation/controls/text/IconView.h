// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QIcon>
#include <QWidget>
#include <optional>

#include "design/DesignTokens.h"

namespace uwf::ui {
class IconView final : public QWidget {
  Q_OBJECT
 public:
  explicit IconView(const QIcon& icon, int size = design::iconSize, std::optional<design::Color> color = design::Color::Muted, QWidget* parent = nullptr);
  void setIcon(const QIcon& icon);
  void setColorRole(design::Color color);
  void setOpticalCentering(bool enabled);
  void setVerticalAlignmentOffset(qreal offset);
  [[nodiscard]] QSize sizeHint() const override;
  [[nodiscard]] QSize minimumSizeHint() const override;

 protected:
  void paintEvent(QPaintEvent* event) override;

 private:
  QIcon m_icon;
  int m_size;
  std::optional<design::Color> m_color;
  bool m_opticalCentering = true;
  qreal m_verticalOffset = 0;
};
}  // namespace uwf::ui
