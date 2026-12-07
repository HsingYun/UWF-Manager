// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/views/shell/StatusSurface.h"

#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QPointer>
#include <QPushButton>

#include "presentation/appearance/I18n.h"
#include "presentation/controls/clipboard/ClipboardText.h"
#include "presentation/controls/inputs/LinkButton.h"
#include "presentation/controls/layout/AlignedGraphic.h"
#include "presentation/controls/text/IconView.h"
#include "presentation/controls/text/TextLabel.h"
#include "presentation/design/theme/DesignProperties.h"

namespace uwf::ui {
StatusSurface::StatusSurface(QWidget* parent)
    : Surface(design::Color::Footer, parent),
      m_icon(new IconView({}, 14, design::Color::Muted, this)),
      m_text(new TextLabel({}, TextStyle::Eyebrow, this)),
      m_pending(new TextLabel({}, TextStyle::Eyebrow, this)),
      m_access(new TextLabel({}, TextStyle::Eyebrow, this)),
      m_runtimeModes(new TextLabel({}, TextStyle::Eyebrow, this)),
      m_copy(createLinkButton(I18n::tr("Copy"), QIcon(QStringLiteral(":/icons/copy.svg")), this, {.fontSize = 11, .fixedHeight = 24})),
      m_discard(createLinkButton(I18n::tr("Discard changes"), {}, this, {.fontSize = 11, .iconSize = 0, .fixedHeight = 24})),
      m_pendingGroup(new QWidget(this)) {
  setObjectName(QStringLiteral("mainStatusSurface"));
  setBorder(Qt::TopEdge);
  setFixedHeight(design::mainStatusHeight);
  setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  auto* row = new QHBoxLayout(this);
  row->setContentsMargins(21, 7, 21, 7);
  row->setSpacing(8);
  auto* left = new QWidget(this);
  auto* leading = new QHBoxLayout(left);
  leading->setContentsMargins(0, 0, 0, 0);
  leading->setSpacing(8);
  m_icon->setObjectName(QStringLiteral("statusBarIcon"));
  leading->addWidget(new AlignedGraphic(m_icon, m_text, left));
  m_text->setObjectName(QStringLiteral("statusBarLabel"));
  m_text->setElideMode(Qt::ElideRight);
  m_text->setColorRole(design::Color::Muted);
  for (auto* label : {m_text, m_pending, m_access, m_runtimeModes}) {
    label->setAlignment(Qt::AlignLeading | Qt::AlignVCenter);
    label->setVerticalReference(TextVerticalReference::FontMetrics);
  }
  leading->addWidget(m_text);
  for (auto* button : {m_copy, m_discard}) {
    setTextVerticalReference(button, TextVerticalReference::FontMetrics);
    button->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
  }
  m_copy->setObjectName(QStringLiteral("statusCopyButton"));
  leading->addSpacing(4);
  leading->addWidget(m_copy, 0, Qt::AlignVCenter);
  leading->addStretch();
  row->addWidget(left, 1);
  auto* pending = new QHBoxLayout(m_pendingGroup);
  pending->setContentsMargins(0, 0, 0, 0);
  pending->setSpacing(6);
  auto* dot = new IconView(QIcon(QStringLiteral(":/icons/dot.svg")), 6, design::Color::Warning, m_pendingGroup);
  dot->setObjectName(QStringLiteral("statusPendingIndicator"));
  // Keep the circular ink inside its canvas during fractional alignment.
  dot->setFixedSize(8, 8);
  pending->addWidget(new AlignedGraphic(dot, m_pending, m_pendingGroup));
  m_pending->setObjectName(QStringLiteral("statusPendingLabel"));
  pending->addWidget(m_pending);
  auto* trailing = new QHBoxLayout();
  trailing->setSpacing(16);
  trailing->addWidget(m_pendingGroup, 0, Qt::AlignVCenter);
  trailing->addWidget(m_discard, 0, Qt::AlignVCenter);
  trailing->addWidget(m_access, 0, Qt::AlignVCenter);
  m_runtimeModes->setObjectName(QStringLiteral("runtimeModeBadge"));
  m_runtimeModes->setColorRole(design::Color::Muted);
  m_runtimeModes->setElideMode(Qt::ElideRight);
  m_runtimeModes->hide();
  trailing->addWidget(m_runtimeModes, 0, Qt::AlignVCenter);
  row->addLayout(trailing);
  connect(m_copy, &QPushButton::clicked, this, [this] {
    const QPointer self(this);
    if (writeClipboardText(m_detail) == ClipboardWriteResult::Submitted && self) emit copiedToClipboard();
  });
  connect(m_discard, &QPushButton::clicked, this, &StatusSurface::discardRequested);
  setPending(0);
  I18n::bind(this, [this] {
    m_copy->setText(I18n::tr("Copy"));
    m_discard->setText(I18n::tr("Discard changes"));
    setPending(m_pendingCount);
    setAccess(m_writable);
    renderMessage();
  });
}
void StatusSurface::setText(const QString& text) {
  m_message = text;
  renderMessage();
}
void StatusSurface::renderMessage() {
  const bool ready = m_message.isEmpty() && m_detail.isEmpty();
  // Hover hints and selected records can contain multiple lines. Keep the
  // footer a single line; m_detail retains the original text for copying.
  auto display = ready ? I18n::tr("Ready") : m_message.isEmpty() ? m_detail : m_message;
  display.replace(QStringLiteral("\r\n"), QStringLiteral(" "));
  display.replace(u'\r', u' ').replace(u'\n', u' ').replace(QChar::LineSeparator, u' ').replace(QChar::ParagraphSeparator, u' ');
  m_text->setText(display);
  m_copy->setVisible(!m_detail.isEmpty() && m_message.isEmpty());
  m_icon->setIcon(QIcon(ready ? QStringLiteral(":/icons/status_success.svg") : QStringLiteral(":/icons/info.svg")));
}
void StatusSurface::setDetail(const QString& detail) {
  m_detail = detail;
  renderMessage();
}
void StatusSurface::setPending(const std::size_t count) {
  m_pendingCount = count;
  const int pending = static_cast<int>(count);
  m_pending->setText(I18n::tr("%n pending change(s)", nullptr, pending));
  m_pendingGroup->setVisible(count > 0);
  m_discard->setVisible(count > 0);
}
void StatusSurface::setAccess(const bool writable) {
  m_writable = writable;
  m_access->setText(writable ? QString{} : I18n::tr("Read-only"));
  m_access->setVisible(!writable);
}
void StatusSurface::setRuntimeModes(const QString& modes) {
  if (m_runtimeModes->text() == modes) return;
  m_runtimeModes->setText(modes);
  m_runtimeModes->setToolTip(modes);
  m_runtimeModes->setVisible(!modes.isEmpty());
}
}  // namespace uwf::ui
#include "moc_StatusSurface.cpp"
