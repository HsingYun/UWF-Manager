// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QRect>
class QFocusFrame;

namespace uwf::ui {
class FocusIndicator final : public QObject {
 public:
  static void install();
  [[nodiscard]] static bool keyboardNavigation();

 protected:
  bool eventFilter(QObject* object, QEvent* event) override;

 private:
  FocusIndicator();
  void updateIndicator();
  void setKeyboardNavigation(bool keyboard);
  bool m_keyboard = false;
  bool m_pendingRefresh = false;
  QPointer<QFocusFrame> m_frame;
  QMetaObject::Connection m_targetUpdate;
  QRect m_tabFocusRect;
};
}  // namespace uwf::ui
