// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QMetaType>
#include <QString>
#include <optional>
#include <stdexcept>

#include "application/registry/contracts/RegistryCommitTypes.h"

namespace uwf::app {

enum class EnhancedModeState {
  Disabled,
  Enabled,
  Stopped,
  RepairRequired,
};

enum class EnhancedModeAction {
  Enable,
  Disable,
  Remove,
  Start,
  Repair,
};

enum class EnhancedModeAgentState {
  Unobserved,
  Connecting,
  Disconnected,
  Connected,
};

struct EnhancedModeServiceConfig {
  bool ownProcess = false;
  bool automaticStart = false;
  bool startupDisabled = false;
  bool localSystemAccount = false;
  bool executableMatches = false;
  bool preshutdownTimeoutConfigured = false;
  bool requiredPrivilegesConfigured = false;

  [[nodiscard]] bool installationSatisfied() const noexcept {
    return ownProcess && localSystemAccount && executableMatches && preshutdownTimeoutConfigured && requiredPrivilegesConfigured;
  }
  [[nodiscard]] bool configurationSatisfied() const noexcept { return installationSatisfied() && automaticStart; }
};

struct EnhancedModeServiceRuntime {
  bool running = false;
  bool preshutdownAccepted = false;
};

struct EnhancedModeServiceObservation {
  bool exists = false;
  bool registryPresent = false;
  EnhancedModeServiceConfig config{};
  EnhancedModeServiceRuntime runtime{};
  QString serviceName;
  QString executablePath;

  [[nodiscard]] bool hasRemnants() const noexcept { return exists || registryPresent; }
  [[nodiscard]] bool installationSatisfied() const noexcept { return exists && config.installationSatisfied(); }
  [[nodiscard]] bool configurationSatisfied() const noexcept { return exists && config.configurationSatisfied(); }
  [[nodiscard]] bool contractSatisfied() const noexcept { return configurationSatisfied() && runtime.running && runtime.preshutdownAccepted; }
};

struct EnhancedModeStatus {
  EnhancedModeState state = EnhancedModeState::Disabled;
  std::optional<EnhancedModeServiceObservation> service{};
  // Only the interactive client observes its agent connection. Connected means
  // mutual authentication completed; CLI service control leaves this Unobserved.
  EnhancedModeAgentState agentState = EnhancedModeAgentState::Unobserved;
  QString statusReadError;

  [[nodiscard]] bool serviceObserved() const noexcept { return service.has_value(); }
  [[nodiscard]] bool hasRemnants() const noexcept { return service && service->hasRemnants(); }
  [[nodiscard]] bool serviceInstallationSatisfied() const noexcept { return service && service->installationSatisfied(); }
  [[nodiscard]] bool serviceConfigurationSatisfied() const noexcept { return service && service->configurationSatisfied(); }
  [[nodiscard]] bool serviceContractSatisfied() const noexcept { return service && service->contractSatisfied(); }
  [[nodiscard]] EnhancedModeAction availableAction() const {
    switch (state) {
      case EnhancedModeState::Disabled:
        return EnhancedModeAction::Enable;
      case EnhancedModeState::Enabled:
        return EnhancedModeAction::Disable;
      case EnhancedModeState::Stopped:
        return EnhancedModeAction::Start;
      case EnhancedModeState::RepairRequired:
        return EnhancedModeAction::Repair;
    }
    throw std::logic_error("unknown enhanced mode state");
  }
};

struct EnhancedModeChangeResult {
  std::optional<EnhancedModeStatus> status{};
  std::optional<RegistryCommitResult> persistence{};
  std::optional<OperationFailure> persistenceFailure{};
  QString persistenceError{};
  QString statusReadError{};

  [[nodiscard]] bool hasPersistenceIssue() const noexcept { return persistenceFailure.has_value() || (persistence && !persistence->succeeded()); }
};

}  // namespace uwf::app

Q_DECLARE_METATYPE(uwf::app::EnhancedModeStatus)
Q_DECLARE_METATYPE(uwf::app::EnhancedModeAgentState)
