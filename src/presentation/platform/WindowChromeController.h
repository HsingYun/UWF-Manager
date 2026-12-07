// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QMargins>
#include <QObject>
#include <QRect>
#include <memory>

class QMainWindow;

namespace uwf::ui {

// Native window geometry, resizing, activation and drag interactions.
class WindowChromeController : public QObject {
 public:
  explicit WindowChromeController(QMainWindow* window, QObject* parent = nullptr);
  ~WindowChromeController() override;

  void applyTitleBarTheme() const;
  void initializeGeometry() const;
  [[nodiscard]] static QRect startupGeometry(const QRect& available, const QMargins& frameMargins, const QSize& minimumClientSize);
  void raiseToFront() const;
  bool nativeEvent(void* message, qintptr* result);

 protected:
  bool eventFilter(QObject* obj, QEvent* ev) override;

 private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
};

}  // namespace uwf::ui
