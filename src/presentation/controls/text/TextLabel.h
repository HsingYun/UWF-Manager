// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QLabel>
#include <QRectF>
#include <QSizeF>
#include <memory>
#include <optional>

#include "design/DesignTokens.h"
#include "presentation/design/painting/TextPainting.h"

class QTextLayout;
class QTransform;

namespace uwf::ui {
enum class TextStyle { Body, Label, Caption, Eyebrow, Subtitle, Title, Section, Description, Metric, MessageTitle };
class TextLabel : public QLabel {
  Q_OBJECT
 public:
  explicit TextLabel(const QString& text = {}, TextStyle style = TextStyle::Body, QWidget* parent = nullptr);
  ~TextLabel() override;
  [[nodiscard]] static QSizeF measureLineSize(const QString& text, const QFont& font, bool mnemonic = false);
  void setTextStyle(TextStyle style);
  void setElideMode(Qt::TextElideMode mode);
  [[nodiscard]] Qt::TextElideMode elideMode() const { return m_elide; }
  void setAlignment(Qt::Alignment alignment);
  void setWordWrap(bool on);
  void setColorRole(design::Color role);
  void setLineHeight(qreal height);
  void setVerticalReference(TextVerticalReference reference);
  [[nodiscard]] TextVerticalReference verticalReference() const { return m_verticalReference; }
  void setVerticalAlignmentOffset(qreal offset);
  [[nodiscard]] qreal verticalAlignmentOffset() const { return m_verticalOffset; }
  [[nodiscard]] QRectF firstLineBoxBounds() const;
  [[nodiscard]] QRectF firstLineInkBounds() const;
  [[nodiscard]] QRectF inkBounds() const;
  [[nodiscard]] QRectF alignmentBounds(bool firstLineOnly = false) const;
  [[nodiscard]] QSize sizeHint() const override;
  [[nodiscard]] QSize minimumSizeHint() const override;
  [[nodiscard]] bool hasHeightForWidth() const override;
  [[nodiscard]] int heightForWidth(int width) const override;
 public slots:
  void setText(const QString& text);
  void clear();

 signals:
  void layoutMetricsChanged();

 protected:
  bool event(QEvent* event) override;
  void paintEvent(QPaintEvent* event) override;

 private:
  struct MeasureCache;
  struct LayoutCache;
  [[nodiscard]] LayoutCache& layoutCache() const;
  void invalidateLayoutCache();
  [[nodiscard]] qreal lineHeightPixels() const;
  [[nodiscard]] QSizeF measureText(int availableWidth, MeasureCache& cache) const;
  [[nodiscard]] QSize measure(int width) const;
  [[nodiscard]] const QTextLayout& ensurePaintLayout(const QRect& bounds) const;
  [[nodiscard]] qreal ensureAlignedTop(const QRect& bounds, const QTransform& device) const;
  [[nodiscard]] QRectF textBounds(bool firstLineOnly, TextVerticalReference reference) const;
  std::optional<design::Color> m_colorRole;
  std::optional<design::Color> m_toneRole;
  Qt::TextElideMode m_elide = Qt::ElideNone;
  qreal m_lineHeight = 1.6;
  TextVerticalReference m_verticalReference = TextVerticalReference::GlyphBounds;
  qreal m_verticalOffset = 0;
  bool m_suppressMetricsSignal = false;
  mutable std::unique_ptr<LayoutCache> m_cache;
};
}  // namespace uwf::ui
