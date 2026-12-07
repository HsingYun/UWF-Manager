// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QString>
#include <functional>

#include "presentation/controls/layout/Surface.h"

namespace uwf::ui {
class TextLabel;

class HoverToolTip final : public Surface {
  Q_OBJECT
 public:
  static constexpr int delayMs = design::tooltipDelayMs;
  explicit HoverToolTip(QWidget* parent = nullptr);
  [[nodiscard]] TextLabel* textLabel() const { return m_label; }
  void setText(const QString& text);

  // Idempotent per target: observes the target's visible bounds with a
  // visible-only coarse timer (safe for click-through HUDs).
  static void watchTarget(QWidget* target, std::function<QString()> text);

 private:
  TextLabel* m_label = nullptr;
};
}  // namespace uwf::ui
