// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/design/controls/FocusIndicator.h"

#include <QAbstractButton>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QComboBox>
#include <QFocusFrame>
#include <QKeyEvent>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QTabBar>
#include <QTextEdit>

#include "presentation/design/theme/DesignProperties.h"

namespace uwf::ui {
namespace {
bool isTextEditingControl(const QWidget* control) {
  for (; control; control = control->parentWidget()) {
    if (qobject_cast<const QLineEdit*>(control) || qobject_cast<const QTextEdit*>(control) || qobject_cast<const QPlainTextEdit*>(control) ||
        qobject_cast<const QAbstractSpinBox*>(control))
      return true;
    if (const auto* combo = qobject_cast<const QComboBox*>(control); combo && combo->isEditable()) return true;
    if (control->isWindow()) break;
  }
  return false;
}
}  // namespace
void FocusIndicator::install() {
  if (!qApp->findChild<QObject*>(QStringLiteral("designFocusIndicator"), Qt::FindDirectChildrenOnly)) new FocusIndicator();
}
bool FocusIndicator::keyboardNavigation() {
  const auto* indicator = qApp->findChild<QObject*>(QStringLiteral("designFocusIndicator"), Qt::FindDirectChildrenOnly);
  return indicator && static_cast<const FocusIndicator*>(indicator)->m_keyboard;
}
FocusIndicator::FocusIndicator() : QObject(qApp) {
  setObjectName(QStringLiteral("designFocusIndicator"));
  qApp->installEventFilter(this);
  connect(qApp, &QApplication::focusChanged, this, [this] { updateIndicator(); });
}
void FocusIndicator::setKeyboardNavigation(const bool keyboard) {
  if (m_keyboard == keyboard) return;
  m_keyboard = keyboard;
  updateIndicator();
  if (auto* target = QApplication::focusWidget()) target->update();
}
void FocusIndicator::updateIndicator() {
  m_pendingRefresh = false;
  auto* target = QApplication::focusWidget();
  if (target && qobject_cast<QLineEdit*>(target) &&
      (qobject_cast<QAbstractSpinBox*>(target->parentWidget()) || qobject_cast<QComboBox*>(target->parentWidget())))
    target = target->parentWidget();
  const bool supported = target && (qobject_cast<QAbstractButton*>(target) || qobject_cast<QComboBox*>(target) || qobject_cast<QAbstractSpinBox*>(target) ||
                                    qobject_cast<QLineEdit*>(target) || isFocusIndicatorEnabled(target));
  if (!m_keyboard || !supported || !target->isVisible() || !target->isEnabled()) {
    QObject::disconnect(m_targetUpdate);
    m_tabFocusRect = {};
    if (m_frame) {
      m_frame->setWidget(nullptr);
      m_frame->hide();
    }
    return;
  }
  if (!m_frame) m_frame = new QFocusFrame(target->window());
  QObject::disconnect(m_targetUpdate);
  if (auto* tabs = qobject_cast<QTabBar*>(target)) {
    m_tabFocusRect = tabs->currentIndex() >= 0 ? tabs->tabRect(tabs->currentIndex()) : QRect{};
    m_targetUpdate = connect(tabs, &QTabBar::currentChanged, this, [this, tabs = QPointer(tabs)] {
      m_tabFocusRect = tabs && tabs->currentIndex() >= 0 ? tabs->tabRect(tabs->currentIndex()) : QRect{};
      if (m_frame) m_frame->update();
    });
  } else {
    m_tabFocusRect = {};
  }
  m_frame->setWidget(target);
  if (m_frame->widget() != target) {
    QObject::disconnect(m_targetUpdate);
    m_tabFocusRect = {};
    return;
  }
  // Raise and keep the frame shown even when a QScrollArea focus change has not
  // yet run ensureWidgetVisible(); the viewport clips it until scrolling brings it in.
  m_frame->raise();
  m_frame->show();
  m_frame->update();
}
bool FocusIndicator::eventFilter(QObject* object, QEvent* event) {
  const auto type = event->type();
  if (type == QEvent::MouseButtonPress || type == QEvent::TouchBegin) setKeyboardNavigation(false);
  if (type == QEvent::KeyPress) {
    const int key = static_cast<QKeyEvent*>(event)->key();
    const bool traversal = key == Qt::Key_Tab || key == Qt::Key_Backtab;
    const bool editing = isTextEditingControl(QApplication::focusWidget());
    if (traversal || (!editing && key != Qt::Key_Shift && key != Qt::Key_Control && key != Qt::Key_Alt && key != Qt::Key_Meta)) setKeyboardNavigation(true);
  }
  if (m_keyboard && m_frame && object == m_frame->widget()) {
    if (type == QEvent::StyleChange && !m_pendingRefresh) {
      // QFocusFrame hides itself on StyleChange; restore once the event finishes.
      m_pendingRefresh = true;
      QMetaObject::invokeMethod(this, [this] { updateIndicator(); }, Qt::QueuedConnection);
    } else if (type == QEvent::LayoutDirectionChange && qobject_cast<const QTabBar*>(object)) {
      m_tabFocusRect = {};
      m_frame->update();
    } else if (type == QEvent::Paint || type == QEvent::LayoutRequest || type == QEvent::Resize) {
      if (const auto* tabs = qobject_cast<const QTabBar*>(object)) {
        const QRect rect = tabs->currentIndex() >= 0 ? tabs->tabRect(tabs->currentIndex()) : QRect{};
        if (rect != m_tabFocusRect) {
          m_tabFocusRect = rect;
          m_frame->update();
        }
      }
    }
  }
  return false;
}
}  // namespace uwf::ui
