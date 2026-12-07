// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/staging/persistence/DurableFileStagingStore.h"

#include <optional>
#include <stdexcept>
#include <system_error>
#include <utility>

#include "application/identity/contracts/ObjectIdentity.h"
#include "application/operations/contracts/OperationError.h"
#include "application/overlay/contracts/OverlayPolicy.h"
#include "application/paths/ExclusionCoverage.h"
#include "application/staging/contracts/FileStagingTypes.h"
#include "domain/uwf/policies/CommitPolicy.h"
#include "domain/uwf/policies/ConfigurationModePolicy.h"
#include "foundation/paths/RegistryPath.h"

namespace uwf::app {

bool isFileStagingRegistryRoot(const QString& key) {
  const auto root = QString::fromLatin1(kFileStagingRegistryRoot.data(), static_cast<qsizetype>(kFileStagingRegistryRoot.size()));
  return equalObjectNames(QString::fromStdString(regkey::expandHive(key.toStdString())), root);
}

bool isOwnedFileStagingRegistryRoot(const QString& key) {
  auto path = regkey::expandHive(key.toStdString());
  while (!path.empty() && path.back() == '\\') path.pop_back();
  return isFileStagingRegistryRoot(QString::fromStdString(path));
}

bool hasStagingRegistryExclusionConflict(const core::UwfSnapshot& snapshot, const OverlayPolicySnapshot& policy) {
  const auto mode = policy.configurationModeState(snapshot);
  if (core::registryWriteDisposition(mode) != core::RegistryWriteDisposition::RequiresCommit) return false;
  const auto key = QString::fromLatin1(kFileStagingRegistryKey.data(), static_cast<qsizetype>(kFileStagingRegistryKey.size()));
  const auto action = registryExclusionCoverage(snapshot.current.registryExclusions, key)
                          .commitAction(core::exclusionsBypassWrites(core::evaluateCommitRuntimeMode(mode.runtime)));
  return action == ExclusionCommitAction::UnconfirmedBypass || action == ExclusionCommitAction::UnreliableCommit;
}

namespace {

template <class Work>
void executeDurabilityWrite(Work&& work) {
  bool attempted = false;
  try {
    std::forward<Work>(work)(attempted);
  } catch (const OperationError& error) {
    if (attempted) throw OperationError(error, WriteEffect::Uncertain);
    throw;
  } catch (const std::exception& error) {
    throw OperationError(std::make_error_code(std::errc::io_error), error.what(), attempted ? WriteEffect::Uncertain : WriteEffect::None);
  } catch (...) {
    throw OperationError(std::make_error_code(std::errc::io_error), "File staging could not be saved", attempted ? WriteEffect::Uncertain : WriteEffect::None);
  }
}

struct CurrentRegistryCommit {
  std::shared_ptr<UwfRegistryMaintenanceTarget> target;
  std::vector<std::string> exclusions;

  void ensurePrepared(UwfMaintenanceRepository& repository, const CommitRequirement requirement) {
    if (!requirement.requiresCommit) {
      target.reset();
      exclusions.clear();
      return;
    }
    if (target) return;
    auto prepared = repository.prepareRegistryMaintenance();
    if (!prepared) throw std::runtime_error("file staging durability requires a current UWF registry filter record");
    exclusions = prepared->exclusions();
    target = std::move(prepared);
  }

