// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QIcon>
#include <QString>

class QPushButton;
class QWidget;

namespace uwf::ui {

struct LinkButtonOptions {
  int fontSize = 12;
  int iconSize = 14;
  int fixedHeight = 0;
  bool muted = false;
};

[[nodiscard]] QPushButton* createLinkButton(const QString& text, const QIcon& icon, QWidget* parent, const LinkButtonOptions& options = {});

}  // namespace uwf::ui
