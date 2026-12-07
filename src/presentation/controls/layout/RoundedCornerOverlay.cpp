// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/layout/RoundedCornerOverlay.h"

#include <QBrush>
#include <QEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <algorithm>
#include <utility>

namespace uwf::ui {

namespace {

// Selected edges include adjacent corners; r follows the stroke centerline.
// Draws each selected straight edge and each adjacent corner arc once.
QPainterPath bracketPath(const QRectF& r, const qreal rad, const Qt::Edges edges) {
  QPainterPath path;
  const qreal d = 2 * rad;
  const bool top = edges.testFlag(Qt::TopEdge);
  const bool right = edges.testFlag(Qt::RightEdge);
  const bool bottom = edges.testFlag(Qt::BottomEdge);
  const bool left = edges.testFlag(Qt::LeftEdge);
  const bool tl = top || left;
  const bool tr = top || right;
  const bool br = bottom || right;
  const bool bl = bottom || left;
  // Walk clockwise around the 8-part perimeter (TL arc, Top, TR arc, Right, BR arc, Bottom, BL arc, Left)
  // starting at the first gap so contiguous segments form continuous subpaths.
  const bool active[8] = {tl, top, tr, right, br, bottom, bl, left};
  int start = 0;
  for (int i = 0; i < 8; ++i) {
    if (!active[i]) {
      start = (i + 1) % 8;
      break;
    }
  }
  bool drawing = false;
  const auto moveOrLine = [&](const QPointF& pt) {
    if (!drawing) {
      path.moveTo(pt);
      drawing = true;
    } else if (path.currentPosition() != pt) {
      path.lineTo(pt);
    }
  };
  for (int step = 0; step < 8; ++step) {
    const int idx = (start + step) % 8;
    if (!active[idx]) {
      drawing = false;
      continue;
    }
    switch (idx) {
      case 0:  // Top-left corner arc: (left, top+rad) -> (left+rad, top)
        if (rad > 0) {
          moveOrLine(QPointF(r.left(), r.top() + rad));
          path.arcTo(r.left(), r.top(), d, d, 180, -90);
        } else {
          moveOrLine(QPointF(r.left(), r.top()));
        }
        break;
      case 1:  // Top edge
        moveOrLine(QPointF(r.left() + rad, r.top()));
        path.lineTo(r.right() - rad, r.top());
        break;
      case 2:  // Top-right corner arc: (right-rad, top) -> (right, top+rad)
        if (rad > 0) {
          moveOrLine(QPointF(r.right() - rad, r.top()));
          path.arcTo(r.right() - d, r.top(), d, d, 90, -90);
        } else {
          moveOrLine(QPointF(r.right(), r.top()));
        }
        break;
      case 3:  // Right edge
        moveOrLine(QPointF(r.right(), r.top() + rad));
        path.lineTo(r.right(), r.bottom() - rad);
        break;
      case 4:  // Bottom-right corner arc: (right, bottom-rad) -> (right-rad, bottom)
        if (rad > 0) {
          moveOrLine(QPointF(r.right(), r.bottom() - rad));
          path.arcTo(r.right() - d, r.bottom() - d, d, d, 0, -90);
        } else {
          moveOrLine(QPointF(r.right(), r.bottom()));
        }
        break;
      case 5:  // Bottom edge
        moveOrLine(QPointF(r.right() - rad, r.bottom()));
        path.lineTo(r.left() + rad, r.bottom());
        break;
      case 6:  // Bottom-left corner arc: (left+rad, bottom) -> (left, bottom-rad)
        if (rad > 0) {
          moveOrLine(QPointF(r.left() + rad, r.bottom()));
          path.arcTo(r.left(), r.bottom() - d, d, d, 270, -90);
        } else {
          moveOrLine(QPointF(r.left(), r.bottom()));
        }
        break;
      case 7:  // Left edge
        moveOrLine(QPointF(r.left(), r.bottom() - rad));
        path.lineTo(r.left(), r.top() + rad);
        break;
    }
  }
  return path;
}

}  // namespace

RoundedCornerOverlay::RoundedCornerOverlay(QWidget* host, const qreal inset, const qreal radius, std::function<QColor()> colorFn,
                                           std::function<QColor()> borderFn, const qreal borderWidth, std::function<Qt::Edges()> edgesFn)
    : QWidget(host),
      m_inset(inset),
      m_radius(std::max(qreal{0}, radius)),
      m_colorFn(std::move(colorFn)),
      m_borderFn(std::move(borderFn)),
      m_borderWidth(std::max(qreal{0}, borderWidth)),
      m_edgesFn(std::move(edgesFn)) {
  setAttribute(Qt::WA_TransparentForMouseEvents);
  // Preserves the backing store for antialiased blending with underlying content.
  setAttribute(Qt::WA_NoSystemBackground);
  if (host) {
    // QAbstractScrollArea's resize hook follows its viewport, which can retain
    // its whole-row height while the surrounding list frame changes size.
    host->installEventFilter(this);
    syncToParent();
  }
}

bool RoundedCornerOverlay::eventFilter(QObject* object, QEvent* event) {
  if (object == parentWidget() && (event->type() == QEvent::Resize || event->type() == QEvent::Show || event->type() == QEvent::ChildAdded)) syncToParent();
  return QWidget::eventFilter(object, event);
}

void RoundedCornerOverlay::syncToParent() {
  auto* host = parentWidget();
  if (!host) return;
  if (geometry() != host->rect()) setGeometry(host->rect());
  raise();
}

void RoundedCornerOverlay::paintEvent(QPaintEvent*) {
  const QRectF r = rect();
  if (r.isEmpty() || !m_colorFn) return;
  const QRectF inner = r.adjusted(m_inset, 0, -m_inset, 0);
  if (inner.width() <= 0 || inner.height() <= 0) return;
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing, true);

