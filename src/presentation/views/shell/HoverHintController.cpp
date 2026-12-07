// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/views/shell/HoverHintController.h"

#include <QAbstractItemView>
#include <QAction>
#include <QApplication>
#include <QCursor>
#include <QDialog>
#include <QHoverEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QTabBar>
#include <QWidget>

#include "design/DesignTokens.h"

namespace uwf::ui {
namespace {
QPoint eventPosition(QWidget* widget, QEvent* event) {
  switch (event->type()) {
    case QEvent::MouseMove:
      return static_cast<const QMouseEvent*>(event)->position().toPoint();
    case QEvent::HoverEnter:
    case QEvent::HoverMove:
      return static_cast<const QHoverEvent*>(event)->position().toPoint();
    default:
      return widget->mapFromGlobal(QCursor::pos());
  }
}
}  // namespace
HoverHintController::HoverHintController(QWidget* rootWindow, QObject* parent) : QObject(parent), m_rootWindow(rootWindow) {
  m_delay.setSingleShot(true);
  m_delay.setTimerType(Qt::PreciseTimer);
  m_delay.setInterval(design::statusHoverDelayMs);
  connect(&m_delay, &QTimer::timeout, this, [this] {
    if (m_target) m_target->showHover(m_source ? m_hint : QString{});
  });
  qApp->installEventFilter(this);
}
void HoverHintController::setTarget(TransientLabel* target) {
  clearHint();
  m_target = target;
}
void HoverHintController::clearHint() {
  m_delay.stop();
  m_source.clear();
  m_lastItemIndex = QPersistentModelIndex{};
  m_hint.clear();
  if (m_target) m_target->showHover({});
}
void HoverHintController::queueHint(QWidget* source, const QString& text) {
  // Mouse events can bubble from a hinted child to an unhinted ancestor.
  if (text.isEmpty() && m_source && source != m_source && source->isAncestorOf(m_source)) return;
  if (m_source == source && m_hint == text) return;
  m_source = source;
  m_hint = text;
  m_delay.start();
}
bool HoverHintController::eventFilter(QObject* object, QEvent* event) {
  if (!m_target || !m_rootWindow) return false;
  const auto type = event->type();
  if (type != QEvent::Show && type != QEvent::ToolTip && type != QEvent::MouseButtonPress && type != QEvent::Leave && type != QEvent::HoverLeave &&
      type != QEvent::Hide && type != QEvent::Enter && type != QEvent::HoverEnter && type != QEvent::MouseMove && type != QEvent::HoverMove)
    return false;
  auto* widget = qobject_cast<QWidget*>(object);
  if (!widget) return false;
  // Dialogs retain their own tooltips and never publish a pending main hint.
  QWidget* const topWindow = widget->window();
  QMenu* menu = nullptr;
  if (topWindow != m_rootWindow) {
    if (qobject_cast<QDialog*>(topWindow)) {
      if (type == QEvent::Show) clearHint();
      return false;
    }
    menu = qobject_cast<QMenu*>(widget);
    if (!menu) return false;
    bool owned = false;
    for (QObject* ancestor = menu->parent(); ancestor; ancestor = ancestor->parent()) {
      if (qobject_cast<QDialog*>(ancestor)) {
        if (type == QEvent::Show) clearHint();
        return false;
      }
      if (ancestor == m_rootWindow) {
        owned = true;
        break;
      }
    }
    if (!owned) return false;
  }
  if (type == QEvent::ToolTip) return true;
  if (type == QEvent::MouseButtonPress) {
    clearHint();
    return false;
  }
  if (type == QEvent::Leave || type == QEvent::HoverLeave || type == QEvent::Hide) {
    if (m_source && (widget == m_source || widget->isAncestorOf(m_source))) {
      m_delay.stop();
      m_source.clear();
      m_lastItemIndex = QPersistentModelIndex{};
      m_hint.clear();
      m_delay.start();
    }
    return false;
  }
  if (type != QEvent::Enter && type != QEvent::HoverEnter && type != QEvent::MouseMove && type != QEvent::HoverMove) return false;
  const auto position = eventPosition(widget, event);
  QString hint;
  if (menu) {
    m_lastItemIndex = QPersistentModelIndex{};
    auto* action = menu->actionAt(position);
    if (action && action->toolTip() != action->text()) hint = action->toolTip();
  } else {
    if (auto* bar = qobject_cast<QTabBar*>(widget)) {
      m_lastItemIndex = QPersistentModelIndex{};
      hint = bar->tabToolTip(bar->tabAt(position));
    } else if (auto* view = qobject_cast<QAbstractItemView*>(widget->parentWidget()); view && view->viewport() == widget) {
      const auto index = view->indexAt(position);
      if (widget == m_source && index.isValid() && index == m_lastItemIndex) return false;
      m_lastItemIndex = index;
      hint = index.data(Qt::ToolTipRole).toString();
    } else {
      m_lastItemIndex = QPersistentModelIndex{};
    }
    if (hint.isEmpty()) {
      auto* ancestor = widget;
      while (ancestor && ancestor->toolTip().isEmpty() && ancestor != m_rootWindow) ancestor = ancestor->parentWidget();
      if (ancestor) hint = ancestor->toolTip();
    }
  }
  queueHint(widget, hint);
  return false;
}
}  // namespace uwf::ui
