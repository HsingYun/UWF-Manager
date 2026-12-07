// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/design/painting/MenuPainting.h"

#include <QPainter>
#include <QPainterPath>
#include <QRegularExpression>
#include <QtMath>

#include "presentation/design/controls/ControlShape.h"
#include "presentation/design/painting/IconPainting.h"
#include "presentation/design/painting/ItemHighlight.h"
#include "presentation/design/painting/TextPainting.h"
#include "presentation/design/theme/DesignSystem.h"

namespace uwf::ui {
namespace {
using design::Color;
QColor themeColor(const Color role) { return DesignSystem::instance().color(role); }
}  // namespace

QString menuItemDisplayLabel(QString label) {
  static const QRegularExpression suffix(QStringLiteral(R"(\s*[（(]&[A-Za-z0-9][）)])"));
  return label.remove(suffix);
}

int menuItemPreferredWidth(const QString& text, const QIcon& icon, const bool checkable, const bool submenu, const QFont& font, const bool heading) {
  const QString label = menuItemDisplayLabel(text.section(QLatin1Char('\t'), 0, 0));
  const QString shortcut = text.section(QLatin1Char('\t'), 1);
  QFont shortcutFont = font;
  shortcutFont.setPixelSize(11);
  const int leading = heading || icon.isNull() ? 10 : 36;
  const int trailing = shortcut.isEmpty() ? 10 + (checkable ? 26 : 0) + (submenu ? 26 : 0) : 15 + qCeil(textLineSize(shortcut, shortcutFont).width()) + 24;
  return leading + qCeil(textLineSize(label, font, true).width()) + trailing + 4;
}

void paintMenuItem(QPainter& painter, const QWidget* host, const MenuItemPaintSpec& spec) {
  painter.save();
  painter.setLayoutDirection(spec.direction);
  const QRect r = spec.rect;
  const auto visual = [&](QRectF bounds) {
    if (spec.direction == Qt::RightToLeft) bounds.moveLeft(r.left() + r.right() + 1 - bounds.right());
    return bounds;
  };
  if (spec.itemType == QStyleOptionMenuItem::Separator) {
    painter.setPen(themeColor(Color::LineSoft));
    painter.drawLine(r.left() + 5, r.center().y(), r.right() - 5, r.center().y());
    painter.restore();
    return;
  }
  if (!spec.enabled && !spec.heading) painter.setOpacity(painter.opacity() * .4);
  const qreal highlight = ItemHighlight::opacity(host, spec.highlightKey, spec.enabled && spec.selected);
  paintControlShape(painter, r, 4, DesignSystem::mix(Qt::transparent, themeColor(Color::Hover), highlight), Qt::transparent);
  const QColor ink = themeColor(spec.destructive ? Color::Danger : Color::Text);
  painter.setFont(spec.font);
  const QRectF glyph = visual(QRectF(r.left() + 10, QRectF(r).center().y() - 8, 16, 16));
  if (!spec.icon.isNull()) paintIcon(painter, spec.icon, glyph, themeColor(spec.destructive ? Color::Danger : Color::Muted));
  const QString label = menuItemDisplayLabel(spec.text.section(QLatin1Char('\t'), 0, 0));
  const QString shortcut = spec.text.section(QLatin1Char('\t'), 1);
  QFont shortcutFont = spec.font;
  shortcutFont.setPixelSize(11);
  const int leading = spec.heading || spec.icon.isNull() ? 10 : 36;
  const bool submenu = spec.itemType == QStyleOptionMenuItem::SubMenu;
  const int trailing = shortcut.isEmpty() ? 10 + (spec.checkType != QStyleOptionMenuItem::NotCheckable ? 26 : 0) + (submenu ? 26 : 0)
                                          : 15 + qCeil(textLineSize(shortcut, shortcutFont).width()) + 24;
  painter.setPen(ink);
  paintTextLine(painter, visual(r.adjusted(leading, 0, -trailing, 0)), label, spec.font, Qt::AlignVCenter | Qt::AlignLeading, true);
  painter.setPen(themeColor(Color::Faint));
  paintTextLine(painter, visual(r.adjusted(leading, 0, -15, 0)), shortcut, shortcutFont, Qt::AlignVCenter | Qt::AlignTrailing);
  if (submenu)
    paintChevronArrow(painter, visual(QRectF(r.right() - 20, QRectF(r).center().y() - 5, 10, 10)), themeColor(Color::Muted),
                      spec.direction == Qt::RightToLeft ? Qt::LeftArrow : Qt::RightArrow);
  if (spec.checked) {
    const auto mark = visual(QRectF(r.right() - (submenu ? 51 : 25), QRectF(r).center().y() - 7.5, 15, 15));
    QPainterPath path;
    path.moveTo(mark.left() + 12.5, mark.top() + 3.75);
    path.lineTo(mark.left() + 5.625, mark.top() + 10.625);
    path.lineTo(mark.left() + 2.5, mark.top() + 7.5);
    paintIconPath(painter, path, mark, themeColor(Color::Accent), 1.65 * 15 / 24);
  }
  painter.restore();
}

}  // namespace uwf::ui
