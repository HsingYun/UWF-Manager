// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QObject>

class QProgressBar;
class QVariantAnimation;
class QWidget;

namespace uwf::ui {

class ControlAnimation final : public QObject {
  Q_OBJECT
 public:
  struct States {
    qreal hover = 0;
    qreal press = 0;
  };
  static void attach(QWidget* widget);
  [[nodiscard]] static States currentStates(const QWidget* widget);
  [[nodiscard]] static States states(const QWidget* widget, bool hovered, bool pressed);
  [[nodiscard]] static qreal hover(const QWidget* widget, bool hovered);
  [[nodiscard]] static qreal press(const QWidget* widget, bool pressed);
  [[nodiscard]] static qreal progressValue(const QProgressBar* progress);
  [[nodiscard]] static qreal busyPhase(const QProgressBar* progress);

 protected:
  bool eventFilter(QObject* object, QEvent* event) override;

 private:
  explicit ControlAnimation(QWidget* widget);
  void setHovered(bool hovered);
  void setPressed(bool pressed);
  void reset();
  qreal sampleHover(bool hovered);
  qreal samplePress(bool pressed);

  QWidget* m_widget;
  QVariantAnimation* m_hover;
  QVariantAnimation* m_press;
  qreal m_hoverValue = 0.0;
  qreal m_pressValue = 0.0;
  bool m_hoverTarget = false;
  bool m_pressTarget = false;
  bool m_hoverSynced = false;
  bool m_pressSynced = false;
  bool m_suppressUpdate = false;
};

}  // namespace uwf::ui
