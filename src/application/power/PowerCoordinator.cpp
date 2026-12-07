// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/power/PowerCoordinator.h"

#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QPointer>
#include <QScopeGuard>
#include <exception>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "application/execution/BackgroundWork.h"
#include "application/localization/ApplicationText.h"
#include "application/power/contracts/PowerInteraction.h"
#include "application/staging/execution/FileStagingTask.h"
#include "foundation/logging/Log.h"

namespace uwf::app {

class PowerCoordinator::Operation final : public std::enable_shared_from_this<Operation> {
 public:
  Operation(PowerCoordinator& owner, const PowerServices& services, const PowerInteraction& interaction)
      : m_owner(&owner), m_interaction(interaction), m_repository(services.repository), m_fileStaging(services.fileStaging), m_traversal(services.traversal) {}

  std::optional<PowerActionDialogMode> confirmPowerAction(PowerAction action, PowerActionDialogMode mode);
  void reportFailure(PowerAction action, PowerActionDialogMode mode, const std::exception_ptr& failure);

 private:
  PowerActionDialogOutcome confirm(PowerActionDialogRequest request) {
    // Dialogs may keep their callbacks until deferred destruction. Their state
    // belongs to this action, and becomes inert as soon as confirmation ends.
    const auto finish = qScopeGuard([this] {
      m_closed = true;
      m_stagingTask.reset();
    });
    return m_interaction.confirm(std::move(request));
  }
  std::optional<PowerStagingPreparation> pollStagingPreparation();
  std::optional<PowerStagingPreparation> pollStagingRevalidation();
  PowerStagingProgress advanceStaging();
  QString recordStagingException(const char* logOperation, std::exception_ptr failure);
  void reportPowerFailure(PowerAction action, const QString& detail, std::string_view logDetail, PowerActionDialogMode mode);
  void reportUnknownPowerFailure(PowerAction action, PowerActionDialogMode mode);

