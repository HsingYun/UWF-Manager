// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/state/ApplicationStateSession.h"

#include <utility>

#include "domain/uwf/policies/ConfigurationModePolicy.h"

namespace uwf::app {

void ApplicationStateSession::commit(ApplicationState state) {
  m_state = std::move(state);
  m_committed = true;
  m_reconciliationRequired = false;
}

void ApplicationStateSession::adoptPublishedConfiguration(ApplicationState state) {
  if (!m_committed) return;
  state.snapshot.runtime.currentConsumptionMb = m_state.snapshot.runtime.currentConsumptionMb;
  state.snapshot.runtime.availableSpaceMb = m_state.snapshot.runtime.availableSpaceMb;
  m_state.snapshot = std::move(state.snapshot);
  m_state.overlayPolicy = std::move(state.overlayPolicy);
  m_state.overlayUsageSampled = false;
  m_state.overlayUsageError.reset();
}

void ApplicationStateSession::requireReconciliation() { m_reconciliationRequired = true; }

bool ApplicationStateSession::configurationWritesAllowed() const {
  return m_committed && m_state.snapshot.uwfAvailable && m_state.snapshot.elevated && !m_reconciliationRequired &&
         core::hormAllowsChanges(m_state.snapshot.runtime.hormEnabled);
}

}  // namespace uwf::app
