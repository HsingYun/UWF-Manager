// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace uwf::core {

// Strip conventional wrappers/trailing separators and lowercase ASCII text; this does not validate GUID syntax.
[[nodiscard]] std::string normalizeVolumeId(std::string value);

// Accept a bare GUID, {GUID}, Volume{GUID}, or device-prefixed volume path;
// return a lowercase bare GUID. Reject whitespace, NUL, malformed text, and
// extra separators/suffixes. This validates syntax, not volume existence.
[[nodiscard]] std::optional<std::string> parseVolumeId(std::string_view value);

// Conventional volume-path spelling; does not infer a drive letter.
[[nodiscard]] std::string volumePath(const std::string& id);

}  // namespace uwf::core
