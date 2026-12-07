// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/viewmodels/power/PowerDialogViewModel.h"

#include <QLocale>
#include <QPointer>
#include <algorithm>
#include <chrono>
#include <exception>
#include <limits>
#include <stdexcept>
#include <utility>

#include "presentation/viewmodels/common/AutomaticCommitText.h"
#include "presentation/viewmodels/common/PresentationText.h"
#include "presentation/viewmodels/common/PresentationTiming.h"

namespace uwf::presentation {
using namespace app;
namespace {
int progressValue(const std::size_t value) { return static_cast<int>(std::min(value, static_cast<std::size_t>(std::numeric_limits<int>::max()))); }
QString countText(const std::size_t value) { return QLocale().toString(static_cast<qulonglong>(value)); }
}  // namespace
PowerDialogViewModel::PowerDialogViewModel(PowerActionDialogRequest request, const std::chrono::milliseconds minimumPreparationDuration)
    : m_request(std::move(request)), m_lifecycle(static_cast<bool>(m_request.pollStagingPreparation)) {
  m_preparation.required = static_cast<bool>(m_request.pollStagingPreparation);
  m_preparation.minimumDuration = minimumPreparationDuration;
  if (m_request.mode == PowerActionDialogMode::Direct && m_request.pollStagingPreparation) {
    throw std::invalid_argument("direct power dialog cannot prepare file staging");
  }
  m_preparation.timer.setSingleShot(true);
  m_preparation.timer.setTimerType(Qt::PreciseTimer);
  m_execution.stepTimer.setSingleShot(true);
  connect(&m_preparation.timer, &QTimer::timeout, this, &PowerDialogViewModel::pollPreparation);
  connect(&m_execution.stepTimer, &QTimer::timeout, this, &PowerDialogViewModel::advanceStaging);
}
void PowerDialogViewModel::start() {
  if (m_preparation.required) {
    m_preparation.timer.start(timing::kProgressUpdateInterval);
  }
}
AutomaticCommitPresentation PowerDialogViewModel::automaticCommitPresentation() const {
  auto view = uwf::presentation::automaticCommitPresentation(m_plan.automaticCommit, m_plan.filesToCommit);
  if (!view.unavailable && !view.paused && !view.alreadyPersistent)
    view.description = m_request.action == PowerAction::Shutdown
                           ? PresentationText::tr("Only staged files are committed automatically. Other uncommitted changes may be lost after shutdown.")
                           : PresentationText::tr("Only staged files are committed automatically. Other uncommitted changes may be lost after restart.");
  return view;
}
PowerDialogViewModel::PresentationState PowerDialogViewModel::presentationState() const {
  const bool shutdown = m_request.action == PowerAction::Shutdown;
  const auto safeText = shutdown ? PresentationText::tr("Safe shutdown") : PresentationText::tr("Safe restart");
  const auto baseIcon = shutdown ? QStringLiteral(":/icons/shutdown.svg") : QStringLiteral(":/icons/restart.svg");
  const auto defaultDescription =
      shutdown ? PresentationText::tr("Commit staged files to disk, then shut down.") : PresentationText::tr("Commit staged files to disk, then restart.");
  const auto defaultNote = shutdown
                               ? PresentationText::tr("Only staged files are committed automatically. Other uncommitted changes may be lost after shutdown.")
                               : PresentationText::tr("Only staged files are committed automatically. Other uncommitted changes may be lost after restart.");

  PresentationState view;
  view.windowTitle = safeText;
  view.description = defaultDescription;
  view.headerIcon = baseIcon;
  view.summaryIcon = QStringLiteral(":/icons/file_staging.svg");
  view.summaryTitle = PresentationText::tr("File staging");
  view.unitsText = PresentationText::tr("staged files");
  view.noteText = defaultNote;
  view.noteIcon = QStringLiteral(":/icons/status_warning.svg");
  view.actionText = safeText;
  view.actionIcon = baseIcon;
  view.cancelText = PresentationText::tr("Cancel");

  const auto applyPreparedSummary = [&](const AutomaticCommitPresentation& automaticCommit) {
    const bool hasFiles = hasStaging() && m_plan.filesToCommit > 0;
    view.noteText = automaticCommit.description;
    if (automaticCommit.unavailable)
      view.description = automaticCommit.description;
    else if (automaticCommit.paused && !hasFiles)
      view.description = shutdown ? PresentationText::tr("Automatic staged-file commits are paused for this shutdown.")
                                  : PresentationText::tr("Automatic staged-file commits are paused for this restart.");
    else
      view.description = defaultDescription;
    view.summaryTitle = hasFiles ? PresentationText::tr("Files to commit") : PresentationText::tr("File staging");
    view.summaryIcon = automaticCommit.unavailable          ? QStringLiteral(":/icons/status_warning.svg")
                       : automaticCommit.paused || hasFiles ? QStringLiteral(":/icons/file_staging.svg")
                                                            : QStringLiteral(":/icons/status_success.svg");
    view.totalText = hasFiles                      ? countText(m_plan.filesToCommit)
                     : automaticCommit.unavailable ? automaticCommit.status
                     : automaticCommit.paused      ? PresentationText::tr("Automatic commits paused")
                                                   : PresentationText::tr("No files to commit");
    view.totalEmphasis = hasFiles ? TotalEmphasis::Hero : TotalEmphasis::Standard;
    view.unitsVisible = hasFiles;
    view.detailVisible = true;
    view.detailText = hasFiles   ? PresentationText::tr("Committing many staged files may take longer.")
                      : shutdown ? PresentationText::tr("UWF safe shutdown will run directly.")
                                 : PresentationText::tr("UWF safe restart will run directly.");
    view.actionEnabled = !automaticCommit.unavailable;
  };

  const auto current = m_lifecycle.state();
  if (current == PowerDialogState::State::Preparing) {
    if (m_preparation.revalidating) {
      applyPreparedSummary(automaticCommitPresentation());
      view.totalText = PresentationText::tr("Reading state…");
      view.detailVisible = false;
    } else {
      view.totalText = PresentationText::tr("Counting staged files…");
      view.detailVisible = true;
      view.detailText = PresentationText::tr("Scanning staged paths");
    }
    view.spinnerVisible = true;
    view.totalMuted = true;
    view.totalEmphasis = TotalEmphasis::Compact;
    view.unitsVisible = false;
    view.actionEnabled = false;
    return view;
  }

  if (current == PowerDialogState::State::FailureDecision) {
    const bool canContinue = m_execution.failureCanContinue;
    view.failureLayout = true;
    view.leadingVisible = false;
    view.footerIcon = QStringLiteral(":/icons/status_warning.svg");
    view.footerText = PresentationText::tr("Confirm before continuing");
    view.footerInfoVisible = canContinue;
    view.windowTitle = canContinue ? PresentationText::tr("Some files could not be committed") : PresentationText::tr("Automatic file commits incomplete");
    view.description = canContinue ? (shutdown ? PresentationText::tr("Review the failure details before continuing shutdown.")
                                               : PresentationText::tr("Review the failure details before restarting."))
                                   : PresentationText::tr("File staging stopped. Resolve the error before trying again.");
    view.summaryTitle = PresentationText::tr("File commits incomplete");
    view.headerIcon = QStringLiteral(":/icons/status_warning.svg");
    view.summaryIcon = QStringLiteral(":/icons/status_warning.svg");
    view.totalsVisible = false;
    view.totalText = PresentationText::tr("Automatic file commits incomplete");
    view.totalEmphasis = TotalEmphasis::Standard;
    view.failureDisclosureVisible = true;
    view.noteText = shutdown ? PresentationText::tr("If you continue shutdown, uncommitted file changes may be lost.")
                             : PresentationText::tr("If you continue restart, uncommitted file changes may be lost.");
    view.failureNoticeText = view.noteText;
    view.failureNoticeVisible = canContinue;
    view.noteVisible = false;
    view.actionText = shutdown ? PresentationText::tr("Shut down anyway") : PresentationText::tr("Restart anyway");
    view.actionIcon = m_execution.started ? QString{} : baseIcon;
    view.actionDestructive = true;
    view.actionEnabled = canContinue;
    view.actionVisible = canContinue;
    view.directEnabled = false;
    view.directVisible = false;
    view.rejectionEnabled = true;
    view.cancelText = canContinue ? PresentationText::tr("Cancel") : PresentationText::tr("Close");
    return view;
  }

  if (current == PowerDialogState::State::Staging || (current == PowerDialogState::State::Confirmed && m_execution.started)) {
    const auto automaticCommit = automaticCommitPresentation();
    const bool hasFiles = hasStaging() && m_plan.filesToCommit > 0;
    view.summaryIcon = automaticCommit.unavailable          ? QStringLiteral(":/icons/status_warning.svg")
                       : automaticCommit.paused || hasFiles ? QStringLiteral(":/icons/file_staging.svg")
                                                            : QStringLiteral(":/icons/status_success.svg");
    view.leadingVisible = false;
    view.footerIcon = QStringLiteral(":/icons/lock.svg");
    view.footerText = PresentationText::tr("Committing");
    view.footerInfoVisible = true;
    view.windowTitle = PresentationText::tr("Committing staged files");
    view.description = shutdown ? PresentationText::tr("Shutdown will continue after committing. Keep the application open.")
                                : PresentationText::tr("Restart will continue after committing. Keep the application open.");
    view.summaryTitle = PresentationText::tr("Committing to disk");
    const std::size_t totalFiles = m_execution.hasProgress ? m_execution.lastProgress.totalFiles : m_plan.filesToCommit;
    const std::size_t processedFiles = m_execution.hasProgress ? m_execution.lastProgress.processedFiles : 0;
    view.totalText = m_execution.hasProgress ? countText(processedFiles) : QStringLiteral("0");
    view.totalEmphasis = TotalEmphasis::Hero;
    view.unitsText = PresentationText::tr("/ %Ln file(s)", nullptr, progressValue(totalFiles));
    view.unitsVisible = true;
    view.progressMaximum = std::max(1, progressValue(totalFiles));
    view.progressValue = progressValue(processedFiles);
    view.progressVisible = true;
    view.percentageVisible = true;
    if (m_execution.hasProgress) {
      view.percentageText =
          QString::number(totalFiles ? std::clamp(static_cast<int>(100.0 * static_cast<double>(processedFiles) / static_cast<double>(totalFiles)), 0, 100)
                                     : 0) +
          u'%';
    }
    view.currentPath = m_execution.lastCurrentPath;
    view.currentPathVisible = !m_execution.lastCurrentPath.isEmpty();
    view.actionText = PresentationText::tr("Committing…");
    view.actionIcon = {};
    view.actionEnabled = false;
    view.directEnabled = false;
    view.directVisible = false;
    view.rejectionEnabled = false;
    view.noteText = PresentationText::tr("File commits have started and cannot be canceled.");
    view.noteIcon = QStringLiteral(":/icons/lock.svg");
    return view;
  }

  applyPreparedSummary(automaticCommitPresentation());
  return view;
}
void PowerDialogViewModel::showFailure(const PowerStagingProgress& status) {
  m_preparation.timer.stop();
  m_execution.stepTimer.stop();
  m_execution.failureCanContinue = status.failureResult && !status.failureResult->succeeded();
  m_lifecycle.post(PowerDialogState::Event::FailureObserved);
  recordProgress(status);
  emit failureObserved(status);
}
void PowerDialogViewModel::recordProgress(const PowerStagingProgress& status) {
  m_execution.hasProgress = true;
  m_execution.lastProgress = status;
  if (!status.currentPath.isEmpty()) m_execution.lastCurrentPath = status.currentPath;
  const int maximum = std::max(1, progressValue(status.totalFiles));
  m_execution.displayedProgress = std::min(progressValue(status.processedFiles), maximum);
}
void PowerDialogViewModel::advanceStaging() {
  if (m_lifecycle.state() != PowerDialogState::State::Staging) return;
  const auto advance = m_plan.advance;
  const auto processed = static_cast<std::size_t>(std::max(0, m_execution.displayedProgress));
  const auto total = m_plan.filesToCommit;
  const QPointer<PowerDialogViewModel> self(this);
  PowerStagingProgress status;
  try {
    status = advance();
  } catch (const std::exception& error) {
    status = {PowerStagingState::Failed,
              processed,
              total,
              {},
              PresentationText::tr("Automatic file staging stopped unexpectedly:\n%1").arg(QString::fromUtf8(error.what()))};
  } catch (...) {
    status = {PowerStagingState::Failed, processed, total, {}, PresentationText::tr("Automatic file staging stopped because of an unknown error.")};
  }

  if (!self || m_lifecycle.state() != PowerDialogState::State::Staging) return;
  recordProgress(status);
  emit progressChanged(status);
  if (!self || m_lifecycle.terminal()) return;
  switch (status.state) {
    case PowerStagingState::InProgress:
      m_execution.stepTimer.start(timing::kProgressUpdateInterval);
      break;
    case PowerStagingState::Completed:
      m_lifecycle.post(PowerDialogState::Event::StagingCompleted);
      emit accepted();
      break;
    case PowerStagingState::Failed:
      showFailure(status);
      break;
  }
}
void PowerDialogViewModel::pollPreparation() {
  if (m_preparation.directConfirmationOpen || m_preparation.polling || m_lifecycle.state() != PowerDialogState::State::Preparing) return;
  if (!m_preparation.completed) {
    const auto poll = m_request.pollStagingPreparation;
    const QPointer<PowerDialogViewModel> self(this);
    m_preparation.polling = true;
    std::optional<PowerStagingPreparation> prepared;
    try {
      prepared = poll();
    } catch (const std::exception& error) {
      prepared = PowerStagingFailure{PresentationText::tr("Automatic file staging stopped unexpectedly:\n%1").arg(QString::fromUtf8(error.what()))};
    } catch (...) {
      prepared = PowerStagingFailure{PresentationText::tr("Automatic file staging stopped because of an unknown error.")};
    }
    if (!self) return;
    m_preparation.polling = false;
    if (m_lifecycle.state() != PowerDialogState::State::Preparing) return;
    m_preparation.completed = std::move(prepared);
    if (m_preparation.directConfirmationOpen) return;
  }

  // The minimum display interval starts after the first synchronous poll returns.
  if (!m_preparation.elapsed.isValid()) m_preparation.elapsed.start();

  if (!m_preparation.completed) {
    m_preparation.timer.start(timing::kProgressUpdateInterval);
    return;
  }

  // Keep the calculating state visible for the shared minimum duration.
  // Only result publication is delayed; polling and the event loop remain responsive.
  const auto elapsed = std::chrono::milliseconds{m_preparation.elapsed.elapsed()};
  const auto remaining = m_preparation.minimumDuration - elapsed;
  if (remaining > std::chrono::milliseconds::zero()) {
    m_preparation.timer.start(remaining);
    return;
  }

  m_request.pollStagingPreparation = {};
  PowerStagingPreparation prepared = std::move(*m_preparation.completed);
  m_preparation.completed.reset();
  if (const auto* failure = std::get_if<PowerStagingFailure>(&prepared)) {
    showFailure({PowerStagingState::Failed, 0, 0, {}, failure->details, failure->result});
    return;
  }

  m_plan = {};
  if (auto* commit = std::get_if<PowerStagingCommit>(&prepared)) {
    m_plan.filesToCommit = commit->filesToCommit;
    m_plan.advance = std::move(commit->advanceStaging);
    m_plan.automaticCommit = commit->automaticCommit;
    m_plan.proposal = commit->proposal;
  } else if (const auto* skipped = std::get_if<PowerStagingNotRequired>(&prepared)) {
    m_plan.automaticCommit = skipped->automaticCommit;
    m_plan.proposal = skipped->proposal;
  }

  const bool confirmedSameProposal = m_preparation.revalidating && m_reviewed == currentReviewedPlan();
  m_preparation.revalidating = false;
  m_lifecycle.post(PowerDialogState::Event::PreparationReady);
  const QPointer<PowerDialogViewModel> self(this);
  emit preparationReady();
  if (self && confirmedSameProposal && !m_preparation.directConfirmationOpen && m_lifecycle.state() == PowerDialogState::State::Confirmation) {
    m_preparation.finalChecked = true;
    confirm();
  }
}
void PowerDialogViewModel::confirm() {
  switch (m_lifecycle.state()) {
    case PowerDialogState::State::FailureDecision:
      if (!m_execution.failureCanContinue) return;
      m_lifecycle.post(PowerDialogState::Event::Confirm);
      emit accepted();
      return;
    case PowerDialogState::State::Confirmation:
      if (m_request.mode == PowerActionDialogMode::Direct) {
        confirmDirect();
        return;
      }
      if (m_plan.automaticCommit.unavailable()) return;
      if (m_request.pollStagingRevalidation && !m_preparation.finalChecked) {
        m_reviewed = currentReviewedPlan();
        m_preparation.revalidating = true;
        m_preparation.completed.reset();
        m_preparation.elapsed.invalidate();
        m_request.pollStagingPreparation = m_request.pollStagingRevalidation;
        m_lifecycle.post(PowerDialogState::Event::Revalidate);
        m_preparation.timer.start(0);
        emit preparationBegan();
        return;
      }
      if (!m_plan.advance) {
        m_lifecycle.post(PowerDialogState::Event::Confirm);
        emit accepted();
        return;
      }
      break;
    case PowerDialogState::State::Preparing:
    case PowerDialogState::State::Staging:
    case PowerDialogState::State::Confirmed:
    case PowerDialogState::State::DirectConfirmed:
    case PowerDialogState::State::Canceled:
    case PowerDialogState::State::Count:
      return;
  }

  m_lifecycle.post(PowerDialogState::Event::BeginStaging);
  m_execution.resetForRun();
  m_execution.stepTimer.start(0);
  emit stagingBegan();
}
void PowerDialogViewModel::confirmDirect() {
  if (m_lifecycle.state() != PowerDialogState::State::Preparing && m_lifecycle.state() != PowerDialogState::State::Confirmation) return;
  m_preparation.timer.stop();
  m_execution.stepTimer.stop();
  m_lifecycle.post(PowerDialogState::Event::ConfirmDirect);
  emit accepted();
}
void PowerDialogViewModel::beginDirectConfirmation() {
  m_preparation.directConfirmationOpen = true;
  m_preparation.timer.stop();
}
void PowerDialogViewModel::cancelDirectConfirmation() {
  if (!m_preparation.directConfirmationOpen) return;
  m_preparation.directConfirmationOpen = false;
  if (m_lifecycle.state() == PowerDialogState::State::Preparing) m_preparation.timer.start(timing::kProgressUpdateInterval);
}
PowerActionDialogOutcome PowerDialogViewModel::finish(const bool accepted) {
  if (!m_lifecycle.terminal()) {
    const auto current = m_lifecycle.state();
    const bool confirmationAllowed =
        current == PowerDialogState::State::Confirmation && (m_request.mode == PowerActionDialogMode::Direct || !m_plan.automaticCommit.unavailable());
    const bool mayAccept = accepted && (confirmationAllowed || (current == PowerDialogState::State::FailureDecision && m_execution.failureCanContinue));
    const auto acceptEvent = m_request.mode == PowerActionDialogMode::Direct && current == PowerDialogState::State::Confirmation
                                 ? PowerDialogState::Event::ConfirmDirect
                                 : PowerDialogState::Event::Confirm;
    m_lifecycle.post(mayAccept ? acceptEvent : PowerDialogState::Event::Cancel);
  }
  const auto outcome = m_lifecycle.outcome();
  m_preparation.timer.stop();
  m_execution.stepTimer.stop();
  return outcome;
}
}  // namespace uwf::presentation

#include "moc_PowerDialogViewModel.cpp"
