// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/commit/CommitPlanner.h"

#include <QStringView>
#include <algorithm>
#include <exception>
#include <map>
#include <set>
#include <utility>

#include "application/commit/contracts/CommitTraversalSource.h"
#include "application/localization/ApplicationText.h"
#include "application/operations/contracts/OperationError.h"
#include "application/paths/PathPolicy.h"
#include "domain/uwf/contracts/Types.h"
#include "foundation/text/Utf8.h"

namespace uwf::app {
bool FileCommitTarget::operator==(const FileCommitTarget& other) const {
  const auto volume = compat::parseVolumeId(volumeId);
  const auto otherVolume = compat::parseVolumeId(other.volumeId);
  if (!volume || !otherVolume) return volumeId == other.volumeId && relativePath == other.relativePath;
  return volume == otherVolume && equalObjectNames(relativePath, other.relativePath);
}
void validateCommitNodeText(const CommitNode& node) {
  const auto valid = [](const QString& text) { return !text.contains(QChar::Null) && isValidUtf16(QStringView(text)); };
  if (!valid(node.path) || !valid(node.valueName) || (node.fileTarget && !valid(node.fileTarget->relativePath)))
    throw CommitFailureError(std::errc::invalid_argument, {CommitMessageKind::InvalidArgument},
                             "A parameter was rejected by the system (invalid path or argument).");
}
void validateFileCommitTarget(const FileCommitTarget& target) {
  if (!compat::parseVolumeId(target.volumeId) || target.relativePath.isEmpty() || !target.relativePath.startsWith(u'\\') ||
      target.relativePath.startsWith(QStringLiteral("\\\\")) || target.relativePath.contains(QChar::Null) || !isValidUtf16(QStringView(target.relativePath)))
    throw OperationError(std::make_error_code(std::errc::protocol_error), "The file source returned an invalid volume-relative identity");
}
CommitNode bindFileCommitTarget(const CommitTraversalSource& source, CommitNode target) {
  validateCommitNodeText(target);
  if (target.kind == CommitTargetKind::RegistryKey || target.kind == CommitTargetKind::RegistryValue) return target;
  auto identity = source.resolveFileTarget(target.path);
  validateFileCommitTarget(identity);
  identity.volumeId = compat::normalizeVolumeId(identity.volumeId);
  if (target.fileTarget && *target.fileTarget != identity)
    throw OperationError(std::make_error_code(std::errc::device_or_resource_busy), "The file path now resolves to a different volume or object");
  target.fileTarget = std::move(identity);
  return target;
}
CommitSkipTemplates captureCommitSkipTemplates() {
  return {
      ApplicationText::tr("Reparse points are skipped to keep traversal within the selected scope."),
      ApplicationText::tr("File changes are already persistent; no UWF commit is required."),
      ApplicationText::tr("Registry changes are already persistent; no UWF commit is required."),
      ApplicationText::tr("This path is in the file exclusion list.\nExclusion: %1"),
      ApplicationText::tr("This key is in the registry exclusion list.\nExclusion: %1"),
  };
}
QString formatCommitSkip(const CommitNode& node, const CommitSkipTemplates& templates) {
  const bool registry = node.kind == CommitTargetKind::RegistryKey || node.kind == CommitTargetKind::RegistryValue;
  switch (node.skip.reason) {
    case CommitSkipReason::None:
      return {};
    case CommitSkipReason::ReparsePoint:
      return templates.reparsePoint;
    case CommitSkipReason::AlreadyPersistent:
      return registry ? templates.registryAlreadyPersistent : templates.fileAlreadyPersistent;
    case CommitSkipReason::Excluded:
      return (registry ? templates.registryExcludedPattern : templates.fileExcludedPattern).arg(node.skip.detail);
    case CommitSkipReason::Other:
      return node.skip.detail;
  }
  return {};
}
QString describeCommitSkip(const CommitNode& node) { return formatCommitSkip(node, captureCommitSkipTemplates()); }
namespace {
// Language-neutral English fallback populated on worker threads; UI callers
// format localized text from CommitNode::skip via formatCommitSkip().
QString neutralCommitSkip(const CommitNode& node) {
  const bool registry = node.kind == CommitTargetKind::RegistryKey || node.kind == CommitTargetKind::RegistryValue;
  switch (node.skip.reason) {
    case CommitSkipReason::None:
      return {};
    case CommitSkipReason::ReparsePoint:
      return QStringLiteral("Reparse points are skipped to keep traversal within the selected scope.");
    case CommitSkipReason::AlreadyPersistent:
      return registry ? QStringLiteral("Registry changes are already persistent; no UWF commit is required.")
                      : QStringLiteral("File changes are already persistent; no UWF commit is required.");
    case CommitSkipReason::Excluded:
      return (registry ? QStringLiteral("This key is in the registry exclusion list.\nExclusion: %1")
                       : QStringLiteral("This path is in the file exclusion list.\nExclusion: %1"))
          .arg(node.skip.detail);
    case CommitSkipReason::Other:
      return node.skip.detail;
  }
  return {};
}
}  // namespace
CommitMessageTemplates captureCommitMessageTemplates() {
  return {
      .invalidArgument = ApplicationText::tr("A parameter was rejected by the system (invalid path or argument)."),
      .unknownError = ApplicationText::tr("The operation failed with an unknown error."),
      .targetNotFound = ApplicationText::tr("The target no longer exists."),
      .fileTypeChanged = ApplicationText::tr("The staged file now refers to a different path type."),
      .directoryTypeChanged = ApplicationText::tr("The staged folder now refers to a different path type."),
      .directoryCaseCollisionPattern =
          ApplicationText::tr("Multiple entries in this directory differ only in letter case (%1 and %2) and cannot be committed unambiguously by UWF."),
      .registryTargetNotPreserved = ApplicationText::tr("UWF cannot preserve the exact registry target for this key."),
      .registryAlreadyPersistentDeletion = ApplicationText::tr("Registry changes are already persistent; UWF cannot perform this deletion."),
      .registryFilterMissing = ApplicationText::tr("No current-session registry filter record found."),
      .registryExcludedPattern = ApplicationText::tr("This key is in the registry exclusion list.\nExclusion: %1"),
      .volumeRootDeletion = ApplicationText::tr("A volume root cannot be deleted."),
      .fileAlreadyPersistentDeletion = ApplicationText::tr("File changes are already persistent; UWF cannot perform this deletion."),
      .volumeRecordMissingPattern = ApplicationText::tr("No current-session record found for volume %1."),
      .fileExcludedPattern = ApplicationText::tr("This path is in the file exclusion list.\nExclusion: %1"),
      .folderNotEmpty = ApplicationText::tr("The folder is not empty; unprocessed content has been retained."),
      .registryKeyHasSubkeys = ApplicationText::tr("The registry key still has subkeys; unprocessed content has been retained."),
      .registryKeyHasNewValues = ApplicationText::tr("The registry key has new values; unprocessed content has been retained."),
  };
}
QString formatCommitMessage(const CommitMessage& message, const CommitMessageTemplates& templates) {
  switch (message.kind) {
    case CommitMessageKind::None:
      return {};
    case CommitMessageKind::InvalidArgument:
      return templates.invalidArgument;
    case CommitMessageKind::UnknownError:
      return templates.unknownError;
    case CommitMessageKind::TargetNotFound:
      return templates.targetNotFound;
    case CommitMessageKind::FileTypeChanged:
      return templates.fileTypeChanged;
    case CommitMessageKind::DirectoryTypeChanged:
      return templates.directoryTypeChanged;
    case CommitMessageKind::DirectoryCaseCollision:
      return templates.directoryCaseCollisionPattern.arg(message.first, message.second);
    case CommitMessageKind::RegistryTargetNotPreserved:
      return templates.registryTargetNotPreserved;
    case CommitMessageKind::RegistryAlreadyPersistentDeletion:
      return templates.registryAlreadyPersistentDeletion;
    case CommitMessageKind::RegistryFilterMissing:
      return templates.registryFilterMissing;
    case CommitMessageKind::RegistryExcluded:
      return templates.registryExcludedPattern.arg(message.first);
    case CommitMessageKind::VolumeRootDeletion:
      return templates.volumeRootDeletion;
    case CommitMessageKind::FileAlreadyPersistentDeletion:
      return templates.fileAlreadyPersistentDeletion;
    case CommitMessageKind::VolumeRecordMissing:
      return templates.volumeRecordMissingPattern.arg(message.first);
    case CommitMessageKind::FileExcluded:
      return templates.fileExcludedPattern.arg(message.first);
    case CommitMessageKind::FolderNotEmpty:
      return templates.folderNotEmpty;
    case CommitMessageKind::RegistryKeyHasSubkeys:
      return templates.registryKeyHasSubkeys;
    case CommitMessageKind::RegistryKeyHasNewValues:
      return templates.registryKeyHasNewValues;
  }
  return {};
}
QString formatCommitMessage(const CommitMessage& message) { return formatCommitMessage(message, captureCommitMessageTemplates()); }
QString formatCommitException(const std::exception_ptr& failure) {
  try {
    std::rethrow_exception(failure);
  } catch (const CommitFailureError& error) {
    return formatCommitMessage(error.message());
  } catch (const std::exception& error) {
    return QString::fromUtf8(error.what());
  } catch (...) {
    return ApplicationText::tr("The operation failed with an unknown error.");
  }
}
namespace {
bool container(const CommitNode& node) { return node.kind == CommitTargetKind::Folder || node.kind == CommitTargetKind::RegistryKey; }
QString objectPath(const CommitNode& node) {
  if ((node.kind == CommitTargetKind::File || node.kind == CommitTargetKind::Folder) && node.fileTarget)
    return paths::volumeFilePath({node.fileTarget->volumeId, node.fileTarget->relativePath});
  return node.path;
}
QString scopePath(const CommitNode& node) {
  auto path = objectPath(node);
  if (node.kind == CommitTargetKind::File || node.kind == CommitTargetKind::Folder)
    while (path.size() > 3 && path.endsWith(u'\\')) path.chop(1);
  return path;
}
QString exactFilePath(const CommitNode& node) {
  QString path;
  if (node.fileTarget) {
    path = node.fileTarget->relativePath;
  } else if (const auto address = paths::splitVolumeFilePath(node.path)) {
    path = address->relativePath;
  } else {
    path = node.path;
  }
  while (path.size() > 1 && path.endsWith(u'\\')) path.chop(1);
  return path;
}
QString exactLeafName(const CommitNode& node) {
  const auto path = exactFilePath(node);
  const auto slash = path.lastIndexOf(u'\\');
  return slash >= 0 ? path.mid(slash + 1) : path;
}
bool compactRecords(QList<CommitTraversalRecord>& records) {
  std::map<CommitNodeIdentity, qsizetype> indexes;
  QList<CommitTraversalRecord> unique;
  const auto priority = [](const TraversalStatus status) { return status == TraversalStatus::Failed ? 2 : status == TraversalStatus::Skipped ? 1 : 0; };
  for (const auto& record : std::as_const(records)) {
    auto captured = record;
    if (!captured.error.isEmpty() && !captured.errorHistory.contains(captured.error)) captured.errorHistory.append(captured.error);
    const auto [found, inserted] = indexes.try_emplace(record.node.identity(), unique.size());
    if (inserted) {
      unique.append(std::move(captured));
      continue;
    }
    auto& retained = unique[found->second];
    const auto history = retained.errorHistory;
    const auto attempts = std::max(retained.attempts, record.attempts);
    if (priority(captured.status) > priority(retained.status)) retained = captured;
    for (const auto& error : history)
      if (!retained.errorHistory.contains(error)) retained.errorHistory.append(error);
    for (const auto& error : std::as_const(captured.errorHistory))
      if (!retained.errorHistory.contains(error)) retained.errorHistory.append(error);
    retained.attempts = attempts;
  }
  const bool changed = unique.size() != records.size();
  records = std::move(unique);
  return changed;
}
}  // namespace
CommitNodeIdentity CommitNode::identity() const {
  return {kind == CommitTargetKind::Folder ? CommitTargetKind::File : kind, ObjectIdentity(objectPath(*this)), ObjectIdentity(valueName)};
}
QString CommitNode::display() const {
  return kind == CommitTargetKind::RegistryValue ? path + QStringLiteral(" : ") + (valueName.isEmpty() ? ApplicationText::tr("(Default)") : valueName) : path;
}
QString CommitNode::neutralDisplay() const {
  return kind == CommitTargetKind::RegistryValue ? path + QStringLiteral(" : ") + (valueName.isEmpty() ? QStringLiteral("(Default)") : valueName) : path;
}
CommitTraversalProgress CommitPlan::progress() const {
  CommitTraversalProgress result;
  result.kind = request.target.kind;
  for (const auto& record : records) {
    if (record.status == TraversalStatus::Failed)
      ++result.failed;
    else if (record.status == TraversalStatus::Succeeded) {
      if (container(record.node))
        ++result.containers;
      else
        ++result.items;
    }
  }
  return result;
}
namespace {
CommitPlanAnalysis analyzePlan(const CommitPlan& plan) {
  CommitPlanAnalysis analysis;
  if (plan.canceled) return analysis;
  std::set<CommitNodeIdentity> emitted;
  std::set<CommitNodeIdentity> retained;
  std::set<CommitNodeIdentity> unavailable;
  std::set<QString, ObjectNameLess> blocked;
  const auto blockAncestors = [&](QString path) {
    while (!path.isEmpty()) {
      blocked.insert(path);
      const auto slash = path.lastIndexOf(u'\\');
      if (slash < 0) break;
      if (slash == 2 && path.size() >= 3 && path[1] == u':') {
        blocked.insert(path.left(3));
        break;
      }
      path.truncate(slash);
    }
  };
  for (const auto& record : plan.records)
    if (record.status != TraversalStatus::Succeeded) {
      unavailable.insert(record.node.identity());
      blockAncestors(scopePath(record.node));
      // Rejected/unread bindings need not describe the selected object. Keep
      // the display ancestry blocked as well so malformed observations cannot
      // make a containing deletion appear complete.
      auto display = record.node;
      display.fileTarget.reset();
      blockAncestors(scopePath(display));
    }
  if (!unavailable.empty() && container(plan.request.target)) {
    // Every record came from this selected traversal. Even an unresolved legacy
    // alias is an incomplete branch of its root, regardless of its spelling.
    blockAncestors(scopePath(plan.request.target));
    auto display = plan.request.target;
    display.fileTarget.reset();
    blockAncestors(scopePath(display));
  }
  std::set<QString, ObjectNameLess> deletedKeys;
  if (plan.request.operation == CommitOperation::DeleteAndPersist)
    for (const auto& record : plan.records)
      if (record.status == TraversalStatus::Succeeded && record.node.kind == CommitTargetKind::RegistryKey && !blocked.contains(record.node.path))
        deletedKeys.insert(record.node.path);
  for (const auto& record : plan.records) {
    if (record.status != TraversalStatus::Succeeded) continue;
    const auto& node = record.node;
    const auto identity = node.identity();
    if (emitted.contains(identity) || unavailable.contains(identity)) continue;
    if (plan.request.operation == CommitOperation::Persist) {
      if (!container(node)) {
        emitted.insert(identity);
        analysis.targets.append(node);
      }
    } else {
      // Deleting a registry key includes its values. Never enqueue a parent
      // containing an unread/skipped branch, even when partial work is accepted.
      if (plan.request.target.kind == CommitTargetKind::RegistryKey && node.kind == CommitTargetKind::RegistryValue &&
          (deletedKeys.contains(node.path) || node.valueName.isEmpty()))
        continue;
      if (container(node)) {
        auto display = node;
        display.fileTarget.reset();
        if (blocked.contains(scopePath(node)) || blocked.contains(scopePath(display))) {
          if (retained.insert(identity).second) ++analysis.retainedContainers;
          continue;
        }
      }
      emitted.insert(identity);
      analysis.targets.append(node);
    }
  }
  if (plan.request.operation == CommitOperation::DeleteAndPersist)
    std::ranges::stable_sort(analysis.targets, [](const CommitNode& a, const CommitNode& b) { return scopePath(a).count(u'\\') > scopePath(b).count(u'\\'); });
  return analysis;
}
}  // namespace

CommitPlanAnalysis CommitPlan::analyze() const { return analyzePlan(*this); }
QList<CommitNode> CommitPlan::targets() const { return analyze().targets; }
qsizetype CommitPlan::retainedContainers() const { return analyze().retainedContainers; }
namespace {
class CommitTraversalRunner final {
 public:
  CommitTraversalRunner(const CommitRequest& request, const CommitTraversalSource& source, CommitPlan plan, const std::stop_token stop,
                        const CommitPreparationProgress& publish)
      : m_request(request), m_source(source), m_plan(std::move(plan)), m_stop(stop), m_publish(publish) {
    const auto previousTarget = m_plan.request.target;
    compactRecords(m_plan.records);
    if (m_request.preparationIntent == CommitPreparationIntent::TraverseScope) {
      for (const auto& record : std::as_const(m_plan.records)) m_history.emplace(record.node.identity(), record);
      m_plan.records.clear();
    }
    m_plan.request = m_request;
    if (m_request.preparationIntent == CommitPreparationIntent::TraverseScope) {
      m_plan.request.target.skip = {};
      if (!m_plan.request.target.fileTarget && previousTarget.fileTarget) m_plan.request.target.fileTarget = previousTarget.fileTarget;
    }
    m_plan.canceled = false;
    for (qsizetype i = 0; i < m_plan.records.size(); ++i) {
      m_indexes.emplace(m_plan.records[i].node.identity(), i);
      if (m_plan.records[i].status == TraversalStatus::Failed) {
        const auto& node = m_plan.records[i].node;
        const bool selected = m_request.target.fileTarget && node.identity() == m_request.target.identity() && node.fileTarget == m_request.target.fileTarget;
        m_pending.append(PendingNode{node, selected ? Observation::Required : Observation::Retry});
      }
    }
    if (m_plan.records.isEmpty()) m_pending.append(PendingNode{m_plan.request.target});
    m_counts = m_plan.progress();
  }

