// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QDialog>
#include <QMargins>
#include <optional>

class QAbstractButton;
class QHBoxLayout;
class QPushButton;

namespace uwf::ui {
class IconView;
class Surface;
class TextLabel;

class DialogWindow : public QDialog {
  Q_OBJECT
 public:
  enum class HeaderStyle { Standard, Power, Message };
  struct HeaderMetrics {
    QMargins margins;
    int titleFontSize = 0;  // Zero keeps the size selected by HeaderStyle.
    qreal titleLineHeight = 0;
  };
  [[nodiscard]] QPushButton* closeButton() const { return m_close; }
  [[nodiscard]] QWidget* headerWidget() const { return m_header; }
  [[nodiscard]] HeaderStyle headerStyle() const { return m_headerStyle; }
  void setDescription(const QString& text);
  void setHeaderIcon(const QIcon& icon);
  void setHeaderStyle(HeaderStyle style);
  void setHeaderMetrics(HeaderMetrics metrics);
  void bindRejectionButton(QAbstractButton* button);
  [[nodiscard]] bool rejectionEnabled() const { return m_rejectionEnabled; }
  void setRejectionEnabled(bool enabled);
  void reject() override final;
  void done(int result) override final;

 signals:
  void headerStyleChanged(uwf::ui::DialogWindow::HeaderStyle style);
  void rejectionEnabledChanged(bool enabled);

 protected:
  enum class Kind { Panel, Information };
  explicit DialogWindow(Kind kind, QWidget* parent);
  // A cancellation request may need to finish asynchronously before closing.
  virtual bool requestRejection();
  void changeEvent(QEvent* event) override;
  void paintEvent(QPaintEvent* event) override;
  bool eventFilter(QObject* object, QEvent* event) override;
  void contextMenuEvent(QContextMenuEvent* event) override;
  void showEvent(QShowEvent* event) override;
  bool focusNextPrevChild(bool next) override;
  bool nativeEvent(const QByteArray& type, void* message, qintptr* result) override;

 private:
  void updateHeaderMetrics();
  void updateEyebrowFont();
  void updateTitleFont();
  void moveCloseButtonToEndOfTabChain();
  void showSystemMenu(const QPoint& position);

  Kind m_kind;
  bool m_rejectionEnabled = true;
  bool m_rejecting = false;
  HeaderStyle m_headerStyle = HeaderStyle::Standard;
  std::optional<HeaderMetrics> m_headerMetrics;
  QWidget* m_header = nullptr;
  QHBoxLayout* m_titleRow = nullptr;
  TextLabel* m_eyebrow = nullptr;
  TextLabel* m_title = nullptr;
  TextLabel* m_description = nullptr;
  Surface* m_headerIcon = nullptr;
  IconView* m_headerGlyph = nullptr;
  QPushButton* m_close = nullptr;
};
}  // namespace uwf::ui
