// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <stdexcept>

#include "domain/uwf/contracts/Backend.h"

namespace uwf::test {
// These callers must consume the public response without consulting a second state source.
class RequestOnlyUwf : public compat::Uwf {
 public:
  compat::UwfStateSnapshot stateSnapshot() const final { throw std::logic_error("Unexpected state read"); }
  void updateState(compat::UwfStateFacts) const final { throw std::logic_error("Unexpected state publication"); }
  void synchronize(const std::function<void()>&) const final { throw std::logic_error("Unexpected state transaction"); }
  compat::Response refreshState(const compat::Context&) const final { throw std::logic_error("Unexpected refresh"); }
};
}  // namespace uwf::test
