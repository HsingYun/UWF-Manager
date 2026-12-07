// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/commit/CommitWorkflow.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <utility>

#include "application/commit/CommitPlanner.h"
#include "application/commit/CommitTarget.h"
#include "application/commit/contracts/CommitTraversalSource.h"
#include "application/paths/ExclusionCoverage.h"
#include "application/paths/PathPolicy.h"
#include "domain/uwf/contracts/Types.h"
#include "domain/uwf/policies/CommitPolicy.h"

namespace uwf::app {
namespace {
QStringList toExclusionStrings(const std::vector<std::string>& entries) {
  QStringList result;
  result.reserve(static_cast<qsizetype>(entries.size()));
  for (const auto& entry : entries) result.append(QString::fromStdString(entry));
  return result;
}
class CommitAdmissionSource final : public CommitTraversalSource {
 public:
  CommitAdmissionSource(const CommitTraversalSource& source, QStringList exclusions, const bool registry, const bool alreadyPersistent = false)
      : m_source(source), m_exclusions(std::move(exclusions)), m_registry(registry), m_alreadyPersistent(alreadyPersistent) {}
  [[nodiscard]] std::optional<CommitNode> inspect(const CommitNode& node) const override {
    const auto selected = m_registry || node.fileTarget ? node : bindFileCommitTarget(m_source, node);
    if (!m_registry) validateFileCommitTarget(*selected.fileTarget);
    if (m_alreadyPersistent) {
      auto observed = m_source.inspect(selected);
      if (observed && !observed->skip) observed->skip = {CommitSkipReason::AlreadyPersistent, {}};
      return observed;
    }
    if (m_registry && !core::preservesRegistryCommitTarget(node.path.toStdString()))
      throw CommitFailureError(std::errc::operation_not_supported, {CommitMessageKind::RegistryTargetNotPreserved},
                               "UWF cannot preserve the exact registry target for this key.");
    const auto hit =
        m_registry ? registryCommitSkipExclusion(m_exclusions, node.path) : rawFileCommitSkipExclusion(m_exclusions, selected.fileTarget->relativePath);
    if (hit.isEmpty()) {
      auto observed = m_source.inspect(selected);
      if (observed && !m_registry) observed->fileTarget = selected.fileTarget;
      return observed;
    }
    auto skipped = selected;
    skipped.skip = {CommitSkipReason::Excluded, hit};
    return skipped;
  }
  [[nodiscard]] QString enumerateChildren(const CommitNode& node, std::stop_token stop, const CommitNodeVisitor& discover) const override {
    return m_source.enumerateChildren(node, stop, discover);
  }
  [[nodiscard]] bool exists(const CommitNode& node) const override { return m_source.exists(node); }
  [[nodiscard]] std::string driveLetterForPath(const QString& path) const override { return m_source.driveLetterForPath(path); }
  [[nodiscard]] std::string driveLetterForPath(const QString& path, const FileCommitTarget& target) const override {
    return m_source.driveLetterForPath(path, target);
  }
  [[nodiscard]] FileCommitTarget resolveFileTarget(const QString& path) const override { return m_source.resolveFileTarget(path); }

