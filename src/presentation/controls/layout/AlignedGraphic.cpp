// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/layout/AlignedGraphic.h"

#include <QAbstractButton>
#include <QEvent>
#include <algorithm>
#include <stdexcept>
#include <utility>

#include "presentation/controls/feedback/BusyIndicator.h"
#include "presentation/controls/text/IconView.h"
#include "presentation/controls/text/TextLabel.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/design/theme/DesignSystem.h"

namespace uwf::ui {
void setGraphicVerticalAlignmentOffset(QWidget& graphic, const qreal offset) {
  if (auto* icon = qobject_cast<IconView*>(&graphic)) {
    icon->setVerticalAlignmentOffset(offset);
  } else if (auto* spinner = qobject_cast<BusyIndicator*>(&graphic)) {
    spinner->setVerticalAlignmentOffset(offset);
  } else if (auto* text = qobject_cast<TextLabel*>(&graphic)) {
    text->setVerticalAlignmentOffset(offset);
  } else if (auto* button = qobject_cast<QAbstractButton*>(&graphic)) {
    setVerticalAlignmentOffset(button, offset);
  }
}
AlignedGraphic::AlignedGraphic(QWidget* graphic, TextLabel* reference, QWidget* parent) : AlignedGraphic(graphic, reference, TextAnchor::FirstLine, parent) {}
AlignedGraphic::AlignedGraphic(QWidget* graphic, QWidget* reference, const TextAnchor anchor, QWidget* parent) : QWidget(parent), m_graphic(graphic) {
  if (!m_graphic) throw std::invalid_argument("an aligned graphic requires a widget");
  const bool hidden = m_graphic->isHidden() && m_graphic->testAttribute(Qt::WA_WState_ExplicitShowHide);
  m_graphic->setParent(this);
  syncGraphicSize();
  if (!hidden) m_graphic->show();
  setVisible(!hidden);
  m_graphic->installEventFilter(this);
  connect(&DesignSystem::instance(), &DesignSystem::changed, this, [this] {
    syncGraphicSize();
    alignGraphic();
  });
  setReferenceWidget(reference, anchor);
}
AlignedGraphic::~AlignedGraphic() {
  detachReferenceObservers();
  if (m_watchedParent) m_watchedParent->removeEventFilter(this);
}
void AlignedGraphic::syncGraphicSize() {
  if (!m_graphic) return;
  const auto size = m_graphic->sizeHint().expandedTo(m_graphic->minimumSize()).boundedTo(m_graphic->maximumSize());
  if (m_graphic->size() != size) m_graphic->resize(size);
  if (minimumWidth() != size.width() || maximumWidth() != size.width()) setFixedWidth(size.width());
  if (minimumHeight() != size.height()) setMinimumHeight(size.height());
}
void AlignedGraphic::setReference(TextLabel* reference) { setReferenceWidget(reference, TextAnchor::FirstLine); }
void AlignedGraphic::detachChildLabelObservers() {
  for (const auto& connection : m_childLabelConnections) QObject::disconnect(connection);
  m_childLabelConnections.clear();
  for (const auto& label : m_watchedLabels)
    if (label) label->removeEventFilter(this);
  m_watchedLabels.clear();
}
void AlignedGraphic::attachChildLabelObservers() {
  if (!m_reference || m_anchor != TextAnchor::VisibleBlock) return;
  for (auto texts = m_reference->findChildren<TextLabel*>(); auto* text : std::as_const(texts)) {
    if (!text || text == m_reference) continue;
    text->installEventFilter(this);
    m_watchedLabels.emplace_back(text);
    m_childLabelConnections.push_back(connect(text, &TextLabel::layoutMetricsChanged, this, &AlignedGraphic::alignGraphic));
  }
}
void AlignedGraphic::detachReferenceObservers() {
  detachChildLabelObservers();
  if (m_referenceConnection) {
    QObject::disconnect(m_referenceConnection);
    m_referenceConnection = {};
  }
  if (m_reference) m_reference->removeEventFilter(this);
}
void AlignedGraphic::attachReferenceObservers() {
  if (!m_reference) return;
  m_reference->installEventFilter(this);
  if (auto* text = qobject_cast<TextLabel*>(m_reference))
    m_referenceConnection = connect(text, &TextLabel::layoutMetricsChanged, this, &AlignedGraphic::alignGraphic);
  attachChildLabelObservers();
}
void AlignedGraphic::syncParentObserver() {
  auto* parent = parentWidget();
  auto* target = (parent && m_reference && parent != m_reference->parentWidget()) ? parent : nullptr;
  if (m_watchedParent == target) return;
  if (m_watchedParent) m_watchedParent->removeEventFilter(this);
  m_watchedParent = target;
  if (m_watchedParent) m_watchedParent->installEventFilter(this);
}
void AlignedGraphic::setReferenceWidget(QWidget* reference, const TextAnchor anchor) {
  detachReferenceObservers();
  m_reference = reference;
  m_anchor = anchor;
  attachReferenceObservers();
  syncParentObserver();
  alignGraphic();
}
QRectF AlignedGraphic::referenceBounds() const {
  if (!m_reference) return {};
  if (m_anchor == TextAnchor::FirstLine) {
    const auto* text = qobject_cast<TextLabel*>(m_reference);
    if (!text) return {};
    const auto bounds = text->alignmentBounds(true);
    return bounds.isEmpty() ? text->firstLineBoxBounds() : bounds;
  }
  QRectF block;
  const auto include = [&](TextLabel* text) {
    if (!text->isVisibleTo(m_reference)) return;
    block = block.united(text->alignmentBounds().translated(text->mapTo(m_reference, QPoint())));
  };
  if (auto* text = qobject_cast<TextLabel*>(m_reference)) include(text);
  for (auto texts = m_reference->findChildren<TextLabel*>(); auto* text : std::as_const(texts)) include(text);
  return block.isEmpty() ? QRectF(m_reference->rect()) : block;
}
void AlignedGraphic::alignGraphic() {
  if (!m_reference || !m_graphic) return;
  const auto line = referenceBounds();
  const auto origin = mapFromGlobal(m_reference->mapToGlobal(QPoint()));
  const qreal top = origin.y() + line.center().y() - m_graphic->height() / 2.0;
  const int position = std::clamp(qRound(top), 0, std::max(0, height() - m_graphic->height()));
  if (m_graphic->pos() != QPoint(0, position)) m_graphic->move(0, position);
  const qreal center = origin.y() + line.center().y() - position;
  setGraphicVerticalAlignmentOffset(*m_graphic, center - m_graphic->height() / 2.0);
  for (auto widgets = m_graphic->findChildren<QWidget*>(); auto* widget : std::as_const(widgets)) {
    if (auto* icon = qobject_cast<IconView*>(widget)) {
      const auto local = icon->mapTo(m_graphic, QPoint());
      setGraphicVerticalAlignmentOffset(*icon, center - local.y() - icon->height() / 2.0);
    }
  }
}
bool AlignedGraphic::event(QEvent* event) {
  const bool handled = QWidget::event(event);
  switch (event->type()) {
    case QEvent::ParentChange:
      syncParentObserver();
      alignGraphic();
      break;
    case QEvent::Show:
    case QEvent::LayoutRequest:
    case QEvent::FontChange:
    case QEvent::StyleChange:
    case QEvent::Polish:
    case QEvent::DevicePixelRatioChange:
      syncGraphicSize();
      alignGraphic();
      break;
    case QEvent::Resize:
    case QEvent::Move:
    case QEvent::LayoutDirectionChange:
    case QEvent::ContentsRectChange:
      alignGraphic();
      break;
    default:
      break;
  }
  return handled;
}
bool AlignedGraphic::eventFilter(QObject* object, QEvent* event) {
  const auto type = event->type();
  if (object == m_graphic) {
    if (type == QEvent::ShowToParent) show();
    if (type == QEvent::HideToParent) hide();
    if (type == QEvent::FontChange || type == QEvent::LayoutRequest || type == QEvent::Show || type == QEvent::StyleChange || type == QEvent::Resize ||
        type == QEvent::DevicePixelRatioChange) {
      syncGraphicSize();
      alignGraphic();
    }
    return QWidget::eventFilter(object, event);
  }
  if (object == m_watchedParent) {
    if (type == QEvent::Move || type == QEvent::Resize) alignGraphic();
    return QWidget::eventFilter(object, event);
  }
  if (object == m_reference && m_anchor == TextAnchor::VisibleBlock && (type == QEvent::ChildPolished || type == QEvent::ChildRemoved)) {
    detachChildLabelObservers();
    attachChildLabelObservers();
    alignGraphic();
    return QWidget::eventFilter(object, event);
  }
  if (type == QEvent::Resize || type == QEvent::Move || type == QEvent::Show || type == QEvent::Hide || type == QEvent::FontChange ||
      type == QEvent::LayoutRequest || type == QEvent::ContentsRectChange || type == QEvent::LayoutDirectionChange || type == QEvent::DevicePixelRatioChange) {
    alignGraphic();
  }
  return QWidget::eventFilter(object, event);
}
}  // namespace uwf::ui

#include "moc_AlignedGraphic.cpp"
