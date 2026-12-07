// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/inputs/CodeEditor.h"

#include <QAbstractTextDocumentLayout>
#include <QEvent>
#include <QMimeData>
#include <QPaintEvent>
#include <QPainter>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTextBlock>
#include <QTextBlockFormat>
#include <QTextLayout>
#include <QWheelEvent>
#include <algorithm>

#include "presentation/design/theme/DesignProperties.h"
#include "presentation/design/theme/DesignSystem.h"

namespace uwf::ui {
namespace {
class LineNumbers final : public QWidget {
 public:
  explicit LineNumbers(CodeEditor* editor) : QWidget(editor), m_editor(editor) {
    setObjectName(QStringLiteral("codeLineNumbers"));
    setAttribute(Qt::WA_TransparentForMouseEvents);
  }

 protected:
  void paintEvent(QPaintEvent* event) override { m_editor->paintLineNumbers(event); }

 private:
  CodeEditor* m_editor;
};
}  // namespace
CodeEditor::CodeEditor(QWidget* parent) : QTextEdit(parent), m_numbers(new LineNumbers(this)) {
  setObjectName(QStringLiteral("codeEditor"));
  setFrameShape(QFrame::NoFrame);
  setPlainDocumentSurface(this, true);
  setLineWrapMode(QTextEdit::NoWrap);
  setAcceptRichText(false);
  setLayoutDirection(Qt::LeftToRight);
  QFont type = font();
  type.setFamilies(DesignSystem::monospaceFamilies());
  type.setPixelSize(13);
  setFont(type);
  document()->setDefaultFont(type);
  setTabStopDistance(QFontMetricsF(type).horizontalAdvance(u' ') * 4);
  document()->setDocumentMargin(0);
  resetLineFormat();
  viewport()->installEventFilter(this);
  connect(document(), &QTextDocument::contentsChange, this, [this](const int position, int, const int added) {
    if (m_formatting) return;
    const int start = std::max(0, position - 1);
    const int end = position + added + 1;
    if (m_hasPendingFormat) {
      m_pendingFormatStart = std::min(m_pendingFormatStart, start);
      m_pendingFormatEnd = std::max(m_pendingFormatEnd, end);
    } else {
      m_pendingFormatStart = start;
      m_pendingFormatEnd = end;
      m_hasPendingFormat = true;
    }
  });
  connect(document(), &QTextDocument::contentsChanged, this, &CodeEditor::normalizePendingLineFormats);
  connect(document(), &QTextDocument::blockCountChanged, this, [this] { updateGutter(); });
  connect(this, &QTextEdit::textChanged, m_numbers, qOverload<>(&QWidget::update));
  connect(verticalScrollBar(), &QScrollBar::valueChanged, m_numbers, qOverload<>(&QWidget::update));
  connect(&DesignSystem::instance(), &DesignSystem::changed, this, [this] {
    m_numbers->update();
    viewport()->update();
  });
  updateGutter();
}
int CodeEditor::blockCount() const { return document()->blockCount(); }
void CodeEditor::setLineNumbersVisible(const bool visible) {
  m_lineNumbersVisible = visible;
  m_numbers->setVisible(visible);
  updateGutter();
}
void CodeEditor::setLineHeight(const qreal pixels) {
  m_lineHeight = std::max(qreal{1}, pixels);
  {
    const QSignalBlocker blockEdit(this);
    resetLineFormat();
  }
  m_numbers->update();
}
void CodeEditor::setContentMargins(const QMargins& margins) {
  m_contentMargins = margins;
  updateGutter();
}
void CodeEditor::setPlaceholderText(const QString& text) {
  if (m_placeholder == text) return;
  m_placeholder = text;
  QTextEdit::setPlaceholderText({});
  viewport()->update();
  emit placeholderTextChanged(text);
}
void CodeEditor::wheelEvent(QWheelEvent* event) {
  if (event->modifiers().testFlag(Qt::ControlModifier)) {
    event->ignore();
    return;
  }
  QTextEdit::wheelEvent(event);
}
void CodeEditor::paintEvent(QPaintEvent* event) {
  QTextEdit::paintEvent(event);
  if (!document()->isEmpty() || m_placeholder.isEmpty()) return;
  const auto* layout = document()->firstBlock().layout();
  if (!layout || layout->lineCount() == 0 || !layout->preeditAreaText().isEmpty()) return;
  const auto line = layout->lineAt(0);
  QPainter painter(viewport());
  painter.setFont(font());
  painter.setPen(DesignSystem::instance().color(design::Color::Faint));
  painter.drawText(QPointF(0, layout->position().y() + line.y() + line.ascent() - verticalScrollBar()->value()), m_placeholder);
}
void CodeEditor::resetLineFormat() {
  const QScopedValueRollback formatting(m_formatting, true);
  QTextCursor cursor(document());
  cursor.select(QTextCursor::Document);
  QTextBlockFormat format;
  format.setLineHeight(m_lineHeight, QTextBlockFormat::FixedHeight);
  // Qt's rich-text control resets a blank paragraph on Return and consumes
  // that key when its format differs from the default. Code blocks explicitly
  // opt out of that word-processor behavior, preserving empty code lines.
  format.setProperty(QTextFormat::BlockCodeLanguage, QStringLiteral("plain"));
  cursor.setBlockFormat(format);
}
void CodeEditor::normalizePendingLineFormats() {
  if (m_formatting || !m_hasPendingFormat) return;
  m_hasPendingFormat = false;
  const int start = m_pendingFormatStart;
  const int end = m_pendingFormatEnd;
  auto block = document()->findBlock(start);
  bool needsFormat = false;
  for (auto scan = block; scan.isValid() && scan.position() <= end; scan = scan.next()) {
    const auto format = scan.blockFormat();
    if (format.lineHeightType() != QTextBlockFormat::FixedHeight || !qFuzzyCompare(format.lineHeight(), m_lineHeight) ||
        !format.hasProperty(QTextFormat::BlockCodeLanguage)) {
      needsFormat = true;
      break;
    }
  }
  if (!needsFormat) {
    m_numbers->update();
    return;
  }
  const QScopedValueRollback formatting(m_formatting, true);
  const QSignalBlocker blockEdit(this);
  QTextCursor edit(document());
  edit.joinPreviousEditBlock();
  while (block.isValid() && block.position() <= end) {
    auto format = block.blockFormat();
    if (format.lineHeightType() != QTextBlockFormat::FixedHeight || !qFuzzyCompare(format.lineHeight(), m_lineHeight) ||
        !format.hasProperty(QTextFormat::BlockCodeLanguage)) {
      format.setLineHeight(m_lineHeight, QTextBlockFormat::FixedHeight);
      format.setProperty(QTextFormat::BlockCodeLanguage, QStringLiteral("plain"));
      edit.setPosition(block.position());
      edit.setBlockFormat(format);
    }
    block = block.next();
  }
  edit.endEditBlock();
  m_numbers->update();
}
void CodeEditor::setPlainText(const QString& text) {
  m_hasPendingFormat = false;
  {
    const QScopedValueRollback formatting(m_formatting, true);
    QTextEdit::setPlainText(text);
  }
  {
    const QSignalBlocker blockEdit(this);
    resetLineFormat();
  }
  document()->clearUndoRedoStacks();
  document()->setModified(false);
  m_numbers->update();
}
void CodeEditor::clear() {
  m_hasPendingFormat = false;
  {
    const QScopedValueRollback formatting(m_formatting, true);
    QTextEdit::clear();
  }
  {
    const QSignalBlocker blockEdit(this);
    resetLineFormat();
  }
  document()->clearUndoRedoStacks();
  document()->setModified(false);
  m_numbers->update();
}
void CodeEditor::insertFromMimeData(const QMimeData* source) {
  if (source && source->hasText()) insertPlainText(source->text());
}
int CodeEditor::gutterWidth() const {
  return m_contentMargins.left() + (m_lineNumbersVisible ? 15 + QFontMetrics(font()).horizontalAdvance(QString::number(std::max(1, blockCount()))) : 0);
}
void CodeEditor::syncGutterGeometry() {
  const QRect vp = viewport()->geometry();
  const QRect target(0, vp.y(), gutterWidth(), std::max(0, vp.height()));
  if (m_numbers->geometry() != target) m_numbers->setGeometry(target);
}
void CodeEditor::updateGutter() {
  setViewportMargins(gutterWidth(), m_contentMargins.top(), m_contentMargins.right(), m_contentMargins.bottom());
  syncGutterGeometry();
  m_numbers->update();
}
bool CodeEditor::eventFilter(QObject* object, QEvent* event) {
  if (object == viewport() && (event->type() == QEvent::Resize || event->type() == QEvent::Move)) {
    syncGutterGeometry();
    m_numbers->update();
  }
  return QTextEdit::eventFilter(object, event);
}
void CodeEditor::changeEvent(QEvent* event) {
  QTextEdit::changeEvent(event);
  if (event->type() == QEvent::FontChange) {
    const QFont currentFont = font();
    document()->setDefaultFont(currentFont);
    setTabStopDistance(QFontMetricsF(currentFont).horizontalAdvance(u' ') * 4);
    updateGutter();
    viewport()->update();
  }
}
void CodeEditor::resizeEvent(QResizeEvent* event) {
  QTextEdit::resizeEvent(event);
  updateGutter();
}
void CodeEditor::paintLineNumbers(QPaintEvent* event) {
  QPainter painter(m_numbers);
  const auto& system = DesignSystem::instance();
  painter.fillRect(event->rect(), system.color(design::Color::Surface));
  auto type = font();
  painter.setFont(type);
  painter.setPen(system.color(design::Color::Faint));
  auto block = cursorForPosition(QPoint(0, 0)).block();
  int number = block.blockNumber();
  while (block.isValid()) {
    const auto blockBounds = document()->documentLayout()->blockBoundingRect(block);
    const qreal top = blockBounds.top() - verticalScrollBar()->value();
    if (top > event->rect().bottom()) break;
    const auto height = blockBounds.height();
    if (block.isVisible() && top + height >= event->rect().top() && block.layout()->lineCount() > 0) {
      const auto line = block.layout()->lineAt(0);
      const QString label = QString::number(number + 1);
      // blockBoundingRect already contains the line's vertical adjustment.
      // QTextLayout's origin is the coordinate space used to draw the text.
      const qreal baseline = block.layout()->position().y() + line.y() + line.ascent() - verticalScrollBar()->value() + viewport()->y() - m_numbers->y();
      painter.drawText(QPointF(m_numbers->width() - 15 - QFontMetricsF(type).horizontalAdvance(label), baseline), label);
    }
    block = block.next();
    ++number;
  }
}
}  // namespace uwf::ui
#include "moc_CodeEditor.cpp"
