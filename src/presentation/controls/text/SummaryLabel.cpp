// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/text/SummaryLabel.h"

#if QT_CONFIG(accessibility)
#include <QAccessible>
#include <QAccessibleWidget>
#endif
#include <QEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QResizeEvent>

#include "presentation/design/theme/DesignProperties.h"

namespace uwf::ui {
namespace {
constexpr auto separator = QStringView(u" · ");

void installSummaryLabelAccessibility() {
#if QT_CONFIG(accessibility)
  static bool installed = false;
  if (installed) return;
  installed = true;
  QAccessible::installFactory([](const QString& classname, QObject* object) -> QAccessibleInterface* {
    if (classname != QLatin1String("uwf::ui::SummaryLabel")) return nullptr;
    auto* label = qobject_cast<SummaryLabel*>(object);
    if (!label) return nullptr;
    class SummaryLabelAccessible final : public QAccessibleWidget {
     public:
      explicit SummaryLabelAccessible(SummaryLabel* summary) : QAccessibleWidget(summary, QAccessible::Link) {}
      QString text(const QAccessible::Text type) const override {
        const auto* summary = static_cast<const SummaryLabel*>(widget());
        if (!summary) return {};
        if (type == QAccessible::Name) {
          const QString base = QAccessibleWidget::text(type);
          return !base.isEmpty() ? base : summary->fullText();
        }
        return QAccessibleWidget::text(type);
      }
      QAccessible::State state() const override {
        const auto* summary = static_cast<const SummaryLabel*>(widget());
        if (!summary) return {};
        auto st = QAccessibleWidget::state();
        st.linked = true;
        st.pressed = summary->isPressed();
        return st;
      }
      QStringList actionNames() const override {
        const auto* summary = static_cast<const SummaryLabel*>(widget());
        if (!summary) return {};
        QStringList names;
        if (summary->isEnabled()) names << pressAction();
        const QStringList baseActions = QAccessibleWidget::actionNames();
        for (const auto& name : baseActions)
          if (!names.contains(name)) names << name;
        return names;
      }
      void doAction(const QString& actionName) override {
        auto* summary = static_cast<SummaryLabel*>(widget());
        if (!summary || !summary->isEnabled()) return;
        if (actionName == pressAction())
          summary->activate();
        else
          QAccessibleWidget::doAction(actionName);
      }
    };
    return new SummaryLabelAccessible(label);
  });
#endif
}
}  // namespace
SummaryLabel::SummaryLabel(const QStringList& parts, QWidget* parent) : TextLabel({}, TextStyle::Eyebrow, parent) {
  installSummaryLabelAccessibility();
  setElideMode(Qt::ElideRight);
  setVerticalReference(TextVerticalReference::FontMetrics);
  setCursor(Qt::PointingHandCursor);
  setFocusPolicy(Qt::StrongFocus);
  setFocusIndicatorEnabled(this, true);
  setParts(parts);
}
void SummaryLabel::setParts(const QStringList& parts) {
  m_parts.clear();
  for (const auto& part : parts)
    if (!part.isEmpty()) m_parts.append(part);
  m_fullText = m_parts.join(separator);
  setToolTip(m_fullText);
  setAccessibleLabel(this, m_fullText);
  updateText();
  updateGeometry();
}
void SummaryLabel::activate() {
  if (isEnabled()) emit activated(m_fullText);
}
QSize SummaryLabel::sizeHint() const {
  auto size = TextLabel::sizeHint();
  const auto margins = contentsMargins();
  size.setWidth(fontMetrics().horizontalAdvance(m_fullText) + margins.left() + margins.right());
  return size;
}
void SummaryLabel::updateText() {
  auto parts = m_parts;
  while (parts.size() > 1 && fontMetrics().horizontalAdvance(parts.join(separator)) > contentsRect().width()) parts.removeLast();
  const auto display = parts.join(separator);
  if (text() != display) TextLabel::setText(display);
}
bool SummaryLabel::event(QEvent* event) {
  const auto type = event->type();
  if (type == QEvent::UngrabMouse || type == QEvent::Hide || (type == QEvent::EnabledChange && !isEnabled())) m_pressed = false;
  if (type == QEvent::EnabledChange) setCursor(isEnabled() ? Qt::PointingHandCursor : Qt::ArrowCursor);
  return TextLabel::event(event);
}
void SummaryLabel::resizeEvent(QResizeEvent* event) {
  TextLabel::resizeEvent(event);
  updateText();
}
void SummaryLabel::changeEvent(QEvent* event) {
  TextLabel::changeEvent(event);
  if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange || event->type() == QEvent::ContentsRectChange) updateText();
}
void SummaryLabel::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && isEnabled()) {
    m_pressed = true;
    event->accept();
  } else {
    TextLabel::mousePressEvent(event);
  }
}
void SummaryLabel::mouseReleaseEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton) {
    const bool shouldActivate = m_pressed && isEnabled() && rect().contains(event->position().toPoint());
    m_pressed = false;
    event->accept();
    if (shouldActivate) activate();
  } else {
    TextLabel::mouseReleaseEvent(event);
  }
}
void SummaryLabel::keyPressEvent(QKeyEvent* event) {
  if (isEnabled() && (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter || event->key() == Qt::Key_Space)) {
    event->accept();
    if (!event->isAutoRepeat()) activate();
  } else {
    TextLabel::keyPressEvent(event);
  }
}
}  // namespace uwf::ui

#include "moc_SummaryLabel.cpp"
