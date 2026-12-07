// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/feedback/ContentHintBox.h"

#include <QAbstractTextDocumentLayout>
#include <QEvent>
#include <QMouseEvent>
#include <QPalette>
#include <QScopedValueRollback>
#include <QTextBlock>
#include <QTextBlockFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextFragment>
#include <QTimer>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <memory>

#include "presentation/design/theme/DesignProperties.h"
#include "presentation/design/theme/DesignSystem.h"

namespace uwf::ui {
namespace {
int documentHeightForWidth(const QTextDocument& document, const int width, const QTextOption::WrapMode wrapMode) {
  const std::unique_ptr<QTextDocument> measured(document.clone());
  measured->documentLayout()->setPaintDevice(document.documentLayout()->paintDevice());
  auto option = measured->defaultTextOption();
  option.setWrapMode(wrapMode);
  measured->setDefaultTextOption(option);
  measured->setTextWidth(std::max(1, width));
  return static_cast<int>(std::ceil(measured->size().height()));
}
}  // namespace

ContentHintBox::ContentHintBox(QWidget* parent) : QTextBrowser(parent) {
  setPlainDocumentSurface(this, true);
  setReadOnly(true);
  setCursorWidth(0);
  setMouseTracking(true);
  viewport()->setMouseTracking(true);
  viewport()->setCursor(Qt::ArrowCursor);
  setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
  setFrameShape(QFrame::NoFrame);
  document()->setDocumentMargin(0);
  setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  auto policy = QSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
  policy.setHeightForWidth(true);
  setSizePolicy(policy);
  connect(document(), &QTextDocument::contentsChanged, this, [this] {
    invalidateHeightCache();
    if (!m_formatting && !extraSelections().isEmpty()) setExtraSelections({});
    formatDocument();
    scheduleGeometryUpdate();
  });
  connect(&DesignSystem::instance(), &DesignSystem::changed, this, [this] {
    syncPalette();
    formatDocument();
  });
  connect(document()->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged, this, [this] { scheduleGeometryUpdate(); });
}
void ContentHintBox::invalidateHeightCache() { ++m_documentRevision; }
void ContentHintBox::setColorRole(const design::Color role) {
  if (m_colorRole && *m_colorRole == role) return;
  m_colorRole = role;
  syncPalette();
}
void ContentHintBox::syncPalette() {
  if (!m_colorRole || m_syncingPalette) return;
  const QScopedValueRollback syncing(m_syncingPalette, true);
  QPalette pal = palette();
  const QColor ink = DesignSystem::instance().color(*m_colorRole);
  const QPalette themePalette = DesignSystem::instance().palette();
  for (const auto group : {QPalette::Active, QPalette::Inactive}) {
    pal.setColor(group, QPalette::Text, ink);
    pal.setColor(group, QPalette::WindowText, ink);
  }
  pal.setColor(QPalette::Disabled, QPalette::Text, themePalette.color(QPalette::Disabled, QPalette::Text));
  pal.setColor(QPalette::Disabled, QPalette::WindowText, themePalette.color(QPalette::Disabled, QPalette::WindowText));
  setPalette(pal);
  viewport()->update();
}
void ContentHintBox::changeEvent(QEvent* event) {
  QTextBrowser::changeEvent(event);
  const auto type = event->type();
  if (type == QEvent::ApplicationPaletteChange || type == QEvent::PaletteChange) syncPalette();
  if (type == QEvent::FontChange || type == QEvent::StyleChange || type == QEvent::ContentsRectChange || type == QEvent::LayoutDirectionChange) {
    invalidateHeightCache();
    scheduleGeometryUpdate();
  }
}
void ContentHintBox::mouseMoveEvent(QMouseEvent* event) {
  QTextBrowser::mouseMoveEvent(event);
  const auto anchor = anchorAt(event->position().toPoint());
  QList<QTextEdit::ExtraSelection> selections;
  if (!anchor.isEmpty()) {
    auto cursor = cursorForPosition(event->position().toPoint());
    const auto block = cursor.block();
    for (auto it = block.begin(); !it.atEnd(); ++it) {
      const auto fragment = it.fragment();
      if (fragment.isValid() && fragment.charFormat().anchorHref() == anchor && cursor.position() >= fragment.position() &&
          cursor.position() <= fragment.position() + fragment.length()) {
        cursor.setPosition(fragment.position());
        cursor.setPosition(fragment.position() + fragment.length(), QTextCursor::KeepAnchor);
        QTextEdit::ExtraSelection selected;
        selected.cursor = cursor;
        selected.format.setFontUnderline(true);
        selections.append(selected);
        break;
      }
    }
  }
  setExtraSelections(selections);
}
void ContentHintBox::leaveEvent(QEvent* event) {
  setExtraSelections({});
  QTextBrowser::leaveEvent(event);
}
void ContentHintBox::wheelEvent(QWheelEvent* event) {
  if (event->modifiers().testFlag(Qt::ControlModifier)) {
    event->ignore();
    return;
  }
  QTextBrowser::wheelEvent(event);
}
void ContentHintBox::formatDocument() {
  if (m_formatting) return;
  const QScopedValueRollback formatting(m_formatting, true);
  const auto accent = DesignSystem::instance().color(design::Color::Accent);
  const QString css = QStringLiteral("a { color: %1; text-decoration: none; }").arg(accent.name());
  if (document()->defaultStyleSheet() != css) document()->setDefaultStyleSheet(css);

  bool editStarted = false;
  QTextCursor edit(document());
  const auto ensureEdit = [&] {
    if (!editStarted) {
      edit.beginEditBlock();
      editStarted = true;
    }
  };
  for (auto block = document()->firstBlock(); block.isValid(); block = block.next()) {
    if (m_lineHeight > 0) {
      auto blockFormat = block.blockFormat();
      if (blockFormat.lineHeightType() != QTextBlockFormat::FixedHeight || !qFuzzyCompare(blockFormat.lineHeight() + 1.0, m_lineHeight + 1.0)) {
        ensureEdit();
        blockFormat.setLineHeight(m_lineHeight, QTextBlockFormat::FixedHeight);
        edit.setPosition(block.position());
        edit.setBlockFormat(blockFormat);
      }
    }
    for (auto fragment = block.begin(); !fragment.atEnd(); ++fragment) {
      const auto text = fragment.fragment();
      if (!text.isValid() || !text.charFormat().isAnchor()) continue;
      auto charFormat = text.charFormat();
      if (charFormat.foreground().color() == accent && !charFormat.fontUnderline()) continue;
      ensureEdit();
      charFormat.setForeground(accent);
      charFormat.setFontUnderline(false);
      edit.setPosition(text.position());
      edit.setPosition(text.position() + text.length(), QTextCursor::KeepAnchor);
      edit.setCharFormat(charFormat);
    }
  }
  if (editStarted) {
    edit.endEditBlock();
    invalidateHeightCache();
  }
  viewport()->update();
}
void ContentHintBox::setLineHeight(const qreal pixels) {
  if (qFuzzyCompare(m_lineHeight + 1.0, pixels + 1.0)) return;
  m_lineHeight = pixels;
  formatDocument();
  invalidateHeightCache();
  scheduleGeometryUpdate();
}

void ContentHintBox::scheduleGeometryUpdate() {
  if (m_geometryUpdateQueued) return;
  m_geometryUpdateQueued = true;
  QTimer::singleShot(0, this, [this] {
    m_geometryUpdateQueued = false;
    updateGeometry();
  });
}

int ContentHintBox::heightForWidth(const int width) const {
  const auto margins = contentsMargins();
  const int availableWidth = std::max(1, width - margins.left() - margins.right());
  const auto wrapMode = wordWrapMode();
  const QFont currentFont = font();
  if (m_cachedRevision != m_documentRevision || m_cachedWidth != availableWidth || m_cachedWrapMode != wrapMode || m_cachedFont != currentFont) {
    m_cachedHeight = documentHeightForWidth(*document(), availableWidth, wrapMode);
    m_cachedRevision = m_documentRevision;
    m_cachedWidth = availableWidth;
    m_cachedWrapMode = wrapMode;
    m_cachedFont = currentFont;
  }
  return m_cachedHeight + margins.top() + margins.bottom();
}

QSize ContentHintBox::sizeHint() const {
  const int width = QTextBrowser::sizeHint().width();
  return QSize(width, heightForWidth(width));
}

QSize ContentHintBox::minimumSizeHint() const { return {0, 0}; }

}  // namespace uwf::ui

#include "moc_ContentHintBox.cpp"