  const bool hasBorder = m_borderFn && m_borderWidth > 0;
  // A one-pixel gap separates selection fills from the border antialiasing.
  const bool ringBorder = hasBorder && !m_edgesFn;
  const qreal g = ringBorder ? m_borderWidth + 1 : 0;
  const QRectF contentRect = inner.adjusted(g, g, -g, -g);
  const qreal clampedRadius = std::min({m_radius, inner.width() / 2.0, inner.height() / 2.0});

  if (contentRect.width() > 0 && contentRect.height() > 0) {
    const qreal contentRad = std::clamp(clampedRadius - g, qreal{0}, std::min(contentRect.width(), contentRect.height()) / 2.0);
    QPainterPath cover;
    cover.addRect(r);
    QPainterPath content;
    content.addRoundedRect(contentRect, contentRad, contentRad);
    p.fillPath(cover.subtracted(content), m_colorFn());
  } else {
    p.fillRect(r, m_colorFn());
  }

  if (!hasBorder) return;

  if (m_edgesFn) {
    // The half-stroke inset keeps the border inside the widget.
    const Qt::Edges edges = m_edgesFn();
    if (!edges) return;
    const qreal half = m_borderWidth / 2.0;
    const QRectF br = inner.adjusted(half, half, -half, -half);
    if (br.width() <= 0 || br.height() <= 0) return;
    const qreal rad = std::clamp(clampedRadius - half, qreal{0}, std::min(br.width(), br.height()) / 2.0);
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(m_borderFn(), m_borderWidth));
    if (edges == (Qt::TopEdge | Qt::BottomEdge | Qt::LeftEdge | Qt::RightEdge))
      p.drawRoundedRect(br, rad, rad);
    else
      p.drawPath(bracketPath(br, rad, edges));
  } else {
    // The ring covers the underlying non-antialiased border.
    QPainterPath outerRR;
    outerRR.addRoundedRect(inner, clampedRadius, clampedRadius);
    const QRectF ringRect = inner.adjusted(m_borderWidth, m_borderWidth, -m_borderWidth, -m_borderWidth);
    if (ringRect.width() > 0 && ringRect.height() > 0) {
      const qreal ringRad = std::clamp(clampedRadius - m_borderWidth, qreal{0}, std::min(ringRect.width(), ringRect.height()) / 2.0);
      QPainterPath ringInner;
      ringInner.addRoundedRect(ringRect, ringRad, ringRad);
      p.fillPath(outerRR.subtracted(ringInner), m_borderFn());
    } else {
      p.fillPath(outerRR, m_borderFn());
    }
  }
}

}  // namespace uwf::ui

#include "moc_RoundedCornerOverlay.cpp"
