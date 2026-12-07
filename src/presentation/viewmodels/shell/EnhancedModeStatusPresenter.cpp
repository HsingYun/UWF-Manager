// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/viewmodels/shell/EnhancedModeStatusPresenter.h"

#include <algorithm>
#include <exception>
#include <utility>

#include "presentation/viewmodels/common/PresentationText.h"

namespace uwf::presentation {

EnhancedModeStatusPresenter::EnhancedModeStatusPresenter(std::unique_ptr<app::EnhancedModeSession> session, QObject* parent)
    : QObject(parent), m_session(std::move(session)) {
  m_retryTimer.setSingleShot(true);
  connect(&m_retryTimer, &QTimer::timeout, this, &EnhancedModeStatusPresenter::refresh);
  if (!m_session) return;
  connect(m_session.get(), &app::EnhancedModeSession::statusChanged, this, &EnhancedModeStatusPresenter::applyStatus);
  connect(m_session.get(), &app::EnhancedModeSession::refreshFailed, this, &EnhancedModeStatusPresenter::handleRefreshFailure);
  connect(m_session.get(), &app::EnhancedModeSession::refreshRequested, this, &EnhancedModeStatusPresenter::refresh);
  connect(m_session.get(), &app::EnhancedModeSession::agentConnectionStateChanged, this, [this](const app::EnhancedModeAgentState state) {
    m_status.agentState = state;
    emit appearanceChanged();
  });
  connect(&m_session->actions(), &app::EnhancedModeActions::operationStarted, this, &EnhancedModeStatusPresenter::operationAvailabilityChanged);
  connect(&m_session->actions(), &app::EnhancedModeActions::operationFinished, this, [this] { emit operationAvailabilityChanged(); });
}

EnhancedModeStatusPresenter::~EnhancedModeStatusPresenter() {
  m_retryTimer.stop();
  if (m_session) {
    disconnect(&m_session->actions(), nullptr, this, nullptr);
    disconnect(m_session.get(), nullptr, this, nullptr);
  }
  m_session.reset();
}

EnhancedModeStatusPresenter::IconTone EnhancedModeStatusPresenter::iconTone() const {
  if (!m_status.statusReadError.isEmpty()) return IconTone::Warning;
  switch (m_status.state) {
    case app::EnhancedModeState::Enabled:
      return m_status.agentState == app::EnhancedModeAgentState::Connected ? IconTone::Success : IconTone::Accent;
    case app::EnhancedModeState::Stopped:
    case app::EnhancedModeState::RepairRequired:
      return IconTone::Warning;
    case app::EnhancedModeState::Disabled:
      return IconTone::Default;
  }
  return IconTone::Default;
}

void EnhancedModeStatusPresenter::refresh() {
  if (!m_session) return;
  try {
    m_session->requestRefresh();
  } catch (...) {
    handleRefreshFailure(std::current_exception());
  }
}

void EnhancedModeStatusPresenter::applyStatus(const app::EnhancedModeStatus& status) {
  m_retryTimer.stop();
  m_retryDelayMs = kRetryInitialMs;
  m_status = status;
  if (!m_status.service) m_status.service.emplace();
  m_status.statusReadError.clear();
  emit statusChanged(m_status);
}

void EnhancedModeStatusPresenter::handleRefreshFailure(std::exception_ptr failure) {
  try {
    std::rethrow_exception(failure);
  } catch (const std::exception& error) {
    recordFailure(QString::fromUtf8(error.what()));
  } catch (...) {
    recordFailure(PresentationText::tr("The enhanced mode status read failed because of an unknown error."));
  }
}

void EnhancedModeStatusPresenter::recordFailure(const QString& detail) {
  // SCM read failures retain the last confirmed service observation and agent
  // ownership while recording the read error separately and scheduling a retry.
  m_status.statusReadError = detail;
  if (!m_retryTimer.isActive()) {
    m_retryTimer.start(m_retryDelayMs);
    m_retryDelayMs = std::min(m_retryDelayMs * 2, kRetryMaximumMs);
  }
  emit appearanceChanged();
}

}  // namespace uwf::presentation

#include "moc_EnhancedModeStatusPresenter.cpp"
