// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <array>
#include <string>
#include <string_view>

namespace uwf::core {

// Add rejects the HKLM root and these exact targets, not their descendants.
inline constexpr std::array<std::string_view, 6> kReservedRegistryExclusionKeys = {
    R"(HKEY_LOCAL_MACHINE\SYSTEM)",   R"(HKEY_LOCAL_MACHINE\SYSTEM\CURRENTCONTROLSET)",
    R"(HKEY_LOCAL_MACHINE\SOFTWARE)", R"(HKEY_LOCAL_MACHINE\SAM)",
    R"(HKEY_LOCAL_MACHINE\SECURITY)", R"(HKEY_LOCAL_MACHINE\COMPONENTS)",
};

enum class FileExclusionError { None, Empty, EmbeddedNull, InvalidCharacter, TooLong };

// Validate original Add syntax, not Find/Remove identity or target eligibility.
// The exact \\?\ prefix is excluded from validation and raises the body limit
// from 260 to 32767 UTF-16 units. The body must be nonempty and exclude
// <>:"/|?* and units below U+001F. Preserve separators, dot segments, spaces,
// and U+001F; do not apply this validation when removing observed raw entries.
[[nodiscard]] FileExclusionError fileExclusionError(std::u16string_view path);

enum class RegistryExclusionError { None, MachineSubkeyRequired, EmbeddedNull, ComponentTooLong, TooManyComponents, Reserved };

// Validate the original HKLM subkey: at most 512 nonempty components of 255
// UTF-16 units and six exact reserved targets. Preserve separators and non-NUL
// characters, including controls. Machine-account routing is separate editor policy.
[[nodiscard]] RegistryExclusionError registryExclusionError(std::u16string_view key);

// Management target syntax/reservations only; existence, protection, and exclusions
// are separate. Values require HKLM. Whole-key deletion uses its own blacklist.
[[nodiscard]] bool isRegistryCommitTargetAllowed(const std::string& key, bool valueOperation);

// Reject CurrentControlSetExtra-style names that native prefix rewriting would
// redirect to a different ControlSetNNNExtra object. This does not validate permissions.
[[nodiscard]] bool preservesRegistryCommitTarget(std::string_view key);

}  // namespace uwf::core
