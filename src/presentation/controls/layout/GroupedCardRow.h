// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QWidget>

namespace uwf::ui {

// Paints a segmented rounded card row (group header, interior row, or trailing row with bottom gap).
class GroupedCardRow : public QWidget {
  Q_OBJECT
 public:
  explicit GroupedCardRow(bool heading = false, QWidget* parent = nullptr);
  void setHeading(bool heading);
  [[nodiscard]] bool isHeading() const { return m_heading; }
  void setLastInGroup(bool last);
  [[nodiscard]] bool isLastInGroup() const { return m_lastInGroup; }
  void setGroupGap(int gap);
  [[nodiscard]] int groupGap() const { return m_groupGap; }

 protected:
  void paintEvent(QPaintEvent* event) override;

 private:
  bool m_heading = false;
  bool m_lastInGroup = false;
  int m_groupGap = 16;
};

}  // namespace uwf::ui
