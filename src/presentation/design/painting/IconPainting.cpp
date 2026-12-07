// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/design/painting/IconPainting.h"

#include <QApplicationStatic>
#include <QCoreApplication>
#include <QFile>
#include <QHash>
#include <QIconEngine>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QSvgRenderer>
#include <algorithm>
#include <utility>

#include "presentation/design/painting/RasterInkBounds.h"

namespace uwf::ui {
namespace {

qreal centerOffset(const QRectF& bounds, const QRectF& ink) { return bounds.center().y() - ink.center().y(); }

class ColoredSvgIconEngine final : public QIconEngine {
 public:
  ColoredSvgIconEngine(QByteArray bytes, const Qt::Alignment align, const qreal opacity)
      : m_bytes(std::move(bytes)), m_renderer(m_bytes), m_align(align), m_opacity(opacity) {}
  void paint(QPainter* painter, const QRect& rect, const QIcon::Mode mode, QIcon::State) override {
    if (rect.isEmpty() || !m_renderer.isValid()) return;
    painter->save();
    qreal opacity = m_opacity;
    if (mode == QIcon::Disabled) opacity *= .38;
    if (opacity < 1.0) painter->setOpacity(painter->opacity() * opacity);
    const int side = std::min(rect.width(), rect.height());
    const int x = m_align.testFlag(Qt::AlignHCenter) ? rect.x() + (rect.width() - side) / 2
                  : m_align.testFlag(Qt::AlignRight) ? rect.right() - side + 1
                                                     : rect.x();
    m_renderer.render(painter, QRectF(x, rect.y() + (rect.height() - side) / 2, side, side));
    painter->restore();
  }
  QPixmap pixmap(const QSize& size, const QIcon::Mode mode, const QIcon::State state) override {
    if (size.isEmpty() || !m_renderer.isValid()) return {};
    QPixmap bitmap(size);
    bitmap.fill(Qt::transparent);
    QPainter painter(&bitmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    paint(&painter, QRect(QPoint{}, size), mode, state);
    return bitmap;
  }
  [[nodiscard]] QIconEngine* clone() const override { return new ColoredSvgIconEngine(m_bytes, m_align, m_opacity); }
  [[nodiscard]] QString key() const override { return QStringLiteral("colored-svg"); }

 private:
  QByteArray m_bytes;
  QSvgRenderer m_renderer;
  Qt::Alignment m_align;
  qreal m_opacity = 1.0;
};

struct PaintedIconKey {
  qint64 cacheKey = 0;
  int width = 0;
  int height = 0;
  int dprMilli = 1000;
  QRgb inkRgba = 0;
  bool tinted = false;
  bool operator==(const PaintedIconKey&) const = default;
};

size_t qHash(const PaintedIconKey& key, const size_t seed = 0) noexcept {
  return qHashMulti(seed, key.cacheKey, key.width, key.height, key.dprMilli, key.inkRgba, key.tinted);
}

struct CachedPaintedIcon {
  QPixmap pixmap;
  QRect visibleInk;
  int pixelHeight = 0;
};

struct PaintedIconCache {
  static constexpr qsizetype kMaxEntries = 512;
  QHash<PaintedIconKey, CachedPaintedIcon> entries;
};

}  // namespace

using IconCache = QHash<QString, QIcon>;
Q_APPLICATION_STATIC(IconCache, resourceIcons)
Q_APPLICATION_STATIC(IconCache, svgIcons)
Q_APPLICATION_STATIC(PaintedIconCache, paintedIconCache)

QIcon cachedResourceIcon(const QString& resourcePath) {
  if (resourcePath.isEmpty()) return {};
  if (!QCoreApplication::instance() || QCoreApplication::closingDown()) return QIcon(resourcePath);
  auto& icons = *resourceIcons;
  if (const auto found = icons.constFind(resourcePath); found != icons.cend()) return found.value();
  QIcon icon(resourcePath);
  if (icons.size() >= 256) icons.clear();
  icons.insert(resourcePath, icon);
  return icon;
}

QIcon coloredSvgIcon(const QString& resourcePath, const QColor& ink, const Qt::Alignment align) {
  static QHash<QString, QByteArray> sources;
  if (!QCoreApplication::instance() || QCoreApplication::closingDown()) return {};
  const QString key = QStringLiteral("%1|%2|%3").arg(resourcePath, ink.name(QColor::HexArgb)).arg(static_cast<int>(align));
  auto& icons = *svgIcons;
  if (const auto cached = icons.constFind(key); cached != icons.cend()) return cached.value();
  if (!sources.contains(resourcePath)) {
    QFile file(resourcePath);
    if (!file.open(QIODevice::ReadOnly)) return {};
    sources.insert(resourcePath, file.readAll());
  }
  auto source = QString::fromUtf8(sources.value(resourcePath));
  source.replace(QStringLiteral("#E8EAED"), ink.name(QColor::HexRgb), Qt::CaseInsensitive);
  const QIcon icon(new ColoredSvgIconEngine(source.toUtf8(), align, ink.alphaF()));
  if (icons.size() >= 512) icons.clear();
  icons.insert(key, icon);
  return icon;
}

void paintIcon(QPainter& painter, const QIcon& icon, const QRectF& bounds, const QColor& ink, const bool opticalCentering) {
  if (icon.isNull() || bounds.isEmpty()) return;
  const QSize logicalSize = bounds.size().toSize();
  if (logicalSize.isEmpty()) return;
  const qreal dpr = painter.device() ? painter.device()->devicePixelRatioF() : 1.0;
  QPixmap bitmap;
  QRect visible;
  int pixelHeight = 0;
  const bool useCache = QCoreApplication::instance() && !QCoreApplication::closingDown();
  const PaintedIconKey key{icon.cacheKey(), logicalSize.width(), logicalSize.height(), qRound(dpr * 1000.0), ink.isValid() ? ink.rgba() : 0u, ink.isValid()};
  if (useCache) {
    auto& cache = *paintedIconCache;
    if (const auto found = cache.entries.constFind(key); found != cache.entries.cend()) {
      bitmap = found->pixmap;
      visible = found->visibleInk;
      pixelHeight = found->pixelHeight;
    }
  }
  if (bitmap.isNull()) {
    bitmap = icon.pixmap(logicalSize, dpr, QIcon::Normal, QIcon::Off);
    if (bitmap.isNull()) return;
    if (ink.isValid()) {
      QPainter tint(&bitmap);
      tint.setCompositionMode(QPainter::CompositionMode_SourceIn);
      tint.fillRect(QRectF(QPointF(), bitmap.deviceIndependentSize()), ink);
    }
    const auto pixels = bitmap.toImage();
    visible = rasterInkBounds(pixels);
    pixelHeight = pixels.height();
    if (useCache) {
      auto& cache = *paintedIconCache;
      if (cache.entries.size() >= PaintedIconCache::kMaxEntries) cache.entries.clear();
      cache.entries.insert(key, {bitmap, visible, pixelHeight});
    }
  }
  QRectF target = bounds;
  if (opticalCentering && !visible.isEmpty() && pixelHeight > 0) {
    const qreal scale = bounds.height() / pixelHeight;
    target.translate(0, centerOffset(bounds, QRectF(bounds.left(), bounds.top() + visible.top() * scale, bounds.width(), visible.height() * scale)));
  }
  painter.save();
  painter.setRenderHint(QPainter::SmoothPixmapTransform);
  painter.drawPixmap(target, bitmap, QRectF(bitmap.rect()));
  painter.restore();
}

void paintIconPath(QPainter& painter, const QPainterPath& path, const QRectF& bounds, const QColor& ink, const qreal strokeWidth) {
  if (path.isEmpty() || bounds.isEmpty()) return;
  painter.save();
  painter.setRenderHint(QPainter::Antialiasing);
  painter.setPen(QPen(ink, strokeWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
  painter.setBrush(Qt::NoBrush);
  painter.translate(0, centerOffset(bounds, path.boundingRect()));
  painter.drawPath(path);
  painter.restore();
}

void paintChevronArrow(QPainter& painter, const QRectF& rect, const QColor& ink, const Qt::ArrowType direction) {
  const QPointF center = rect.center();
  QPainterPath path;
  if (direction == Qt::DownArrow) {
    path.moveTo(center + QPointF(-3, -1.5));
    path.lineTo(center + QPointF(0, 1.5));
    path.lineTo(center + QPointF(3, -1.5));
  } else if (direction == Qt::UpArrow) {
    path.moveTo(center + QPointF(-3, 1.5));
    path.lineTo(center + QPointF(0, -1.5));
    path.lineTo(center + QPointF(3, 1.5));
  } else if (direction == Qt::LeftArrow) {
    path.moveTo(center + QPointF(1.5, -3));
    path.lineTo(center + QPointF(-1.5, 0));
    path.lineTo(center + QPointF(1.5, 3));
  } else {
    path.moveTo(center + QPointF(-1.5, -3));
    path.lineTo(center + QPointF(1.5, 0));
    path.lineTo(center + QPointF(-1.5, 3));
  }
  paintIconPath(painter, path, rect, ink, 1.2);
}

void paintCheckMark(QPainter& painter, const QRectF& rect, const QColor& ink) {
  QPainterPath path;
  path.moveTo(rect.left() + rect.width() * .22, rect.top() + rect.height() * .52);
  path.lineTo(rect.left() + rect.width() * .43, rect.top() + rect.height() * .72);
  path.lineTo(rect.left() + rect.width() * .80, rect.top() + rect.height() * .28);
  paintIconPath(painter, path, rect, ink, 1.8);
}

}  // namespace uwf::ui