  CommitPlan run() {
    while (!m_pending.isEmpty() && !m_stop.stop_requested()) processPendingNode(m_pending.takeLast());
    m_plan.canceled = m_stop.stop_requested();
    if (!m_retired.empty()) {
      QList<CommitTraversalRecord> active;
      active.reserve(m_plan.records.size() - static_cast<qsizetype>(m_retired.size()));
      for (qsizetype i = 0; i < m_plan.records.size(); ++i)
        if (!m_retired.contains(i)) active.append(std::move(m_plan.records[i]));
      m_plan.records = std::move(active);
    }
    if (compactRecords(m_plan.records) && m_publish) {
      auto finalProgress = m_plan.progress();
      finalProgress.kind = m_plan.request.target.kind;
      finalProgress.path = m_counts.path;
      m_publish(finalProgress);
    }
    return std::move(m_plan);
  }

 private:
  enum class Observation { Required, Available, Retry };
  struct PendingNode {
    CommitNode node;
    Observation observation = Observation::Required;
  };
  struct ObservedSibling {
    CommitNode node;
    QString leaf;
    CommitNodeIdentity resolvedIdentity;
  };
  struct DirectoryCollisionState {
    QString error;
    CommitMessage message{};
    std::map<CommitNodeIdentity, ObservedSibling> observedSiblings;
  };

