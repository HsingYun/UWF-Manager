// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/dialogs/DialogLayout.h"

#include <QAbstractScrollArea>
#include <QCursor>
#include <QDialog>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFrame>
#include <QGuiApplication>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QResizeEvent>
#include <QScopedValueRollback>
#include <QScreen>
#include <QScrollBar>
#include <QStyle>
#include <QTimer>
#include <QWindow>
#include <algorithm>
#include <utility>

#include "design/DesignTokens.h"
#include "presentation/controls/layout/FlexibleColumnLayout.h"
#include "presentation/controls/layout/VerticalScrollArea.h"
#include "presentation/controls/pagination/PagedWindowLayout.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/design/theme/DesignSystem.h"
#include "presentation/dialogs/DialogAppearance.h"
#include "presentation/dialogs/DialogWindow.h"

namespace uwf::ui {
namespace {
int computeFooterHintMinimumWidth(const QLabel* hint, const int footerHeight, const int paddingY) {
  int low = 1;
  int high = hint->fontMetrics().horizontalAdvance(hint->text());
  const int maxTextHeight = std::max(1, footerHeight - paddingY * 2);
  while (low < high) {
    const int width = low + (high - low) / 2;
    if (hint->heightForWidth(width) > maxTextHeight)
      low = width + 1;
    else
      high = width;
  }
  return low;
}

class DialogFooter final : public QFrame {
 public:
  explicit DialogFooter(QWidget* parent) : QFrame(parent) { connect(&DesignSystem::instance(), &DesignSystem::changed, this, qOverload<>(&QWidget::update)); }
  void setDividerColor(design::Color color) {
    m_divider = color;
    update();
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    const auto& system = DesignSystem::instance();
    auto fill = system.color(design::Color::Footer);
    if (isSystemBackdropActive(window())) fill.setAlphaF(.5);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    QPainterPath shape;
    shape.addRoundedRect(QRectF(rect()).adjusted(0, -8, 0, 0), 8, 8);
    painter.fillPath(shape, fill);
    painter.fillRect(0, 0, width(), 1, system.color(m_divider));
  }

