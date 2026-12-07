// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QPointer>
#include <cstdint>
#include <memory>

#include "application/enhanced/contracts/EnhancedModeActions.h"
#include "application/enhanced/contracts/EnhancedModeAgentConnection.h"
#include "application/enhanced/contracts/PreshutdownCommitControl.h"

namespace uwf::app {

// Coordinates service actions and authentication for one interactive session.
// Owned connections stop before their worker and service actions are destroyed.
class EnhancedModeSession final : public QObject {
  Q_OBJECT
 public:
  EnhancedModeSession(std::unique_ptr<EnhancedModeActions> actions, std::shared_ptr<EnhancedModeAgentConnection> agent);
  ~EnhancedModeSession() override;

  [[nodiscard]] EnhancedModeActions& actions() const { return *m_actions; }
  [[nodiscard]] std::shared_ptr<EnhancedModeActions> sharedActions() const { return m_actions; }
  [[nodiscard]] const EnhancedModeStatus& status() const { return m_status; }
  void requestRefresh();
  [[nodiscard]] PreshutdownControlSource preshutdownControlSource();

 signals:
  void statusChanged(const uwf::app::EnhancedModeStatus& status);
  void refreshFailed(std::exception_ptr failure);
  void agentConnectionStateChanged(uwf::app::EnhancedModeAgentState state);
  void refreshRequested();

 private:
  void applyStatus(EnhancedModeStatus status);

  std::shared_ptr<EnhancedModeActions> m_actions;
  std::shared_ptr<EnhancedModeAgentConnection> m_agent;
  EnhancedModeStatus m_status;
  std::uint64_t m_observationGeneration = 0;
};

}  // namespace uwf::app
