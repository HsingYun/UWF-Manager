// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QColor>
#include <QFont>
#include <QObject>
#include <QPalette>
#include <QString>
#include <QStringList>
#include <functional>
#include <optional>

#include "design/DesignTokens.h"

namespace uwf::ui {
class DesignSystem final : public QObject {
  Q_OBJECT
 public:
  static DesignSystem& instance();
  [[nodiscard]] static QFont defaultFont();
  [[nodiscard]] static QStringList monospaceFamilies();
  [[nodiscard]] bool isLight() const { return m_light; }
  void setLight(bool light);
  void updateLight(bool light, const std::function<void()>& afterStateUpdate);
  [[nodiscard]] bool animationsEnabled() const { return m_animationsEnabled; }
  void setAnimationsEnabled(bool enabled);
  [[nodiscard]] QColor color(design::Color role) const;
  [[nodiscard]] QPalette palette() const;
  [[nodiscard]] static QColor mix(const QColor& from, const QColor& to, qreal amount);
 signals:
  void changed();
  void animationsEnabledChanged(bool enabled);

 private:
  [[nodiscard]] static QFont platformFont();
  [[nodiscard]] static QFont buildDefaultFont();
  std::optional<QFont> m_defaultFont;
  bool m_light = false;
  bool m_animationsEnabled = true;
};
}  // namespace uwf::ui
