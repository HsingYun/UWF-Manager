// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/staging/execution/FileStagingCommitter.h"

#include <QElapsedTimer>
#include <QScopeGuard>
#include <algorithm>
#include <exception>
#include <set>
#include <stdexcept>
#include <system_error>
#include <utility>
#include <vector>

#include "application/commit/CommitPlanner.h"
#include "application/commit/contracts/CommitTraversalSource.h"
#include "application/paths/ExclusionCoverage.h"
#include "application/paths/PathPolicy.h"
#include "application/staging/editing/FileStagingEntries.h"
#include "domain/uwf/contracts/Types.h"
#include "foundation/logging/Log.h"

namespace uwf::app {

namespace {

void throwIfStagingCanceled(const std::stop_token stop) {
  if (stop.stop_requested())
    throw OperationError(std::make_error_code(std::errc::operation_canceled), "File staging preparation was canceled", WriteEffect::None);
}

AutomaticCommitDisposition automaticCommitDisposition(const UwfMaintenanceRepository& repository, const std::string& volume) {
  const auto disposition = repository.automaticFileCommitDisposition(volume);
  if (disposition == AutomaticCommitDisposition::Unavailable)
    throw OperationError(std::make_error_code(std::errc::state_not_recoverable), "The automatic file commit state is unavailable");
  return disposition;
}

const char* failureKindName(const FileStagingCommitFailureKind kind) noexcept {
  switch (kind) {
    case FileStagingCommitFailureKind::InvalidPath:
      return "invalid-path";
    case FileStagingCommitFailureKind::ReparsePoint:
      return "reparse-point";
    case FileStagingCommitFailureKind::PathInspectionFailed:
      return "path-inspection-failed";
    case FileStagingCommitFailureKind::FileTypeChanged:
      return "file-type-changed";
    case FileStagingCommitFailureKind::DirectoryTypeChanged:
      return "directory-type-changed";
    case FileStagingCommitFailureKind::DirectoryEnumerationFailed:
      return "directory-enumeration-failed";
    case FileStagingCommitFailureKind::VolumeResolutionFailed:
      return "volume-resolution-failed";
    case FileStagingCommitFailureKind::VolumeRoot:
      return "volume-root";
    case FileStagingCommitFailureKind::ProviderFailure:
      return "provider-failure";
    case FileStagingCommitFailureKind::UnknownFailure:
      return "unknown-failure";
  }
  return "unknown-failure";
}

void recordFailure(QList<FileStagingCommitFailure>& failures, const QString& path, const FileStagingCommitFailureKind kind, const QString& detail = {},
                   std::optional<OperationFailure> operation = {}) {
  failures.append({path, kind, detail, operation});
  // Log each failure before summaries truncate it; logging must not abort the batch.
  try {
    UWF_LOG_E("staging") << "file staging item failed: path=" << path.toStdString() << " kind=" << failureKindName(kind) << " error=" << detail.toStdString();
  } catch (...) {
  }
}

struct VolumePlanPolicy {
  QStringList exclusions;
  bool exclusionsBypassWrites = false;
};
using VolumePlanPolicies = std::map<std::string, VolumePlanPolicy>;
ExclusionCoverage coverageOf(const VolumePlanPolicies& policies, const CommitNode& node) {
  if (!node.fileTarget) return {};
  const auto found = policies.find(node.fileTarget->volumeId);
  return found == policies.end() ? ExclusionCoverage{} : rawFileExclusionCoverage(found->second.exclusions, node.fileTarget->relativePath);
}
bool exclusionBypassConfirmed(const VolumePlanPolicies& policies, const CommitNode& node) {
  if (!node.fileTarget) return false;
  const auto found = policies.find(node.fileTarget->volumeId);
  return found != policies.end() && found->second.exclusionsBypassWrites;
}
class StagingTraversalSource final : public CommitTraversalSource {
 public:
  StagingTraversalSource(const CommitTraversalSource& files, const VolumePlanPolicies& policies) : m_policies(policies), m_files(files) {}
  bool exists(const CommitNode& target) const override { return m_files.exists(target); }
  std::string driveLetterForPath(const QString& path) const override { return m_files.driveLetterForPath(path); }
  std::string driveLetterForPath(const QString& path, const FileCommitTarget& target) const override { return m_files.driveLetterForPath(path, target); }
  FileCommitTarget resolveFileTarget(const QString& path) const override { return m_files.resolveFileTarget(path); }
  std::optional<CommitNode> inspect(const CommitNode& target) const override {
    const auto selected = target.fileTarget ? target : bindFileCommitTarget(m_files, target);
    validateFileCommitTarget(*selected.fileTarget);
    const auto coverage = coverageOf(m_policies, selected);
    const auto recordRejection = [&](const ExclusionCommitAction action) {
      m_exclusionRejections.insert_or_assign(target.identity(), action);
      m_exclusionRejections.insert_or_assign(selected.identity(), action);
    };
    switch (coverage.commitAction(exclusionBypassConfirmed(m_policies, selected))) {
      case ExclusionCommitAction::Commit: {
        auto observed = m_files.inspect(selected);
        if (observed) observed->fileTarget = selected.fileTarget;
        return observed;
      }
      case ExclusionCommitAction::SkipBypassed: {
        auto skipped = selected;
        skipped.skip = {CommitSkipReason::Excluded, coverage.directWriteExclusion};
        return skipped;
      }
      case ExclusionCommitAction::UnreliableCommit:
        recordRejection(ExclusionCommitAction::UnreliableCommit);
        throw std::runtime_error(coverage.unreliableCommitReason().toStdString());
      case ExclusionCommitAction::UnconfirmedBypass:
        recordRejection(ExclusionCommitAction::UnconfirmedBypass);
        throw OperationError(std::make_error_code(std::errc::state_not_recoverable), ExclusionCoverage::unconfirmedBypassReason().toStdString());
    }
    return {};
  }
  QString enumerateChildren(const CommitNode& target, std::stop_token stop, const CommitNodeVisitor& discover) const override {
    return m_files.enumerateChildren(target, stop, discover);
  }
  [[nodiscard]] std::optional<ExclusionCommitAction> exclusionRejection(const CommitNode& node) const {
    const auto found = m_exclusionRejections.find(node.identity());
    return found == m_exclusionRejections.end() ? std::nullopt : std::optional{found->second};
  }