 private:
  const CommitTraversalSource& m_source;
  QStringList m_exclusions;
  bool m_registry;
  bool m_alreadyPersistent;
};
class PreparedCommitBackend final : public CommitBackend {
 public:
  PreparedCommitBackend(std::shared_ptr<UwfMaintenanceRepository> repository, std::shared_ptr<const CommitTraversalSource> source)
      : m_repository(std::move(repository)), m_source(std::move(source)) {}
  CommitPlan prepare(const CommitRequest& request, CommitPlan previous, const std::stop_token stop, const CommitPreparationProgress& progress) override {
    if (stop.stop_requested()) {
      previous.canceled = true;
      return previous;
    }
    m_volume.reset();
    m_registry.reset();
    m_knownValues.clear();
    validateCommitNodeText(request.target);
    const bool registry = request.target.kind == CommitTargetKind::RegistryKey || request.target.kind == CommitTargetKind::RegistryValue;
    if (registry && request.operation == CommitOperation::DeleteAndPersist && request.target.kind == CommitTargetKind::RegistryValue &&
        request.target.valueName.isEmpty())
      throw OperationError(std::make_error_code(std::errc::operation_not_supported), "UWF cannot preserve an exact default-value deletion target");
    auto admittedRequest = request;
    // Re-traversal changes discovery intent, never the physical selection that
    // was already reviewed. Resolve the display path against its prior binding.
    if (!registry && previous.request.target.fileTarget) admittedRequest.target.fileTarget = previous.request.target.fileTarget;
    if (registry) {
      const auto requirement = request.operation == CommitOperation::DeleteAndPersist ? m_repository->registryDeletionCommitRequirement()
                                                                                      : m_repository->registryCommitRequirement();
      if (!requirement.requiresCommit) {
        if (request.operation == CommitOperation::DeleteAndPersist)
          throw CommitFailureError(std::errc::device_or_resource_busy, {CommitMessageKind::RegistryAlreadyPersistentDeletion},
                                   "Registry changes are already persistent; UWF cannot perform this deletion.");
        const CommitAdmissionSource source(*m_source, {}, true, true);
        return prepareCommit(request, source, std::move(previous), stop, progress);
      }
    }
    QStringList exclusions;
    if (registry) {
      const auto row = m_repository->prepareRegistryMaintenance();
      if (!row)
        throw CommitFailureError(std::errc::no_such_file_or_directory, {CommitMessageKind::RegistryFilterMissing},
                                 "No current-session registry filter record found.");
      m_registry = row;
      exclusions = toExclusionStrings(row->exclusions());
      const auto skipped = registryCommitSkipExclusion(exclusions, request.target.path);
      if (!skipped.isEmpty())
        throw CommitFailureError(std::errc::operation_not_permitted, {CommitMessageKind::RegistryExcluded, skipped},
                                 QStringLiteral("This key is in the registry exclusion list.\nExclusion: %1").arg(skipped).toStdString());
    } else {
      const auto selected = bindFileCommitTarget(*m_source, admittedRequest.target);
      if (request.operation == CommitOperation::DeleteAndPersist && paths::stripTrailingSeparators(selected.fileTarget->relativePath.toStdString()).empty())
        throw CommitFailureError(std::errc::operation_not_supported, {CommitMessageKind::VolumeRootDeletion}, "A volume root cannot be deleted.");
      if (request.expectedKind) {
        const auto observed = m_source->inspect(selected);
        if (observed && !observed->skip && observed->kind != *request.expectedKind) {
          const bool expectedFolder = *request.expectedKind == CommitTargetKind::Folder;
          throw CommitFailureError(
              expectedFolder ? std::errc::not_a_directory : std::errc::is_a_directory,
              {expectedFolder ? CommitMessageKind::DirectoryTypeChanged : CommitMessageKind::FileTypeChanged},
              expectedFolder ? "The staged folder now refers to a different path type." : "The staged file now refers to a different path type.");
        }
      }
      admittedRequest.target = selected;
      const auto& volumeId = selected.fileTarget->volumeId;
      if (!m_repository->fileCommitRequirement(volumeId).requiresCommit) {
        if (request.operation == CommitOperation::DeleteAndPersist)
          throw CommitFailureError(std::errc::device_or_resource_busy, {CommitMessageKind::FileAlreadyPersistentDeletion},
                                   "File changes are already persistent; UWF cannot perform this deletion.");
        const CommitAdmissionSource source(*m_source, {}, false, true);
        auto boundRequest = request;
        boundRequest.target = selected;
        return prepareCommit(boundRequest, source, std::move(previous), stop, progress);
      }
      const auto rows = m_repository->prepareVolumeTargets();
      const auto found = std::ranges::find_if(rows, [&](const auto& target) { return compat::normalizeVolumeId(target->volume().volumeName) == volumeId; });
      const auto row = found == rows.end() ? nullptr : *found;
      if (!row) {
        QString volumeLabel;
        if (const auto address = paths::splitVolumeFilePath(selected.path); address && !compat::parseVolumeId(address->volume))
          volumeLabel = QString::fromStdString(address->volume);
        if (volumeLabel.isEmpty()) {
          try {
            volumeLabel = QString::fromStdString(m_source->driveLetterForPath(selected.path, *selected.fileTarget));
          } catch (...) {
          }
        }
        if (volumeLabel.isEmpty()) volumeLabel = QString::fromStdString(volumeId);
        throw CommitFailureError(std::errc::no_such_file_or_directory, {CommitMessageKind::VolumeRecordMissing, volumeLabel},
                                 QStringLiteral("No current-session record found for volume %1.").arg(volumeLabel).toStdString());
      }
      m_volume = row;
      exclusions = toExclusionStrings(row->exclusions());
      {
        const auto skipped = rawFileCommitSkipExclusion(exclusions, selected.fileTarget->relativePath);
        if (!skipped.isEmpty())
          throw CommitFailureError(std::errc::operation_not_permitted, {CommitMessageKind::FileExcluded, skipped},
                                   QStringLiteral("This path is in the file exclusion list.\nExclusion: %1").arg(skipped).toStdString());
      }
    }
    CommitAdmissionSource source(*m_source, std::move(exclusions), registry);
    auto plan = prepareCommit(admittedRequest, source, std::move(previous), stop, progress);
    m_knownValues.clear();
    for (const auto& record : std::as_const(plan.records))
      if (record.status == TraversalStatus::Succeeded && record.node.kind == CommitTargetKind::RegistryValue)
        m_knownValues[record.node.path].insert(record.node.valueName);
    return plan;
  }
  CommitTargetResult execute(const CommitNode& node, const CommitOperation operation) override {
    validateCommitNodeText(node);
    CommitNode selected = node;
    auto validate = [&] {
      const bool fileTarget = node.kind == CommitTargetKind::File || node.kind == CommitTargetKind::Folder;
      if (fileTarget) {
        selected = bindFileCommitTarget(*m_source, node);
        if (!m_volume || compat::normalizeVolumeId(m_volume->volume().volumeName) != selected.fileTarget->volumeId)
          throw OperationError(std::make_error_code(std::errc::device_or_resource_busy), "The prepared UWF volume does not match the selected file");
      }
      const auto observed = m_source->inspect(selected);
      if (!observed || observed->kind != node.kind || observed->skip)
        throw std::runtime_error(fileTarget ? "The selected file or folder no longer exists or is not the expected type."
                                            : "The selected registry target no longer exists or is a symbolic link.");
      if (operation == CommitOperation::DeleteAndPersist) verifyDeletionContents(selected);
    };
    auto commit = [&](const CommitNode& target) -> WriteEffect {
      if (target.fileTarget) {
        if (operation == CommitOperation::Persist) return m_volume->commitFile(target.fileTarget->relativePath.toStdString());
        return m_volume->commitFileDeletion(target.fileTarget->relativePath.toStdString());
      }
      if (!m_registry) throw OperationError(std::make_error_code(std::errc::device_or_resource_busy), "The prepared UWF registry target is unavailable");
      if (operation == CommitOperation::Persist) return m_registry->commit(target.path.toStdString(), target.valueName.toStdString());
      return m_registry->commitDeletion(
          target.path.toStdString(), target.kind == CommitTargetKind::RegistryKey ? std::nullopt : std::optional<std::string>{target.valueName.toStdString()});
    };
    if (operation == CommitOperation::Persist) {
      decltype(nullptr) noProbe = nullptr;
      return executeCommitTarget(selected, selected.neutralDisplay(), operation, commit, noProbe, validate);
    }
    auto exists = [this](const CommitNode& target) { return m_source->exists(target); };
    return executeCommitTarget(selected, selected.neutralDisplay(), operation, commit, exists, validate);
  }

