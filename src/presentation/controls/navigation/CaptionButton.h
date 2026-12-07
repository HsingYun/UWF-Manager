// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QPointer>
#include <QPushButton>

namespace uwf::ui {

// Custom-painted window title-bar caption button (Minimize, Maximize/Restore, Close).
class CaptionButton final : public QPushButton {
  Q_OBJECT
 public:
  enum class Kind { Minimize, Maximize, Close };
  explicit CaptionButton(Kind kind, QWidget* parent = nullptr);
  ~CaptionButton() override;
  [[nodiscard]] Kind kind() const { return m_kind; }

 signals:
  void windowStateChanged();

 protected:
  bool event(QEvent* event) override;
  bool eventFilter(QObject* object, QEvent* event) override;
  void paintEvent(QPaintEvent* event) override;

 private:
  void syncWindowObserver();
  const Kind m_kind;
  QPointer<QWidget> m_observedWindow;
};

}  // namespace uwf::ui
