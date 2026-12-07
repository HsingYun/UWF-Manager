// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/viewmodels/enhanced/EnhancedModeViewModel.h"

#include <QPointer>
#include <QStringList>
#include <algorithm>
#include <array>
#include <exception>
#include <limits>
#include <stdexcept>
#include <utility>

#include "presentation/viewmodels/common/AutomaticCommitText.h"
#include "presentation/viewmodels/common/PresentationText.h"
#include "presentation/viewmodels/common/RuntimeWriteText.h"

namespace uwf::presentation {
namespace {
using Tone = EnhancedModeViewModel::FeedbackTone;
QStringList statusIssues(const app::EnhancedModeStatus& status) {
  QStringList issues;
  const auto& service = status.service;
  const bool running = service && service->runtime.running;
  const bool intentionallyDisabled = status.state == app::EnhancedModeState::Disabled && service && service->config.startupDisabled && !running;
  if (service && service->exists) {
    struct ContractRule {
      bool app::EnhancedModeServiceConfig::* satisfied;
      const char* message;
    };
    constexpr std::array rules{
        ContractRule{&app::EnhancedModeServiceConfig::ownProcess, QT_TRANSLATE_NOOP("uwf", "The service is not configured as an independent process.")},
        ContractRule{&app::EnhancedModeServiceConfig::automaticStart, QT_TRANSLATE_NOOP("uwf", "The service is not configured for automatic startup.")},
        ContractRule{&app::EnhancedModeServiceConfig::localSystemAccount, QT_TRANSLATE_NOOP("uwf", "The service is not configured to run as LocalSystem.")},
        ContractRule{&app::EnhancedModeServiceConfig::executableMatches,
                     QT_TRANSLATE_NOOP("uwf", "The service executable path or startup arguments do not match this executable.")},
        ContractRule{&app::EnhancedModeServiceConfig::preshutdownTimeoutConfigured,
                     QT_TRANSLATE_NOOP("uwf", "The service preshutdown timeout is not configured correctly.")},
        ContractRule{&app::EnhancedModeServiceConfig::requiredPrivilegesConfigured,
                     QT_TRANSLATE_NOOP("uwf", "The service does not declare the privileges required to start the UI agent.")},
    };
    for (const auto& rule : rules) {
      if (intentionallyDisabled && rule.satisfied == &app::EnhancedModeServiceConfig::automaticStart) continue;
      if (!(service->config.*(rule.satisfied))) issues.append(PresentationText::tr(rule.message));
    }
    if (!running && !intentionallyDisabled) {
      issues.append(status.state == app::EnhancedModeState::Stopped
                        ? PresentationText::tr("The service is installed but stopped. Start it to resume automatic file commits.")
                        : PresentationText::tr("The service is not running."));
    } else if (running && !service->runtime.preshutdownAccepted) {
      issues.append(PresentationText::tr("The service cannot receive Windows preshutdown notifications."));
    }
  } else if (service && service->registryPresent) {
    issues.append(PresentationText::tr("The service is absent, but its service registry data remains."));
  }

  if (running) {
    switch (status.agentState) {
      case app::EnhancedModeAgentState::Unobserved:
        break;
      case app::EnhancedModeAgentState::Connecting:
        issues.append(PresentationText::tr("Waiting for the UI agent to complete authentication."));
        break;
      case app::EnhancedModeAgentState::Disconnected:
        issues.append(PresentationText::tr("The service is running, but no authenticated UI agent is connected."));
        break;
      case app::EnhancedModeAgentState::Connected:
        break;
    }
  }
  return issues;
}

Tone issueTone(const app::EnhancedModeStatus& status) {
  switch (status.state) {
    case app::EnhancedModeState::RepairRequired:
      return Tone::Warning;
    case app::EnhancedModeState::Stopped:
      return Tone::Warning;
    case app::EnhancedModeState::Disabled:
      return Tone::Neutral;
    case app::EnhancedModeState::Enabled:
      break;
  }
  if (status.agentState == app::EnhancedModeAgentState::Disconnected) return Tone::Error;
  return status.agentState == app::EnhancedModeAgentState::Connecting ? Tone::Warning : Tone::Neutral;
}

QString formatPersistenceIssue(const app::EnhancedModeChangeResult& result) {
  if (result.persistence && !result.persistence->succeeded()) {
    const auto& failures = result.persistence->failures;
    QString detail = PresentationText::tr("%n registry operation(s) failed.", nullptr,
                                          static_cast<int>(std::min<std::size_t>(failures.size(), std::numeric_limits<int>::max())));
    constexpr std::size_t kVisible = 4;
    for (std::size_t index = 0; index < std::min(kVisible, failures.size()); ++index) {
      const auto& failure = failures[index];
      detail += QStringLiteral("\n%1: %2").arg(QString::fromStdString(failure.target.key), QString::fromStdString(failure.detail));
    }
    return detail;
  }
  if (result.persistenceFailure) {
    return result.persistenceError.isEmpty() ? PresentationText::tr("The operation failed with an unknown error.") : result.persistenceError;
  }
  return {};
}

}  // namespace

EnhancedModeViewModel::EnhancedModeViewModel(std::shared_ptr<app::EnhancedModeActions> actions) : m_manager(std::move(actions)) {
  if (!m_manager) throw std::invalid_argument("enhanced mode view model requires actions");
  connect(m_manager.get(), &app::EnhancedModeActions::operationStarted, this, [this] {
    const QPointer self(this);
    clearOperationFeedback();
    if (self) emit operationStarted();
  });
  connect(m_manager.get(), &app::EnhancedModeActions::operationFinished, this, &EnhancedModeViewModel::finishOperation);
  connect(m_manager.get(), &app::EnhancedModeActions::statusChanged, this, [this](const app::EnhancedModeStatus& status) {
    // The change result publishes status and feedback together. Every other
    // successful SCM observation also applies to this dialog.
    if (m_manager->operationInProgress()) return;
    const auto feedback = std::exchange(m_pendingStatusRead, std::nullopt);
    if (!feedback || feedback->isEmpty())
      updateStatus(status);
    else
      publishStatus(status, {}, OperationFeedback{*feedback, FeedbackTone::Error});
  });
  connect(m_manager.get(), &app::EnhancedModeActions::refreshFailed, this, &EnhancedModeViewModel::statusReadFailed);
  connect(m_manager.get(), &app::EnhancedModeActions::agentConnectionStateChanged, this, [this](const app::EnhancedModeAgentState state) {
    if (!m_status) {
      if (!m_pendingStatusRead) refreshStatus();
      return;
    }
    auto status = *m_status;
    status.agentState = state;
    updateStatus(status);
  });
}
EnhancedModeViewModel::StatusText EnhancedModeViewModel::statusText() const {
  StatusText result;
  const auto automatic = automaticCommitPresentation(m_automaticCommitSummary);
  result.canApply = !busy();
  result.stagingDescription = automatic.description;
  if (!m_status && m_pendingStatusRead) {
    result.label = result.action = PresentationText::tr("Reading state…");
    result.actionIcon = QStringLiteral(":/icons/refresh.svg");
    return result;
  }
  if (!m_status) {
    result.label = PresentationText::tr("Status unavailable");
    result.action = PresentationText::tr("Retry");
    result.actionIcon = QStringLiteral(":/icons/refresh.svg");
    result.statusTone = result.issueTone = Tone::Error;
    result.icon = QStringLiteral(":/icons/status_error.svg");
    result.service = result.staging = PresentationText::tr("Unavailable");
    result.issueHeading = PresentationText::tr("Unable to read service status");
    result.issues = PresentationText::tr("The enhanced mode service status could not be read. Check service permissions and retry.");
    result.details = m_statusFailure;
    return result;
  }
  const auto& status = *m_status;
  const auto& service = status.service;
  const bool exists = service && service->exists;
  const bool running = service && service->runtime.running;
  result.showFacts = exists;
  if (!exists) result.details = PresentationText::tr("Not installed");
  if (service) {
    result.serviceName = service->serviceName;
    result.executablePath = service->executablePath;
  }
  result.showFallbackCommitHint =
      m_writeRestriction == app::RuntimeWriteRestriction::None && !automatic.unavailable && !automatic.paused && !automatic.alreadyPersistent;
  switch (status.state) {
    case app::EnhancedModeState::Disabled:
      result.label = PresentationText::tr("Disabled");
      break;
    case app::EnhancedModeState::Enabled:
      result.label = PresentationText::tr("Enabled");
      result.statusTone = Tone::Success;
      result.icon = QStringLiteral(":/icons/check.svg");
      break;
    case app::EnhancedModeState::Stopped:
      result.label = PresentationText::tr("Service stopped");
      result.statusTone = Tone::Warning;
      break;
    case app::EnhancedModeState::RepairRequired:
      result.label = PresentationText::tr("Repair required");
      result.statusTone = Tone::Error;
      result.icon = QStringLiteral(":/icons/status_error.svg");
      result.issueHeading = PresentationText::tr("Service configuration needs repair");
      break;
  }
  switch (status.availableAction()) {
    case app::EnhancedModeAction::Enable:
      result.action = PresentationText::tr("Enable enhanced mode");
      break;
    case app::EnhancedModeAction::Disable:
      result.action = PresentationText::tr("Disable enhanced mode");
      result.primaryAction = false;
      break;
    case app::EnhancedModeAction::Start:
      result.action = PresentationText::tr("Start service");
      break;
    case app::EnhancedModeAction::Repair:
      result.action = PresentationText::tr("Repair enhanced mode");
      break;
    case app::EnhancedModeAction::Remove:
      result.action = PresentationText::tr("Delete service");
      result.primaryAction = false;
      break;
  }
  if (status.state != app::EnhancedModeState::Enabled) result.actionIcon = QStringLiteral(":/icons/enhanced.svg");
  result.service = status.state == app::EnhancedModeState::RepairRequired ? PresentationText::tr("Configuration error")
                   : running                                              ? PresentationText::tr("Running")
                   : exists                                               ? PresentationText::tr("Stopped")
                                                                          : PresentationText::tr("Not installed");
  result.staging = status.serviceContractSatisfied() ? automatic.status : PresentationText::tr("Unavailable");
  result.stagingDescription = automatic.description;
  result.account = service && service->config.localSystemAccount ? QStringLiteral("LocalSystem") : PresentationText::tr("Not configured");
  result.startup = service && service->config.automaticStart    ? PresentationText::tr("Automatic")
                   : service && service->config.startupDisabled ? PresentationText::tr("Disabled", "service startup type")
                                                                : PresentationText::tr("Not configured");
  result.agent = status.agentState == app::EnhancedModeAgentState::Connected    ? PresentationText::tr("Connected and authenticated")
                 : status.agentState == app::EnhancedModeAgentState::Connecting ? PresentationText::tr("Connecting…")
                                                                                : PresentationText::tr("Not connected");
  result.issues = statusIssues(status).join(u'\n');
  result.issueTone = issueTone(status);
  result.canRemove = !busy() && status.hasRemnants();
  if (m_writeRestriction != app::RuntimeWriteRestriction::None) {
    result.canApply = result.canRemove = false;
    if (m_writeRestriction == app::RuntimeWriteRestriction::ReadOnlyMediaActive) {
      result.issueHeading = PresentationText::tr("Read-only");
      result.issues = PresentationText::tr("File and registry commits are unavailable while Read-Only Media mode is active.");
    } else {
      result.issueHeading = PresentationText::tr("Automatic saving is unavailable in the current mode");
      result.issues = runtimeWriteRestrictionText(m_writeRestriction);
    }
    result.issueTone = Tone::Neutral;
  }
  return result;
}
void EnhancedModeViewModel::setWriteRestriction(const app::RuntimeWriteRestriction restriction) {
  if (m_writeRestriction == restriction) return;
  m_writeRestriction = restriction;
  ++m_revision;
  emit feedbackChanged();
}
void EnhancedModeViewModel::setAutomaticCommitSummary(const app::AutomaticCommitSummary summary) {
  if (m_automaticCommitSummary == summary) return;
  m_automaticCommitSummary = summary;
  ++m_revision;
  emit feedbackChanged();
}
void EnhancedModeViewModel::retranslate() { emit feedbackChanged(); }
void EnhancedModeViewModel::updateStatus(const app::EnhancedModeStatus& status) { publishStatus(status, {}, m_operationFeedback); }
void EnhancedModeViewModel::updateStatusUnavailable(const QString& detail) { publishStatus({}, detail, {}); }
void EnhancedModeViewModel::publishStatus(std::optional<app::EnhancedModeStatus> status, QString failure, std::optional<OperationFeedback> feedback) {
  // Every notification sees the complete presentation state. Keep signal
  // arguments owned across callbacks that may refresh or release the receiver.
  const auto revision = ++m_revision;
  m_status = status;
  m_statusFailure = failure;
  m_operationFeedback = std::move(feedback);
  const QPointer self(this);
  if (status)
    emit statusChanged(*status);
  else
    emit statusUnavailable(failure);
  if (self && m_revision == revision) emit feedbackChanged();
}

void EnhancedModeViewModel::refreshStatus() { requestStatus({}); }

void EnhancedModeViewModel::requestStatus(QString operationFailure) {
  if (m_manager->operationInProgress()) return;
  ++m_revision;
  m_pendingStatusRead = std::move(operationFailure);
  const QPointer self(this);
  try {
    m_manager->requestRefresh();
  } catch (...) {
    if (self) statusReadFailed(std::current_exception());
    return;
  }
  if (self && m_pendingStatusRead) emit feedbackChanged();
}

void EnhancedModeViewModel::statusReadFailed(const std::exception_ptr failure) {
  if (m_manager->operationInProgress()) return;
  const auto pending = std::exchange(m_pendingStatusRead, std::nullopt);
  const auto operationFailure = pending.value_or(QString{});
  QString reason;
  try {
    std::rethrow_exception(failure);
  } catch (const std::exception& error) {
    reason = QString::fromUtf8(error.what());
    if (!operationFailure.isEmpty()) reason = PresentationText::tr("The current service state could not be read:\n%1").arg(reason);
  } catch (...) {
    reason = operationFailure.isEmpty() ? PresentationText::tr("The enhanced mode status read failed because of an unknown error.")
                                        : PresentationText::tr("The current service state could not be read because of an unknown error.");
  }
  if (pending)
    updateStatusUnavailable(operationFailure.isEmpty() ? reason : operationFailure + QLatin1Char('\n') + reason);
  else
    publishStatus({}, reason, m_operationFeedback);
}

void EnhancedModeViewModel::clearOperationFeedback() {
  ++m_revision;
  m_pendingStatusRead.reset();
  m_operationFeedback.reset();
  emit feedbackChanged();
}

void EnhancedModeViewModel::applyRequestedState() {
  if (busy()) return;
  if (!m_status) {
    refreshStatus();
    return;
  }
  if (m_writeRestriction != app::RuntimeWriteRestriction::None) return;
  const auto action = m_status->availableAction();
  m_manager->requestChange(action, PresentationText::tr("UWF Manager enhanced mode helper service"));
}
void EnhancedModeViewModel::removeService() {
  if (busy() || m_writeRestriction != app::RuntimeWriteRestriction::None || !m_status || !m_status->hasRemnants()) return;
  m_manager->requestChange(app::EnhancedModeAction::Remove);
}
void EnhancedModeViewModel::finishOperation(const app::EnhancedModeAction action, const app::EnhancedModeChangeResult& result,
                                            const std::exception_ptr failure) {
  const bool removing = action == app::EnhancedModeAction::Remove;
  if (failure) {
    try {
      std::rethrow_exception(failure);
    } catch (const std::exception& error) {
      requestStatus((removing ? PresentationText::tr("The enhanced mode service could not be deleted:\n%1")
                              : PresentationText::tr("The enhanced mode configuration failed:\n%1"))
                        .arg(QString::fromUtf8(error.what())));
    } catch (...) {
      requestStatus(removing ? PresentationText::tr("The enhanced mode service could not be deleted because of an unknown error.")
                             : PresentationText::tr("The enhanced mode configuration failed because of an unknown error."));
    }
    return;
  }
  QString message;
  FeedbackTone tone = FeedbackTone::Success;
  const QString persistenceWarning = formatPersistenceIssue(result);
  if (removing) {
    if (!persistenceWarning.isEmpty()) {
      message = PresentationText::tr("The service deletion was requested, but residual cleanup reported:\n%1").arg(persistenceWarning);
      tone = FeedbackTone::Warning;
    } else if (!result.status) {
      message = PresentationText::tr("The enhanced mode service deletion was requested, but the final service state could not be verified.");
      tone = FeedbackTone::Warning;
    } else if (result.status->hasRemnants()) {
      message = PresentationText::tr("The enhanced mode service deletion was requested, but service or configuration remnants are still present.");
      tone = FeedbackTone::Warning;
    } else {
      message = PresentationText::tr("The enhanced mode service and its remaining configuration were deleted.");
      tone = FeedbackTone::Success;
    }
  } else if (persistenceWarning.isEmpty()) {
    message = PresentationText::tr("The enhanced mode configuration was applied.");
    tone = FeedbackTone::Success;
  } else {
    message = PresentationText::tr("The service configuration was applied, but UWF persistence reported:\n%1").arg(persistenceWarning);
    tone = FeedbackTone::Warning;
  }
  const auto feedback = OperationFeedback{message, tone};
  m_pendingStatusRead.reset();
  if (result.status) {
    publishStatus(*result.status, {}, feedback);
    return;
  }
  const QString readDetail = result.statusReadError.isEmpty()
                                 ? PresentationText::tr("The current service state could not be read because of an unknown error.")
                                 : PresentationText::tr("The current service state could not be read:\n%1").arg(result.statusReadError);
  publishStatus(std::nullopt, readDetail, feedback);
}
}  // namespace uwf::presentation

#include "moc_EnhancedModeViewModel.cpp"