  [[nodiscard]] UwfRegistryMaintenanceTarget* forKey(const std::string_view key, const CommitRequirement requirement) const {
    if (!requirement.requiresCommit || !target) return nullptr;
    const auto coverage = registryExclusionCoverage(exclusions, QString::fromUtf8(key), [&] { return target->currentControlSet(); });
    switch (coverage.commitAction(requirement.exclusionsBypassWrites)) {
      case ExclusionCommitAction::SkipBypassed:
        return nullptr;
      case ExclusionCommitAction::UnconfirmedBypass:
        throw OperationError(std::make_error_code(std::errc::state_not_recoverable), ExclusionCoverage::unconfirmedBypassReason().toStdString());
      case ExclusionCommitAction::UnreliableCommit:
        throw OperationError(std::make_error_code(std::errc::permission_denied), kStagingExclusionConflictError);
      case ExclusionCommitAction::Commit:
        return target.get();
    }
    return target.get();
  }
};

}  // namespace

DurableFileStagingStore::DurableFileStagingStore(std::shared_ptr<FileStagingStorage> storage, std::shared_ptr<UwfMaintenanceRepository> repository)
    : m_storage(std::move(storage)), m_repository(std::move(repository)) {
  if (!m_storage || !m_repository) throw std::invalid_argument("durable staging requires storage and a repository");
}
QList<FileStagingEntry> DurableFileStagingStore::load() const { return m_storage->load(); }
void DurableFileStagingStore::replace(const QList<FileStagingEntry>& entries) {
  executeDurabilityWrite([&](bool& attempted) {
    const auto capability = m_repository->uwfCapability();
    auto requirement = capability == UwfCapability::Available ? m_repository->registryWriteRequirement() : CommitRequirement::alreadyPersistent();
    CurrentRegistryCommit current;
    current.ensurePrepared(*m_repository, requirement);
    // Revalidate after exclusion discovery before choosing the host mutation.
    if (capability == UwfCapability::Available) {
      requirement = m_repository->registryWriteRequirement();
      current.ensurePrepared(*m_repository, requirement);
    }
    if (entries.isEmpty() && !current.forKey(kFileStagingRegistryRoot, requirement)) {
      attempted = true;
      m_storage->eraseTree(kFileStagingRegistryRoot);
      return;
    }
    // Persist the replacement, including an empty list, before touching protected
    // metadata. A later deletion failure must not revive the previous entries.
    const auto* entriesTarget = current.forKey(kFileStagingRegistryKey, requirement);
    attempted = true;
    m_storage->write(entries);
    if (entriesTarget) entriesTarget->commit(std::string(kFileStagingRegistryKey), std::string(kFileStagingEntriesValue));
    if (entries.isEmpty()) {
      for (const auto& key : m_storage->deletionKeys()) {
        const auto deletionRequirement =
            m_repository->uwfCapability() == UwfCapability::Available ? m_repository->registryWriteRequirement() : CommitRequirement::alreadyPersistent();
        current.ensurePrepared(*m_repository, deletionRequirement);
        if (const auto* target = current.forKey(key, deletionRequirement))
          target->commitDeletion(key, std::nullopt);
        else
          m_storage->eraseTree(key);
      }
    }
  });
}
void DurableFileStagingStore::reconcileDurability() {
  executeDurabilityWrite([&](bool& attempted) {
    const auto entries = load();
    if (entries.isEmpty() || m_repository->uwfCapability() != UwfCapability::Available) return;
    const auto requirement = m_repository->registryCommitRequirement();
    CurrentRegistryCommit current;
    current.ensurePrepared(*m_repository, requirement);
    if (const auto* target = current.forKey(kFileStagingRegistryKey, requirement)) {
      attempted = true;
      target->commit(std::string(kFileStagingRegistryKey), std::string(kFileStagingEntriesValue));
    }
    // Only auto-exclude kFileStagingRegistryRoot in Next when exclusions can be
    // confirmed to bypass writes; on OverlayFlags-unsupported hosts (e.g. WMI-only),
    // excluding it would deadlock subsequent staging edits after reboot.
    if (!requirement.exclusionsBypassWrites || !m_repository->supportsNextExclusionDurability()) return;
    const auto root = QString::fromLatin1(kFileStagingRegistryRoot.data(), static_cast<qsizetype>(kFileStagingRegistryRoot.size()));
    if (!registryExclusionCoverage(m_repository->nextRegistryExclusions(), root).writesBypass()) {
      attempted = true;
      m_repository->addNextRegistryExclusion(std::string(kFileStagingRegistryRoot));
    }
  });
}
}  // namespace uwf::app
