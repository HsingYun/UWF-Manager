// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QMargins>
#include <QTextEdit>

namespace uwf::ui {
class CodeEditor final : public QTextEdit {
  Q_OBJECT
  Q_PROPERTY(QString placeholderText READ placeholderText WRITE setPlaceholderText NOTIFY placeholderTextChanged)
 public:
  explicit CodeEditor(QWidget* parent = nullptr);
  void paintLineNumbers(QPaintEvent* event);
  [[nodiscard]] int blockCount() const;
  void setLineNumbersVisible(bool visible);
  void setLineHeight(qreal pixels);
  void setContentMargins(const QMargins& margins);
  void setPlaceholderText(const QString& text);
  [[nodiscard]] QString placeholderText() const { return m_placeholder; }

 public slots:
  void setPlainText(const QString& text);
  void clear();

 signals:
  void placeholderTextChanged(const QString& text);

 protected:
  bool eventFilter(QObject* object, QEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;
  void insertFromMimeData(const QMimeData* source) override;
  void changeEvent(QEvent* event) override;
  void paintEvent(QPaintEvent* event) override;
  void wheelEvent(QWheelEvent* event) override;

 private:
  [[nodiscard]] int gutterWidth() const;
  void updateGutter();
  void syncGutterGeometry();
  void resetLineFormat();
  void normalizePendingLineFormats();
  bool m_formatting = false;
  bool m_hasPendingFormat = false;
  int m_pendingFormatStart = 0;
  int m_pendingFormatEnd = 0;
  QWidget* m_numbers;
  bool m_lineNumbersVisible = true;
  qreal m_lineHeight = 28;
  QMargins m_contentMargins{18, 16, 18, 16};
  QString m_placeholder;
};
}  // namespace uwf::ui
