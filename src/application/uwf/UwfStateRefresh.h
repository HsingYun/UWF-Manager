// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include "domain/uwf/contracts/UwfStateEnvironment.h"

namespace uwf::app {
using ReadUwfEnvironment = std::function<void(const compat::UwfStateEnvironment&)>;
// The host can lend a single observation scope for the duration of the refresh. Provider reads finish first.
[[nodiscard]] compat::Response readUwfState(const compat::UwfTransport& transport, compat::UwfStateFacts& state, const compat::Context& context,
                                            const std::function<void(const ReadUwfEnvironment&)>& withEnvironment = {});
}  // namespace uwf::app
