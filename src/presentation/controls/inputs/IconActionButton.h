// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QPushButton>

namespace uwf::ui {

// Compact icon-only action button supporting quiet (with optional pending dot),
// information, and restriction tones.
class IconActionButton final : public QPushButton {
  Q_OBJECT
 public:
  enum class Tone { Quiet, Information, Restriction };
  explicit IconActionButton(Tone tone = Tone::Quiet, QWidget* parent = nullptr);
  [[nodiscard]] Tone tone() const { return m_tone; }
  void setIndicatorVisible(bool visible);
  [[nodiscard]] bool isIndicatorVisible() const { return m_indicatorVisible; }

 protected:
  void paintEvent(QPaintEvent* event) override;

 private:
  void syncQuietIconColor();
  const Tone m_tone;
  bool m_indicatorVisible = false;
};

}  // namespace uwf::ui
