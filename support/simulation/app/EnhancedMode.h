// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <vector>

#include "application/enhanced/contracts/EnhancedModeAgentConnection.h"
#include "application/enhanced/contracts/EnhancedModeServiceControl.h"

namespace uwf::simulation::application {
app::EnhancedModeStatus completeEnhancedModeStatus();

class MemoryEnhancedModeServiceControl final : public app::EnhancedModeServiceControl {
 public:
  class Barrier final : public DeletionBarrier {
   public:
    explicit Barrier(MemoryEnhancedModeServiceControl& owner) : m_owner(owner) { ++m_owner.activeDeletionBarriers; }
    ~Barrier() override {
      --m_owner.activeDeletionBarriers;
      if (m_owner.afterDeletionBarrier) m_owner.afterDeletionBarrier();
    }

   private:
    MemoryEnhancedModeServiceControl& m_owner;
  };

  app::EnhancedModeStatus current;
  QString queryFailure;
  int installs = 0;
  int starts = 0;
  int disables = 0;
  int removals = 0;
  int activeDeletionBarriers = 0;
  mutable int queries = 0;
  mutable bool queriedDuringDeletion = false;
  std::vector<uwf::app::RegistryCommitTarget> installationPlan;
  std::vector<uwf::app::RegistryCommitTarget> deletionPlan;
  QString installedDescription;
  std::function<void()> beforeInstall;
  std::function<void()> beforeDisable;
  std::function<void()> beforeCommitPlan;
  std::function<void()> beforeDeletionPlan;
  std::function<void()> beforeDeleteRemnants;
  std::function<void()> beforeQuery;
  std::function<void()> afterDeletionBarrier;
  RemovalState removalState = RemovalState::MarkedForDeletion;

  [[nodiscard]] app::EnhancedModeStatus query() const override {
    ++queries;
    if (beforeQuery) beforeQuery();
    if (!queryFailure.isEmpty()) throw std::runtime_error(queryFailure.toStdString());
    if (activeDeletionBarriers != 0) queriedDuringDeletion = true;
    auto observed = current;
    if (!observed.service) observed.service.emplace();
    return observed;
  }
  void installAndStart(const QString& description) override {
    if (beforeInstall) beforeInstall();
    ++installs;
    installedDescription = description;
    current = completeEnhancedModeStatus();
  }
  void start() override {
    ++starts;
    auto& service = current.service ? *current.service : current.service.emplace();
    service.runtime.running = true;
    service.runtime.preshutdownAccepted = true;
    current.state = current.serviceContractSatisfied() ? app::EnhancedModeState::Enabled : app::EnhancedModeState::RepairRequired;
  }
  void disable() override {
    if (beforeDisable) beforeDisable();
    if (!current.service || !current.service->exists) throw std::runtime_error("enhanced mode service does not exist");
    ++disables;
    auto& service = *current.service;
    service.runtime.running = false;
    service.runtime.preshutdownAccepted = false;
    service.config.automaticStart = false;
    service.config.startupDisabled = true;
    current.state = current.serviceInstallationSatisfied() ? app::EnhancedModeState::Disabled : app::EnhancedModeState::RepairRequired;
  }
  [[nodiscard]] std::vector<uwf::app::RegistryCommitTarget> planRegistryCommit() const override {
    if (beforeCommitPlan) beforeCommitPlan();
    return installationPlan;
  }
  [[nodiscard]] std::vector<uwf::app::RegistryCommitTarget> planRegistryDeletion() const override {
    if (beforeDeletionPlan) beforeDeletionPlan();
    return deletionPlan;
  }

  void deleteRegistryRemnants() override {
    if (beforeDeleteRemnants) beforeDeleteRemnants();
    if (current.service) current.service->registryPresent = false;
  }
  [[nodiscard]] Removal stopAndMarkForDeletion() override {
    ++removals;
    current = {};
    return {removalState, removalState == RemovalState::MarkedForDeletion ? std::make_unique<Barrier>(*this) : nullptr};
  }
};

class MemoryEnhancedModeAgent final : public app::EnhancedModeAgentConnection {
 public:
  int starts = 0;
  int stops = 0;
  bool canStart = true;
  bool connectOnStart = false;
  void setAcknowledgement(const bool acknowledge) {
    const std::lock_guard lock(m_control->mutex);
    m_control->acknowledge = acknowledge;
  }
  [[nodiscard]] std::vector<bool> preshutdownCommitStates() const {
    const std::lock_guard lock(m_control->mutex);
    return m_control->requests;
  }

  void start() override {
    if (m_running) return;
    ++starts;
    m_running = canStart;
    if (m_running && connectOnStart) publishConnectionState(true);
  }

  void stop() override {
    if (!m_running) return;
    m_running = false;
    ++stops;
    publishConnectionState(false);
  }

  [[nodiscard]] bool running() const override { return m_running; }
  [[nodiscard]] app::PreshutdownCommitControl preparePreshutdownControl() const override {
    const auto submit = [weak = std::weak_ptr{m_control}](const bool handled) {
      if (const auto control = weak.lock()) {
        const std::lock_guard lock(control->mutex);
        if (control->connected) {
          control->requests.push_back(handled);
          if (control->acknowledge) return app::PreshutdownControlResult::Acknowledged;
        }
      }
      return app::PreshutdownControlResult::Unacknowledged;
    };
    return {[submit] { return submit(true); }, [submit] { return submit(false); }};
  }

  void publishConnectionState(const bool connected) {
    {
      const std::lock_guard lock(m_control->mutex);
      m_control->connected = connected;
    }
    emit connectionStateChanged(connected);
  }

 private:
  struct Control {
    std::mutex mutex;
    bool connected = false;
    bool acknowledge = true;
    std::vector<bool> requests;
  };
  std::shared_ptr<Control> m_control = std::make_shared<Control>();
  bool m_running = false;
};

}  // namespace uwf::simulation::application
