// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/navigation/CommandBar.h"

#include <QAction>
#include <QEvent>
#include <QHBoxLayout>
#include <QResizeEvent>
#include <QStyle>
#include <QStyleOptionToolButton>
#include <QToolButton>
#include <utility>

#include "presentation/design/theme/DesignProperties.h"

namespace uwf::ui {
namespace {
class CommandBarButton final : public QToolButton {
 public:
  explicit CommandBarButton(const bool optional, QWidget* parent) : QToolButton(parent), m_optional(optional) {
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  }
  [[nodiscard]] bool isOptional() const { return m_optional; }
  [[nodiscard]] QSize sizeHint() const override {
    ensurePolished();
    QStyleOptionToolButton opt;
    initStyleOption(&opt);
    return style()->sizeFromContents(QStyle::CT_ToolButton, &opt, QSize{}, this);
  }
  [[nodiscard]] QSize minimumSizeHint() const override { return sizeHint(); }

 protected:
  void changeEvent(QEvent* event) override {
    QToolButton::changeEvent(event);
    if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange || event->type() == QEvent::LanguageChange) updateGeometry();
  }

 private:
  bool m_optional = false;
};
}  // namespace

CommandBar::CommandBar(QWidget* parent) : Surface(design::Color::Window, parent), m_layout(new QHBoxLayout(this)) {
  setWindowDragSurface(this, true);
  setBorder(Qt::BottomEdge);
  m_layout->setContentsMargins(17, 8, 17, 14);
  m_layout->setSpacing(4);
  setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}
QAction* CommandBar::addCommand(const QString& text, const bool optional) {
  auto* action = new QAction(text, this);
  auto* button = new CommandBarButton(optional, this);
  button->setAutoRaise(true);
  setButtonRole(button, ButtonRole::Quiet);
  button->setDefaultAction(action);
  button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  button->setIconSize({16, 16});
  button->setFixedHeight(32);
  auto font = button->font();
  font.setPixelSize(design::smallFontSize);
  font.setWeight(QFont::Medium);
  button->setFont(font);
  m_buttons.append(button);
  m_layout->addWidget(button);
  const auto syncButton = [this, button] { updateButton(button, m_compact.value_or(window()->width() <= design::compactWindowWidth)); };
  connect(action, &QAction::changed, this, syncButton);
  syncButton();
  return action;
}
void CommandBar::addSeparator() {
  auto* line = new Surface(design::Color::Line, this);
  line->setFixedSize(1, 20);
  m_layout->addSpacing(8);
  m_layout->addWidget(line);
  m_layout->addSpacing(8);
}
void CommandBar::addStretch() { m_layout->addStretch(); }
QToolButton* CommandBar::buttonForAction(QAction* action) const {
  for (auto* button : std::as_const(m_buttons))
    if (button->defaultAction() == action) return button;
  return nullptr;
}
void CommandBar::resizeEvent(QResizeEvent* event) {
  Surface::resizeEvent(event);
  arrange();
}
void CommandBar::updateButton(QToolButton* button, const bool compact) {
  const auto* cmdButton = static_cast<const CommandBarButton*>(button);
  const auto buttonStyle = compact && cmdButton->isOptional() ? Qt::ToolButtonIconOnly : Qt::ToolButtonTextBesideIcon;
  if (button->toolButtonStyle() != buttonStyle) button->setToolButtonStyle(buttonStyle);
  setButtonPaddingX(button, compact ? 7 : 10);
  button->updateGeometry();
}
void CommandBar::arrange() {
  const bool compact = window()->width() <= design::compactWindowWidth;
  if (m_compact == compact) return;
  m_compact = compact;
  for (auto* button : std::as_const(m_buttons)) updateButton(button, compact);
}
}  // namespace uwf::ui

#include "moc_CommandBar.cpp"