  QPointer<PowerCoordinator> m_owner;
  PowerInteraction m_interaction;
  std::shared_ptr<UwfMaintenanceRepository> m_repository;
  std::shared_ptr<FileStagingStore> m_fileStaging;
  std::shared_ptr<const CommitTraversalSource> m_traversal;
  bool m_closed = false;
  bool m_revalidating = false;
  bool m_finalPreparationValidated = false;
  struct StagingSummary {
    enum class Outcome { Succeeded, CompletedWithFailures, Failed };
    Outcome outcome = Outcome::Succeeded;
    QString detail;
    [[nodiscard]] bool completed() const { return outcome != Outcome::Failed; }
  };
  QElapsedTimer m_loadElapsed;
  QFuture<BackgroundResult<QList<FileStagingEntry>>> m_loadFuture;
  std::optional<QList<FileStagingEntry>> m_stagedEntries;
  std::optional<StagingSummary> m_stagingResult;
  std::optional<FileStagingTask> m_stagingTask;
};

PowerCoordinator::PowerCoordinator(PowerServices services, PowerInteraction interaction, QObject* parent)
    : QObject(parent), m_services(std::move(services)), m_interaction(std::move(interaction)) {
  if (!m_services.repository || !m_services.fileStaging) throw std::invalid_argument("power coordination requires a repository and file staging store");
}

void PowerCoordinator::safeShutdown() { execute(PowerAction::Shutdown, PowerActionDialogMode::Safe); }

void PowerCoordinator::safeRestart() { execute(PowerAction::Restart, PowerActionDialogMode::Safe); }

void PowerCoordinator::directRestart() { execute(PowerAction::Restart, PowerActionDialogMode::Direct); }

PowerCoordinator::~PowerCoordinator() {
  m_stop.request_stop();
  // Drain any in-flight power dispatch before the owner stops enhanced-mode IPC
  // so failure-path skip-token revocation still reaches the service channel.
  if (m_dispatchFuture.isValid()) m_dispatchFuture.waitForFinished();
}

namespace {
class SkipTokenUnacknowledgedError final : public std::runtime_error {
 public:
  SkipTokenUnacknowledgedError() : std::runtime_error("enhanced mode preshutdown skip token was not acknowledged") {}
};

void dispatchPowerAction(const UwfMaintenanceRepository& repository, const PowerAction action, const PowerActionDialogMode mode,
                         const PreshutdownCommitControl& control, std::stop_token stop) {
  using ControlResult = PreshutdownControlResult;
  // Prepare power admission before arming the service skip token to minimize the
  // interval in which an interrupted client could suppress the service fallback.
  if (stop.stop_requested()) return;
  const auto invokePower = repository.preparePowerAction(action);
  if (stop.stop_requested()) return;

  ControlResult skipResult = ControlResult::NotApplicable;
  if (control.markHandled) {
    try {
      skipResult = control.markHandled();
    } catch (const std::exception& error) {
      UWF_LOG_W("power") << "enhanced mode preshutdown skip token failed: error=" << error.what();
      skipResult = ControlResult::Unacknowledged;
    } catch (...) {
      UWF_LOG_W("power") << "enhanced mode preshutdown skip token failed: error=non-standard-exception";
      skipResult = ControlResult::Unacknowledged;
    }
  }
  auto revokeSkipOnFailure = qScopeGuard([&]() noexcept {
    try {
      if (skipResult != ControlResult::NotApplicable && control.markRequired && control.markRequired() == ControlResult::Unacknowledged)
        UWF_LOG_W("power") << "enhanced mode preshutdown skip token revocation was not acknowledged";
    } catch (const std::exception& error) {
      UWF_LOG_E("power") << "enhanced mode preshutdown skip token revocation failed: error=" << error.what();
    } catch (...) {
      UWF_LOG_E("power") << "enhanced mode preshutdown skip token revocation failed: error=non-standard-exception";
    }
  });
  if (skipResult == ControlResult::Unacknowledged) {
    if (mode == PowerActionDialogMode::Direct) {
      UWF_LOG_W("power") << "enhanced mode preshutdown skip token was not acknowledged; aborting direct power action";
      throw SkipTokenUnacknowledgedError();
    }
    UWF_LOG_W("power") << "enhanced mode preshutdown skip token was not acknowledged; service fallback remains authoritative";
  }
  if (stop.stop_requested()) return;
  invokePower();
  revokeSkipOnFailure.dismiss();
}

}  // namespace

void PowerCoordinator::finishAction() {
  m_actionActive = false;
  emit activeChanged(false);
}

void PowerCoordinator::execute(const PowerAction action, PowerActionDialogMode mode) {
  if (m_actionActive || m_suspended) return;
  const auto operation = std::make_shared<Operation>(*this, m_services, m_interaction);
  const QPointer self(this);
  m_actionActive = true;
  auto release = qScopeGuard([self] {
    if (self) self->finishAction();
  });
  emit activeChanged(true);
  if (!self) return;
  try {
    const auto confirmed = operation->confirmPowerAction(action, mode);
    if (!self || !confirmed) return;
    mode = *confirmed;
    auto control = m_services.preshutdown ? m_services.preshutdown() : PreshutdownCommitControl{};
    if (!self) return;
    using Result = BackgroundResult<std::monostate>;
    auto* watcher = new QFutureWatcher<Result>(this);
    connect(watcher, &QFutureWatcher<Result>::finished, this, [self, operation, watcher, action, mode] {
      auto result = takeBackgroundOutcome(watcher->future());
      watcher->deleteLater();
      if (self) self->m_dispatchFuture = {};
      if (const auto* failure = std::get_if<std::exception_ptr>(&result)) operation->reportFailure(action, mode, *failure);
      if (self) self->finishAction();
    });
    m_dispatchFuture = launchBackground(
        [repository = m_services.repository, control = std::move(control), action, mode](const std::stop_token stop) {
          dispatchPowerAction(*repository, action, mode, control, stop);
          return std::monostate{};
        },
        m_stop.get_token());
    watcher->setFuture(m_dispatchFuture);
    release.dismiss();
  } catch (...) {
    operation->reportFailure(action, mode, std::current_exception());
  }
}

QString PowerCoordinator::Operation::recordStagingException(const char* const logOperation, const std::exception_ptr failure) {
  try {
    std::rethrow_exception(failure);
  } catch (const std::exception& error) {
    if (!m_stagingTask || !m_stagingTask->failed()) UWF_LOG_E("power") << logOperation << ": error=" << error.what();
    const QString detail = ApplicationText::tr("Automatic file staging stopped unexpectedly:\n%1").arg(QString::fromUtf8(error.what()));
    m_stagingResult = StagingSummary{StagingSummary::Outcome::Failed, detail};
    return detail;
  } catch (...) {
    if (!m_stagingTask || !m_stagingTask->failed()) UWF_LOG_E("power") << logOperation << ": error=non-standard-exception";
    const QString detail = ApplicationText::tr("Automatic file staging stopped because of an unknown error.");
    m_stagingResult = StagingSummary{StagingSummary::Outcome::Failed, detail};
    return detail;
  }
}

PowerStagingProgress PowerCoordinator::Operation::advanceStaging() {
  if (m_closed || !m_owner) return {PowerStagingState::Failed, 0, 0, {}, {}};
  if (m_stagingResult && !m_stagingResult->completed()) return {PowerStagingState::Failed, 0, 0, {}, m_stagingResult->detail};
  try {
    if (!m_stagingTask || !m_stagingTask->preparationFinished()) throw std::logic_error("file staging task is unavailable");
    FileStagingTaskProgress progress;
    if (!m_stagingTask->finished()) progress = m_stagingTask->advance();
    if (!m_stagingTask->finished()) {
      return {PowerStagingState::InProgress,          progress.processedFiles, progress.totalFiles, progress.currentPath, {}, {},
              m_stagingTask->automaticCommitSummary()};
    }

    const auto& result = m_stagingTask->result();
    const QString failureDetail = result.succeeded() ? QString{} : m_interaction.describeStagingResult(result);
    m_stagingResult = StagingSummary{result.succeeded() ? StagingSummary::Outcome::Succeeded : StagingSummary::Outcome::CompletedWithFailures, failureDetail};
    UWF_LOG_I("power") << "automatic file staging completed: discovered=" << result.discoveredFiles << " committed=" << result.committedFiles
                       << " skippedFiles=" << result.skippedFiles << " skippedEntries=" << result.skippedEntries << " pausedFiles=" << result.pausedFiles
                       << " pausedEntries=" << result.pausedEntries << " failures=" << result.failures.size();
    if (result.succeeded()) {
      return {PowerStagingState::Completed, progress.processedFiles, progress.totalFiles, progress.currentPath, {}, {}, result.automaticCommit};
    }

    return {PowerStagingState::Failed, progress.processedFiles, progress.totalFiles, progress.currentPath, failureDetail, result};
  } catch (...) {
    return {PowerStagingState::Failed, 0, 0, {}, recordStagingException("automatic file staging failed", std::current_exception())};
  }
}

std::optional<PowerStagingPreparation> PowerCoordinator::Operation::pollStagingPreparation() {
  if (m_closed || !m_owner) return PowerStagingNotRequired{};
  if (m_stagingResult && !m_stagingResult->completed()) return PowerStagingFailure{m_stagingResult->detail};
  try {
    if (!m_stagedEntries) {
      if (!m_loadFuture.isValid()) {
        m_loadElapsed.start();
        UWF_LOG_I("power") << "reading file staging list for safe power action";
        m_loadFuture = launchBackground([store = m_fileStaging](std::stop_token) { return store->load(); }, m_owner->m_stop.get_token());
      }
      if (!m_loadFuture.isFinished()) return std::nullopt;
      try {
        m_stagedEntries = takeBackgroundResult(m_loadFuture);
        UWF_LOG_I("power") << "file staging list read: entries=" << m_stagedEntries->size() << " elapsedMs=" << m_loadElapsed.elapsed();
      } catch (const std::exception& error) {
        UWF_LOG_E("power") << "file staging list read failed: error=" << error.what();
        const QString detail = ApplicationText::tr("The file staging list could not be read:\n%1").arg(QString::fromUtf8(error.what()));
        m_stagingResult = StagingSummary{StagingSummary::Outcome::Failed, detail};
        return PowerStagingFailure{detail};
      } catch (...) {
        UWF_LOG_E("power") << "file staging list read failed: error=non-standard-exception";
        const QString detail = ApplicationText::tr("The file staging list could not be read because of an unknown error.");
        m_stagingResult = StagingSummary{StagingSummary::Outcome::Failed, detail};
        return PowerStagingFailure{detail};
      }
      if (!m_owner) return PowerStagingNotRequired{};
      if (m_stagedEntries->isEmpty()) {
        m_stagingResult = StagingSummary{};
        return PowerStagingNotRequired{};
      }
      m_stagingTask.emplace(m_repository, *m_stagedEntries, m_traversal);
    }

    if (!m_stagingTask) throw std::logic_error("file staging task was not created for a non-empty staging list");
    if (!m_stagingTask->pollPreparation()) return std::nullopt;
    const std::size_t filesToCommit = m_stagingTask->totalFiles();
    UWF_LOG_I("power") << "automatic file staging prepared: files=" << filesToCommit;
    if (m_stagingTask->finished()) {
      const auto status = advanceStaging();
      if (status.state == PowerStagingState::Failed) return PowerStagingFailure{status.failureDetails, status.failureResult};
      return PowerStagingNotRequired{m_stagingTask->automaticCommitSummary(), m_stagingTask->proposal()};
    }
    return PowerStagingCommit{filesToCommit, [operation = shared_from_this()] { return operation->advanceStaging(); }, m_stagingTask->automaticCommitSummary(),
                              m_stagingTask->proposal()};
  } catch (...) {
    return PowerStagingFailure{recordStagingException("automatic file staging preparation failed", std::current_exception())};
  }
}
std::optional<PowerStagingPreparation> PowerCoordinator::Operation::pollStagingRevalidation() {
  if (m_closed || !m_owner) return PowerStagingNotRequired{};
  try {
    if (!m_revalidating) {
      m_finalPreparationValidated = false;
      if (!m_stagingTask) {
        m_finalPreparationValidated = true;
        return PowerStagingNotRequired{};
      }
      m_stagingTask->revalidatePreparation();
      m_stagingResult.reset();
      m_revalidating = true;
    }
    auto prepared = pollStagingPreparation();
    if (prepared) {
      m_revalidating = false;
      m_finalPreparationValidated = !std::holds_alternative<PowerStagingFailure>(*prepared);
    }
    return prepared;
  } catch (...) {
    m_revalidating = false;
    m_finalPreparationValidated = false;
    return PowerStagingFailure{recordStagingException("automatic file staging revalidation failed", std::current_exception())};
  }
}

std::optional<PowerActionDialogMode> PowerCoordinator::Operation::confirmPowerAction(const PowerAction action, const PowerActionDialogMode mode) {
  if (mode == PowerActionDialogMode::Direct) {
    const auto outcome = confirm({action, {}, mode});
    if (!m_owner || outcome == PowerActionDialogOutcome::Canceled) return std::nullopt;
    if (outcome != PowerActionDialogOutcome::DirectConfirmed) throw std::logic_error("direct restart dialog returned an invalid outcome");
    return mode;
  }
  PowerActionDialogRequest dialogRequest{action, [operation = shared_from_this()] { return operation->pollStagingPreparation(); }};
  dialogRequest.pollStagingRevalidation = [operation = shared_from_this()] { return operation->pollStagingRevalidation(); };

  const auto dialogOutcome = confirm(std::move(dialogRequest));
  if (!m_owner) return std::nullopt;
  bool continuationApproved = false;
  switch (dialogOutcome) {
    case PowerActionDialogOutcome::Canceled:
      return std::nullopt;
    case PowerActionDialogOutcome::CanceledAfterStagingFailure:
      UWF_LOG_I("power") << "safe power action canceled after file staging failure";
      return std::nullopt;
    case PowerActionDialogOutcome::DirectConfirmed:
      return PowerActionDialogMode::Direct;
    case PowerActionDialogOutcome::ContinuedAfterStagingFailure:
      UWF_LOG_W("power") << "safe power action continuing after user accepted file staging failures";
      if (!m_stagingResult) throw std::logic_error("safe power action has no file staging failure to approve");
      if (m_stagingResult->outcome != StagingSummary::Outcome::CompletedWithFailures)
        throw std::logic_error("cannot approve a file staging failure without a recorded failed target");
      continuationApproved = true;
      break;
    case PowerActionDialogOutcome::Confirmed:
      break;
  }

  if (!m_stagingResult) throw std::logic_error("safe power action has no final file staging result");
  if (!m_finalPreparationValidated && m_stagedEntries && !m_stagedEntries->isEmpty() && !continuationApproved)
    throw std::logic_error("safe power action requires a final staging revalidation");
  if (m_stagingResult->outcome != StagingSummary::Outcome::Succeeded && !continuationApproved) {
    throw std::logic_error("safe power action cannot continue without a completed staging result or explicit user approval");
  }
  return PowerActionDialogMode::Safe;
}

void PowerCoordinator::Operation::reportFailure(const PowerAction action, const PowerActionDialogMode mode, const std::exception_ptr& failure) {
  try {
    std::rethrow_exception(failure);
  } catch (const SkipTokenUnacknowledgedError& error) {
    reportPowerFailure(
        action,
        ApplicationText::tr(
            "Could not confirm with the enhanced mode service that automatic file commits will be skipped. The direct power action was canceled."),
        error.what(), mode);
  } catch (const std::exception& error) {
    reportPowerFailure(action, QString::fromUtf8(error.what()), error.what(), mode);
  } catch (...) {
    reportUnknownPowerFailure(action, mode);
  }
}

void PowerCoordinator::Operation::reportPowerFailure(const PowerAction action, const QString& detail, const std::string_view logDetail,
                                                     const PowerActionDialogMode mode) {
  const bool shutdown = action == PowerAction::Shutdown;
  const bool direct = mode == PowerActionDialogMode::Direct;
  UWF_LOG_E("power") << (direct ? (shutdown ? "direct shutdown failed: error=" : "direct restart failed: error=")
                                : (shutdown ? "safe shutdown failed: error=" : "safe restart failed: error="))
                     << logDetail;
  const QString title = direct ? (shutdown ? ApplicationText::tr("Direct shutdown failed") : ApplicationText::tr("Direct restart failed"))
                               : (shutdown ? ApplicationText::tr("Safe shutdown failed") : ApplicationText::tr("Safe restart failed"));
  const QString message = shutdown ? ApplicationText::tr("Shutdown failed: %1").arg(detail) : ApplicationText::tr("Restart failed: %1").arg(detail);
  if (m_owner) m_interaction.warning(title, message);
}

void PowerCoordinator::Operation::reportUnknownPowerFailure(const PowerAction action, const PowerActionDialogMode mode) {
  const bool shutdown = action == PowerAction::Shutdown;
  const bool direct = mode == PowerActionDialogMode::Direct;
  UWF_LOG_E("power") << (direct ? (shutdown ? "direct shutdown failed: error=non-standard-exception" : "direct restart failed: error=non-standard-exception")
                                : (shutdown ? "safe shutdown failed: error=non-standard-exception" : "safe restart failed: error=non-standard-exception"));
  if (m_owner)
    m_interaction.warning(direct ? (shutdown ? ApplicationText::tr("Direct shutdown failed") : ApplicationText::tr("Direct restart failed"))
                                 : (shutdown ? ApplicationText::tr("Safe shutdown failed") : ApplicationText::tr("Safe restart failed")),
                          ApplicationText::tr("The operation failed with an unknown error."));
}

}  // namespace uwf::app

#include "moc_PowerCoordinator.cpp"
