// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/feedback/HoverToolTip.h"

#include <QApplication>
#include <QCursor>
#include <QElapsedTimer>
#include <QEvent>
#include <QPointer>
#include <QScreen>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <utility>

#include "presentation/controls/text/TextLabel.h"

namespace uwf::ui {
namespace {
constexpr auto kWatchObjectName = QLatin1StringView("designHoverToolTipWatch");

class HoverToolTipWatch final : public QObject {
 public:
  HoverToolTipWatch(QWidget* target, std::function<QString()> text)
      : QObject(target), m_target(target), m_text(std::move(text)), m_tip(new HoverToolTip(target)) {
    setObjectName(QString::fromLatin1(kWatchObjectName));
    m_tip->setObjectName(QStringLiteral("hubHoverToolTip"));
    m_timer.setTimerType(Qt::CoarseTimer);
    m_timer.setInterval(design::hoverPollIntervalMs);
    connect(&m_timer, &QTimer::timeout, this, [this] { poll(); });
    target->installEventFilter(this);
    if (m_text && target->isVisible()) m_timer.start();
  }

  void setTextProvider(std::function<QString()> text) {
    m_text = std::move(text);
    if (!m_text) {
      m_timer.stop();
      hideTip();
    } else if (m_target && m_target->isVisible() && !m_timer.isActive()) {
      m_timer.start();
    }
  }

 protected:
  bool eventFilter(QObject* object, QEvent* event) override {
    if (object != m_target) return QObject::eventFilter(object, event);
    const auto type = event->type();
    if (type == QEvent::Hide || type == QEvent::Close) {
      m_timer.stop();
      hideTip();
    } else if (type == QEvent::WindowDeactivate) {
      hideTip();
    } else if (type == QEvent::Show) {
      if (m_text) m_timer.start();
    }
    return QObject::eventFilter(object, event);
  }

 private:
  void hideTip() {
    m_dwell.invalidate();
    if (m_tip) m_tip->hide();
  }

  void poll() {
    if (!m_target || !m_tip || !m_target->isVisible() || !m_text) {
      m_timer.stop();
      hideTip();
      return;
    }
    if (QApplication::activePopupWidget() != nullptr || (!m_target->windowFlags().testFlag(Qt::WindowTransparentForInput) && !m_target->isActiveWindow())) {
      hideTip();
      return;
    }
    const QPoint cursorPos = QCursor::pos();
    const QRect bounds(m_target->mapToGlobal(QPoint()), m_target->size());
    if (!bounds.contains(cursorPos)) {
      hideTip();
      return;
    }
    if (!m_dwell.isValid()) m_dwell.start();
    if (m_dwell.elapsed() < HoverToolTip::delayMs) return;
    const QString content = m_text();
    if (content.isEmpty()) {
      m_tip->hide();
      return;
    }
    m_tip->setText(content);
    const auto* screen = m_target->screen();
    if (!screen) return;
    const QRect area = screen->availableGeometry();
    const int x = qBound(area.left(), cursorPos.x() + 12, std::max(area.left(), area.right() - m_tip->width() + 1));
    const int aboveY = bounds.top() - m_tip->height() - 10;
    const int belowY = bounds.bottom() + 10;
    const int y = aboveY >= area.top() ? aboveY : std::min(belowY, std::max(area.top(), area.bottom() - m_tip->height() + 1));
    m_tip->move(x, y);
    m_tip->show();
  }

  QPointer<QWidget> m_target;
  std::function<QString()> m_text;
  QPointer<HoverToolTip> m_tip;
  QTimer m_timer;
  QElapsedTimer m_dwell;
};
}  // namespace

HoverToolTip::HoverToolTip(QWidget* parent) : Surface(design::Color::Surface, parent) {
  setWindowFlags(Qt::ToolTip | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus | Qt::WindowTransparentForInput);
  setAttribute(Qt::WA_TranslucentBackground);
  setAttribute(Qt::WA_ShowWithoutActivating);
  setAttribute(Qt::WA_QuitOnClose, false);
  setBorder(Qt::LeftEdge | Qt::TopEdge | Qt::RightEdge | Qt::BottomEdge, 4);
  auto* row = new QVBoxLayout(this);
  row->setContentsMargins(11, 8, 11, 8);
  m_label = new TextLabel({}, TextStyle::Description, this);
  auto font = m_label->font();
  font.setPixelSize(11);
  m_label->setFont(font);
  m_label->setColorRole(design::Color::Muted);
  row->addWidget(m_label);
}

void HoverToolTip::setText(const QString& text) {
  if (m_label->text() == text) return;
  m_label->setText(text);
  adjustSize();
}

void HoverToolTip::watchTarget(QWidget* target, std::function<QString()> text) {
  if (!target) return;
  if (auto* existing = target->findChild<QObject*>(QString::fromLatin1(kWatchObjectName), Qt::FindDirectChildrenOnly)) {
    static_cast<HoverToolTipWatch*>(existing)->setTextProvider(std::move(text));
    return;
  }
  new HoverToolTipWatch(target, std::move(text));
}

}  // namespace uwf::ui

#include "moc_HoverToolTip.cpp"