 private:
  const VolumePlanPolicies& m_policies;
  const CommitTraversalSource& m_files;
  mutable std::map<CommitNodeIdentity, ExclusionCommitAction> m_exclusionRejections;
};

void mergeVolumeTargets(std::vector<std::shared_ptr<UwfVolumeTarget>>& destination, std::vector<std::shared_ptr<UwfVolumeTarget>> source) {
  for (auto& target : source)
    if (std::ranges::none_of(destination, [&](const auto& existing) {
          return compat::normalizeVolumeId(existing->volume().volumeName) == compat::normalizeVolumeId(target->volume().volumeName);
        }))
      destination.push_back(std::move(target));
}

std::shared_ptr<UwfVolumeTarget> findOrRefreshVolumeTarget(std::vector<std::shared_ptr<UwfVolumeTarget>>& targets, const UwfMaintenanceRepository& repository,
                                                           const std::string& id) {
  const auto lookup = [&] {
    const auto found = std::ranges::find_if(targets, [&](const auto& target) { return compat::normalizeVolumeId(target->volume().volumeName) == id; });
    return found == targets.end() ? nullptr : *found;
  };
  if (auto existing = lookup()) return existing;
  mergeVolumeTargets(targets, repository.prepareVolumeTargets());
  return lookup();
}

}  // namespace

FileStagingCommitter::FileStagingCommitter(std::shared_ptr<UwfMaintenanceRepository> repository, std::shared_ptr<const CommitTraversalSource> source)
    : m_repository(repository), m_source(std::move(source)) {
  if (!m_repository || !m_source) throw std::invalid_argument("file staging requires a repository and traversal source");
}

FileStagingCommitPlan FileStagingCommitter::plan(const QList<app::FileStagingEntry>& entries, const std::stop_token stopToken) const {
  throwIfStagingCanceled(stopToken);
  FileStagingCommitPlan result;
  QList<app::FileStagingEntry> candidates;
  for (const auto& entry : entries) {
    if (!app::isAbsoluteLocalFileStagingPath(entry.path)) {
      recordFailure(result.m_failures, entry.path, FileStagingCommitFailureKind::InvalidPath);
      continue;
    }
    candidates.append(entry);
  }
  if (candidates.isEmpty()) return result;

  QList<CommitNode> pendingEntries;
  VolumePlanPolicies volumePolicies;
  for (const auto& entry : candidates) {
    throwIfStagingCanceled(stopToken);
    CommitNode selected{entry.kind == FileStagingKind::Directory ? CommitTargetKind::Folder : CommitTargetKind::File, entry.path, {}, {}, entry.fileTarget};
    try {
      selected = bindFileCommitTarget(*m_source, std::move(selected));
    } catch (const std::exception& error) {
      recordFailure(result.m_failures, entry.path, FileStagingCommitFailureKind::VolumeResolutionFailed, QString::fromUtf8(error.what()),
                    operationFailure(error, WriteEffect::None));
      continue;
    }
    const auto& id = selected.fileTarget->volumeId;
    if (automaticFileCommitPaused(automaticCommitDisposition(*m_repository, id))) {
      result.m_pausedTargets.append(std::move(selected));
      continue;
    }
    result.m_selectedTargets.append(selected);
    const auto requirement = m_repository->fileCommitRequirement(id);
    if (!requirement.requiresCommit) {
      result.m_persistentTargets.append(selected);
      ++result.m_skippedEntries;
      continue;
    }
    if (!requirement.exclusionsBypassWrites && result.m_exclusionSkippedVolumes.contains(id))
      throw OperationError(std::make_error_code(std::errc::state_not_recoverable), ExclusionCoverage::unconfirmedBypassReason().toStdString());
    const auto volume = findOrRefreshVolumeTarget(result.m_volumes, *m_repository, id);
    if (!volume || !volume->volume().isProtected) throw std::runtime_error("The UWF inventory disagrees with the selected volume protection");
    auto [policyIt, inserted] = volumePolicies.try_emplace(id);
    if (inserted) {
      const auto raw = volume->exclusions();
      policyIt->second.exclusions.reserve(static_cast<qsizetype>(raw.size()));
      for (const auto& pattern : raw) policyIt->second.exclusions.append(QString::fromStdString(pattern));
      policyIt->second.exclusionsBypassWrites = requirement.exclusionsBypassWrites;
    } else {
      policyIt->second.exclusionsBypassWrites = policyIt->second.exclusionsBypassWrites && requirement.exclusionsBypassWrites;
    }
    const auto coverage = coverageOf(volumePolicies, selected);
    switch (coverage.commitAction(policyIt->second.exclusionsBypassWrites)) {
      case ExclusionCommitAction::SkipBypassed:
        result.m_exclusionSkippedVolumes.insert(id);
        ++result.m_skippedEntries;
        continue;
      case ExclusionCommitAction::UnconfirmedBypass:
        recordFailure(result.m_failures, entry.path, FileStagingCommitFailureKind::ProviderFailure, ExclusionCoverage::unconfirmedBypassReason(),
                      OperationFailure{OperationFailureKind::Unavailable, WriteEffect::None, {}});
        continue;
      case ExclusionCommitAction::UnreliableCommit:
        recordFailure(result.m_failures, entry.path, FileStagingCommitFailureKind::ProviderFailure, coverage.unreliableCommitReason());
        continue;
      case ExclusionCommitAction::Commit:
        break;
    }
    pendingEntries.append(std::move(selected));
  }

  std::set<ObjectIdentity> seenTargets;
  QElapsedTimer elapsed;
  elapsed.start();
  std::size_t visited = 0;
  constexpr qint64 kProgressLogIntervalMs = 10'000;
  constexpr std::size_t kProgressLogCheckStride = 1024;
  qint64 nextProgressMs = kProgressLogIntervalMs;
  UWF_LOG_I("staging") << "file staging scan started: entries=" << pendingEntries.size() << " exclusions=" << volumePolicies.size();
  const auto addFile = [&](CommitNode node, const bool excluded) {
    const QString path = paths::normalize(node.path);
    node.path = path;
    const auto identity = ObjectIdentity(fileStagingObjectPath({FileStagingKind::File, path, node.fileTarget}));
    if (seenTargets.contains(identity)) return;
    seenTargets.insert(identity);
    if (excluded) {
      result.m_excludedTargets.append(node);
      ++result.m_skippedFiles;
      return;
    }
    result.m_files.append(std::move(node));
  };

  for (const auto& entry : std::as_const(pendingEntries)) {
    throwIfStagingCanceled(stopToken);

    const QString path = paths::normalize(entry.path);
    QElapsedTimer entryElapsed;
    const auto filesBefore = seenTargets.size();
    if (entry.kind == CommitTargetKind::Folder) {
      entryElapsed.start();
      UWF_LOG_I("staging") << "scanning staged directory: path=" << path.toStdString();
    }
    const auto logEntryCompletion = qScopeGuard([&] {
      if (entry.kind == CommitTargetKind::Folder) {
        UWF_LOG_I("staging") << "staged directory scanned: path=" << path.toStdString() << " discoveredFiles=" << seenTargets.size() - filesBefore
                             << " elapsedMs=" << entryElapsed.elapsed();
      }
    });
    std::optional<CommitNode> node;
    try {
      const auto bound = bindFileCommitTarget(*m_source, entry);
      node = m_source->inspect(bound);
      if (node) node->fileTarget = bound.fileTarget;
    } catch (const std::exception& error) {
      recordFailure(result.m_failures, path, FileStagingCommitFailureKind::PathInspectionFailed, QString::fromUtf8(error.what()),
                    operationFailure(error, WriteEffect::None));
      continue;
    }
    if (!node) {
      ++result.m_skippedEntries;
      continue;
    }
    if (node->skip) {
      recordFailure(result.m_failures, path, FileStagingCommitFailureKind::ReparsePoint);
      continue;
    }

    if (entry.kind == CommitTargetKind::File) {
      if (node->kind != CommitTargetKind::File) {
        recordFailure(result.m_failures, path, FileStagingCommitFailureKind::FileTypeChanged);
        continue;
      }
      const auto coverage = coverageOf(volumePolicies, *node);
      switch (coverage.commitAction(exclusionBypassConfirmed(volumePolicies, *node))) {
        case ExclusionCommitAction::UnconfirmedBypass:
          recordFailure(result.m_failures, path, FileStagingCommitFailureKind::ProviderFailure, ExclusionCoverage::unconfirmedBypassReason(),
                        OperationFailure{OperationFailureKind::Unavailable, WriteEffect::None, {}});
          continue;
        case ExclusionCommitAction::UnreliableCommit:
          recordFailure(result.m_failures, path, FileStagingCommitFailureKind::ProviderFailure, coverage.unreliableCommitReason());
          continue;
        case ExclusionCommitAction::SkipBypassed:
          result.m_exclusionSkippedVolumes.insert(node->fileTarget->volumeId);
          addFile(*node, true);
          continue;
        case ExclusionCommitAction::Commit:
          addFile(*node, false);
          continue;
      }
    }

    if (node->kind != CommitTargetKind::Folder) {
      recordFailure(result.m_failures, path, FileStagingCommitFailureKind::DirectoryTypeChanged);
      continue;
    }
    if (node->fileTarget->relativePath == QStringLiteral("\\")) {
      recordFailure(result.m_failures, path, FileStagingCommitFailureKind::VolumeRoot);
      continue;
    }

    const StagingTraversalSource traversalSource(*m_source, volumePolicies);
    const auto prepared = prepareCommit({CommitOperation::Persist, *node}, traversalSource, {}, stopToken, [&](const CommitTraversalProgress& progress) {
      ++visited;
      if (visited % kProgressLogCheckStride == 0 && elapsed.elapsed() >= nextProgressMs) {
        UWF_LOG_I("staging") << "file staging scan progress: visited=" << visited << " files=" << seenTargets.size() << " elapsedMs=" << elapsed.elapsed()
                             << " path=" << progress.path.toStdString();
        nextProgressMs = elapsed.elapsed() + kProgressLogIntervalMs;
      }
    });
    throwIfStagingCanceled(stopToken);
    for (const auto& record : prepared.records) {
      if (record.status == TraversalStatus::Succeeded && record.node.kind == CommitTargetKind::File)
        addFile(record.node, false);
      else if (record.status == TraversalStatus::Skipped && record.node.skip.reason == CommitSkipReason::Excluded) {
        if (record.node.fileTarget) result.m_exclusionSkippedVolumes.insert(record.node.fileTarget->volumeId);
        if (record.node.kind == CommitTargetKind::File)
          addFile(record.node, true);
        else
          result.m_excludedTargets.append(record.node);
      } else if (record.status == TraversalStatus::Skipped) {
        recordFailure(result.m_failures, record.node.path, FileStagingCommitFailureKind::ReparsePoint);
      } else if (record.status == TraversalStatus::Failed) {
        if (const auto rejection = traversalSource.exclusionRejection(record.node)) {
          recordFailure(result.m_failures, record.node.path, FileStagingCommitFailureKind::ProviderFailure, record.error,
                        *rejection == ExclusionCommitAction::UnconfirmedBypass
                            ? std::optional{OperationFailure{OperationFailureKind::Unavailable, WriteEffect::None, {}}}
                            : std::nullopt);
          continue;
        }
        // Disappearance is an idempotent skip; access/enumeration failures remain explicit.
        try {
          if (!m_source->exists(record.node)) continue;
        } catch (...) {
        }
        recordFailure(result.m_failures, record.node.path, FileStagingCommitFailureKind::DirectoryEnumerationFailed, record.error);
      }
    }
  }

  throwIfStagingCanceled(stopToken);
  result.m_discoveredFiles = static_cast<std::size_t>(result.m_files.size()) + result.m_skippedFiles;
  UWF_LOG_I("staging") << "file staging scan ended: visited=" << visited << " files=" << result.m_files.size() << " failures=" << result.m_failures.size()
                       << " elapsedMs=" << elapsed.elapsed();
  return result;
}

FileStagingCommitOperation::FileStagingCommitOperation(std::shared_ptr<UwfMaintenanceRepository> repository,
                                                       std::shared_ptr<const CommitTraversalSource> source, FileStagingCommitPlan plan,
                                                       const bool includeProposal)
    : m_repository(std::move(repository)), m_source(std::move(source)), m_volumes(std::move(plan.m_volumes)) {
  m_result.discoveredFiles = plan.m_discoveredFiles;
  m_result.skippedFiles = plan.m_skippedFiles;
  m_result.skippedEntries = plan.m_skippedEntries;
  m_result.automaticCommit = plan.m_automaticCommit;
  m_result.failures = std::move(plan.m_failures);
  const auto requireDisposition = [&](const std::string& volumeId) -> AutomaticCommitDisposition {
    const auto found = plan.m_dispositions.find(volumeId);
    if (found == plan.m_dispositions.end()) throw std::logic_error("A prepared staging target has no revalidated volume disposition");
    return found->second;
  };
  const auto includeScope = [&](const CommitNode& selected) {
    if (includeProposal && selected.fileTarget) m_proposal.scopes.emplace_back(selected.identity(), requireDisposition(selected.fileTarget->volumeId));
  };
  std::set<decltype(std::declval<CommitNode>().identity())> pausedIdentities;
  for (const auto& selected : std::as_const(plan.m_pausedTargets)) {
    includeScope(selected);
    pausedIdentities.emplace(selected.identity());
  }
  for (const auto& selected : std::as_const(plan.m_selectedTargets)) {
    includeScope(selected);
    if (selected.fileTarget && automaticFileCommitPaused(requireDisposition(selected.fileTarget->volumeId))) {
      pausedIdentities.emplace(selected.identity());
    }
  }
  if (includeProposal)
    for (const auto& excluded : std::as_const(plan.m_excludedTargets)) includeScope(excluded);
  m_result.pausedEntries = pausedIdentities.size();
  for (auto& file : plan.m_files) {
    if (!file.fileTarget) throw std::logic_error("A prepared staging file has no bound volume");
    const auto disposition = requireDisposition(file.fileTarget->volumeId);
    if (automaticFileCommitPaused(disposition))
      ++m_result.pausedFiles;
    else if (disposition == AutomaticCommitDisposition::AlreadyPersistent)
      ++m_result.skippedFiles;
    else
      m_files.append(std::move(file));
  }
  if (includeProposal) {
    m_proposal.files.reserve(static_cast<std::size_t>(m_files.size()));
    for (const auto& file : std::as_const(m_files)) m_proposal.files.push_back(file.identity());
    std::ranges::sort(m_proposal.scopes);
    m_proposal.scopes.erase(std::unique(m_proposal.scopes.begin(), m_proposal.scopes.end()), m_proposal.scopes.end());
    std::ranges::sort(m_proposal.files);
  }
}

QString FileStagingCommitOperation::advance(const std::stop_token stop) {
  if (finished()) throw std::logic_error("cannot advance a completed file staging operation");

  if (stop.stop_requested())
    throw OperationError(std::make_error_code(std::errc::operation_canceled), "File staging commit was canceled", m_result.writeEffect());
  const auto selected = m_files.at(m_nextFile);
  const QString path = selected.path;
  ++m_nextFile;

  std::optional<CommitNode> node;
  try {
    const auto bound = bindFileCommitTarget(*m_source, selected);
    const auto disposition = automaticCommitDisposition(*m_repository, bound.fileTarget->volumeId);
    m_result.automaticCommit.include(disposition);
    if (automaticFileCommitPaused(disposition)) {
      ++m_result.pausedFiles;
      return path;
    }
    node = m_source->inspect(bound);
    if (node) node->fileTarget = bound.fileTarget;
  } catch (const std::exception& error) {
    recordFailure(m_result.failures, path, FileStagingCommitFailureKind::PathInspectionFailed, QString::fromUtf8(error.what()),
                  operationFailure(error, WriteEffect::None));
    return path;
  }
  if (!node) {
    ++m_result.skippedFiles;
    return path;
  }
  if (node->skip) {
    recordFailure(m_result.failures, path, FileStagingCommitFailureKind::ReparsePoint);
    return path;
  }
  if (node->kind != CommitTargetKind::File) {
    recordFailure(m_result.failures, path, FileStagingCommitFailureKind::FileTypeChanged);
    return path;
  }

  const auto& id = node->fileTarget->volumeId;
  const auto found = std::ranges::find_if(m_volumes, [&](const auto& target) { return compat::normalizeVolumeId(target->volume().volumeName) == id; });
  const auto volume = found == m_volumes.end() ? nullptr : *found;
  if (!volume || !volume->volume().isProtected) {
    recordFailure(m_result.failures, path, FileStagingCommitFailureKind::ProviderFailure, QStringLiteral("The prepared UWF volume is unavailable"));
    return path;
  }

  bool dispatched = false;
  try {
    if (!m_repository->fileCommitRequirement(id).requiresCommit) {
      ++m_result.skippedFiles;
      return path;
    }
    dispatched = true;
    m_result.effect = combineWriteEffects(m_result.effect, volume->commitFile(node->fileTarget->relativePath.toStdString()));
    ++m_result.committedFiles;
  } catch (const std::exception& error) {
    recordFailure(m_result.failures, path, FileStagingCommitFailureKind::ProviderFailure, QString::fromUtf8(error.what()),
                  operationFailure(error, dispatched ? WriteEffect::Uncertain : WriteEffect::None));
  } catch (...) {
    recordFailure(m_result.failures, path, FileStagingCommitFailureKind::UnknownFailure, {},
                  OperationFailure{OperationFailureKind::Failed, dispatched ? WriteEffect::Uncertain : WriteEffect::None, {}});
  }

  return path;
}

FileStagingCommitOperation FileStagingCommitter::revalidate(FileStagingCommitPlan& plan, const std::stop_token stop, const bool includeProposal) const {
  throwIfStagingCanceled(stop);
  // Build the revalidated plan in a local copy so a read/scan failure or
  // cancellation leaves the caller's existing plan intact.
  FileStagingCommitPlan updated = plan;
  std::set<ObjectIdentity> resolutionFailedPaths;
  std::set<CommitNodeIdentity> failedTargetIdentities;
  for (const auto& failure : std::as_const(updated.m_failures))
    if (failure.kind == FileStagingCommitFailureKind::VolumeResolutionFailed) resolutionFailedPaths.emplace(paths::normalize(failure.path));
  const auto tryBindTarget = [&](const CommitNode& selected) -> std::optional<CommitNode> {
    try {
      return bindFileCommitTarget(*m_source, selected);
    } catch (const OperationError& error) {
      // A path rebound to another volume invalidates the reviewed target identity
      // and must force re-review rather than certifying an all-skipped plan.
      if (error.failureKind() == OperationFailureKind::Conflict) throw;
      failedTargetIdentities.emplace(selected.identity());
      if (resolutionFailedPaths.emplace(paths::normalize(selected.path)).second)
        recordFailure(updated.m_failures, selected.path, FileStagingCommitFailureKind::VolumeResolutionFailed, QString::fromUtf8(error.what()),
                      operationFailure(error, WriteEffect::None));
      return std::nullopt;
    } catch (const std::exception& error) {
      failedTargetIdentities.emplace(selected.identity());
      if (resolutionFailedPaths.emplace(paths::normalize(selected.path)).second)
        recordFailure(updated.m_failures, selected.path, FileStagingCommitFailureKind::VolumeResolutionFailed, QString::fromUtf8(error.what()),
                      operationFailure(error, WriteEffect::None));
      return std::nullopt;
    }
  };
  QList<FileStagingEntry> resumed;
  const auto persistent = std::exchange(updated.m_persistentTargets, {});
  for (const auto& selected : persistent) {
    auto bound = tryBindTarget(selected);
    if (!bound) {
      --updated.m_skippedEntries;
      updated.m_selectedTargets.removeIf([&](const auto& target) { return target.identity() == selected.identity(); });
      continue;
    }
    const auto disposition = automaticCommitDisposition(*m_repository, bound->fileTarget->volumeId);
    if (disposition == AutomaticCommitDisposition::AlreadyPersistent) {
      updated.m_persistentTargets.append(std::move(*bound));
      continue;
    }
    --updated.m_skippedEntries;
    updated.m_selectedTargets.removeIf([&](const auto& target) { return target.identity() == selected.identity(); });
    if (automaticFileCommitPaused(disposition))
      updated.m_pausedTargets.append(std::move(*bound));
    else
      resumed.append({bound->kind == CommitTargetKind::Folder ? FileStagingKind::Directory : FileStagingKind::File, bound->path, bound->fileTarget});
  }
  const auto paused = std::exchange(updated.m_pausedTargets, {});
  for (const auto& selected : paused) {
    auto bound = tryBindTarget(selected);
    if (!bound) continue;
    if (automaticFileCommitPaused(automaticCommitDisposition(*m_repository, bound->fileTarget->volumeId)))
      updated.m_pausedTargets.append(std::move(*bound));
    else
      resumed.append({bound->kind == CommitTargetKind::Folder ? FileStagingKind::Directory : FileStagingKind::File, bound->path, bound->fileTarget});
  }
  if (!resumed.isEmpty()) {
    auto additional = this->plan(resumed, stop);
    std::set<decltype(std::declval<CommitNode>().identity())> existingFiles;
    for (const auto& existing : std::as_const(updated.m_files)) existingFiles.emplace(existing.identity());
    std::size_t addedFiles = 0;
    for (auto& candidate : additional.m_files) {
      if (existingFiles.emplace(candidate.identity()).second) {
        updated.m_files.append(std::move(candidate));
        ++addedFiles;
      }
    }
    updated.m_discoveredFiles += addedFiles + additional.m_skippedFiles;
    updated.m_skippedFiles += additional.m_skippedFiles;
    updated.m_skippedEntries += additional.m_skippedEntries;
    updated.m_failures.append(additional.m_failures);
    updated.m_pausedTargets.append(additional.m_pausedTargets);
    updated.m_persistentTargets.append(additional.m_persistentTargets);
    updated.m_selectedTargets.append(additional.m_selectedTargets);
    updated.m_excludedTargets.append(additional.m_excludedTargets);
    updated.m_exclusionSkippedVolumes.insert(additional.m_exclusionSkippedVolumes.begin(), additional.m_exclusionSkippedVolumes.end());
    mergeVolumeTargets(updated.m_volumes, std::move(additional.m_volumes));
  }
  // Revalidate durability after scanning, including plans whose exclusion-based skips leave no writes.
  std::set<std::string> volumes;
  updated.m_automaticCommit = {};
  updated.m_dispositions.clear();
  const auto retainBound = [&](QList<CommitNode>& targets) {
    QList<CommitNode> kept;
    kept.reserve(targets.size());
    for (const auto& target : std::as_const(targets)) {
      if (auto bound = tryBindTarget(target)) {
        volumes.insert(bound->fileTarget->volumeId);
        kept.append(std::move(*bound));
      }
    }
    targets = std::move(kept);
  };
  retainBound(updated.m_selectedTargets);
  if (!updated.m_persistentTargets.isEmpty()) {
    std::set<CommitNodeIdentity> selectedIdentities;
    for (const auto& selected : std::as_const(updated.m_selectedTargets)) selectedIdentities.emplace(selected.identity());
    updated.m_persistentTargets.removeIf([&](const auto& persistentTarget) {
      if (selectedIdentities.contains(persistentTarget.identity())) return false;
      if (updated.m_skippedEntries > 0) --updated.m_skippedEntries;
      return true;
    });
  }
  retainBound(updated.m_pausedTargets);
  // Reuse already-bound child identities without re-resolving display paths
  // during revalidate(); per-file rebinding runs inside advance().
  const auto retainBoundChildren = [&](QList<CommitNode>& children, const char* missingVolumeMessage) {
    children.removeIf([&](const CommitNode& child) {
      if (!child.fileTarget) throw std::logic_error(missingVolumeMessage);
      return !volumes.contains(child.fileTarget->volumeId) || failedTargetIdentities.contains(child.identity()) ||
             resolutionFailedPaths.contains(ObjectIdentity(paths::normalize(child.path)));
    });
  };
  retainBoundChildren(updated.m_excludedTargets, "A prepared excluded staging target has no bound volume");
  retainBoundChildren(updated.m_files, "A prepared staging file has no bound volume");
  for (const auto& volume : volumes) {
    const auto disposition = automaticCommitDisposition(*m_repository, volume);
    updated.m_automaticCommit.include(disposition);
    updated.m_dispositions.emplace(volume, disposition);
    if (!automaticFileCommitPaused(disposition)) {
      const auto requirement = m_repository->fileCommitRequirement(volume);
      if (requirement.requiresCommit && !requirement.exclusionsBypassWrites && updated.m_exclusionSkippedVolumes.contains(volume))
        throw OperationError(std::make_error_code(std::errc::state_not_recoverable), ExclusionCoverage::unconfirmedBypassReason().toStdString());
    }
  }
  throwIfStagingCanceled(stop);
  plan = std::move(updated);
  return FileStagingCommitOperation(m_repository, m_source, plan, includeProposal);
}

}  // namespace uwf::app
