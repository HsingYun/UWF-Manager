// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/inputs/SearchField.h"

#include <QAction>
#include <QIcon>

namespace uwf::ui {
SearchField::SearchField(QWidget* parent) : QLineEdit(parent) {
  auto type = font();
  type.setPixelSize(12);
  type.setWeight(QFont::Normal);
  setFont(type);
  setClearButtonEnabled(true);
  addAction(QIcon(QStringLiteral(":/icons/search.svg")), LeadingPosition);
}
}  // namespace uwf::ui
#include "moc_SearchField.cpp"
