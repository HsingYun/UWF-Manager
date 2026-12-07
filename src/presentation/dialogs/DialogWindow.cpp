// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/dialogs/DialogWindow.h"

#include <QContextMenuEvent>
#include <QEvent>
#include <QFont>
#include <QHBoxLayout>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QScopeGuard>
#include <QShortcut>
#include <utility>

#include "presentation/controls/layout/AlignedGraphic.h"
#include "presentation/controls/layout/Surface.h"
#include "presentation/controls/text/IconView.h"
#include "presentation/controls/text/TextLabel.h"
#include "presentation/design/controls/ControlShape.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/design/theme/DesignSystem.h"
#include "presentation/dialogs/DialogAppearance.h"
#include "presentation/dialogs/DialogCloseButton.h"
#include "presentation/platform/WindowAppearance.h"

namespace uwf::ui {

DialogWindow::DialogWindow(const Kind kind, QWidget* parent)
    : QDialog(parent, Qt::Dialog | Qt::FramelessWindowHint | Qt::WindowSystemMenuHint | Qt::WindowCloseButtonHint), m_kind(kind) {
  setDialogSurface(this, true);
  prepareWindowBackdrop(this);
  setContentsMargins(design::windowBorder, design::windowBorder, design::windowBorder, design::windowBorder);
  configureDialogWindow(this);
  installWindowShadow(this);
  m_header = new QWidget(this);
  m_eyebrow = new TextLabel(QStringLiteral("UWF Manager"), TextStyle::Eyebrow, m_header);
  m_title = new TextLabel({}, TextStyle::Title, m_header);
  m_description = new TextLabel({}, TextStyle::Subtitle, m_header);
  m_headerIcon = new Surface(design::Color::SurfaceSoft, m_header);
  m_headerGlyph = new IconView({}, 23, design::Color::Text, m_headerIcon);
  m_close = new DialogCloseButton(m_header);
  bindRejectionButton(m_close);
  setWindowCloseAvailability(this, [this] { return m_rejectionEnabled && (!m_close || m_close->isEnabled()); });
  m_header->setObjectName(QStringLiteral("dialogHeader"));
  setWindowDragSurface(m_header, true);
  m_header->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
  auto* stack = new QVBoxLayout(m_header);
  stack->setContentsMargins(design::dialogBodyPaddingX, design::dialogHeaderTop, design::dialogBodyPaddingX, design::dialogHeaderBottom);
  stack->setSpacing(8);
  m_eyebrow->setColorRole(design::Color::Faint);
  m_eyebrow->setContentsMargins(0, 0, 28, 0);
  updateEyebrowFont();
  stack->addWidget(m_eyebrow);
  m_titleRow = new QHBoxLayout();
  m_titleRow->setContentsMargins(0, 0, 28, 0);
  m_titleRow->setSpacing(14);
  m_headerIcon->setObjectName(QStringLiteral("dialogHeaderIcon"));
  m_headerIcon->setFixedSize(42, 42);
  styleDialogIcon(m_headerIcon, m_headerGlyph);
  auto* iconLayout = new QVBoxLayout(m_headerIcon);
  iconLayout->setContentsMargins(1, 1, 1, 1);
  m_headerGlyph->setFixedSize(m_headerIcon->size() - QSize(iconLayout->contentsMargins().left() + iconLayout->contentsMargins().right(),
                                                           iconLayout->contentsMargins().top() + iconLayout->contentsMargins().bottom()));
  iconLayout->addWidget(m_headerGlyph, 0, Qt::AlignCenter);
  m_headerIcon->hide();
  m_titleRow->addWidget(new AlignedGraphic(m_headerIcon, m_title, TextAnchor::VisibleBlock, m_header));
  m_title->setObjectName(QStringLiteral("dialogTitle"));
  m_title->setAlignment(Qt::AlignLeading | Qt::AlignVCenter);
  m_title->setWordWrap(true);
  updateTitleFont();
  m_titleRow->addWidget(m_title, 1);
  stack->addLayout(m_titleRow);
  m_description->setWordWrap(true);
  m_description->setColorRole(design::Color::Muted);
  m_description->hide();
  stack->addWidget(m_description);
  m_header->installEventFilter(this);
  m_close->raise();
  m_close->setDefault(kind == Kind::Information);
  connect(this, &QWidget::windowTitleChanged, m_title, &TextLabel::setText);
  connect(m_close, &QPushButton::clicked, this, &QDialog::reject);
  auto* systemMenu = new QShortcut(QKeySequence(Qt::AltModifier | Qt::Key_Space), this);
  connect(systemMenu, &QShortcut::activated, this, [this] { showSystemMenu(m_header->mapToGlobal(QPoint(0, m_header->height()))); });
}

void DialogWindow::bindRejectionButton(QAbstractButton* button) {
  button->setEnabled(m_rejectionEnabled);
  connect(this, &DialogWindow::rejectionEnabledChanged, button, &QWidget::setEnabled, Qt::UniqueConnection);
}

void DialogWindow::setRejectionEnabled(const bool enabled) {
  if (m_rejectionEnabled == enabled) return;
  m_rejectionEnabled = enabled;
  emit rejectionEnabledChanged(enabled);
}

bool DialogWindow::requestRejection() { return true; }

void DialogWindow::reject() { done(QDialog::Rejected); }

void DialogWindow::done(const int result) {
  if (result == QDialog::Rejected) {
    if (m_rejecting || !m_rejectionEnabled) return;
    m_rejecting = true;
    const QPointer<DialogWindow> guard(this);
    const auto reset = qScopeGuard([guard] {
      if (guard) guard->m_rejecting = false;
    });
    if (!requestRejection() || !guard) return;
  }
  QDialog::done(result);
}

void DialogWindow::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  const auto& system = DesignSystem::instance();
  const QColor fill = isSystemBackdropActive(this) ? QColor(Qt::transparent) : system.color(design::Color::Window);
  if (fill.alpha() == 0) {
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.fillRect(rect(), Qt::transparent);
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
  }
  paintControlShape(painter, rect(), design::windowRadius, fill, system.color(design::Color::Line));
}

