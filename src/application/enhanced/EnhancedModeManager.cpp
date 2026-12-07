// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/enhanced/EnhancedModeManager.h"

#include <QFutureWatcher>
#include <QPointer>
#include <system_error>

#include "application/execution/BackgroundWork.h"
#include "application/operations/contracts/OperationError.h"

namespace uwf::app {
EnhancedModeManager::EnhancedModeManager(std::shared_ptr<EnhancedModeServiceControl> control, std::shared_ptr<UwfMaintenanceRepository> repository,
                                         QObject* parent)
    : EnhancedModeActions(parent), m_operations(std::make_shared<EnhancedModeOperations>(std::move(control), std::move(repository))) {}

void EnhancedModeManager::requestRefresh() {
  // The operation publishes its observed result when it finishes. Coalesce
  // duplicate refresh requests while a status read is already in flight.
  if (operationInProgress() || m_refreshInProgress) return;
  m_refreshInProgress = true;
  m_refreshStop.request_stop();
  m_refreshStop = std::stop_source{};
  const auto refreshToken = m_refreshStop.get_token();
  const auto generation = ++m_observationGeneration;
  using Result = BackgroundResult<EnhancedModeStatus>;
  QFutureWatcher<Result>* watcher = nullptr;
  try {
    watcher = new QFutureWatcher<Result>(this);
    connect(watcher, &QFutureWatcher<Result>::finished, this, [this, watcher, generation] {
      watcher->deleteLater();
      auto outcome = takeBackgroundOutcome(watcher->future());
      if (m_observationGeneration != generation) return;
      m_refreshInProgress = false;
      if (auto* observed = std::get_if<EnhancedModeStatus>(&outcome)) {
        auto published = *observed;
        published.agentState = m_agentState;
        emit statusChanged(std::move(published));
      } else {
        emit refreshFailed(std::get<std::exception_ptr>(outcome));
      }
    });
    watcher->setFuture(launchBackground(
        [operations = m_operations, refreshToken](const std::stop_token stop) {
          if (stop.stop_requested() || refreshToken.stop_requested())
            throw OperationError(std::make_error_code(std::errc::operation_canceled), "Enhanced mode refresh canceled", WriteEffect::None);
          return operations->status();
        },
        stopToken()));
  } catch (...) {
    m_refreshInProgress = false;
    delete watcher;
    throw;
  }
}
void EnhancedModeManager::acceptChangeResult(EnhancedModeChangeResult& result) {
  m_refreshInProgress = false;
  m_refreshStop.request_stop();
  ++m_observationGeneration;
  if (!result.status) return;
  result.status->agentState = m_agentState;
  const QPointer guard(this);
  emit statusChanged(*result.status);
  if (!guard) return;
  // Session observers may start the agent synchronously. Preserve that newer
  // observation in the result delivered to the operation's initiating view.
  result.status->agentState = m_agentState;
}
EnhancedModeActions::ChangeWork EnhancedModeManager::prepareChange(const EnhancedModeAction action, const QString& description) {
  m_refreshInProgress = false;
  m_refreshStop.request_stop();
  ++m_observationGeneration;
  return [operations = m_operations, action, description] {
    switch (action) {
      case EnhancedModeAction::Disable:
        return operations->disable();
      case EnhancedModeAction::Remove:
        return operations->remove();
      case EnhancedModeAction::Start:
        return operations->start();
      case EnhancedModeAction::Enable:
      case EnhancedModeAction::Repair:
        return operations->enable(description);
    }
    throw std::logic_error("invalid enhanced mode action");
  };
}
void EnhancedModeManager::setAgentState(const EnhancedModeAgentState state) {
  if (m_agentState == state) return;
  m_agentState = state;
  emit agentConnectionStateChanged(state);
}
}  // namespace uwf::app
#include "moc_EnhancedModeManager.cpp"
