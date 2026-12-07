// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/platform/WindowChromeController.h"

#include <dwmapi.h>
#include <windows.h>

#include <QAbstractButton>
#include <QApplication>
#include <QEvent>
#include <QMainWindow>
#include <QMouseEvent>
#include <QPointer>
#include <cmath>
#include <utility>

#include "presentation/design/theme/DesignProperties.h"
#include "presentation/platform/DesktopPlatform.h"
#include "presentation/platform/WindowAppearance.h"
#include "presentation/platform/WindowAppearanceCommon.h"

namespace uwf::ui {

namespace {

QPoint logicalClientPoint(const QMainWindow* window, const int physicalX, const int physicalY) {
  const qreal scale = window->devicePixelRatioF();
  return {static_cast<int>(std::floor(physicalX / scale)), static_cast<int>(std::floor(physicalY / scale))};
}

QWidget* nonClientTarget(QMainWindow* window, const MSG& message) {
  POINT point{static_cast<short>(LOWORD(message.lParam)), static_cast<short>(HIWORD(message.lParam))};
  if (!ScreenToClient(message.hwnd, &point)) return nullptr;
  return window->childAt(logicalClientPoint(window, point.x, point.y));
}

QAbstractButton* captionButton(QWidget* target) {
  for (; target; target = target->parentWidget()) {
    auto* button = qobject_cast<QAbstractButton*>(target);
    if (button && button->isEnabled() && platform::nativeCaptionHit(button)) return button;
  }
  return nullptr;
}

}  // namespace

struct WindowChromeController::Impl {
  explicit Impl(QMainWindow* target) : window(target) {}

  void setCaptionHover(QAbstractButton* button) {
    if (button == hoveredCaption) return;
    if (hoveredCaption) setNativeCaptionHovered(hoveredCaption, false);
    hoveredCaption = button;
    if (button) setNativeCaptionHovered(button, true);
  }