void DialogWindow::setDescription(const QString& text) {
  m_description->setText(text);
  m_description->setVisible(!text.isEmpty());
}

void DialogWindow::setHeaderIcon(const QIcon& icon) {
  m_headerGlyph->setIcon(icon);
  m_headerIcon->setVisible(!icon.isNull());
}
void DialogWindow::setHeaderStyle(const HeaderStyle style) {
  const bool changed = m_headerStyle != style;
  m_headerStyle = style;
  updateHeaderMetrics();
  m_eyebrow->setVisible(style != HeaderStyle::Message);
  m_description->setContentsMargins(0, style == HeaderStyle::Power ? 10 : 0, 0, 0);
  if (changed) emit headerStyleChanged(style);
}
void DialogWindow::setHeaderMetrics(HeaderMetrics metrics) {
  m_headerMetrics = std::move(metrics);
  updateHeaderMetrics();
}
void DialogWindow::updateHeaderMetrics() {
  auto* stack = qobject_cast<QVBoxLayout*>(m_header->layout());
  const bool message = m_headerStyle == HeaderStyle::Message;
  const QMargins margins(message ? design::messageBodyPaddingX : design::dialogBodyPaddingX,
                         message                               ? design::messageHeaderTop
                         : m_headerStyle == HeaderStyle::Power ? 30
                                                               : design::dialogHeaderTop,
                         message ? design::messageBodyPaddingX : design::dialogBodyPaddingX,
                         message                               ? design::messageHeaderBottom
                         : m_headerStyle == HeaderStyle::Power ? 20
                                                               : design::dialogHeaderBottom);
  stack->setContentsMargins(m_headerMetrics ? m_headerMetrics->margins : margins);
  updateTitleFont();
}

bool DialogWindow::eventFilter(QObject* object, QEvent* event) {
  if (object == m_header && event->type() == QEvent::Resize) {
    // Keep the close button pinned to the physical top-right corner in both LTR and RTL.
    m_close->move(m_header->width() - m_close->width() - 12, 12);
    m_close->raise();
  }
  return QDialog::eventFilter(object, event);
}

