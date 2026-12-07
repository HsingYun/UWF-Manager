// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/views/shell/WindowTitleBar.h"

#include <QAction>
#include <QEvent>
#include <QHBoxLayout>
#include <QMenu>
#include <QToolButton>

#include "presentation/appearance/I18n.h"
#include "presentation/controls/layout/AlignedGraphic.h"
#include "presentation/controls/navigation/CaptionButton.h"
#include "presentation/controls/navigation/CommandMenu.h"
#include "presentation/controls/text/IconView.h"
#include "presentation/controls/text/TextLabel.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/platform/DesktopPlatform.h"

namespace uwf::ui {
namespace {
using WindowCommand = platform::CaptionCommand;
CaptionButton::Kind captionKind(const WindowCommand command) {
  return command == WindowCommand::Minimize   ? CaptionButton::Kind::Minimize
         : command == WindowCommand::Maximize ? CaptionButton::Kind::Maximize
                                              : CaptionButton::Kind::Close;
}
void updateCaptionName(CaptionButton* button, const WindowCommand command) {
  const QString name = command == WindowCommand::Minimize   ? I18n::tr("Minimize")
                       : command == WindowCommand::Maximize ? (button->window() && button->window()->isMaximized() ? I18n::tr("Restore") : I18n::tr("Maximize"))
                                                            : I18n::tr("Close");
  setAccessibleLabel(button, name);
  button->setToolTip(name);
}
}  // namespace
WindowTitleBar::WindowTitleBar(QWidget* parent) : Surface(design::Color::Window, parent), m_utilities(new QHBoxLayout()) {
  setObjectName(QStringLiteral("mainTitleBar"));
  setWindowDragSurface(this, true);
  setFixedHeight(49);
  auto* row = m_row = new QHBoxLayout(this);
  syncDirectionalMargins();
  row->setSpacing(0);
  auto* appIcon = new IconView(QIcon(QStringLiteral(":/icons/app.svg")), 25, std::nullopt, this);
  appIcon->setObjectName(QStringLiteral("mainApplicationIcon"));
  auto* title = new TextLabel(I18n::applicationTitle(), TextStyle::Label, this);
  title->setObjectName(QStringLiteral("mainApplicationName"));
  title->setAlignment(Qt::AlignLeading | Qt::AlignVCenter);
  title->setElideMode(Qt::ElideRight);
  title->setFixedHeight(25);
  auto titleFont = title->font();
  titleFont.setWeight(QFont::DemiBold);
  title->setFont(titleFont);
  row->addWidget(new AlignedGraphic(appIcon, title, this));
  row->addSpacing(10);
  row->addWidget(title, 0, Qt::AlignVCenter);
  I18n::bind(this, [this, title] {
    title->setText(I18n::applicationTitle());
    syncDirectionalMargins();
  });
  row->addStretch();
  m_utilities->setSpacing(4);
  row->addLayout(m_utilities);
  row->addSpacing(16);
  for (auto command : {WindowCommand::Minimize, WindowCommand::Maximize, WindowCommand::Close}) {
    auto* button = new CaptionButton(captionKind(command), this);
    platform::configureCaptionButton(button, command);
    connect(button, &QPushButton::clicked, button, [button, command] { platform::invokeCaptionCommand(button->window(), command); });
    if (command == WindowCommand::Maximize)
      connect(button, &CaptionButton::windowStateChanged, button, [button, command] { updateCaptionName(button, command); });
    I18n::bind(button, [button, command] { updateCaptionName(button, command); });
    m_windowCommands.append(button);
    row->addWidget(button);
  }
}
void WindowTitleBar::addUtility(QAction* action) {
  auto* button = new QToolButton(this);
  button->setAutoRaise(true);
  setButtonRole(button, ButtonRole::Quiet);
  button->setDefaultAction(action);
  button->setFixedSize(30, 30);
  button->setIconSize({16, 16});
  button->setToolButtonStyle(Qt::ToolButtonIconOnly);
  if (action->isCheckable()) {
    setButtonCheckedIconOnly(button, true);
    button->setObjectName(QStringLiteral("hubVisibilityButton"));
  }
  if (action->menu()) {
    button->setPopupMode(QToolButton::InstantPopup);
    if (auto* menu = qobject_cast<CommandMenu*>(action->menu())) menu->setAnchor(button);
  }
  m_utilities->addWidget(button);
  m_focusOrder.append(button);
  const auto order = m_focusOrder + m_windowCommands;
  for (int index = 1; index < order.size(); ++index) QWidget::setTabOrder(order[index - 1], order[index]);
}
void WindowTitleBar::changeEvent(QEvent* event) {
  Surface::changeEvent(event);
  if (event->type() == QEvent::LayoutDirectionChange) syncDirectionalMargins();
}
void WindowTitleBar::syncDirectionalMargins() {
  if (!m_row) return;
  const bool rtl = layoutDirection() == Qt::RightToLeft;
  m_row->setContentsMargins(rtl ? 0 : 21, 0, rtl ? 21 : 0, 0);
}
}  // namespace uwf::ui
