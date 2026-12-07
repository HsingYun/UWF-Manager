// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QPoint>
#include <QPointer>
#include <QSize>
#include <QVBoxLayout>
#include <QVector>

#include "design/DesignTokens.h"
#include "presentation/controls/layout/FlexibleColumnLayout.h"
#include "presentation/dialogs/DialogWindow.h"

class QDialog;
class QFrame;
class QScreen;

namespace uwf::ui {

class VerticalScrollArea;

enum class DialogContent { Scrollable, Form };

// Presentation only: callers retain ownership of action semantics, results,
// modality, cancellation and task lifetime.
class DialogLayout final : public QVBoxLayout {
  Q_OBJECT
 public:
  explicit DialogLayout(QDialog* dialog, DialogContent content = DialogContent::Scrollable, QSize initialSize = {}, QSize minimumSize = {});

  [[nodiscard]] FlexibleColumnLayout* body() const { return m_body; }
  [[nodiscard]] VerticalScrollArea* scrollArea() const { return m_scroll; }
  void setAutoSizeToContent(bool enabled) { m_autoSizeToContent = enabled; }
  void setActionMetrics(int paddingX, int paddingY, int minimumHeight);
  void setDividerColor(design::Color color);
  void setActions(QWidget* actions, QWidget* leading = nullptr, QWidget* trailingInformation = nullptr);

 protected:
  bool eventFilter(QObject* object, QEvent* event) override;

 private:
  void applyHeaderStyle(DialogWindow::HeaderStyle style);
  void queueAdaptiveUpdate(bool refit);
  void fitToContent();
  void updateAdaptiveSize();
  void updateChromeMinimums();
  [[nodiscard]] int footerBaseHeight() const;
  [[nodiscard]] QScreen* resolveTargetScreen(bool initial) const;
  [[nodiscard]] QRect availableWorkArea() const;
  [[nodiscard]] QSize availableClientSize() const;
  [[nodiscard]] int contentHeight() const;
  [[nodiscard]] int chromeHeight() const;

  QDialog* m_dialog;
  QWidget* m_content;
  FlexibleColumnLayout* m_body;
  QFrame* m_footer;
  QWidget* m_header = nullptr;
  QPointer<QWidget> m_leadingContent;
  VerticalScrollArea* m_scroll = nullptr;
  bool m_fitContent;
  bool m_autoSizeToContent = false;
  bool m_initialized = false;
  bool m_updateQueued = false;
  bool m_refitPending = false;
  bool m_fitting = false;
  int m_initialHeight = 0;
  int m_actionPaddingX;
  int m_actionPaddingY;
  int m_actionHeight;
  QPoint m_center;
  QSize m_minimumSize;
  QVector<QPointer<QWidget>> m_hiddenByReplace;
};

}  // namespace uwf::ui
