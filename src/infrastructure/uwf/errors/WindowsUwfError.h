// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <cstdint>
#include <optional>

#include "domain/uwf/contracts/Requests.h"
#include "domain/uwf/contracts/Types.h"

namespace uwf::windows {
enum class WindowsUwfErrorContext { Operation, Observation };

// True when a provider/native 0x80070032 / MI_RESULT_NOT_SUPPORTED status on this
// request represents an authoritative business conflict (ineligible volume,
// non-fixed media binding, or missing saved defaults) rather than an
// unimplemented backend entry point.
[[nodiscard]] bool isBusinessNotSupportedConflict(const compat::Request& request) noexcept;

// Classifies shared Win32/HRESULT meanings; adapters handle unknown and
// provider-specific codes. Invalid-data statuses imply Protocol only for
// observations, since a mutating failure does not establish malformed output.
[[nodiscard]] std::optional<compat::ErrorKind> classifyWindowsUwfError(std::uint32_t code,
                                                                       WindowsUwfErrorContext context = WindowsUwfErrorContext::Operation) noexcept;
// Request-aware classification shared across Windows backends and FakeUwf so
// business-conflict 0x80070032 / ERROR_NOT_SUPPORTED codes map identically.
[[nodiscard]] std::optional<compat::ErrorKind> classifyWindowsUwfError(std::uint32_t code, const compat::Request& request) noexcept;
}  // namespace uwf::windows