  [[nodiscard]] std::optional<qsizetype> indexOf(const CommitNode& node) const {
    const auto found = m_indexes.find(node.identity());
    return found == m_indexes.cend() ? std::nullopt : std::optional<qsizetype>{found->second};
  }
  [[nodiscard]] bool finished(const CommitNode& node) const {
    const auto index = indexOf(node);
    return index && m_plan.records[*index].status != TraversalStatus::Failed;
  }
  [[nodiscard]] CommitTraversalRecord seedRecord(const CommitNode& node, const std::optional<qsizetype> previous) const {
    CommitTraversalRecord record;
    if (previous)
      record = m_plan.records[*previous];
    else if (const auto old = m_history.find(node.identity()); old != m_history.end())
      record = old->second;
    record.node = node;
    record.error.clear();
    record.message = {};
    ++record.attempts;
    return record;
  }
  void restoreObservedHistory(CommitTraversalRecord& record, std::optional<qsizetype>& previous) const {
    if (previous) return;
    previous = indexOf(record.node);
    if (previous) {
      record.errorHistory = m_plan.records[*previous].errorHistory;
      record.attempts = m_plan.records[*previous].attempts + 1;
    } else if (const auto old = m_history.find(record.node.identity()); old != m_history.end()) {
      record.errorHistory = old->second.errorHistory;
      record.attempts = old->second.attempts + 1;
    }
  }
  void updateCounts(const CommitTraversalRecord& value, const int sign) {
    if (value.status == TraversalStatus::Failed)
      m_counts.failed += sign;
    else if (value.status == TraversalStatus::Succeeded) {
      if (container(value.node))
        m_counts.containers += sign;
      else
        m_counts.items += sign;
    }
  }
  void remember(CommitTraversalRecord record, const std::optional<qsizetype> previous) {
    if (!record.error.isEmpty()) record.errorHistory.append(record.error);
    if (previous) {
      updateCounts(m_plan.records[*previous], -1);
      m_indexes.erase(m_plan.records[*previous].node.identity());
      m_plan.records[*previous] = record;
      m_indexes.insert_or_assign(record.node.identity(), *previous);
    } else {
      m_indexes.insert_or_assign(record.node.identity(), m_plan.records.size());
      m_plan.records.append(record);
    }
    updateCounts(record, 1);
    m_counts.path = record.node.neutralDisplay();
    m_counts.kind = m_plan.request.target.kind;
    if (m_publish) m_publish(m_counts);
  }
  void reuseAlias(const qsizetype existing, const qsizetype previous) {
    if (existing == previous || m_retired.contains(previous)) return;
    auto& target = m_plan.records[existing];
    const auto& old = m_plan.records[previous];
    target.attempts = std::max(target.attempts, old.attempts);
    for (const auto& error : old.errorHistory)
      if (!target.errorHistory.contains(error)) target.errorHistory.append(error);
    if (!old.error.isEmpty() && !target.errorHistory.contains(old.error)) target.errorHistory.append(old.error);
    updateCounts(old, -1);
    m_indexes.erase(old.node.identity());
    // Retire superseded aliases in place instead of removing from plan.records
    // mid-traversal so outer frames keep stable indices across enumerateChildren().
    m_retired.insert(previous);
    m_counts.path = target.node.neutralDisplay();
    m_counts.kind = m_plan.request.target.kind;
    if (m_publish) m_publish(m_counts);
  }
  static void observeFailure(CommitTraversalRecord& record) {
    record.status = TraversalStatus::Failed;
    try {
      throw;
    } catch (const CommitFailureError& error) {
      record.message = error.message();
      record.error = QString::fromUtf8(error.what());
    } catch (const std::exception& error) {
      record.message = {};
      record.error = QString::fromUtf8(error.what());
    } catch (...) {
      record.message = {CommitMessageKind::UnknownError};
      record.error = QStringLiteral("The operation failed with an unknown error.");
    }
  }
  std::optional<CommitNode> discover(const CommitNode& candidate) {
    if (m_stop.stop_requested()) return std::nullopt;
    if (m_visited.contains(candidate.identity()) || finished(candidate)) {
      const auto existing = indexOf(candidate);
      return existing ? m_plan.records[*existing].node : candidate;
    }
    auto previous = indexOf(candidate);
    auto record = seedRecord(candidate, previous);
    try {
      validateCommitNodeText(candidate);
      const auto observed = m_source.inspect(candidate);
      if (!observed) throw CommitFailureError(std::errc::no_such_file_or_directory, {CommitMessageKind::TargetNotFound}, "The target no longer exists.");
      validateCommitNodeText(*observed);
      record.node = *observed;
      // Inspection can attach a volume identity to an unbound display path.
      // Check it before publishing or queueing a second alias of that object.
      if (record.node.identity() != candidate.identity() && (m_visited.contains(record.node.identity()) || finished(record.node))) {
        m_visited.insert(candidate.identity());
        if (previous) {
          if (const auto existing = indexOf(record.node)) reuseAlias(*existing, *previous);
        }
        return record.node;
      }
      restoreObservedHistory(record, previous);
      if (container(record.node) && !record.node.skip) {
        if (record.node.identity() != candidate.identity()) {
          m_visited.insert(candidate.identity());
          if (previous) {
            if (const auto existing = indexOf(record.node); existing && *existing != *previous) {
              reuseAlias(*existing, *previous);
            } else {
              // Re-key the unbound retry record to the bound container identity so
              // the main traversal loop updates it in place instead of appending a duplicate.
              auto& prior = m_plan.records[*previous];
              m_indexes.erase(prior.node.identity());
              prior.node = record.node;
              m_indexes.insert_or_assign(prior.node.identity(), *previous);
            }
          }
        }
        m_pending.append(PendingNode{record.node, Observation::Available});
        return record.node;
      }
      record.status = record.node.skip ? TraversalStatus::Skipped : TraversalStatus::Succeeded;
      record.error = record.node.skip ? neutralCommitSkip(record.node) : QString{};
    } catch (...) {
      observeFailure(record);
    }
    if (m_stop.stop_requested()) return std::nullopt;
    const auto resolved = record.node;
    m_visited.insert(candidate.identity());
    m_visited.insert(resolved.identity());
    remember(std::move(record), previous);
    return resolved;
  }
  void reportCaseCollision(DirectoryCollisionState& state, const ObservedSibling& existingSibling, const CommitNode& incoming, const QString& incomingLeaf) {
    const CommitMessage collisionMessage{CommitMessageKind::DirectoryCaseCollision, existingSibling.leaf, incomingLeaf};
    const QString error =
        QStringLiteral("Multiple entries in this directory differ only in letter case (%1 and %2) and cannot be committed unambiguously by UWF.")
            .arg(existingSibling.leaf, incomingLeaf);
    if (state.error.isEmpty()) {
      state.error = error;
      state.message = collisionMessage;
    }
    const auto incomingIdentity = incoming.identity();
    m_pending.removeIf([&](const PendingNode& queued) {
      const auto queuedIdentity = queued.node.identity();
      return queuedIdentity == existingSibling.resolvedIdentity || queuedIdentity == incomingIdentity;
    });
    auto existing = indexOf(existingSibling.node);
    if (!existing) existing = indexOf(incoming);
    CommitTraversalRecord failedRecord = existing ? m_plan.records[*existing] : seedRecord(existingSibling.node, std::nullopt);
    failedRecord.status = TraversalStatus::Failed;
    failedRecord.error = error;
    failedRecord.message = collisionMessage;
    m_visited.insert(incomingIdentity);
    m_visited.insert(existingSibling.resolvedIdentity);
    m_visited.insert(failedRecord.node.identity());
    remember(std::move(failedRecord), existing);
  }
  void handleDirectoryChild(DirectoryCollisionState& state, const CommitNode& child) {
    if (m_stop.stop_requested()) return;
    if (child.kind != CommitTargetKind::File && child.kind != CommitTargetKind::Folder) {
      (void)discover(child);
      return;
    }
    const auto childIdentity = child.identity();
    const auto childLeaf = exactLeafName(child);
    if (const auto found = state.observedSiblings.find(childIdentity); found != state.observedSiblings.end()) {
      if (found->second.leaf != childLeaf) {
        reportCaseCollision(state, found->second, child, childLeaf);
        return;
      }
    }
    const auto resolved = discover(child);
    if (!resolved || m_stop.stop_requested()) return;
    const auto resolvedIdentity = resolved->identity();
    if (const auto found = state.observedSiblings.find(resolvedIdentity); found != state.observedSiblings.end()) {
      if (found->second.leaf != childLeaf) {
        reportCaseCollision(state, found->second, *resolved, childLeaf);
        return;
      }
    } else {
      const ObservedSibling entry{*resolved, childLeaf, resolvedIdentity};
      state.observedSiblings.try_emplace(childIdentity, entry);
      state.observedSiblings.try_emplace(resolvedIdentity, entry);
    }
  }
  void processPendingNode(const PendingNode& pendingNode) {
    const auto& candidate = pendingNode.node;
    if (m_visited.contains(candidate.identity()) || finished(candidate)) return;
    m_visited.insert(candidate.identity());
    auto previous = indexOf(candidate);
    auto record = seedRecord(candidate, previous);
    try {
      validateCommitNodeText(candidate);
      const auto selected = pendingNode.observation == Observation::Retry && candidate.fileTarget ? bindFileCommitTarget(m_source, candidate) : candidate;
      const auto observed = pendingNode.observation == Observation::Available ? std::optional{selected} : m_source.inspect(selected);
      if (!observed) throw CommitFailureError(std::errc::no_such_file_or_directory, {CommitMessageKind::TargetNotFound}, "The target no longer exists.");
      validateCommitNodeText(*observed);
      const bool matchesRoot =
          equalObjectNames(observed->path, m_request.target.path) && equalObjectNames(observed->valueName, m_request.target.valueName) &&
          (observed->kind == m_request.target.kind || ((observed->kind == CommitTargetKind::File || observed->kind == CommitTargetKind::Folder) &&
                                                       (m_request.target.kind == CommitTargetKind::File || m_request.target.kind == CommitTargetKind::Folder)));
      if (matchesRoot && m_request.expectedKind && !observed->skip && observed->kind != *m_request.expectedKind) {
        const bool expectedFolder = *m_request.expectedKind == CommitTargetKind::Folder;
        throw CommitFailureError(
            expectedFolder ? std::errc::not_a_directory : std::errc::is_a_directory,
            {expectedFolder ? CommitMessageKind::DirectoryTypeChanged : CommitMessageKind::FileTypeChanged},
            expectedFolder ? "The staged folder now refers to a different path type." : "The staged file now refers to a different path type.");
      }
      record.node = *observed;
      if (record.node.identity() != candidate.identity() && (m_visited.contains(record.node.identity()) || finished(record.node))) {
        if (previous) {
          if (const auto existing = indexOf(record.node)) reuseAlias(*existing, *previous);
        }
        return;
      }
      restoreObservedHistory(record, previous);
      m_visited.insert(record.node.identity());
      if (matchesRoot) m_plan.request.target = record.node;
      if (record.node.skip) {
        record.status = TraversalStatus::Skipped;
        record.error = neutralCommitSkip(record.node);
      } else {
        DirectoryCollisionState collisions;
        if (record.node.kind == CommitTargetKind::Folder) {
          record.error = m_source.enumerateChildren(record.node, m_stop, [&](const CommitNode& child) { handleDirectoryChild(collisions, child); });
        } else {
          record.error = m_source.enumerateChildren(record.node, m_stop, [&](const CommitNode& child) { (void)discover(child); });
        }
        if (record.error.isEmpty() && !collisions.error.isEmpty()) {
          record.error = collisions.error;
          record.message = collisions.message;
        }
        record.status = record.error.isEmpty() ? TraversalStatus::Succeeded : TraversalStatus::Failed;
      }
    } catch (...) {
      observeFailure(record);
    }
    if (m_stop.stop_requested()) return;
    remember(std::move(record), previous);
  }

  const CommitRequest& m_request;
  const CommitTraversalSource& m_source;
  CommitPlan m_plan;
  std::stop_token m_stop;
  const CommitPreparationProgress& m_publish;
  std::map<CommitNodeIdentity, CommitTraversalRecord> m_history;
  std::map<CommitNodeIdentity, qsizetype> m_indexes;
  QList<PendingNode> m_pending;
  std::set<CommitNodeIdentity> m_visited;
  std::set<qsizetype> m_retired;
  CommitTraversalProgress m_counts;
};
}  // namespace

CommitPlan prepareCommit(const CommitRequest& request, const CommitTraversalSource& source, CommitPlan plan, const std::stop_token stop,
                         const CommitPreparationProgress& publish) {
  return CommitTraversalRunner(request, source, std::move(plan), stop, publish).run();
}
}  // namespace uwf::app
