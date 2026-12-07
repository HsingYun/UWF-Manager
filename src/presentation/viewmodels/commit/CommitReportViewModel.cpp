// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/viewmodels/commit/CommitReportViewModel.h"

#include <algorithm>
#include <limits>

#include "foundation/logging/Log.h"
#include "presentation/models/ItemRoles.h"
#include "presentation/viewmodels/common/PresentationText.h"

namespace uwf::presentation {
namespace {
QString commitTargetName(const app::CommitNode& target, const QString& defaultValueName) {
  if (target.kind == app::CommitTargetKind::RegistryValue) return target.valueName.isEmpty() ? defaultValueName : target.valueName;
  // Only file-system paths accept '/' as a separator. A registry key component
  // may contain '/', and a registry value name may also contain '\\' or " : ".
  const QString path = target.kind == app::CommitTargetKind::RegistryKey ? target.path : QString(target.path).replace(u'/', u'\\');
  const auto leaf = path.section(u'\\', -1);
  return leaf.isEmpty() ? target.path : leaf;
}
}  // namespace

CommitReportTemplates captureCommitReportTemplates() {
  return {
      .defaultValueName = PresentationText::tr("(Default)"),
      .failedGeneric = PresentationText::tr(
          "The operation failed. The target may be in use by another process (e.g. an Explorer window browsing the folder, or the file is open). Close any "
          "program holding it and try again."),
      .notFound = PresentationText::tr("The system did not find the target."),
      .invalidArgument = PresentationText::tr("A parameter was rejected by the system (invalid path or argument)."),
      .unknownCause = PresentationText::tr("Unknown cause."),
      .failedSeeLog = PresentationText::tr("The operation failed (see log for details)."),
      .operationRejectedPattern = PresentationText::tr("Operation rejected (code %1)."),
      .unknownError = PresentationText::tr("The operation failed with an unknown error."),
      .unknownReadError = PresentationText::tr("Unknown error while reading the target state."),
      .deletionAcceptedUnverifiedPattern = PresentationText::tr("The system accepted the deletion request, but the target state could not be verified: %1"),
      .deletionResultUnverifiedPattern = PresentationText::tr("The target state could not be verified, so the operation result is unknown: %1"),
      .deletionStillExists = PresentationText::tr("The system accepted the deletion request, but the target still exists after verification."),
      .notProcessedCanceled = PresentationText::tr("Not processed because the operation was canceled."),
      .notProcessedInterrupted = PresentationText::tr("Not processed because the operation was interrupted."),
      .messages = app::captureCommitMessageTemplates(),
  };
}

QString commitNodeDisplay(const app::CommitNode& target, const QString& defaultValueName) {
  return target.kind == app::CommitTargetKind::RegistryValue
             ? target.path + QStringLiteral(" : ") + (target.valueName.isEmpty() ? defaultValueName : target.valueName)
             : target.path;
}

QString explainCommitFailure(app::OperationFailureKind kind, app::OperationDiagnostic diagnostic, const CommitReportTemplates& templates) {
  switch (kind) {
    // General failures do not identify the cause; provider details remain in the log.
    case app::OperationFailureKind::Failed:
      return templates.failedGeneric;
    case app::OperationFailureKind::NotFound:
      return templates.notFound;
    case app::OperationFailureKind::InvalidArgument:
      return templates.invalidArgument;
    default:
      if (diagnostic.code == 0 && diagnostic.result == 0) return templates.unknownCause;
      return diagnostic.code != 0 ? templates.failedSeeLog : templates.operationRejectedPattern.arg(diagnostic.result);
  }
}

QString explainCommitFailure(app::OperationFailureKind kind, app::OperationDiagnostic diagnostic) {
  return explainCommitFailure(kind, diagnostic, captureCommitReportTemplates());
}
QString formatErrorCode(app::OperationDiagnostic diagnostic) {
  if (diagnostic.code != 0) return QString::asprintf("0x%08X", static_cast<uint32_t>(diagnostic.code));
  if (diagnostic.result != 0) return QString("rv=%1").arg(diagnostic.result);
  return "-";
}
CommitReportRow makeCommitReportRow(const app::CommitTargetResult& result, const app::CommitNode& target, const CommitReportTemplates& templates) {
  const auto& existedBefore = result.existedBefore;
  const auto& existsAfter = result.existsAfter;
  const auto diagnostic = result.diagnostic;
  const QString localizedMessage = app::formatCommitMessage(result.message, templates.messages);
  const QString failureDetail = !localizedMessage.isEmpty()                                                           ? localizedMessage
                                : result.verificationFailure == app::CommitVerificationFailure::UnknownOperationError ? templates.unknownError
                                                                                                                      : result.failureDetail;
  const QString verificationError = result.verificationErrorUnknown ? templates.unknownReadError : result.verificationError;
  QString authoritativeFailure = result.authoritativeFailure;
  switch (result.verificationFailure) {
    case app::CommitVerificationFailure::AcceptedUnverified:
      authoritativeFailure = templates.deletionAcceptedUnverifiedPattern.arg(verificationError);
      break;
    case app::CommitVerificationFailure::ResultUnverified:
      authoritativeFailure = templates.deletionResultUnverifiedPattern.arg(verificationError);
      break;
    case app::CommitVerificationFailure::StillExistsAfterDeletion:
      authoritativeFailure = templates.deletionStillExists;
      break;
    case app::CommitVerificationFailure::None:
    case app::CommitVerificationFailure::UnknownOperationError:
      break;
  }
  const bool succeeded = result.succeeded;
  CommitReportRow row;
  row.path = commitNodeDisplay(target, templates.defaultValueName);
  row.targetName = commitTargetName(target, templates.defaultValueName);
  row.existedBefore = existedBefore;
  row.existsAfter = existsAfter;
  if (succeeded) {
    row.status = CommitRowStatus::Succeeded;
    row.errorCode = QStringLiteral("-");
    row.reason = QStringLiteral("-");
  } else {
    const int32_t code = diagnostic.code != 0 ? diagnostic.code : static_cast<int32_t>(diagnostic.result);
    row.status = CommitRowStatus::Failed;
    row.errorCode = code == 0 ? QStringLiteral("-") : formatErrorCode(diagnostic);
    const bool preserveDetail = !failureDetail.isEmpty() && code == 0 &&
                                (result.failureKind == app::OperationFailureKind::Other || result.failureKind == app::OperationFailureKind::AccessDenied ||
                                 result.failureKind == app::OperationFailureKind::Conflict || result.failureKind == app::OperationFailureKind::Unavailable ||
                                 result.failureKind == app::OperationFailureKind::Unsupported || result.failureKind == app::OperationFailureKind::Protocol);
    row.reason = !authoritativeFailure.isEmpty() ? authoritativeFailure
                 : preserveDetail                ? failureDetail
                                                 : explainCommitFailure(result.failureKind, diagnostic, templates);
    const QString detail = !authoritativeFailure.isEmpty() ? authoritativeFailure : failureDetail;
    UWF_LOG_E("commit") << "operation failed: target=" << row.path.toStdString() << " effect=" << static_cast<int>(result.failureEffect)
                        << " error=" << detail.toStdString();
  }
  return row;
}
CommitReportRow makeCommitReportRow(const app::CommitTargetResult& result, const app::CommitNode& target) {
  return makeCommitReportRow(result, target, captureCommitReportTemplates());
}
CommitReportRow makeNotProcessedCommitReportRow(const app::CommitNode& target, const CommitReportTemplates& templates, const bool interrupted) {
  CommitReportRow row;
  row.status = CommitRowStatus::NotProcessed;
  row.path = commitNodeDisplay(target, templates.defaultValueName);
  row.targetName = commitTargetName(target, templates.defaultValueName);
  row.errorCode = QStringLiteral("-");
  row.reason = interrupted ? templates.notProcessedInterrupted : templates.notProcessedCanceled;
  return row;
}
QString commitStatusText(const CommitRowStatus status) {
  switch (status) {
    case CommitRowStatus::Succeeded:
      return PresentationText::tr("Succeeded");
    case CommitRowStatus::Failed:
      return PresentationText::tr("Failed");
    case CommitRowStatus::NotProcessed:
      return PresentationText::tr("Not processed");
  }
  return {};
}
CommitCounts countCommitResults(const QList<CommitReportRow>& rows) {
  CommitCounts counts;
  for (const auto& row : rows) {
    switch (row.status) {
      case CommitRowStatus::Succeeded:
        ++counts.succeeded;
        break;
      case CommitRowStatus::Failed:
        ++counts.failed;
        break;
      case CommitRowStatus::NotProcessed:
        break;
    }
  }
  return counts;
}
CommitOutcome describeCommitOutcome(const CommitCounts counts, const CommitCompletion completion) {
  CommitOutcome result;
  using Tone = CommitOutcome::Tone;
  if (completion.cause == CommitCompletion::Cause::Canceled) {
    result.title = PresentationText::tr("Commit canceled");
    result.tone = Tone::Warning;
  } else if (completion.cause == CommitCompletion::Cause::Interrupted) {
    result.title = PresentationText::tr("Commit interrupted");
    result.tone = Tone::Warning;
  } else if (counts.failed > 0) {
    result.title = counts.succeeded > 0 ? PresentationText::tr("Some operations succeeded") : PresentationText::tr("No operations succeeded");
    result.tone = counts.succeeded > 0 ? Tone::Warning : Tone::Error;
  } else if (completion.unreadBranches > 0 || completion.untouched > 0 || completion.retainedContainers > 0) {
    result.title = counts.succeeded > 0 ? PresentationText::tr("Some operations succeeded") : PresentationText::tr("Traversal completed with unread content");
    result.tone = Tone::Warning;
  } else if (counts.succeeded > 0) {
    result.title = PresentationText::tr("All operations succeeded");
    result.tone = Tone::Success;
  } else {
    result.title = PresentationText::tr("No targets to process");
  }
  result.summary = PresentationText::tr("%1 succeeded; %2 failed.").arg(counts.succeeded).arg(counts.failed);
  if (completion.untouched > 0) result.summary += u'\n' + PresentationText::tr("%n item(s) were not processed.", nullptr, completion.untouched);
  if (completion.unreadBranches > 0)
    result.summary += PresentationText::tr(" · %n branch(es) could not be read", nullptr,
                                           static_cast<int>(std::min<qsizetype>(completion.unreadBranches, std::numeric_limits<int>::max())));
  if (completion.retainedContainers > 0)
    result.summary += PresentationText::tr(" · %n parent folder(s) or key(s) retained", nullptr,
                                           static_cast<int>(std::min<qsizetype>(completion.retainedContainers, std::numeric_limits<int>::max())));
  result.icon = result.tone == Tone::Success   ? QStringLiteral(":/icons/status_success.svg")
                : result.tone == Tone::Error   ? QStringLiteral(":/icons/status_error.svg")
                : result.tone == Tone::Warning ? QStringLiteral(":/icons/status_warning.svg")
                                               : QStringLiteral(":/icons/info.svg");
  return result;
}
CommitReportViewModel::CommitReportViewModel(const QList<CommitReportRow>& rows, const app::CommitOperation operation, const CommitCompletion completion)
    : m_rows(rows), m_showExistence(operation == app::CommitOperation::DeleteAndPersist), m_counts(countCommitResults(rows)), m_completion(completion) {
  m_summary = outcome().summary;
  m_headers = {PresentationText::tr("Result"), PresentationText::tr("Target")};
  if (m_showExistence) m_headers << PresentationText::tr("Existed before") << PresentationText::tr("Exists after");
  m_headers << PresentationText::tr("Error code") << PresentationText::tr("Reason");
}
bool CommitReportViewModel::descriptionWarning() const {
  return m_completion.untouched > 0 || m_completion.unreadBranches > 0 || m_completion.retainedContainers > 0;
}
QString CommitReportViewModel::description() const {
  if (descriptionWarning()) return m_summary;
  const auto result = outcome();
  if (result.tone == CommitOutcome::Tone::Success) return PresentationText::tr("The selected operations completed. UWF may skip excluded targets.");
  if (result.tone == CommitOutcome::Tone::Neutral) return result.title;
  return PresentationText::tr("Some items were not completed or could not be verified. Select an item to view its full path and details.");
}
int CommitReportViewModel::rowCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : static_cast<int>(m_rows.size()); }
int CommitReportViewModel::columnCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : static_cast<int>(m_headers.size()); }
QVariant CommitReportViewModel::headerData(int section, Qt::Orientation orientation, int role) const {
  return orientation == Qt::Horizontal && role == Qt::DisplayRole && section >= 0 && section < m_headers.size() ? QVariant(m_headers[section]) : QVariant{};
}
QVariant CommitReportViewModel::data(const QModelIndex& index, int role) const {
  if (!index.isValid() || index.model() != this || index.row() < 0 || index.row() >= rowCount() || index.column() < 0 || index.column() >= columnCount())
    return {};
  const auto& row = m_rows[index.row()];
  if (role == MonospaceRole) return index.column() == columnCount() - 2;
  if (role == StatusRole && index.column() > 1) return static_cast<int>(ItemStatus::Muted);
  if (index.column() == 0) {
    if (role == StatusBadgeRole || role == StatusIconRole) return true;
    if (role == StatusRole)
      return static_cast<int>(row.status == CommitRowStatus::Succeeded      ? ItemStatus::Success
                              : row.status == CommitRowStatus::NotProcessed ? ItemStatus::Warning
                                                                            : ItemStatus::Error);
  }
  if (role != Qt::DisplayRole && role != FullTextRole && role != Qt::ToolTipRole) return {};
  if (index.column() == 0) return commitStatusText(row.status);
  if (index.column() == 1) return role == Qt::DisplayRole && !row.targetName.isEmpty() ? row.targetName : row.path;
  if (m_showExistence && index.column() == 2) return existenceText(row.existedBefore);
  if (m_showExistence && index.column() == 3) return existenceText(row.existsAfter);
  return index.column() == columnCount() - 2 ? row.errorCode : row.reason;
}
QString CommitReportViewModel::details(const int row) const {
  if (row < 0 || row >= rowCount()) return {};
  const auto& item = m_rows[row];
  QStringList lines{item.path};
  if (m_showExistence)
    lines.append(PresentationText::tr("Existed before") + QStringLiteral(": ") + existenceText(item.existedBefore) + QStringLiteral(" · ") +
                 PresentationText::tr("Exists after") + QStringLiteral(": ") + existenceText(item.existsAfter));
  if (!item.errorCode.isEmpty() && item.errorCode != QLatin1String("-") && item.errorCode != QStringLiteral("—")) lines.append(item.errorCode);
  if (!item.reason.isEmpty() && item.reason != QLatin1String("-")) lines.append(item.reason);
  return lines.join(u'\n');
}
QString CommitReportViewModel::existenceText(const std::optional<bool> value) {
  if (!value) return PresentationText::tr("Unknown");
  return *value ? PresentationText::tr("Yes") : PresentationText::tr("No");
}
QString CommitReportViewModel::allRowsToText() const {
  QString out = m_headers.join('\t');
  for (const auto& r : m_rows) {
    out += '\n' + commitStatusText(r.status) + '\t' + r.path;
    if (m_showExistence) {
      out += '\t';
      out += existenceText(r.existedBefore);
      out += '\t';
      out += existenceText(r.existsAfter);
    }
    out += '\t' + r.errorCode + '\t' + r.reason;
  }
  return out;
}
}  // namespace uwf::presentation

#include "moc_CommitReportViewModel.cpp"
