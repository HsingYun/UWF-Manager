// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <functional>
#include <memory>
#include <mutex>
#include <optional>

#include "domain/uwf/contracts/Backend.h"
#include "domain/uwf/policies/RequestAdmissionRules.h"
#include "foundation/concurrency/AtomicSnapshot.h"

namespace uwf::app {
using UwfStateRefresh = std::function<compat::Response(const compat::UwfTransport&, compat::UwfStateFacts&, const compat::Context&)>;
using UwfFailurePrecheck = std::optional<compat::Reject> (*)(const compat::Request&, const compat::UwfStateFacts&);
// Shared state and cross-capability execution, outside backends and routing.
// Disabling optional inference retains state publication and operation composition.
class PrecheckedUwf final : public compat::Uwf {
 public:
  explicit PrecheckedUwf(std::shared_ptr<compat::UwfTransport> downstream, UwfFailurePrecheck precheck = nullptr, UwfStateRefresh refresh = {});
  [[nodiscard]] compat::UwfStateSnapshot stateSnapshot() const override;
  void updateState(compat::UwfStateFacts state) const override;
  void synchronize(const std::function<void()>& work) const override;
  [[nodiscard]] compat::Response refreshState(const compat::Context& context = {}) const override;

 private:
  [[nodiscard]] compat::Capability probeImpl(const compat::Request& request) const override;
  [[nodiscard]] compat::Capability probeWith(const compat::UwfTransport& downstream, const compat::Request& request) const;
  [[nodiscard]] compat::Response dispatch(const compat::Request& request, const compat::Context& context) const override;
  [[nodiscard]] compat::Response dispatchWith(const compat::UwfTransport& downstream, const compat::Request& request, const compat::Context& context) const;
  [[nodiscard]] std::unique_ptr<compat::UwfTransport> makeReadView() const override;
  class ReadView;
  class Session;
  [[nodiscard]] Session* activeSession() const noexcept;
  static thread_local Session* s_session;
  std::shared_ptr<compat::UwfTransport> m_downstream;
  UwfFailurePrecheck m_precheck;
  UwfStateRefresh m_refresh;
  mutable std::recursive_mutex m_mutex;
  // Immutable publication is independent of the mutex held during native I/O.
  mutable foundation::AtomicSnapshot<compat::UwfStateFacts> m_published;
};

}  // namespace uwf::app
