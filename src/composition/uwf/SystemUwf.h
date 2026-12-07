// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <memory>

#include "domain/uwf/contracts/Backend.h"
#include "domain/uwf/contracts/UwfStateEnvironment.h"

namespace uwf::app {
class VolumeRepository;
}
namespace uwf::composition {
// Public requests, state transactions and their callbacks run on the caller.
// Set eagerRefresh=false when the caller performs its own refresh or only issues
// direct read queries that do not require an upfront full-state snapshot.
[[nodiscard]] std::shared_ptr<compat::Uwf> createSystemUwf(const compat::Context& context, bool eagerRefresh = true);
// Shared state publisher for production and explicitly injected transports.
// Supplying physical inventory initializes configuration and mounts together;
// otherwise construction retains its lightweight, explicitly refreshed contract.
[[nodiscard]] std::shared_ptr<compat::Uwf> uwfWithStateRefresh(std::shared_ptr<compat::UwfTransport> system, const compat::UwfStateEnvironment& environment,
                                                               std::shared_ptr<const app::VolumeRepository> volumes = {}, const compat::Context& context = {});
}  // namespace uwf::composition
