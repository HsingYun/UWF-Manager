// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/platform/WindowChromeController.h"

#include <QApplication>
#include <QEvent>
#include <QMainWindow>
#include <QMouseEvent>

#include "presentation/platform/WindowAppearance.h"
#include "presentation/platform/WindowAppearanceCommon.h"

namespace uwf::ui {

struct WindowChromeController::Impl {
  explicit Impl(QMainWindow* target) : window(target) {}
  QMainWindow* window = nullptr;
};

WindowChromeController::WindowChromeController(QMainWindow* window, QObject* parent) : QObject(parent), m_impl(std::make_unique<Impl>(window)) {
  qApp->installEventFilter(this);
}
WindowChromeController::~WindowChromeController() {
  if (qApp) qApp->removeEventFilter(this);
}
void WindowChromeController::applyTitleBarTheme() const {}
QRect WindowChromeController::startupGeometry(const QRect& available, const QMargins& frameMargins, const QSize& minimumClientSize) {
  return detail::computeWindowStartupGeometry(available, frameMargins, minimumClientSize);
}
void WindowChromeController::initializeGeometry() const { detail::initializeWindowGeometry(m_impl->window, false); }
void WindowChromeController::raiseToFront() const { detail::raiseWindowToFront(m_impl->window); }
bool WindowChromeController::nativeEvent(void*, qintptr*) { return false; }
bool WindowChromeController::eventFilter(QObject* object, QEvent* event) {
  const auto type = event->type();
  if (type != QEvent::MouseButtonPress && type != QEvent::MouseButtonDblClick) return QObject::eventFilter(object, event);
  const auto* widget = qobject_cast<QWidget*>(object);
  if (!widget || widget->window() != m_impl->window || !detail::isWindowDragTarget(object)) return QObject::eventFilter(object, event);
  const auto* mouse = static_cast<QMouseEvent*>(event);
  if (mouse->button() != Qt::LeftButton) return QObject::eventFilter(object, event);
  if (type == QEvent::MouseButtonPress) {
    startWindowDrag(m_impl->window);
    return true;
  }
  m_impl->window->isMaximized() ? m_impl->window->showNormal() : m_impl->window->showMaximized();
  return true;
}

}  // namespace uwf::ui
