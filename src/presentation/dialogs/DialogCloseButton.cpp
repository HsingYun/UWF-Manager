// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/dialogs/DialogCloseButton.h"

#include <QIcon>
#include <QKeyEvent>

#include "design/DesignTokens.h"
#include "presentation/appearance/I18n.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/dialogs/DialogAppearance.h"

namespace uwf::ui {
DialogCloseButton::DialogCloseButton(QWidget* parent) : QPushButton(parent) {
  setObjectName(QStringLiteral("dialogCloseButton"));
  I18n::bind(this, [this] { setAccessibleLabel(this, I18n::tr("Close")); });
  setIcon(QIcon(QStringLiteral(":/icons/close.svg")));
  setIconSize(QSize(design::closeIconSize, design::closeIconSize));
  setFixedSize(design::closeSize, design::closeSize);
  setAutoDefault(false);
  setDialogAction(this, DialogAction::Close);
}

void DialogCloseButton::keyPressEvent(QKeyEvent* event) {
  const auto modifiers = event->modifiers();
  if ((event->key() == Qt::Key_Return && modifiers == Qt::NoModifier) ||
      (event->key() == Qt::Key_Enter && (modifiers == Qt::NoModifier || modifiers == Qt::KeypadModifier))) {
    click();
    event->accept();
    return;
  }
  QPushButton::keyPressEvent(event);
}
}  // namespace uwf::ui
