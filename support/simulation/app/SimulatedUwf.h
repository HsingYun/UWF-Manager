// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <memory>

#include "domain/uwf/contracts/Backend.h"

namespace uwf::simulation {
class FakeUwfBackend;

[[nodiscard]] compat::Response readSimulatedUwfState(const FakeUwfBackend& host, const compat::UwfTransport& transport, compat::UwfStateFacts& facts,
                                                     const compat::Context& context = {});
[[nodiscard]] std::shared_ptr<compat::Uwf> makeSimulatedUwf(std::shared_ptr<FakeUwfBackend> backend);
[[nodiscard]] std::shared_ptr<compat::Uwf> makeSimulatedUwf();
}  // namespace uwf::simulation