void DialogWindow::updateEyebrowFont() {
  auto eyebrowFont = font();
  eyebrowFont.setPixelSize(11);
  eyebrowFont.setWeight(QFont::Normal);
  eyebrowFont.setLetterSpacing(QFont::AbsoluteSpacing, .65);
  m_eyebrow->setFont(eyebrowFont);
}

void DialogWindow::updateTitleFont() {
  const bool message = m_headerStyle == HeaderStyle::Message;
  m_title->setTextStyle(message ? TextStyle::MessageTitle : TextStyle::Title);
  m_titleRow->setContentsMargins(0, 0, message ? design::messageTitlePaddingRight : 28, 0);
  auto titleFont = font();
  titleFont.setPixelSize(m_headerMetrics && m_headerMetrics->titleFontSize > 0 ? m_headerMetrics->titleFontSize
                         : message                                             ? design::messageTitleFontSize
                         : m_headerStyle == HeaderStyle::Power                 ? 23
                                                                               : design::titleFontSize);
  titleFont.setWeight(QFont::DemiBold);
  titleFont.setLetterSpacing(QFont::AbsoluteSpacing, message ? 0 : -.55);
  m_title->setFont(titleFont);
  const qreal lineHeight = m_headerMetrics && m_headerMetrics->titleLineHeight > 0 ? m_headerMetrics->titleLineHeight : (message ? 1.5 : 1.4);
  m_title->setLineHeight(lineHeight);
}

void DialogWindow::changeEvent(QEvent* event) {
  QDialog::changeEvent(event);
  if (event->type() == QEvent::FontChange) {
    if (m_eyebrow) updateEyebrowFont();
    if (m_title) updateTitleFont();
  }
}

void DialogWindow::showSystemMenu(const QPoint& position) { showWindowMenu(this, position); }

void DialogWindow::contextMenuEvent(QContextMenuEvent* event) {
  const QPoint position = m_header->mapFromGlobal(event->globalPos());
  if (m_header->rect().contains(position) && !m_close->geometry().contains(position)) {
    showSystemMenu(event->globalPos());
    event->accept();
    return;
  }
  QDialog::contextMenuEvent(event);
}

void DialogWindow::moveCloseButtonToEndOfTabChain() {
  if (!m_close || m_close->focusPolicy() == Qt::NoFocus) return;
  QWidget* last = nullptr;
  bool seenClose = false;
  bool tabStopAfterClose = false;
  for (auto* widget = nextInFocusChain(); widget != this; widget = widget->nextInFocusChain()) {
    if (widget == m_close) {
      seenClose = true;
      continue;
    }
    if (widget->window() == this && (widget->focusPolicy() & Qt::TabFocus)) {
      last = widget;
      if (seenClose) tabStopAfterClose = true;
    }
  }
  if (last && tabStopAfterClose) QWidget::setTabOrder(last, m_close);
}

void DialogWindow::showEvent(QShowEvent* event) {
  if (m_kind == Kind::Panel) {
    // Keep the initial focus in the workflow; the window close control is the last Tab stop.
    moveCloseButtonToEndOfTabChain();
    if (!focusWidget() || focusWidget() == m_close) {
      for (auto* widget = nextInFocusChain(); widget != this; widget = widget->nextInFocusChain()) {
        if (widget != m_close && widget->window() == this && widget->isVisibleTo(this) && widget->isEnabled() && (widget->focusPolicy() & Qt::TabFocus)) {
          widget->setFocus(Qt::OtherFocusReason);
          break;
        }
      }
    }
  }
  QDialog::showEvent(event);
}

bool DialogWindow::focusNextPrevChild(const bool next) {
  if (m_kind == Kind::Panel) moveCloseButtonToEndOfTabChain();
  return QDialog::focusNextPrevChild(next);
}

bool DialogWindow::nativeEvent(const QByteArray& type, void* message, qintptr* result) {
  return handleWindowResize(this, message, result) || handleWindowMenu(this, message, result) || QDialog::nativeEvent(type, message, result);
}
}  // namespace uwf::ui
#include "moc_DialogWindow.cpp"
