// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/inputs/LinkButton.h"

#include <QPushButton>

#include "presentation/design/theme/DesignProperties.h"

namespace uwf::ui {

QPushButton* createLinkButton(const QString& text, const QIcon& icon, QWidget* parent, const LinkButtonOptions& options) {
  auto* button = new QPushButton(icon, text, parent);
  setButtonRole(button, ButtonRole::Link);
  setButtonPaddingX(button, 0);
  if (options.muted) setTextTone(button, TextTone::Muted);
  if (options.iconSize > 0) button->setIconSize({options.iconSize, options.iconSize});
  if (options.fixedHeight > 0) button->setFixedHeight(options.fixedHeight);
  button->setAutoDefault(true);
  if (options.fontSize > 0) {
    auto font = button->font();
    font.setPixelSize(options.fontSize);
    button->setFont(font);
  }
  return button;
}

}  // namespace uwf::ui
