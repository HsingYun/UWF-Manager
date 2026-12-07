// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <memory>
#include <utility>
#include <vector>

#include "domain/uwf/contracts/Backend.h"

namespace uwf::test {
// Observe commands at the caller's port, including commands completed without provider I/O.
class RecordingUwf final : public compat::Uwf {
 public:
  explicit RecordingUwf(std::shared_ptr<compat::Uwf> system) : m_system(std::move(system)) {}
  mutable std::vector<compat::Request> requests;
  compat::Capability probeImpl(const compat::Request& request) const override { return m_system->probe(request); }
  compat::Response dispatch(const compat::Request& request, const compat::Context& context) const override {
    requests.push_back(request);
    return m_system->execute(request, context);
  }
  compat::UwfStateSnapshot stateSnapshot() const override { return m_system->stateSnapshot(); }
  void updateState(compat::UwfStateFacts facts) const override { m_system->updateState(std::move(facts)); }
  void synchronize(const std::function<void()>& work) const override { m_system->synchronize(work); }
  compat::Response refreshState(const compat::Context& context) const override { return m_system->refreshState(context); }

 private:
  std::shared_ptr<compat::Uwf> m_system;
};
}  // namespace uwf::test
