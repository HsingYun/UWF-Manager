// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <functional>
#include <optional>
#include <stop_token>

#include "application/state/contracts/ApplicationState.h"
#include "application/uwf/contracts/UwfCapability.h"

namespace uwf::app {
// Prepare owned worker inputs on the caller thread. A read returns a complete
// observation or throws; it must not retain the source or GUI objects by reference.
class ApplicationStateSource {
 public:
  using ReadOperation = std::function<ApplicationState(std::stop_token)>;
  virtual ~ApplicationStateSource() = default;
  [[nodiscard]] virtual UwfCapability uwfCapability() const { return UwfCapability::Available; }
  // Zero-I/O observed capability from published state only; returns std::nullopt
  // before an observation settles, never triggering synchronous backend probing.
  [[nodiscard]] virtual std::optional<UwfCapability> observedUwfCapability() const { return std::nullopt; }
  [[nodiscard]] virtual ReadOperation readOperation() = 0;
  // Project published UWF facts without collecting inventory, overlay usage or host observations.
  [[nodiscard]] virtual ReadOperation publishedOperation() = 0;
  // Optional startup pre-warm so an early consumer (e.g. durability reconciliation) can share
  // its initial observation with the first readOperation() without repeating a full UWF refresh.
  virtual void primeStartup(std::stop_token /*stop*/) {}
};
}  // namespace uwf::app