 private:
  design::Color m_divider = design::Color::Line;
};
}  // namespace

DialogLayout::DialogLayout(QDialog* dialog, const DialogContent content, const QSize initialSize, const QSize minimumSize)
    : QVBoxLayout(dialog),
      m_dialog(dialog),
      m_content(new QWidget(dialog)),
      m_body(new FlexibleColumnLayout(m_content)),
      m_footer(new DialogFooter(dialog)),
      m_fitContent(initialSize.height() <= 0),
      m_initialHeight(std::max(0, initialSize.height())),
      m_actionPaddingX(design::footerPaddingX),
      m_actionPaddingY(design::footerPaddingY),
      m_actionHeight(design::footerHeight),
      m_minimumSize(minimumSize.expandedTo(QSize(0, 0))) {
  configureDialogWindow(dialog);
  setContentsMargins(0, 0, 0, 0);
  setSpacing(0);
  setSizeConstraint(QLayout::SetNoConstraint);
  // A scroll viewport clips outlines outside its contents. Keep the first
  // control's keyboard focus frame inside the body, as the side padding does.
  const int bodyTopPadding = content == DialogContent::Scrollable ? dialog->style()->pixelMetric(QStyle::PM_FocusFrameVMargin) : 0;
  m_body->setContentsMargins(design::dialogBodyPaddingX, bodyTopPadding, design::dialogBodyPaddingX, design::dialogBodyPaddingBottom);
  m_body->setSpacing(design::dialogBodyGap);
  m_footer->setObjectName(QStringLiteral("dialogFooter"));
  m_footer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  m_footer->hide();
  if (content == DialogContent::Scrollable) {
    m_scroll = new VerticalScrollArea(dialog);
    setDialogScrollHost(m_scroll, true);
    m_scroll->setFocusPolicy(Qt::NoFocus);
    m_scroll->setMinimumHeight(48);
    m_scroll->setSizeAdjustPolicy(QAbstractScrollArea::AdjustIgnored);
    connect(m_scroll->verticalScrollBar(), &QScrollBar::rangeChanged, this,
            [this](int minimum, int maximum) { m_scroll->setFocusPolicy(maximum > minimum ? Qt::StrongFocus : Qt::NoFocus); });
    m_scroll->setWidget(m_content);
    m_content->setAutoFillBackground(false);
  }
  if (auto* window = qobject_cast<DialogWindow*>(dialog)) {
    m_header = window->headerWidget();
    addWidget(m_header);
    applyHeaderStyle(window->headerStyle());
    connect(window, &DialogWindow::headerStyleChanged, this, &DialogLayout::applyHeaderStyle);
  }
  addWidget(m_scroll ? static_cast<QWidget*>(m_scroll) : m_content, 1);
  addWidget(m_footer);
  dialog->setMinimumSize(minimumSize.expandedTo(QSize(0, 0)));
  dialog->resize(initialSize.width() > 0 ? initialSize.width() : 520, initialSize.height() > 0 ? initialSize.height() : 320);
  dialog->installEventFilter(this);
  m_content->installEventFilter(this);
  m_footer->installEventFilter(this);
}

void DialogLayout::applyHeaderStyle(const DialogWindow::HeaderStyle style) {
  const bool message = style == DialogWindow::HeaderStyle::Message;
  const int bodyTopPadding = m_scroll ? m_dialog->style()->pixelMetric(QStyle::PM_FocusFrameVMargin) : 0;
  const int paddingX = message ? design::messageFooterPaddingX : style == DialogWindow::HeaderStyle::Power ? 27 : design::footerPaddingX;
  const int paddingY = message ? design::messageFooterPaddingY : design::footerPaddingY;
  const int height = message ? design::messageFooterHeight : design::footerHeight;
  m_body->setContentsMargins(message ? design::messageBodyPaddingX : design::dialogBodyPaddingX, bodyTopPadding,
                             message ? design::messageBodyPaddingX : design::dialogBodyPaddingX,
                             message ? design::messageBodyPaddingBottom : design::dialogBodyPaddingBottom);
  setActionMetrics(paddingX, paddingY, height);
}

int DialogLayout::footerBaseHeight() const { return std::max(m_actionHeight, m_dialog->fontMetrics().lineSpacing() * 2 + 24); }

void DialogLayout::setActionMetrics(const int paddingX, const int paddingY, const int minimumHeight) {
  m_actionPaddingX = paddingX;
  m_actionPaddingY = paddingY;
  m_actionHeight = minimumHeight;
  if (auto* layout = m_footer->layout()) {
    layout->setContentsMargins(paddingX, paddingY, paddingX, paddingY);
    m_footer->updateGeometry();
    updateChromeMinimums();
  }
}
void DialogLayout::setDividerColor(const design::Color color) { static_cast<DialogFooter*>(m_footer)->setDividerColor(color); }

int DialogLayout::contentHeight() const {
  if (!m_body->hasHeightForWidth()) return m_body->sizeHint().height();
  const int width = std::max(1, m_dialog->contentsRect().width() - (m_scroll ? 2 * m_scroll->frameWidth() : 0));
  return m_body->totalHeightForWidth(width);
}

int DialogLayout::chromeHeight() const {
  const int width = std::max(1, m_dialog->contentsRect().width());
  const int header = m_header ? (m_header->hasHeightForWidth() ? m_header->heightForWidth(width) : m_header->sizeHint().height()) : 0;
  return header + (m_footer->isHidden() ? 0 : m_footer->height());
}

void DialogLayout::setActions(QWidget* actions, QWidget* leading, QWidget* trailingInformation) {
  if (m_leadingContent) {
    m_leadingContent->removeEventFilter(this);
    m_leadingContent = nullptr;
  }
  if (auto* previous = m_footer->layout()) {
    while (auto* item = previous->takeAt(0)) {
      if (auto* widget = item->widget(); widget && widget != actions && widget != leading && widget != trailingInformation) {
        if (!widget->isHidden()) {
          widget->hide();
          if (!m_hiddenByReplace.contains(QPointer<QWidget>(widget))) m_hiddenByReplace.append(widget);
        }
      }
      delete item;
    }
    delete previous;
  }
  const auto restoreIfReplaced = [this](QWidget* widget) {
    if (!widget) return;
    bool found = false;
    m_hiddenByReplace.removeIf([widget, &found](const QPointer<QWidget>& entry) {
      if (entry == widget) {
        found = true;
        return true;
      }
      return !entry;
    });
    if (found) widget->show();
  };
  if (!actions && !leading && !trailingInformation) {
    m_footer->hide();
    invalidate();
    if (m_initialized) updateAdaptiveSize();
    return;
  }
  restoreIfReplaced(actions);
  restoreIfReplaced(leading);
  restoreIfReplaced(trailingInformation);
  m_leadingContent = leading;
  if (leading) leading->installEventFilter(this);
  if (auto* window = qobject_cast<DialogWindow*>(m_dialog)) {
    const auto bindRejectionButtons = [window](QDialogButtonBox* box) {
      for (auto boxButtons = box->buttons(); auto* button : std::as_const(boxButtons))
        if (box->buttonRole(button) == QDialogButtonBox::RejectRole) window->bindRejectionButton(button);
    };
    if (auto* box = qobject_cast<QDialogButtonBox*>(actions)) bindRejectionButtons(box);
    if (auto* auxiliary = qobject_cast<QDialogButtonBox*>(leading)) bindRejectionButtons(auxiliary);
  }
  const int height = footerBaseHeight();
  auto* row = new QHBoxLayout(m_footer);
  row->setContentsMargins(m_actionPaddingX, m_actionPaddingY, m_actionPaddingX, m_actionPaddingY);
  row->setSpacing(16);
  if (auto* hint = qobject_cast<QLabel*>(leading)) {
    hint->setAlignment(Qt::AlignLeading | Qt::AlignVCenter);
    hint->setWordWrap(true);
    setTextTone(hint, TextTone::Muted);
    hint->setMinimumWidth(computeFooterHintMinimumWidth(hint, height, m_actionPaddingY));
    row->addWidget(hint, 1, Qt::AlignVCenter);
  } else {
    const bool expanding = leading && !qobject_cast<QDialogButtonBox*>(leading) && leading->sizePolicy().horizontalPolicy() == QSizePolicy::Expanding;
    if (leading) row->addWidget(leading, expanding ? 1 : 0, Qt::AlignVCenter);
    if (!expanding) row->addStretch(1);
  }
  if (actions) row->addWidget(actions, 0, Qt::AlignVCenter);
  m_footer->setFixedHeight(height);
  if (trailingInformation) row->addWidget(trailingInformation, 0, Qt::AlignVCenter);
  m_footer->show();
  if (m_initialized) updateChromeMinimums();
}

void DialogLayout::queueAdaptiveUpdate(const bool refit) {
  m_refitPending = m_refitPending || refit;
  if (m_updateQueued) return;
  m_updateQueued = true;
  QTimer::singleShot(0, this, [this] {
    m_updateQueued = false;
    const bool shouldRefit = std::exchange(m_refitPending, false);
    if (m_dialog->isVisible()) {
      if (shouldRefit)
        fitToContent();
      else
        updateAdaptiveSize();
    }
  });
}

bool DialogLayout::eventFilter(QObject* object, QEvent* event) {
  if (object == m_leadingContent && event->type() == QEvent::LayoutRequest && m_footer->layout()) m_footer->layout()->invalidate();
  // Fit a newly shown page before the scroll area processes its content layout
  // request. Deferring this step lets the page paint at the previous page's size.
  if (object == m_content && event->type() == QEvent::LayoutRequest && m_initialized && m_autoSizeToContent && m_fitContent && !m_fitting &&
      m_dialog->isVisible()) {
    fitToContent();
    return QVBoxLayout::eventFilter(object, event);
  }
  if (object == m_dialog && (event->type() == QEvent::Move || event->type() == QEvent::Resize) && m_initialized && !m_fitting) {
    m_center = m_dialog->frameGeometry().center();
    if (event->type() == QEvent::Resize) {
      const auto* resize = static_cast<QResizeEvent*>(event);
      if (!m_scroll && resize->size().width() != resize->oldSize().width()) queueAdaptiveUpdate(false);
    }
  }
  if (object == m_dialog && event->type() == QEvent::Show && !m_initialized) {
    QScreen* target = resolveTargetScreen(true);
    if (target && m_dialog->screen() != target) m_dialog->setScreen(target);
    m_center = target ? target->availableGeometry().center() : m_dialog->frameGeometry().center();
    if (const auto* owner = m_dialog->parentWidget(); owner && owner->window()->isVisible()) m_center = owner->window()->frameGeometry().center();
    m_initialized = true;
    fitToContent();
  } else if (m_initialized && !m_fitting &&
             (event->type() == QEvent::LayoutRequest || event->type() == QEvent::FontChange || event->type() == QEvent::LanguageChange ||
              event->type() == QEvent::ScreenChangeInternal || event->type() == QEvent::DevicePixelRatioChange)) {
    queueAdaptiveUpdate(m_autoSizeToContent && m_fitContent);
  }
  return QVBoxLayout::eventFilter(object, event);
}

void DialogLayout::fitToContent() {
  const QScopedValueRollback<bool> fitting(m_fitting, true);
  if (auto* target = resolveTargetScreen(!m_initialized); target && m_dialog->screen() != target) m_dialog->setScreen(target);
  m_dialog->ensurePolished();
  m_content->ensurePolished();
  const auto available = availableClientSize();
  updateAdaptiveSize();
  activate();
  m_body->activate();
  // Fit the initial content, and refit when the caller opts into automatic
  // sizing. Other dialogs retain their outer geometry as content changes.
  if (m_fitContent) {
    const auto margins = m_dialog->contentsMargins();
    const int natural = contentHeight() + chromeHeight() + margins.top() + margins.bottom();
    m_dialog->resize(m_dialog->width(), std::min(natural, available.height()));
  } else {
    m_dialog->resize(m_dialog->width(), std::min(m_initialHeight, available.height()));
  }
  updateAdaptiveSize();
  m_dialog->resize(m_dialog->size().boundedTo(available));
  if (auto* paged = PagedWindowLayout::findForWindow(m_dialog)) paged->fit();
  const auto workArea = availableWorkArea();
  const auto frame = m_dialog->frameGeometry();
  const QPoint position = m_center - QPoint(frame.width() / 2, frame.height() / 2);
  m_dialog->move(std::clamp(position.x(), workArea.left(), std::max(workArea.left(), workArea.right() - frame.width() + 1)),
                 std::clamp(position.y(), workArea.top(), std::max(workArea.top(), workArea.bottom() - frame.height() + 1)));
}

void DialogLayout::updateAdaptiveSize() {
  const QScopedValueRollback<bool> fitting(m_fitting, true);
  updateChromeMinimums();
  const auto margins = m_dialog->contentsMargins();
  const int chromeMinimum = chromeHeight() + margins.top() + margins.bottom() + (m_scroll ? 48 : contentHeight());
  const int headerWidth = m_header ? m_header->minimumSizeHint().width() : 0;
  const int footerWidth = m_footer->isHidden() ? 0 : m_footer->minimumSizeHint().width();
  const int chromeWidth = std::max(headerWidth, footerWidth) + margins.left() + margins.right();
  const QSize limit = availableClientSize().boundedTo(m_dialog->maximumSize());
  m_dialog->setMinimumSize(m_minimumSize.expandedTo(QSize(chromeWidth, chromeMinimum)).boundedTo(limit));
}

void DialogLayout::updateChromeMinimums() {
  bool changed = false;
  if (!m_footer->isHidden() && m_footer->layout()) {
    const int baseHeight = footerBaseHeight();
    if (auto* hint = qobject_cast<QLabel*>(m_leadingContent)) {
      const int minWidth = computeFooterHintMinimumWidth(hint, baseHeight, m_actionPaddingY);
      if (hint->minimumWidth() != minWidth) {
        hint->setMinimumWidth(minWidth);
        changed = true;
      }
    }
    const auto* layout = m_footer->layout();
    const int natural = layout->hasHeightForWidth() ? layout->totalHeightForWidth(m_dialog->contentsRect().width()) : layout->sizeHint().height();
    const int height = std::max(baseHeight, natural);
    if (m_footer->minimumHeight() != height || m_footer->maximumHeight() != height) {
      m_footer->setFixedHeight(height);
      changed = true;
    }
  }
  if (m_header) {
    const int height = m_header->hasHeightForWidth() ? m_header->heightForWidth(m_dialog->contentsRect().width()) : m_header->sizeHint().height();
    if (m_header->minimumHeight() != height) {
      m_header->setMinimumHeight(height);
      changed = true;
    }
  }
  for (auto boxes = m_footer->findChildren<QDialogButtonBox*>(); auto* box : std::as_const(boxes)) {
    if (box->isHidden()) continue;
    box->ensurePolished();
    const int width = box->sizeHint().width();
    if (box->minimumWidth() == width) continue;
    box->setMinimumWidth(width);
    changed = true;
  }
  if (changed) {
    if (m_footer->layout()) m_footer->layout()->invalidate();
    invalidate();
    activate();
  }
}

QScreen* DialogLayout::resolveTargetScreen(const bool initial) const {
  if (initial) {
    if (const auto* owner = m_dialog->parentWidget(); owner && owner->window()->isVisible()) {
      if (auto* screen = owner->window()->screen()) return screen;
      if (auto* screen = QGuiApplication::screenAt(owner->window()->frameGeometry().center())) return screen;
    }
    if (const auto* handle = m_dialog->windowHandle(); handle && handle->transientParent()) {
      if (auto* screen = handle->transientParent()->screen()) return screen;
    }
    if (const auto* primary = QGuiApplication::primaryScreen(); primary && primary->virtualSiblings().size() > 1) {
      if (auto* screen = QGuiApplication::screenAt(QCursor::pos())) return screen;
    }
  }
  if (m_initialized) {
    if (auto* screen = QGuiApplication::screenAt(m_center)) return screen;
  }
  if (auto* screen = m_dialog->screen()) return screen;
  return QGuiApplication::primaryScreen();
}

QRect DialogLayout::availableWorkArea() const {
  const auto* screen = resolveTargetScreen(!m_initialized);
  return screen ? screen->availableGeometry() : m_dialog->frameGeometry();
}

QSize DialogLayout::availableClientSize() const {
  const QSize frame = (m_dialog->frameGeometry().size() - m_dialog->size()).expandedTo(QSize(0, 0));
  return (availableWorkArea().size() - frame).expandedTo(QSize(1, 1));
}

}  // namespace uwf::ui
#include "moc_DialogLayout.cpp"
