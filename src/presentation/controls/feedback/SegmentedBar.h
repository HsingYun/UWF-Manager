// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QWidget>
#include <cstdint>

#include "design/DesignTokens.h"

namespace uwf::ui {

// Normalized consumption bar with threshold markers and semantic fill role.
class SegmentedBar final : public QWidget {
  Q_OBJECT
 public:
  explicit SegmentedBar(QWidget* parent = nullptr);

  void setData(uint32_t current, uint32_t warning, uint32_t critical, uint64_t total, design::Color fillRole = design::Color::Accent);

  [[nodiscard]] QSize sizeHint() const override;
  [[nodiscard]] QSize minimumSizeHint() const override;

 protected:
  void paintEvent(QPaintEvent* event) override;

 private:
  uint32_t m_current = 0;
  uint32_t m_warning = 0;
  uint32_t m_critical = 0;
  uint64_t m_total = 0;
  design::Color m_fillRole = design::Color::Accent;
};

}  // namespace uwf::ui
