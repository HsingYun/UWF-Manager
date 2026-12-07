// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/text/TextLabel.h"

#include <QEvent>
#include <QFont>
#include <QFontMetricsF>
#include <QGraphicsEffect>
#include <QPainter>
#include <QRect>
#include <QStyle>
#include <QTextLayout>
#include <QTransform>
#include <algorithm>
#include <cmath>

#include "presentation/design/painting/TextPainting.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/design/theme/DesignSystem.h"

namespace uwf::ui {
namespace {
QPoint rasterOrigin(const QWidget& widget) {
  // Effects paint descendants into a local source pixmap. Its origin determines
  // the fractional raster phase used by the corresponding paint event.
  for (const QWidget* ancestor = &widget; ancestor; ancestor = ancestor->parentWidget()) {
    if (const auto* effect = ancestor->graphicsEffect(); effect && effect->isEnabled()) return widget.mapTo(ancestor, QPoint());
    if (ancestor->isWindow()) break;
  }
  return widget.mapTo(widget.window(), QPoint());
}
QString layoutValue(QString value) {
  return value.replace(QStringLiteral("\r\n"), QStringLiteral("\n")).replace(u'\r', u'\n').replace(u'\n', QChar(QChar::LineSeparator));
}
QSizeF layoutText(QTextLayout& layout, int width, qreal step) {
  layout.beginLayout();
  qreal y = 0, maxWidth = 0;
  while (true) {
    auto line = layout.createLine();
    if (!line.isValid()) break;
    line.setLineWidth(width);
    line.setPosition(QPointF(0, y + (step - line.height()) / 2));
    y += step;
    maxWidth = std::max(maxWidth, line.naturalTextWidth());
  }
  layout.endLayout();
  return {maxWidth, y};
}
struct AlignedLayout {
  qreal top = 0;
  QRectF rasterInk;
  bool hasRasterInk = false;
};
AlignedLayout alignedLayout(const QTextLayout& layout, const QSizeF& size, const QRect& bounds, const Qt::Alignment alignment,
                            const TextVerticalReference reference, const qreal offset, const QTransform& device) {
  const QRectF glyphInk = (reference == TextVerticalReference::GlyphBounds && (alignment.testFlag(Qt::AlignVCenter) || alignment.testFlag(Qt::AlignBottom)))
                              ? textInkBounds(layout)
                              : QRectF{};
  qreal top = bounds.top();
  if (alignment.testFlag(Qt::AlignVCenter)) {
    if (reference == TextVerticalReference::GlyphBounds) {
      top = !glyphInk.isEmpty() ? bounds.top() + bounds.height() / 2.0 - glyphInk.center().y() : bounds.top() + (bounds.height() - size.height()) / 2.0;
    } else if (layout.lineCount() == 1) {
      const QFontMetricsF metrics(layout.font());
      const auto line = layout.lineAt(0);
      top = bounds.top() + bounds.height() / 2.0 + (metrics.ascent() - metrics.descent()) / 2.0 - line.ascent() - line.y();
    } else {
      top = bounds.top() + (bounds.height() - size.height()) / 2.0;
    }
  } else if (alignment.testFlag(Qt::AlignBottom)) {
    top = bounds.top() + bounds.height() - (glyphInk.isEmpty() ? size.height() : glyphInk.bottom());
  }
  top += offset;
  if (layout.lineCount() == 0 || !alignment.testFlag(Qt::AlignVCenter)) return {top, {}, false};
  const auto line = layout.lineAt(0);
  const auto snap = [&](const qreal value) {
    if (layout.lineCount() != 1) return value;
    return snapTextBaseline(value + line.y() + line.ascent(), device) - line.y() - line.ascent();
  };
  top = snap(top);
  if (reference == TextVerticalReference::GlyphBounds) {
    if (glyphInk.isEmpty() || bounds.isEmpty()) return {top, {}, true};
    const auto ink = textRasterBounds(layout, QPointF(bounds.left(), top), bounds, device);
    if (ink.isEmpty()) return {top, {}, true};
    const qreal aligned = snap(top + QRectF(bounds).center().y() + offset - ink.center().y());
    const qreal delta = aligned - top;
    const QRectF boundsRect(bounds);
    const QRectF paddedBefore = glyphInk.translated(bounds.left(), top).adjusted(0.0, -2.0, 0.0, 2.0);
    const QRectF paddedAfter = glyphInk.translated(bounds.left(), aligned).adjusted(0.0, -2.0, 0.0, 2.0);
    const bool unclipped = (paddedBefore.top() >= boundsRect.top() && paddedBefore.bottom() <= boundsRect.bottom() && paddedAfter.top() >= boundsRect.top() &&
                            paddedAfter.bottom() <= boundsRect.bottom()) ||
                           (ink.top() >= boundsRect.top() + 1.0 && ink.bottom() <= boundsRect.bottom() - 1.0 && ink.top() + delta >= boundsRect.top() + 1.0 &&
                            ink.bottom() + delta <= boundsRect.bottom() - 1.0);
    const bool exactShift = std::abs(delta) <= 1e-9 || (layout.lineCount() == 1 && device.type() <= QTransform::TxScale && device.isInvertible() && unclipped);
    if (exactShift) return {aligned, ink.translated(0.0, delta), true};
    return {aligned, {}, false};
  }
  return {top, {}, false};
}
}  // namespace
struct TextLabel::MeasureCache {
  QString text;
  QFont font;
  qreal lineHeight = 0;
  bool wordWrap = false;
  int availableWidth = -1;
  QSizeF size;
};

struct TextLabel::LayoutCache {
  MeasureCache fullMeasure;
  MeasureCache widthMeasure;
  QString text;
  QFont font;
  qreal lineHeight = 0;
  bool wordWrap = false;
  Qt::TextElideMode elide = Qt::ElideNone;
  Qt::Alignment alignment;
  Qt::LayoutDirection direction = Qt::LeftToRight;
  int width = -1;
  QSizeF size;
  std::unique_ptr<QTextLayout> layout;
  bool hasAligned = false;
  QRect alignedBounds;
  TextVerticalReference alignedReference = TextVerticalReference::GlyphBounds;
  qreal alignedOffset = 0;
  QTransform alignedDevice;
  qreal alignedTop = 0;
  QRectF alignedRasterInk;
  bool hasAlignedRasterInk = false;
  bool hasFirstLineRasterInk = false;
  QRectF firstLineRasterInk;
  bool hasFullRasterInk = false;
  QRectF fullRasterInk;
};

TextLabel::TextLabel(const QString& value, const TextStyle style, QWidget* parent) : QLabel(value, parent) {
  connect(&DesignSystem::instance(), &DesignSystem::changed, this, qOverload<>(&QWidget::update));
  setTextFormat(Qt::PlainText);
  setTextInteractionFlags(Qt::NoTextInteraction);
  setTextStyle(style);
  setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
}
TextLabel::~TextLabel() = default;
QSizeF TextLabel::measureLineSize(const QString& text, const QFont& font, const bool mnemonic) { return textLineSize(text, font, mnemonic); }
TextLabel::LayoutCache& TextLabel::layoutCache() const {
  if (!m_cache) m_cache = std::make_unique<LayoutCache>();
  return *m_cache;
}
void TextLabel::invalidateLayoutCache() {
  if (!m_cache) return;
  m_cache->fullMeasure.availableWidth = -1;
  m_cache->widthMeasure.availableWidth = -1;
  m_cache->width = -1;
  m_cache->layout.reset();
  m_cache->hasAligned = false;
  m_cache->hasAlignedRasterInk = false;
  m_cache->hasFirstLineRasterInk = false;
  m_cache->hasFullRasterInk = false;
}
void TextLabel::setTextStyle(const TextStyle style) {
  QFont type = font();
  int pixels = design::fontSize;
  m_lineHeight = 1.6;
  type.setWeight(QFont::Normal);
  type.setLetterSpacing(QFont::AbsoluteSpacing, 0);
  switch (style) {
    case TextStyle::Body:
      break;
    case TextStyle::Label:
      pixels = 13;
      break;
    case TextStyle::Caption:
      pixels = 12;
      break;
    case TextStyle::Eyebrow:
      pixels = 11;
      break;
    case TextStyle::Subtitle:
      pixels = 13;
      m_lineHeight = 1.7;
      break;
    case TextStyle::Description:
      pixels = 13;
      m_lineHeight = 1.9;
      break;
    case TextStyle::Title:
      pixels = 25;
      type.setWeight(QFont::DemiBold);
      type.setLetterSpacing(QFont::AbsoluteSpacing, -.55);
      m_lineHeight = 1.4;
      break;
    case TextStyle::Section:
      pixels = 13;
      type.setWeight(QFont::DemiBold);
      break;
    case TextStyle::Metric:
      pixels = 25;
      type.setWeight(QFont::DemiBold);
      m_lineHeight = 1.3;
      break;
    case TextStyle::MessageTitle:
      pixels = design::messageTitleFontSize;
      type.setWeight(QFont::DemiBold);
      m_lineHeight = 1.5;
      break;
  }
  type.setPixelSize(pixels);
  m_suppressMetricsSignal = true;
  setFont(type);
  m_suppressMetricsSignal = false;
  invalidateLayoutCache();
  updateGeometry();
  update();
  emit layoutMetricsChanged();
}
void TextLabel::setColorRole(const design::Color role) {
  m_colorRole = role;
  update();
}
void TextLabel::setLineHeight(const qreal height) {
  if (height <= 0 || qFuzzyCompare(m_lineHeight, height)) return;
  m_lineHeight = height;
  invalidateLayoutCache();
  updateGeometry();
  update();
  emit layoutMetricsChanged();
}
void TextLabel::setVerticalReference(const TextVerticalReference reference) {
  if (m_verticalReference == reference) return;
  m_verticalReference = reference;
  update();
  emit layoutMetricsChanged();
}
void TextLabel::setVerticalAlignmentOffset(const qreal offset) {
  if (std::abs(m_verticalOffset - offset) <= 1e-9) return;
  m_verticalOffset = offset;
  update();
  emit layoutMetricsChanged();
}
QRectF TextLabel::firstLineBoxBounds() const {
  const auto bounds = contentsRect();
  const int availableWidth = std::max(1, std::min(bounds.width(), maximumWidth()));
  const int height = qCeil(measureText(availableWidth, layoutCache().widthMeasure).height());
  const qreal offset = alignment().testFlag(Qt::AlignVCenter)  ? (bounds.height() - height) / 2.0
                       : alignment().testFlag(Qt::AlignBottom) ? bounds.height() - height
                                                               : 0;
  return QRectF(bounds.left(), bounds.top() + offset, bounds.width(), lineHeightPixels());
}
qreal TextLabel::lineHeightPixels() const {
  const auto px = font().pixelSize();
  return (px > 0 ? px : QFontMetricsF(font()).height()) * m_lineHeight;
}
QRectF TextLabel::firstLineInkBounds() const { return textBounds(true, TextVerticalReference::GlyphBounds); }
QRectF TextLabel::inkBounds() const { return textBounds(false, TextVerticalReference::GlyphBounds); }
QRectF TextLabel::alignmentBounds(const bool firstLineOnly) const { return textBounds(firstLineOnly, m_verticalReference); }
const QTextLayout& TextLabel::ensurePaintLayout(const QRect& bounds) const {
  auto& cache = layoutCache();
  const QString currentText = text();
  const QFont currentFont = font();
  const bool wrap = wordWrap();
  const Qt::Alignment align = alignment();
  const Qt::LayoutDirection dir = layoutDirection();
  if (!cache.layout || cache.width != bounds.width() || cache.text != currentText || cache.font != currentFont ||
      !qFuzzyCompare(cache.lineHeight, m_lineHeight) || cache.wordWrap != wrap || cache.elide != m_elide || cache.alignment != align ||
      cache.direction != dir) {
    const QString value = m_elide == Qt::ElideNone ? currentText : fontMetrics().elidedText(currentText, m_elide, bounds.width());
    auto layout = std::make_unique<QTextLayout>(layoutValue(value), currentFont);
    QTextOption option;
    option.setAlignment(QStyle::visualAlignment(dir, align) & Qt::AlignHorizontal_Mask);
    option.setTextDirection(dir);
    option.setWrapMode(wrap ? QTextOption::WrapAtWordBoundaryOrAnywhere : QTextOption::NoWrap);
    layout->setTextOption(option);
    cache.size = layoutText(*layout, bounds.width(), lineHeightPixels());
    cache.layout = std::move(layout);
    cache.text = currentText;
    cache.font = currentFont;
    cache.lineHeight = m_lineHeight;
    cache.wordWrap = wrap;
    cache.elide = m_elide;
    cache.alignment = align;
    cache.direction = dir;
    cache.width = bounds.width();
    cache.hasAligned = false;
    cache.hasAlignedRasterInk = false;
    cache.hasFirstLineRasterInk = false;
    cache.hasFullRasterInk = false;
  }
  return *cache.layout;
}
qreal TextLabel::ensureAlignedTop(const QRect& bounds, const QTransform& device) const {
  auto& cache = layoutCache();
  if (!cache.hasAligned || cache.alignedBounds != bounds || cache.alignedReference != m_verticalReference || cache.alignedOffset != m_verticalOffset ||
      cache.alignedDevice != device) {
    const auto aligned = alignedLayout(*cache.layout, cache.size, bounds, alignment(), m_verticalReference, m_verticalOffset, device);
    cache.alignedBounds = bounds;
    cache.alignedReference = m_verticalReference;
    cache.alignedOffset = m_verticalOffset;
    cache.alignedDevice = device;
    cache.alignedTop = aligned.top;
    cache.alignedRasterInk = aligned.rasterInk;
    cache.hasAlignedRasterInk = aligned.hasRasterInk;
    cache.hasFirstLineRasterInk = false;
    cache.hasFullRasterInk = false;
    cache.hasAligned = true;
  }
  return cache.alignedTop;
}
QRectF TextLabel::textBounds(const bool firstLineOnly, const TextVerticalReference reference) const {
  const auto bounds = contentsRect();
  if (bounds.isEmpty()) return {};
  const auto& layout = ensurePaintLayout(bounds);
  if (layout.lineCount() == 0) return {};
  const auto origin = rasterOrigin(*this);
  const qreal scale = devicePixelRatioF();
  QTransform device;
  device.scale(scale, scale);
  device.translate(origin.x(), origin.y());
  const qreal top = ensureAlignedTop(bounds, device);
  if (reference == TextVerticalReference::FontMetrics) return textCapBounds(layout, firstLineOnly).translated(bounds.left(), top).intersected(bounds);
  auto& cache = layoutCache();
  const bool clipToFirstLine = firstLineOnly && layout.lineCount() > 1;
  if (cache.hasAlignedRasterInk && (!clipToFirstLine || cache.alignedRasterInk.isEmpty())) return cache.alignedRasterInk;
  auto& cachedFlag = clipToFirstLine ? cache.hasFirstLineRasterInk : cache.hasFullRasterInk;
  auto& cachedRect = clipToFirstLine ? cache.firstLineRasterInk : cache.fullRasterInk;
  if (!cachedFlag) {
    const auto line = layout.lineAt(0);
    // A single line can have visible glyph edges beyond its typographic strut.
    const auto clip = clipToFirstLine ? QRectF(bounds.left(), top + line.y(), bounds.width(), line.height()).intersected(bounds) : QRectF(bounds);
    cachedRect = textRasterBounds(layout, QPointF(bounds.left(), top), clip, device);
    cachedFlag = true;
  }
  return cachedRect;
}
void TextLabel::setElideMode(const Qt::TextElideMode mode) {
  if (m_elide == mode) return;
  m_elide = mode;
  invalidateLayoutCache();
  updateGeometry();
  update();
  emit layoutMetricsChanged();
}
void TextLabel::setAlignment(const Qt::Alignment align) {
  if (alignment() == align) return;
  invalidateLayoutCache();
  QLabel::setAlignment(align);
  update();
  emit layoutMetricsChanged();
}
void TextLabel::setWordWrap(const bool on) {
  if (wordWrap() == on) return;
  invalidateLayoutCache();
  QLabel::setWordWrap(on);
  updateGeometry();
  update();
  emit layoutMetricsChanged();
}
void TextLabel::clear() {
  if (text().isEmpty()) {
    QLabel::clear();
    return;
  }
  invalidateLayoutCache();
  QLabel::clear();
  updateGeometry();
  update();
  emit layoutMetricsChanged();
}
void TextLabel::setText(const QString& value) {
  if (text() == value) return;
  invalidateLayoutCache();
  QLabel::setText(value);
  updateGeometry();
  update();
  emit layoutMetricsChanged();
}
bool TextLabel::hasHeightForWidth() const { return wordWrap(); }
QSizeF TextLabel::measureText(const int availableWidth, MeasureCache& cache) const {
  const QString currentText = text();
  const QFont currentFont = font();
  const bool wrap = wordWrap();
  if (cache.availableWidth != availableWidth || cache.text != currentText || cache.font != currentFont || !qFuzzyCompare(cache.lineHeight, m_lineHeight) ||
      cache.wordWrap != wrap) {
    QTextLayout layout(layoutValue(currentText), currentFont);
    QTextOption option;
    option.setWrapMode(wrap ? QTextOption::WrapAtWordBoundaryOrAnywhere : QTextOption::NoWrap);
    layout.setTextOption(option);
    cache.size = layoutText(layout, availableWidth, lineHeightPixels());
    cache.text = currentText;
    cache.font = currentFont;
    cache.lineHeight = m_lineHeight;
    cache.wordWrap = wrap;
    cache.availableWidth = availableWidth;
  }
  return cache.size;
}
QSize TextLabel::measure(const int width) const {
  const auto margins = contentsMargins();
  const int availableWidth = std::max(1, std::min(width, maximumWidth()) - margins.left() - margins.right());
  auto& cache = layoutCache();
  auto& measureCache = width == 100000 ? cache.fullMeasure : cache.widthMeasure;
  const QSizeF size = measureText(availableWidth, measureCache);
  return QSize(qCeil(size.width()) + margins.left() + margins.right(), qCeil(size.height()) + margins.top() + margins.bottom());
}
QSize TextLabel::sizeHint() const { return measure(100000); }
QSize TextLabel::minimumSizeHint() const {
  const auto full = measure(100000);
  const auto margins = contentsMargins();
  return {wordWrap() || m_elide != Qt::ElideNone ? 0 : full.width(),
          wordWrap() ? static_cast<int>(std::ceil(lineHeightPixels())) + margins.top() + margins.bottom() : full.height()};
}
int TextLabel::heightForWidth(const int width) const { return measure(width).height(); }
void TextLabel::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  painter.setLayoutDirection(layoutDirection());
  const auto role = m_colorRole ? m_colorRole : m_toneRole;
  const QColor ink =
      isEnabled() && role ? DesignSystem::instance().color(*role) : palette().color(isEnabled() ? QPalette::Active : QPalette::Disabled, QPalette::WindowText);
  painter.setPen(ink);
  painter.setFont(font());
  const QRect bounds = contentsRect();
  if (bounds.isEmpty()) return;
  const auto& layout = ensurePaintLayout(bounds);
  const qreal y = ensureAlignedTop(bounds, painter.deviceTransform());
  painter.setClipRect(bounds);
  layout.draw(&painter, QPointF(bounds.left(), y));
}
bool TextLabel::event(QEvent* event) {
  if (event->type() == QEvent::DynamicPropertyChange) {
    if (isTextToneProperty(static_cast<QDynamicPropertyChangeEvent*>(event)->propertyName())) {
      m_toneRole = textToneColor(textTone(this));
      update();
    }
  }
  const bool handled = QLabel::event(event);
  if (event->type() == QEvent::FontChange || event->type() == QEvent::ContentsRectChange || event->type() == QEvent::LayoutDirectionChange ||
      event->type() == QEvent::StyleChange) {
    invalidateLayoutCache();
    if (!m_suppressMetricsSignal) emit layoutMetricsChanged();
  }
  return handled;
}
}  // namespace uwf::ui
#include "moc_TextLabel.cpp"
