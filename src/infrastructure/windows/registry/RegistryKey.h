// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

// Registry paths accept short or full hive names and preserve the key suffix
// literally. Names must be valid UTF-8 without embedded NUL. All operations
// select the 64-bit registry view.

#include <cstdint>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace uwf::regkey {

struct RegistryRawValue {
  std::string name;
  std::uint32_t type = 0;
  std::optional<std::vector<std::uint8_t>> data;
};

// Reads REG_SZ/REG_EXPAND_SZ without environment expansion. Missing values
// return nullopt; empty strings remain present. Type and read failures throw.
[[nodiscard]] std::optional<std::string> readString(std::string_view key, std::string_view valueName);

// Missing values return nullopt; zero remains present. Type, size and read
// failures throw.
[[nodiscard]] std::optional<std::uint32_t> readDword(std::string_view key, std::string_view valueName);

// Missing values return nullopt; an empty list remains present. Invalid type,
// malformed termination and read failures throw.
[[nodiscard]] std::optional<std::vector<std::string>> readMultiString(std::string_view key, std::string_view valueName);

// Validates and serializes every entry before creating the key or replacing
// its REG_MULTI_SZ value. Entries must be nonempty UTF-8 without embedded NUL.
void writeMultiString(std::string_view key, std::string_view valueName, const std::vector<std::string>& values);

// Deletes the key and its subtree in the 64-bit view. Missing keys are
// an idempotent success; hive roots are rejected and other failures throw.
void deleteTree(std::string_view key);

// Returns true when the key exists as a registry symbolic link (excluding
// canonical Windows OS links: HKLM\SYSTEM\CurrentControlSet,
// HKCU\Software\Classes, and HKU\<sid>\Software\Classes).
[[nodiscard]] bool isSymbolicLink(std::string_view key);

enum class ProbeStatus { Missing, Present, SymbolicLink };
// Single-open non-following probes avoiding link-check/open TOCTOU.
[[nodiscard]] ProbeStatus probeKeyNoLinks(std::string_view key);
[[nodiscard]] ProbeStatus probeValueNoLinks(std::string_view key, std::string_view valueName);

// Returns direct child names. Missing keys return an empty list; failures throw.
[[nodiscard]] std::vector<std::string> subkeyNames(std::string_view key, std::stop_token stop = {}, bool followLinks = false);
void visitSubkeyNames(std::string_view key, const std::function<void(const std::string&)>& discover, std::stop_token stop = {}, bool followLinks = false);

// Queries the child count without enumeration. Missing keys return false.
[[nodiscard]] bool hasSubkeys(std::string_view key, bool followLinks = false);

// Includes the default value under its empty name. Missing keys return an
// empty list; enumeration failures throw.
[[nodiscard]] std::vector<std::string> valueNames(std::string_view key, std::stop_token stop = {});
void visitValueNames(std::string_view key, const std::function<void(const std::string&)>& discover, std::stop_token stop = {});

// Opens key once without following non-canonical links, then visits values and subkeys.
// Missing keys are a no-op; link, access, and enumeration failures throw.
void visitValuesAndSubkeys(std::string_view key, const std::function<void(const std::string&)>& discoverValue,
                           const std::function<void(const std::string&)>& discoverSubkey, std::stop_token stop = {});

// Preview data is bounded; oversized values retain their name and type.
[[nodiscard]] std::vector<RegistryRawValue> rawValues(std::string_view key, std::stop_token stop = {}, bool followLinks = false);

[[nodiscard]] std::vector<std::string> rootHiveLongNames();

// Returns full paths in postorder, including key last, for child-first deletion.
// Hive names are expanded; key suffixes remain literal.
[[nodiscard]] std::vector<std::string> collectKeyTree(const std::string& key);

}  // namespace uwf::regkey