 private:
  void verifyDeletionContents(const CommitNode& target) const {
    if (target.kind != CommitTargetKind::Folder && target.kind != CommitTargetKind::RegistryKey) return;
    CommitMessageKind violationKind = CommitMessageKind::None;
    const char* neutralViolation = nullptr;
    std::stop_source stop;
    const auto enumerationError = m_source->enumerateChildren(target, stop.get_token(), [&](const CommitNode& child) {
      if (violationKind != CommitMessageKind::None) return;
      if (target.kind == CommitTargetKind::Folder) {
        violationKind = CommitMessageKind::FolderNotEmpty;
        neutralViolation = "The folder is not empty; unprocessed content has been retained.";
      } else if (child.kind == CommitTargetKind::RegistryKey) {
        violationKind = CommitMessageKind::RegistryKeyHasSubkeys;
        neutralViolation = "The registry key still has subkeys; unprocessed content has been retained.";
      } else {
        const auto known = m_knownValues.find(target.path);
        if (known == m_knownValues.end() || !known->second.contains(child.valueName)) {
          violationKind = CommitMessageKind::RegistryKeyHasNewValues;
          neutralViolation = "The registry key has new values; unprocessed content has been retained.";
        }
      }
      if (violationKind != CommitMessageKind::None) stop.request_stop();
    });
    if (violationKind != CommitMessageKind::None) throw CommitFailureError(std::errc::directory_not_empty, {violationKind}, neutralViolation);
    if (!enumerationError.isEmpty()) throw std::runtime_error(enumerationError.toStdString());
  }
  std::shared_ptr<UwfMaintenanceRepository> m_repository;
  std::shared_ptr<const CommitTraversalSource> m_source;
  std::shared_ptr<UwfVolumeTarget> m_volume;
  std::shared_ptr<UwfRegistryMaintenanceTarget> m_registry;
  std::map<QString, std::set<QString, ObjectNameLess>, ObjectNameLess> m_knownValues;
};
}  // namespace
CommitBatchOutcome executeCommitBatch(const CommitBatchRequest& batch, const CommitBatchProgress& progress) {
  CommitBatchOutcome outcome;
  for (int index = 0; index < batch.total; ++index) {
    if (progress.continueAt && !progress.continueAt(index)) {
      outcome.untouched = batch.total - outcome.processed;
      break;
    }
    const QString display = batch.displayOf(index);
    if (progress.targetChanged) progress.targetChanged(index, display);
    auto result = batch.execute(index, display);
    if (progress.completed) progress.completed(result, display);
    ++outcome.processed;
  }
  return outcome;
}

CommitWorkflow::CommitWorkflow(std::shared_ptr<UwfMaintenanceRepository> repository, CommitInteraction interaction,
                               std::shared_ptr<const CommitTraversalSource> source)
    : m_repository(repository), m_interaction(std::move(interaction)), m_source(std::move(source)) {
  if (!m_repository || !m_source || !m_interaction.run) throw std::invalid_argument("commit workflow requires a repository, source and interaction");
}
void CommitWorkflow::run(const CommitOperation operation, const CommitTargetKind kind, const QString& path, const QString& valueName,
                         std::optional<FileCommitTarget> fileTarget, std::optional<CommitTargetKind> expectedKind) {
  if (path.isEmpty()) return;
  const bool registry = kind == CommitTargetKind::RegistryKey || kind == CommitTargetKind::RegistryValue;
  const QString target = registry ? paths::expandRegistryHive(path) : paths::windowsSeparators(path);
  const auto initialKind = !registry && expectedKind ? *expectedKind : kind;
  CommitRequest request{operation, {initialKind, target, valueName, {}, registry ? std::nullopt : std::move(fileTarget)}};
  if (!registry) request.expectedKind = expectedKind;
  m_interaction.run(std::move(request), std::make_shared<PreparedCommitBackend>(m_repository, m_source));
}
void CommitWorkflow::commitFilePath(const QString& path, std::optional<FileCommitTarget> fileTarget, std::optional<CommitTargetKind> expectedKind) {
  run(CommitOperation::Persist, CommitTargetKind::File, path, {}, std::move(fileTarget), expectedKind);
}
void CommitWorkflow::commitFileDeletionPath(const QString& path, std::optional<FileCommitTarget> fileTarget, std::optional<CommitTargetKind> expectedKind) {
  run(CommitOperation::DeleteAndPersist, CommitTargetKind::File, path, {}, std::move(fileTarget), expectedKind);
}
void CommitWorkflow::commitRegistryKey(const QString& key, const std::optional<QString>& valueName) {
  run(CommitOperation::Persist, valueName ? CommitTargetKind::RegistryValue : CommitTargetKind::RegistryKey, key, valueName.value_or(QString{}));
}
void CommitWorkflow::commitRegistryDeletionKey(const QString& key, const std::optional<QString>& valueName) {
  run(CommitOperation::DeleteAndPersist, valueName ? CommitTargetKind::RegistryValue : CommitTargetKind::RegistryKey, key, valueName.value_or(QString{}));
}
}  // namespace uwf::app
