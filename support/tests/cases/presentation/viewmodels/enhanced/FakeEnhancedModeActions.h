// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QPointer>
#include <cstdint>
#include <functional>
#include <stdexcept>

#include "application/enhanced/contracts/EnhancedModeActions.h"
#include "support/app/WorkerGate.h"

namespace uwf::test::viewmodels {
class FakeEnhancedModeActions final : public app::EnhancedModeActions {
 public:
  void setAgentState(app::EnhancedModeAgentState state) override {
    current.agentState = state;
    emit agentConnectionStateChanged(state);
  }

  app::EnhancedModeStatus current;
  bool failRead = false;
  bool failWrite = false;
  bool failPublish = false;
  bool failPostChangeStatus = false;
  bool removalLeavesRemnants = false;
  QString postChangeStatusError = QStringLiteral("SCM post-change query failed");
  QString persistenceWarning;
  QString lastDescription;
  int starts = 0;
  int enables = 0;
  int disables = 0;
  int removes = 0;
  std::shared_ptr<test::WorkerGate> gate;
  std::function<void()> onRead;
  std::function<void()> onPrepare;
  std::function<void()> onPublish;
  void requestRefresh() override {
    const auto generation = ++m_readGeneration;
    const QPointer guard(this);
    const auto observed = current;
    const auto callback = onRead;
    try {
      if (callback) callback();
      if (guard && failRead) throw std::runtime_error("SCM unavailable");
    } catch (...) {
      if (guard && generation == m_readGeneration) emit refreshFailed(std::current_exception());
      return;
    }
    if (guard && generation == m_readGeneration) emit statusChanged(observed);
  }
  ChangeWork prepareChange(const app::EnhancedModeAction action, const QString& description) override {
    if (action == app::EnhancedModeAction::Disable)
      ++disables;
    else if (action == app::EnhancedModeAction::Remove)
      ++removes;
    else if (action == app::EnhancedModeAction::Start)
      ++starts;
    else {
      ++enables;
      lastDescription = description;
    }
    auto next = current;
    if (action == app::EnhancedModeAction::Remove) {
      next = {};
      if (removalLeavesRemnants) {
        auto& service = next.service.emplace();
        service.exists = true;
        service.registryPresent = true;
      }
    } else if (action == app::EnhancedModeAction::Disable) {
      next.state = app::EnhancedModeState::Disabled;
      auto& service = next.service ? *next.service : next.service.emplace();
      service.config.automaticStart = false;
      service.config.startupDisabled = true;
      service.runtime.running = service.runtime.preshutdownAccepted = false;
    } else {
      next.state = app::EnhancedModeState::Enabled;
      auto& service = next.service ? *next.service : next.service.emplace();
      service.exists = service.registryPresent = true;
      service.config.ownProcess = service.config.automaticStart = service.config.localSystemAccount = true;
      service.config.executableMatches = service.config.preshutdownTimeoutConfigured = service.config.requiredPrivilegesConfigured = true;
      service.runtime.running = service.runtime.preshutdownAccepted = true;
      service.config.startupDisabled = false;
    }
    app::EnhancedModeChangeResult change;
    if (!persistenceWarning.isEmpty()) {
      change.persistenceFailure = app::OperationFailure{app::OperationFailureKind::Failed, app::WriteEffect::Uncertain, {}};
      change.persistenceError = persistenceWarning;
    }
    if (failPostChangeStatus) {
      change.statusReadError = postChangeStatusError;
    } else {
      change.status = next;
    }
    ChangeWork work = [failed = failWrite, gate = gate, result = std::move(change)] {
      if (gate) gate->wait();
      if (failed) throw std::runtime_error("write failed");
      return result;
    };
    const auto callback = onPrepare;
    if (callback) callback();
    return work;
  }
  void acceptChangeResult(app::EnhancedModeChangeResult& result) override {
    ++m_readGeneration;
    const bool failed = failPublish;
    const auto callback = onPublish;
    const QPointer guard(this);
    if (!result.status) {
      if (callback) callback();
      if (failed) throw std::runtime_error("agent startup failed");
      return;
    }
    current = *result.status;
    if (callback) callback();
    if (failed) throw std::runtime_error("agent startup failed");
    if (!guard) return;
    emit statusChanged(current);
  }

 private:
  std::uint64_t m_readGeneration = 0;
};
}  // namespace uwf::test::viewmodels
