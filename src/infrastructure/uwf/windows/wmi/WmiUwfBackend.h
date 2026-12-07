// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <functional>
#include <memory>

#include "domain/uwf/contracts/Backend.h"
#include "infrastructure/windows/management/wmi/WmiOperations.h"

namespace uwf::windows::backends {
struct WmiCurrentIdentities;
struct WmiRefreshClasses;

// Maps one raw capability to WMI. The accessor resolves the current thread's
// transport; state prechecks and multi-capability workflows belong to UWF.
class WmiUwfBackend final : public compat::Backend {
 public:
  using Accessor = std::function<wmi::WmiOperations&()>;
  explicit WmiUwfBackend(Accessor operations);
  explicit WmiUwfBackend(wmi::WmiOperations& operations);

  [[nodiscard]] std::string name() const override;
  [[nodiscard]] bool prefersFallback(const compat::Request& request) const noexcept override { return std::holds_alternative<compat::GetVolumes>(request); }

 private:
  WmiUwfBackend(const WmiUwfBackend&) = default;
  [[nodiscard]] compat::Capability probeImpl(const compat::Request& request) const override;
  [[nodiscard]] compat::Response dispatch(const compat::Request& request, const compat::Context& context) const override;
  [[nodiscard]] std::unique_ptr<compat::UwfTransport> makeReadView() const override;
  Accessor m_operations;
  std::shared_ptr<WmiCurrentIdentities> m_currentIdentities;
  std::shared_ptr<WmiRefreshClasses> m_refreshClasses;
};

}  // namespace uwf::windows::backends
