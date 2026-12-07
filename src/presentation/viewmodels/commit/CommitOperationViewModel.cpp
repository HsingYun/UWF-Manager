// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/viewmodels/commit/CommitOperationViewModel.h"

#include <QPointer>
#include <algorithm>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <utility>

#include "application/commit/CommitPlanner.h"
#include "application/commit/CommitWorkflow.h"
#include "presentation/viewmodels/common/PresentationText.h"
#include "presentation/viewmodels/common/PresentationTiming.h"
#include "presentation/viewmodels/common/TextFileExport.h"

namespace uwf::presentation {
struct CommitOperationViewModel::LiveProgress {
  std::mutex mutex;
  app::CommitTraversalProgress progress;
  int processed = 0;
};
namespace {
struct PreparationOutcome {
  app::CommitPlan plan;
  QList<app::CommitNode> targets;
  qsizetype retainedContainers = 0;
  app::CommitTraversalProgress progress;
  QString error;
  std::exception_ptr failure;
};
int clampedCount(const qsizetype count) { return static_cast<int>(std::min<qsizetype>(count, std::numeric_limits<int>::max())); }
struct ExecutionOutcome {
  QList<CommitReportRow> rows;
  CommitCounts counts;
  int untouched = 0;
  QString error;
};
PreparationOutcome preparationFailure(const app::CommitRequest& request, app::CommitPlan previous, QString error) {
  PreparationOutcome result;
  result.plan = std::move(previous);
  result.plan.request = request;
  result.plan.canceled = false;
  result.error = std::move(error);
  auto found = std::ranges::find_if(result.plan.records, [&](const auto& record) {
    if (record.node.identity() == request.target.identity()) return true;
    const bool file = request.target.kind == app::CommitTargetKind::File || request.target.kind == app::CommitTargetKind::Folder;
    if (!file || (record.node.fileTarget && request.target.fileTarget)) return false;
    auto observed = record.node;
    auto selected = request.target;
    observed.fileTarget.reset();
    selected.fileTarget.reset();
    return observed.identity() == selected.identity();
  });
  if (found == result.plan.records.end()) {
    result.plan.records.append({request.target, app::TraversalStatus::Failed, result.error, {result.error}, 1});
  } else {
    // A backend may have bound the previous record before a later preflight
    // failure. Keep that volume identity when the request is still display-only.
    if (!found->node.fileTarget && request.target.fileTarget) found->node.fileTarget = request.target.fileTarget;
    if (!result.plan.request.target.fileTarget && found->node.fileTarget) result.plan.request.target.fileTarget = found->node.fileTarget;
    result.plan.request.target.kind = found->node.kind;
    found->status = app::TraversalStatus::Failed;
    found->error = result.error;
    found->errorHistory.append(result.error);
    ++found->attempts;
  }
  result.progress = result.plan.progress();
  result.progress.path = result.error;
  return result;
}
struct RecordLabels {
  QString header;
  QString succeeded;
  QString failed;
  QString skipped;
  app::CommitSkipTemplates skip;
  app::CommitMessageTemplates messages;
  QString defaultValueName;
};
RecordLabels captureRecordLabels() {
  return {
      QStringList{PresentationText::tr("Path"), PresentationText::tr("Result"), PresentationText::tr("Error"), PresentationText::tr("Attempts")}.join(u'\t'),
      PresentationText::tr("Succeeded"),
      PresentationText::tr("Failed"),
      PresentationText::tr("Skipped"),
      app::captureCommitSkipTemplates(),
      app::captureCommitMessageTemplates(),
      PresentationText::tr("(Default)")};
}
QString recordsText(const app::CommitPlan& plan, const RecordLabels& labels) {
  QStringList lines{labels.header};
  for (const auto& record : plan.records) {
    auto escaped = [](QString value) {
      return value.replace(u'\t', QStringLiteral("\\t")).replace(u'\r', QStringLiteral("\\r")).replace(u'\n', QStringLiteral("\\n"));
    };
    const auto& status = record.status == app::TraversalStatus::Succeeded ? labels.succeeded
                         : record.status == app::TraversalStatus::Failed  ? labels.failed
                                                                          : labels.skipped;
    QStringList notes = record.errorHistory;
    if (record.status == app::TraversalStatus::Skipped && record.node.skip) {
      if (!record.error.isEmpty()) notes.removeAll(record.error);
      const QString reason = app::formatCommitSkip(record.node, labels.skip);
      if (!reason.isEmpty() && !notes.contains(reason)) notes.append(reason);
    } else if (record.status == app::TraversalStatus::Failed && record.message.kind != app::CommitMessageKind::None) {
      const QString localized = app::formatCommitMessage(record.message, labels.messages);
      if (!localized.isEmpty()) {
        if (!record.error.isEmpty()) notes.removeAll(record.error);
        if (!notes.contains(localized)) notes.append(localized);
      }
    }
    lines.append(QStringList{escaped(commitNodeDisplay(record.node, labels.defaultValueName)), status, escaped(notes.join(QStringLiteral("; "))),
                             QString::number(record.attempts)}
                     .join(u'\t'));
  }
  return lines.join(QStringLiteral("\r\n"));
}
}  // namespace
CommitOperationViewModel::CommitOperationViewModel(app::CommitRequest request, std::shared_ptr<app::CommitBackend> backend, QObject* parent)
    : QObject(parent), m_request(std::move(request)), m_backend(std::move(backend)) {
  if (!m_backend) throw std::invalid_argument("commit presentation requires an owned backend");
  m_pulse.setInterval(timing::kProgressUpdateInterval);
  connect(&m_pulse, &QTimer::timeout, this, [this] {
    {
      std::lock_guard lock(m_live->mutex);
      if (m_progress == m_live->progress && m_processed == m_live->processed) return;
      m_progress = m_live->progress;
      m_processed = m_live->processed;
    }
    if (m_phase == Phase::Preparing && m_progress.kind) m_request.target.kind = *m_progress.kind;
    emit stateChanged();
  });
}
CommitOperationViewModel::~CommitOperationViewModel() = default;
void CommitOperationViewModel::start() {
  if (m_phase == Phase::Idle) prepare(app::CommitPreparationIntent::TraverseScope);
}
void CommitOperationViewModel::retry() {
  if (m_executionStarted || (m_phase != Phase::Partial && m_phase != Phase::Empty && m_phase != Phase::Failed)) return;
  prepare(m_phase == Phase::Empty ? app::CommitPreparationIntent::TraverseScope : app::CommitPreparationIntent::RetryFailed);
}
void CommitOperationViewModel::prepare(const app::CommitPreparationIntent intent) {
  m_task.cancel();
  m_request.preparationIntent = intent;
  m_phase = Phase::Preparing;
  m_error.clear();
  m_partialAccepted = false;
  m_live = std::make_shared<LiveProgress>();
  m_live->progress = m_progress;
  const auto ticket = m_loading.begin();
  QPointer<CommitOperationViewModel> self(this);
  auto defaultValueName = PresentationText::tr("(Default)");
  m_task.start(
      [backend = m_backend, request = m_request, previous = m_plan, live = m_live,
       defaultValueName = std::move(defaultValueName)](std::stop_token token) mutable {
        PreparationOutcome result;
        result.plan = previous;
        try {
          result.plan = backend->prepare(request, std::move(previous), token, [live](const app::CommitTraversalProgress& progress) {
            std::lock_guard lock(live->mutex);
            live->progress = progress;
          });
          auto analysis = result.plan.analyze();
          result.targets = std::move(analysis.targets);
          result.retainedContainers = analysis.retainedContainers;
          result.progress = result.plan.progress();
          result.progress.path = commitNodeDisplay(result.plan.request.target, defaultValueName);
          for (const auto& record : std::as_const(result.plan.records))
            if (record.status == app::TraversalStatus::Failed) {
              result.progress.path = commitNodeDisplay(record.node, defaultValueName);
              break;
            }
        } catch (...) {
          result.failure = std::current_exception();
        }
        return result;
      },
      [this, self, ticket](AsyncResult<PreparationOutcome> outcome) mutable {
        if (!m_loading.isCurrent(ticket)) return;
    PreparationOutcome result;
    if (!std::holds_alternative<PreparationOutcome>(outcome)) {
      result = preparationFailure(m_request, m_plan, app::formatCommitException(std::get<std::exception_ptr>(outcome)));
    } else {
      result = std::get<PreparationOutcome>(std::move(outcome));
      if (result.failure) result = preparationFailure(m_request, std::move(result.plan), app::formatCommitException(result.failure));
    }
    m_pulse.stop();
        const bool recursive =
            result.plan.request.target.kind == app::CommitTargetKind::Folder || result.plan.request.target.kind == app::CommitTargetKind::RegistryKey;
        const bool failed = !result.error.isEmpty();
        if (recursive || failed) {
          m_progress = result.progress;
          if (!result.plan.records.isEmpty()) m_request.target.kind = result.plan.request.target.kind;
        }
        auto publish = [this, result = std::move(result)]() mutable {
          m_plan = std::move(result.plan);
          if (!m_plan.records.isEmpty()) m_request = m_plan.request;
          m_progress = std::move(result.progress);
          m_targets = std::move(result.targets);
          m_retainedContainers = result.retainedContainers;
          m_error = std::move(result.error);
          m_phase = !m_error.isEmpty() ? Phase::Failed : m_progress.failed ? Phase::Partial : m_targets.isEmpty() ? Phase::Empty : Phase::Ready;
          emit stateChanged();
        };
        if (!recursive && !failed) {
          m_loading.cancel();
          publish();
        } else {
          emit stateChanged();
          if (!self || !m_loading.isCurrent(ticket)) return;
          m_loading.publish(ticket, std::move(publish));
        }
      });
  m_pulse.start();
  emit stateChanged();
}
void CommitOperationViewModel::continuePartial() {
  if (m_phase != Phase::Partial || m_targets.isEmpty()) return;
  m_partialAccepted = true;
  m_phase = Phase::Ready;
  emit stateChanged();
}
void CommitOperationViewModel::proceed() {
  if (m_phase == Phase::Partial)
    continuePartial();
  else
    commit();
}
void CommitOperationViewModel::commit() {
  if (m_phase != Phase::Ready || m_targets.isEmpty()) return;
  m_phase = Phase::Committing;
  m_executionStarted = true;
  m_processed = 0;
  m_live = std::make_shared<LiveProgress>();
  m_live->progress = m_progress;
  auto templates = captureCommitReportTemplates();
  m_task.start(
      [backend = m_backend, targets = m_targets, operation = m_request.operation, live = m_live, templates = std::move(templates)](std::stop_token token) {
        ExecutionOutcome result;
        result.rows.reserve(targets.size());
        int attempted = 0;
        app::CommitBatchRequest batch{static_cast<int>(targets.size()),
                                      [&targets, &templates](int index) { return commitNodeDisplay(targets[index], templates.defaultValueName); },
                                      [backend, &targets, operation, &attempted](int index, const QString&) {
                                        ++attempted;
                                        return backend->execute(targets[index], operation);
                                      }};
        try {
          // Localized templates are pre-captured on the UI thread so report
          // formatting, counting, and failure logging stay entirely off-thread.
          result.untouched = app::executeCommitBatch(batch, {[token](int) { return !token.stop_requested(); },
                                                             [live](int processed, const QString& path) {
                                                               std::lock_guard lock(live->mutex);
                                                               live->processed = processed;
                                                               live->progress.path = path;
                                                             },
                                                             [live, &result, &targets, &templates](const app::CommitTargetResult& itemResult, const QString&) {
                                                               const auto index = result.rows.size();
                                                               auto row = makeCommitReportRow(itemResult, targets[index], templates);
                                                               if (row.status == CommitRowStatus::Succeeded)
                                                                 ++result.counts.succeeded;
                                                               else
                                                                 ++result.counts.failed;
                                                               result.rows.append(std::move(row));
                                                               std::lock_guard lock(live->mutex);
                                                               ++live->processed;
                                                             }})
                                 .untouched;
        } catch (const std::exception& error) {
          result.error = QString::fromUtf8(error.what());
          result.untouched = static_cast<int>(targets.size()) - attempted;
        } catch (...) {
          result.error = templates.unknownError;
          result.untouched = static_cast<int>(targets.size()) - attempted;
        }
        if (attempted > result.rows.size()) {
          app::CommitTargetResult unknown;
          unknown.failureDetail = result.error;
          unknown.failureEffect = app::WriteEffect::Uncertain;
          result.rows.append(makeCommitReportRow(unknown, targets[attempted - 1], templates));
          ++result.counts.failed;
        }
        const bool interrupted = !result.error.isEmpty();
        for (qsizetype i = result.rows.size(); i < targets.size(); ++i) result.rows.append(makeNotProcessedCommitReportRow(targets[i], templates, interrupted));
        return result;
      },
      [this](AsyncResult<ExecutionOutcome> outcome) {
        ExecutionOutcome result;
        if (const auto* failure = std::get_if<std::exception_ptr>(&outcome)) {
          result.error = PresentationText::exceptionMessage(*failure);
          result.untouched = total();
          const auto templates = captureCommitReportTemplates();
          result.rows.reserve(m_targets.size());
          for (const auto& target : std::as_const(m_targets)) result.rows.append(makeNotProcessedCommitReportRow(target, templates, true));
        } else {
          result = std::get<ExecutionOutcome>(std::move(outcome));
        }
        m_pulse.stop();
        m_rows = std::move(result.rows);
        m_processed = result.counts.succeeded + result.counts.failed;
        m_untouched = result.untouched;
        m_counts = result.counts;
        m_error = std::move(result.error);
        if (!m_error.isEmpty()) m_progress.path = m_error;
        m_phase = !m_error.isEmpty() ? Phase::Failed : m_untouched ? Phase::Canceled : Phase::Complete;
        const QPointer self(this);
        emit stateChanged();
        if (self) emit executionFinished();
      });
  m_pulse.start();
  emit stateChanged();
}
bool CommitOperationViewModel::cancel() {
  if (m_phase == Phase::Complete || m_phase == Phase::Canceled || m_phase == Phase::Failed || m_phase == Phase::Empty) return true;
  if (m_phase == Phase::Committing || m_phase == Phase::Canceling) {
    m_phase = Phase::Canceling;
    m_task.requestStop();
    emit stateChanged();
    return false;
  }
  m_task.cancel();
  m_loading.cancel();
  m_pulse.stop();
  m_phase = Phase::Canceled;
  emit stateChanged();
  return true;
}
void CommitOperationViewModel::exportRecords(const QString& path, app::TextFileWriter writer) {
  if (path.isEmpty() || m_export.isRunning()) return;
  auto labels = captureRecordLabels();
  startTextFileExport(
      m_export, path, std::move(writer), [plan = m_plan, labels = std::move(labels)] { return recordsText(plan, labels); },
      [this](QString error) {
        const QPointer self(this);
        emit stateChanged();
        if (self) emit exportFinished(error);
      });
  emit stateChanged();
}
CommitCompletion CommitOperationViewModel::completion() const {
  const auto cause = m_phase == Phase::Canceled                       ? CommitCompletion::Cause::Canceled
                     : m_phase == Phase::Failed && m_executionStarted ? CommitCompletion::Cause::Interrupted
                                                                      : CommitCompletion::Cause::Finished;
  return {cause, m_untouched, m_progress.failed, m_retainedContainers};
}
CommitOperationText CommitOperationViewModel::text() const {
  CommitOperationText view;
  const bool deleting = m_request.operation == app::CommitOperation::DeleteAndPersist;
  const bool registry = m_request.target.kind == app::CommitTargetKind::RegistryKey || m_request.target.kind == app::CommitTargetKind::RegistryValue;
  view.destructive = deleting;
  view.close = PresentationText::tr("Cancel");
  view.note = deleting ? PresentationText::tr("Nothing has been deleted or committed.") : PresentationText::tr("No changes have been committed.");
  const int itemCount = clampedCount(m_progress.items);
  const int containerCount = clampedCount(m_progress.containers);
  view.count =
      registry ? PresentationText::tr("%n value(s)", nullptr, itemCount) + QStringLiteral(" · ") + PresentationText::tr("%n key(s)", nullptr, containerCount)
               : PresentationText::tr("%n file(s)", nullptr, itemCount) + QStringLiteral(" · ") + PresentationText::tr("%n folder(s)", nullptr, containerCount);
  if (m_progress.failed) view.count += PresentationText::tr(" · %n branch(es) could not be read", nullptr, clampedCount(m_progress.failed));
  view.detail =
      deleting ? PresentationText::tr("Deletion and commit cannot be undone. Only the selected scope is processed; pending UWF configuration is not applied.")
               : PresentationText::tr("Restarting cannot undo a commit. Only the selected scope is processed; pending UWF configuration is not applied.");
  view.exportEnabled = !m_plan.records.isEmpty() && m_phase != Phase::Preparing && !m_export.isRunning();
  switch (m_request.target.kind) {
    case app::CommitTargetKind::File:
      view.title = deleting ? PresentationText::tr("Delete and commit this file?") : PresentationText::tr("Commit file changes?");
      break;
    case app::CommitTargetKind::Folder:
      view.title = deleting ? PresentationText::tr("Delete and commit this folder?") : PresentationText::tr("Commit folder changes?");
      break;
    case app::CommitTargetKind::RegistryKey:
      view.title = deleting ? PresentationText::tr("Delete and commit this registry key?") : PresentationText::tr("Commit registry key changes?");
      break;
    case app::CommitTargetKind::RegistryValue:
      view.title = deleting ? PresentationText::tr("Delete and commit this registry value?") : PresentationText::tr("Commit registry value changes?");
      break;
  }
  view.primary = deleting ? PresentationText::tr("Delete and commit") : PresentationText::tr("Commit changes");
  view.icon = QStringLiteral(":/icons/check.svg");
  switch (m_phase) {
    case Phase::Idle:
    case Phase::Preparing:
      view.title = deleting ? PresentationText::tr("Preparing deletion and commit") : PresentationText::tr("Preparing commit");
      view.heading = registry                                                 ? PresentationText::tr("Traversing the registry")
                     : m_request.target.kind == app::CommitTargetKind::Folder ? PresentationText::tr("Traversing the folder")
                                                                              : view.title;
      view.description = PresentationText::tr("Determining the scope. Unread branches are recorded while traversal continues elsewhere.");
      view.busy = true;
      view.activePath = true;
      view.primaryVisible = true;
      break;
    case Phase::Partial:
      view.title = PresentationText::tr("Traversal completed with unread content");
      view.heading = PresentationText::tr("Successful and failed records are retained");
      view.description = PresentationText::tr("%n branch(es) could not be read. Continue with discovered content, or retry only the failed items.", nullptr,
                                              clampedCount(m_progress.failed));
      view.primary = PresentationText::tr("Continue…");
      view.primaryVisible = true;
      view.primaryEnabled = !m_targets.isEmpty();
      view.retry = PresentationText::tr("Retry failed items");
      view.retryVisible = true;
      view.icon = QStringLiteral(":/icons/status_warning.svg");
      view.warning = true;
      view.activePath = true;
      break;
    case Phase::Ready: {
      const bool retainedDeletion = deleting && !m_partialAccepted && m_retainedContainers > 0;
      view.heading = m_partialAccepted  ? PresentationText::tr("Process only successfully traversed content")
                     : retainedDeletion ? PresentationText::tr("Some parent folders or keys will be retained")
                                        : PresentationText::tr("Preparation complete");
      view.description =
          m_partialAccepted
              ? deleting ? PresentationText::tr("Delete and commit only discovered targets. Unread branches and their parent folders or keys are retained.")
                         : PresentationText::tr("Commit only successfully traversed content. Unread branches remain unchanged.")
          : retainedDeletion
              ? PresentationText::tr("Delete and commit only actionable targets. Skipped items and their parent folders or keys will be retained.")
          : deleting ? PresentationText::tr("Permanently delete the selected content and commit the deletions.")
                     : PresentationText::tr("Commit changes in the selected scope.");
      view.primaryVisible = true;
      view.primaryEnabled = !m_targets.isEmpty();
      if (retainedDeletion) {
        view.icon = QStringLiteral(":/icons/status_warning.svg");
        view.warning = true;
      } else {
        view.success = true;
      }
      break;
    }
    case Phase::Empty:
      view.title = PresentationText::tr("No actionable content");
      view.heading = PresentationText::tr("Traversal complete");
      view.description = PresentationText::tr("No actionable targets were found. Nothing has been deleted or committed.");
      view.retry = PresentationText::tr("Traverse again");
      view.retryVisible = true;
      view.close = PresentationText::tr("Close");
      view.icon = QStringLiteral(":/icons/info.svg");
      view.detail = PresentationText::tr("Traverse again, or close this window.");
      break;
    case Phase::Failed:
      if (m_executionStarted) break;
      view.title = PresentationText::tr("Unable to prepare the operation");
      view.heading = PresentationText::tr("The operation could not be completed");
      view.description = PresentationText::tr("Traversal records are retained and can be exported.");
      view.retry = PresentationText::tr("Retry");
      view.retryVisible = true;
      view.close = PresentationText::tr("Close");
      view.icon = QStringLiteral(":/icons/status_error.svg");
      view.error = true;
      view.activePath = true;
      return view;
    case Phase::Committing:
    case Phase::Canceling:
      view.title = deleting ? PresentationText::tr("Deleting and committing") : PresentationText::tr("Committing changes");
      view.heading = m_phase == Phase::Canceling ? PresentationText::tr("Stopping the operation") : view.title;
      view.description = PresentationText::tr("Canceling stops remaining tasks after the current operation finishes.");
      view.note =
          deleting ? PresentationText::tr("Completed deletions and commits cannot be undone.") : PresentationText::tr("Completed operations cannot be undone.");
      view.count = PresentationText::tr("Processed %1 / %2 items").arg(m_processed).arg(total());
      view.close = PresentationText::tr("Cancel remaining tasks");
      view.cancelEnabled = m_phase != Phase::Canceling;
      view.icon = deleting ? QStringLiteral(":/icons/trash.svg") : QStringLiteral(":/icons/apply.svg");
      view.writing = true;
      view.activePath = true;
      break;
    case Phase::Complete:
    case Phase::Canceled:
      break;
  }
  if (m_phase == Phase::Complete || m_phase == Phase::Canceled || (m_phase == Phase::Failed && m_executionStarted)) {
    const auto outcome = describeCommitOutcome(m_counts, completion());
    view.title = view.heading = outcome.title;
    view.description = outcome.summary;
    view.icon = outcome.icon;
    view.error = outcome.tone == CommitOutcome::Tone::Error;
    view.warning = outcome.tone == CommitOutcome::Tone::Warning;
    view.success = outcome.tone == CommitOutcome::Tone::Success;
    view.note = PresentationText::tr("Completed operations cannot be undone.");
    view.detail = PresentationText::tr("Traversal records are retained and can be exported.");
    view.close = PresentationText::tr("Done");
    view.showReport = !m_rows.isEmpty();
    view.activePath = m_phase == Phase::Failed;
  }
  return view;
}
}  // namespace uwf::presentation
#include "moc_CommitOperationViewModel.cpp"
