// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/enhanced/EnhancedModeOperations.h"

#include <exception>
#include <utility>

#include "application/registry/RegistryBatchCommitter.h"
#include "foundation/logging/Log.h"

namespace uwf::app {

namespace {
template <typename Persist>
void runRegistryPersistence(const char* context, EnhancedModeChangeResult& result, Persist&& persist) {
  bool registryOwnsFailure = false;
  try {
    result.persistence = persist(registryOwnsFailure);
    registryOwnsFailure = false;
  } catch (const std::exception& error) {
    if (!registryOwnsFailure) UWF_LOG_E("enhanced") << context << " failed: error=" << error.what();
    result.persistenceError = QString::fromUtf8(error.what());
    result.persistenceFailure = operationFailure(error);
  } catch (...) {
    if (!registryOwnsFailure) UWF_LOG_E("enhanced") << context << " failed: error=non-standard-exception";
    result.persistenceError.clear();
    result.persistenceFailure = OperationFailure{OperationFailureKind::Failed, WriteEffect::Uncertain, {}};
  }
}

}  // namespace

EnhancedModeOperations::EnhancedModeOperations(std::shared_ptr<EnhancedModeServiceControl> control, std::shared_ptr<UwfMaintenanceRepository> repository)
    : m_serviceControl(std::move(control)), m_repository(std::move(repository)) {
  if (!m_serviceControl || !m_repository) throw std::invalid_argument("enhanced mode requires service control and a repository");
}

EnhancedModeStatus EnhancedModeOperations::status() const {
  auto result = m_serviceControl->query();
  if (!result.service) result.service.emplace();
  return result;
}

EnhancedModeChangeResult EnhancedModeOperations::enable(const QString& serviceDescription) {
  const bool requiresCommit = registryWriteRequiresCommit();
  m_serviceControl->installAndStart(serviceDescription);
  EnhancedModeChangeResult result;
  persistConfiguration(requiresCommit, result);
  observePostChangeStatus(result);
  return result;
}

EnhancedModeChangeResult EnhancedModeOperations::start() {
  const bool requiresCommit = registryWriteRequiresCommit();
  m_serviceControl->start();
  EnhancedModeChangeResult result;
  persistConfiguration(requiresCommit, result);
  observePostChangeStatus(result);
  return result;
}

EnhancedModeChangeResult EnhancedModeOperations::disable() {
  const bool requiresCommit = registryWriteRequiresCommit();
  m_serviceControl->disable();
  EnhancedModeChangeResult result;
  persistConfiguration(requiresCommit, result);
  observePostChangeStatus(result);
  return result;
}

EnhancedModeChangeResult EnhancedModeOperations::remove() {
  auto persistencePlan = prepareRemovalPersistence();
  // Registry-plan reads can outlive admission; reject a newly active protected
  // ROM/HORM mode before stopping the service or deleting its host registry key.
  if (!registryWriteRequiresCommit()) persistencePlan.reset();
  auto removal = m_serviceControl->stopAndMarkForDeletion();
  EnhancedModeChangeResult result;
  if (removal.state == EnhancedModeServiceControl::RemovalState::Absent) {
    if (!registryWriteRequiresCommit()) persistencePlan.reset();
    // Persist deletion through UWF registry commit deletion BEFORE deleting live
    // remnants: the deletion operation removes the Current key first and aborts
    // before updating persistent storage if the Current key is already gone.
    if (persistencePlan) persistRemoval(*persistencePlan, result);
    if (!result.hasPersistenceIssue()) {
      try {
        // Delete any remaining live artifacts (when UWF is off or the key is driver-excluded).
        m_serviceControl->deleteRegistryRemnants();
      } catch (const std::exception& error) {
        UWF_LOG_E("enhanced") << "enhanced mode registry remnant cleanup failed: error=" << error.what();
        result.persistenceError = QString::fromUtf8(error.what());
        result.persistenceFailure = operationFailure(error);
      } catch (...) {
        UWF_LOG_E("enhanced") << "enhanced mode registry remnant cleanup failed: error=non-standard-exception";
        result.persistenceError.clear();
        result.persistenceFailure = OperationFailure{OperationFailureKind::Failed, WriteEffect::Uncertain, {}};
      }
    }
  } else if (persistencePlan) {
    persistRemoval(*persistencePlan, result);
  }
  removal.barrier.reset();
  observePostChangeStatus(result);
  return result;
}

void EnhancedModeOperations::observePostChangeStatus(EnhancedModeChangeResult& result) const {
  try {
    result.status = status();
  } catch (const std::exception& error) {
    UWF_LOG_W("enhanced") << "enhanced mode post-change status read failed: error=" << error.what();
    result.statusReadError = QString::fromUtf8(error.what());
  } catch (...) {
    UWF_LOG_W("enhanced") << "enhanced mode post-change status read failed: error=non-standard-exception";
    result.statusReadError.clear();
  }
}

bool EnhancedModeOperations::registryWriteRequiresCommit() const {
  if (m_repository->uwfCapability() != UwfCapability::Available) return false;
  try {
    return m_repository->registryWriteRequirement().requiresCommit;
  } catch (const std::exception& error) {
    UWF_LOG_E("enhanced") << "enhanced mode persistence preparation failed: error=" << error.what();
    throw;
  } catch (...) {
    UWF_LOG_E("enhanced") << "enhanced mode persistence preparation failed: error=non-standard-exception";
    throw;
  }
}

void EnhancedModeOperations::persistConfiguration(const bool requiresCommit, EnhancedModeChangeResult& result) const {
  if (!requiresCommit) return;
  runRegistryPersistence("enhanced mode configuration persistence", result, [&](bool& registryOwnsFailure) {
    RegistryBatchCommitter registry(m_repository);
    const auto targets = m_serviceControl->planRegistryCommit();
    registryOwnsFailure = true;
    return registry.commit(targets);
  });
}

std::optional<std::vector<RegistryCommitTarget>> EnhancedModeOperations::prepareRemovalPersistence() const {
  if (!registryWriteRequiresCommit()) return std::nullopt;
  try {
    return m_serviceControl->planRegistryDeletion();
  } catch (const std::exception& error) {
    UWF_LOG_E("enhanced") << "enhanced mode removal persistence preparation failed: error=" << error.what();
    throw;
  } catch (...) {
    UWF_LOG_E("enhanced") << "enhanced mode removal persistence preparation failed: error=non-standard-exception";
    throw;
  }
}

void EnhancedModeOperations::persistRemoval(const std::vector<RegistryCommitTarget>& deletionPlan, EnhancedModeChangeResult& result) const {
  if (deletionPlan.empty()) return;
  runRegistryPersistence("enhanced mode removal persistence", result, [&](bool& registryOwnsFailure) {
    RegistryBatchCommitter registry(m_repository);
    registryOwnsFailure = true;
    return registry.persistDeletions(deletionPlan);
  });
}

}  // namespace uwf::app
