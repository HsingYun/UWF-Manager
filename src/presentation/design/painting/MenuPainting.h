// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QFont>
#include <QIcon>
#include <QRect>
#include <QString>
#include <QStyleOptionMenuItem>
#include <cstdint>

class QPainter;
class QWidget;

namespace uwf::ui {

struct MenuItemPaintSpec {
  QRect rect;
  Qt::LayoutDirection direction = Qt::LeftToRight;
  QFont font;
  QString text;
  QIcon icon;
  QStyleOptionMenuItem::MenuItemType itemType = QStyleOptionMenuItem::Normal;
  QStyleOptionMenuItem::CheckType checkType = QStyleOptionMenuItem::NotCheckable;
  bool enabled = true;
  bool selected = false;
  bool checked = false;
  bool heading = false;
  bool destructive = false;
  std::uint64_t highlightKey = 0;
};

[[nodiscard]] QString menuItemDisplayLabel(QString label);
[[nodiscard]] int menuItemPreferredWidth(const QString& text, const QIcon& icon, bool checkable, bool submenu, const QFont& font, bool heading = false);
void paintMenuItem(QPainter& painter, const QWidget* host, const MenuItemPaintSpec& spec);

}  // namespace uwf::ui