  QMainWindow* window = nullptr;
  QPointer<QAbstractButton> pressedCaption;
  QPointer<QAbstractButton> hoveredCaption;
  bool captionCaptured = false;
};

WindowChromeController::WindowChromeController(QMainWindow* window, QObject* parent) : QObject(parent), m_impl(std::make_unique<Impl>(window)) {
  detail::setNativeCaptionCommandsEnabled(m_impl->window, true);
  qApp->installEventFilter(this);
}

WindowChromeController::~WindowChromeController() {
  if (qApp) qApp->removeEventFilter(this);
  m_impl->pressedCaption.clear();
  m_impl->hoveredCaption.clear();
  if (std::exchange(m_impl->captionCaptured, false)) ReleaseCapture();
}

void WindowChromeController::applyTitleBarTheme() const { applyWindowAppearance(m_impl->window); }

QRect WindowChromeController::startupGeometry(const QRect& available, const QMargins& frameMargins, const QSize& minimumClientSize) {
  return detail::computeWindowStartupGeometry(available, frameMargins, minimumClientSize);
}

void WindowChromeController::initializeGeometry() const { detail::initializeWindowGeometry(m_impl->window, true); }

void WindowChromeController::raiseToFront() const { detail::raiseWindowToFront(m_impl->window); }

bool WindowChromeController::nativeEvent(void* message, qintptr* result) {
  if (!message) return false;
  auto& d = *m_impl;
  auto* window = d.window;
  const auto* native = static_cast<const MSG*>(message);
  if (handleWindowResize(window, message, result) || handleWindowMenu(window, message, result)) return true;
  if (native->message == WM_CANCELMODE || native->message == WM_CAPTURECHANGED) {
    if (d.captionCaptured && native->message == WM_CANCELMODE) ReleaseCapture();
    d.captionCaptured = false;
    if (d.pressedCaption) {
      d.pressedCaption->setDown(false);
      d.pressedCaption.clear();
      d.setCaptionHover(nullptr);
    }
  }
  if ((d.pressedCaption || d.captionCaptured) && (native->message == WM_MOUSEMOVE || native->message == WM_LBUTTONUP)) {
    if (!d.pressedCaption) {
      if (native->message == WM_LBUTTONUP && d.captionCaptured) {
        d.captionCaptured = false;
        ReleaseCapture();
      }
      if (result) *result = 0;
      return true;
    }
    const QPoint point = logicalClientPoint(window, static_cast<short>(LOWORD(native->lParam)), static_cast<short>(HIWORD(native->lParam)));
    const bool inside = d.pressedCaption->rect().contains(d.pressedCaption->mapFrom(window, point));
    d.pressedCaption->setDown(inside);
    d.setCaptionHover(inside ? d.pressedCaption.data() : nullptr);
    if (native->message == WM_LBUTTONUP) {
      const QPointer<QAbstractButton> button = d.pressedCaption;
      d.pressedCaption.clear();
      button->setDown(false);
      d.setCaptionHover(nullptr);
      if (d.captionCaptured) {
        d.captionCaptured = false;
        ReleaseCapture();
      }
      // The Qt button routes to WM_SYSCOMMAND. Track the custom rectangle here:
      // DefWindowProc's press loop assumes system caption-button geometry.
      if (inside && button && button->isEnabled()) QMetaObject::invokeMethod(button, &QAbstractButton::click, Qt::QueuedConnection);
    }
    if (result) *result = 0;
    return true;
  }
  if (native->message == WM_NCHITTEST) {
    auto* target = nonClientTarget(window, *native);
    if (auto* button = captionButton(target)) {
      if (result) *result = platform::nativeCaptionHit(button);
      return true;
    }
    if (detail::isWindowDragTarget(target)) {
      if (result) *result = HTCAPTION;
      return true;
    }
  }
  const bool captionHit = native->wParam == HTMINBUTTON || native->wParam == HTMAXBUTTON || native->wParam == HTCLOSE;
  if (native->message == WM_NCMOUSEMOVE || native->message == WM_NCMOUSEHOVER || native->message == WM_NCMOUSELEAVE) {
    d.setCaptionHover(captionHit && native->message != WM_NCMOUSELEAVE ? captionButton(nonClientTarget(window, *native)) : nullptr);
    if (native->message == WM_NCMOUSEMOVE) {
      TRACKMOUSEEVENT tracking{sizeof(TRACKMOUSEEVENT), TME_HOVER | TME_LEAVE | TME_NONCLIENT, native->hwnd, HOVER_DEFAULT};
      TrackMouseEvent(&tracking);
    }
    // DWM owns caption hover and the system Snap Layouts flyout, including the
    // hover/leave messages that Qt's frameless platform path may consume.
    LRESULT nativeResult = 0;
    if (!DwmDefWindowProc(native->hwnd, native->message, native->wParam, native->lParam, &nativeResult))
      nativeResult = DefWindowProcW(native->hwnd, native->message, native->wParam, native->lParam);
    if (result) *result = nativeResult;
    return true;
  }
  if ((native->message == WM_NCLBUTTONDOWN || native->message == WM_NCLBUTTONDBLCLK) && captionHit) {
    if (auto* button = captionButton(nonClientTarget(window, *native))) {
      d.pressedCaption = button;
      button->setDown(true);
      d.captionCaptured = true;
      SetCapture(native->hwnd);
    }
    if (result) *result = 0;
    return true;
  }
  return false;
}

bool WindowChromeController::eventFilter(QObject* obj, QEvent* ev) {
  const auto type = ev->type();
  if (type != QEvent::MouseButtonPress && type != QEvent::MouseButtonDblClick) return QObject::eventFilter(obj, ev);
  const auto* widget = qobject_cast<QWidget*>(obj);
  if (!widget || widget->window() != m_impl->window) return QObject::eventFilter(obj, ev);
  if (type == QEvent::MouseButtonDblClick && detail::isWindowDragTarget(obj)) {
    const auto* mouse = static_cast<QMouseEvent*>(ev);
    if (mouse->button() == Qt::LeftButton) {
      SendMessageW(reinterpret_cast<HWND>(m_impl->window->winId()), WM_SYSCOMMAND, m_impl->window->isMaximized() ? SC_RESTORE : SC_MAXIMIZE, 0);
      return true;
    }
  }
  if (type == QEvent::MouseButtonPress && detail::isWindowDragTarget(obj)) {
    auto* me = static_cast<QMouseEvent*>(ev);
    if (me->button() == Qt::LeftButton) {
      // startSystemMove() leaves Qt's toolbar hover tracking stale after a
      // click on Windows.  Let the native caption loop own this interaction;
      // unlike a delayed startSystemMove(), it also preserves drag-to-move.
      startWindowDrag(m_impl->window);
      return true;
    }
  }
  return QObject::eventFilter(obj, ev);
}

}  // namespace uwf::ui
