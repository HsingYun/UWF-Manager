// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/registry/RegistryKey.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <format>
#include <limits>
#include <stdexcept>
#include <utility>

#include "foundation/logging/Log.h"
#include "foundation/paths/RegistryPath.h"
#include "foundation/text/StringUtil.h"
#include "infrastructure/windows/errors/WindowsSystemError.h"
#include "infrastructure/windows/resources/UniqueHandle.h"
#include "infrastructure/windows/text/UnicodeConversion.h"

namespace uwf::regkey {

namespace {

constexpr REGSAM kRegistryView = KEY_WOW64_64KEY;
constexpr int kRegistryKeyNameBufChars = 256;
constexpr int kRegistryValueNameBufChars = 16384;

// Predefined HKEY macros are not constant expressions.
struct Hive {
  const char* longForm;
  HKEY handle;
};
const Hive kHives[] = {
    {"HKEY_LOCAL_MACHINE", HKEY_LOCAL_MACHINE},   {"HKEY_CURRENT_USER", HKEY_CURRENT_USER},
    {"HKEY_CLASSES_ROOT", HKEY_CLASSES_ROOT},     {"HKEY_USERS", HKEY_USERS},
    {"HKEY_CURRENT_CONFIG", HKEY_CURRENT_CONFIG},
};

using RegistryHandle = windows::UniqueRegKey;

struct RegistryAddress {
  HKEY root = nullptr;
  std::wstring subkey;
};

std::wstring registryName(const std::string_view name) {
  if (name.find('\0') != std::string_view::npos) throw windows::WindowsSystemError(ERROR_INVALID_PARAMETER, "registry object name contains an embedded NUL");
  return windows::utf8ToWide(name);
}

LONG resolveAddress(std::string_view key, RegistryAddress& address) {
  if (key.find('\0') != std::string_view::npos) return ERROR_INVALID_PARAMETER;
  const std::string expanded = expandHive(std::string(key));
  if (expanded.empty()) return ERROR_INVALID_PARAMETER;
  const size_t firstSlash = expanded.find('\\');

  const std::string hive = toUpperAscii(firstSlash == std::string::npos ? expanded : expanded.substr(0, firstSlash));
  for (const auto& candidate : kHives) {
    if (hive == candidate.longForm) {
      address.root = candidate.handle;
      break;
    }
  }
  if (!address.root) return ERROR_INVALID_PARAMETER;

  address.subkey = firstSlash == std::string::npos ? std::wstring{} : registryName(expanded.substr(firstSlash + 1));
  return ERROR_SUCCESS;
}

// An empty subkey opens the hive itself.
LONG openForReadStatus(std::string_view key, RegistryHandle& outKey, const DWORD options = 0, const REGSAM access = KEY_READ) {
  RegistryAddress address;
  const LONG resolveStatus = resolveAddress(key, address);
  if (resolveStatus != ERROR_SUCCESS) return resolveStatus;
  return RegOpenKeyExW(address.root, address.subkey.c_str(), options, access | kRegistryView, outKey.put());
}

bool isNotFound(const LONG status) { return status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND; }

[[noreturn]] void throwRegistryProbeError(const LONG status, const std::string_view operation) {
  throw windows::WindowsSystemError(static_cast<std::uint32_t>(status), operation);
}

[[noreturn]] void throwRegistryTypeError(const DWORD actualType, const std::string_view expectedType) {
  throw windows::WindowsSystemError(ERROR_DATATYPE_MISMATCH, std::format("read registry value: expected {}, got type {}", expectedType, actualType));
}

bool openForRead(std::string_view key, RegistryHandle& outKey, const DWORD options = 0, const REGSAM access = KEY_READ) {
  const LONG status = openForReadStatus(key, outKey, options, access);
  if (isNotFound(status)) return false;
  if (status != ERROR_SUCCESS) throwRegistryProbeError(status, "open registry key for reading");
  return true;
}

bool openForTraversal(std::string_view key, RegistryHandle& opened, bool followLinks = false, REGSAM access = KEY_READ);

std::optional<std::wstring> readStringData(std::string_view key, std::string_view valueName, const bool multi) {
  const auto name = registryName(valueName);
  RegistryHandle opened;
  if (!openForTraversal(key, opened, false, KEY_QUERY_VALUE)) return std::nullopt;
  std::wstring data;
  for (;;) {
    DWORD type = 0;
    DWORD bytes = static_cast<DWORD>(data.size() * sizeof(wchar_t));
    const LONG status = RegQueryValueExW(opened.get(), name.c_str(), nullptr, &type, reinterpret_cast<LPBYTE>(data.data()), &bytes);
    if (isNotFound(status)) return std::nullopt;
    if (status != ERROR_MORE_DATA && status != ERROR_SUCCESS) throwRegistryProbeError(status, "read registry string data");
    if (multi ? type != REG_MULTI_SZ : (type != REG_SZ && type != REG_EXPAND_SZ))
      throwRegistryTypeError(type, multi ? "REG_MULTI_SZ" : "REG_SZ or REG_EXPAND_SZ");
    if (bytes % sizeof(wchar_t) != 0) throwRegistryProbeError(ERROR_INVALID_DATA, "read registry string with an invalid byte length");
    if (status == ERROR_MORE_DATA && bytes / sizeof(wchar_t) <= data.size()) throwRegistryProbeError(status, "read registry string data");
    data.resize(bytes / sizeof(wchar_t));
    if (status == ERROR_SUCCESS) return data;
  }
}

bool wideEqualsAsciiInsensitive(const std::wstring_view left, const std::u16string_view right) noexcept {
  static_assert(sizeof(wchar_t) == sizeof(char16_t));
  return equalAsciiInsensitive(std::u16string_view(reinterpret_cast<const char16_t*>(left.data()), left.size()), right);
}

std::optional<std::vector<std::wstring>> splitSubkeySegments(const std::wstring_view subkey) {
  std::vector<std::wstring> segments;
  std::size_t end = subkey.size();
  while (end > 0 && subkey[end - 1] == L'\\') --end;
  const auto trimmed = subkey.substr(0, end);
  if (trimmed.empty()) return segments;
  std::size_t pos = 0;
  while (pos <= trimmed.size()) {
    const std::size_t next = trimmed.find(L'\\', pos);
    const std::size_t stop = next == std::wstring_view::npos ? trimmed.size() : next;
    if (stop == pos) return std::nullopt;
    segments.emplace_back(trimmed.substr(pos, stop - pos));
    if (next == std::wstring_view::npos) break;
    pos = next + 1;
  }
  return segments;
}

bool isOpenedSymbolicLink(const HKEY opened) {
  DWORD type = 0;
  const LONG probe = RegQueryValueExW(opened, L"SymbolicLinkValue", nullptr, &type, nullptr, nullptr);
  if (probe != ERROR_SUCCESS && !isNotFound(probe)) throwRegistryProbeError(probe, "inspect registry link");
  return probe == ERROR_SUCCESS && type == REG_LINK;
}

void rejectSymbolicLink(const HKEY opened, const std::string_view operation) {
  if (isOpenedSymbolicLink(opened)) throwRegistryProbeError(ERROR_CANT_RESOLVE_FILENAME, operation);
}

enum class OpenNoLinkStatus { Opened, NotFound, SymbolicLink };

bool isCanonicalOsRegistryLink(const HKEY root, const std::vector<std::wstring>& segments, const std::size_t index) noexcept {
  if (root == HKEY_LOCAL_MACHINE && index == 1)
    return wideEqualsAsciiInsensitive(segments[0], u"SYSTEM") && wideEqualsAsciiInsensitive(segments[1], u"CurrentControlSet");
  if (root == HKEY_CURRENT_USER && index == 1)
    return wideEqualsAsciiInsensitive(segments[0], u"Software") && wideEqualsAsciiInsensitive(segments[1], u"Classes");
  if (root == HKEY_USERS && index == 2) return wideEqualsAsciiInsensitive(segments[1], u"Software") && wideEqualsAsciiInsensitive(segments[2], u"Classes");
  return false;
}

// Walk every component from the hive root with REG_OPTION_OPEN_LINK so an
// intermediate registry symlink cannot redirect traversal, inspection, or
// deletion. Only canonical Windows OS links (CurrentControlSet and
// per-user Software\Classes) are exempted; destructive callers pass
// allowCanonicalFinalLink=false so a canonical link itself is never deleted.
OpenNoLinkStatus openNoLinks(const RegistryAddress& address, const REGSAM finalAccess, const std::string_view operation, RegistryHandle& outKey,
                             RegistryHandle* const outParent = nullptr, std::wstring* const outLeafName = nullptr, const bool allowCanonicalFinalLink = true) {
  const auto parsed = splitSubkeySegments(address.subkey);
  if (!parsed) throwRegistryProbeError(ERROR_INVALID_PARAMETER, operation);
  const auto& segments = *parsed;
  if (segments.empty()) {
    const LONG status = RegOpenKeyExW(address.root, L"", 0, finalAccess, outKey.put());
    if (isNotFound(status)) return OpenNoLinkStatus::NotFound;
    if (status != ERROR_SUCCESS) throwRegistryProbeError(status, operation);
    return OpenNoLinkStatus::Opened;
  }

  HKEY current = address.root;
  RegistryHandle ownedCurrent;
  for (std::size_t index = 0; index < segments.size(); ++index) {
    const bool isFinal = index + 1 == segments.size();
    const bool isCanonicalLink = (!isFinal || allowCanonicalFinalLink) && isCanonicalOsRegistryLink(address.root, segments, index);
    const DWORD options = isCanonicalLink ? 0 : REG_OPTION_OPEN_LINK;
    const REGSAM access = isFinal ? finalAccess : (KEY_QUERY_VALUE | kRegistryView);
    RegistryHandle next;
    const LONG status = RegOpenKeyExW(current, segments[index].c_str(), options, access, next.put());
    if (isNotFound(status)) return OpenNoLinkStatus::NotFound;
    if (status != ERROR_SUCCESS) throwRegistryProbeError(status, operation);
    if (!isCanonicalLink && isOpenedSymbolicLink(next.get())) return OpenNoLinkStatus::SymbolicLink;
    if (isFinal) {
      if (outParent) *outParent = std::move(ownedCurrent);
      if (outLeafName) *outLeafName = segments[index];
      outKey = std::move(next);
      return OpenNoLinkStatus::Opened;
    }
    ownedCurrent = std::move(next);
    current = ownedCurrent.get();
  }
  return OpenNoLinkStatus::NotFound;
}

bool openForTraversal(const std::string_view key, RegistryHandle& opened, const bool followLinks, const REGSAM access) {
  if (followLinks) return openForRead(key, opened, 0, access);
  RegistryAddress address;
  const LONG resolveStatus = resolveAddress(key, address);
  if (resolveStatus != ERROR_SUCCESS) throwRegistryProbeError(resolveStatus, "open registry key for reading");
  const auto status = openNoLinks(address, access | kRegistryView, "open registry key for reading", opened);
  if (status == OpenNoLinkStatus::NotFound) return false;
  if (status == OpenNoLinkStatus::SymbolicLink) throwRegistryProbeError(ERROR_CANT_RESOLVE_FILENAME, "traverse registry symbolic link");
  return true;
}

bool tryDecodeRegistryName(const std::wstring_view wide, const std::string_view kind, std::string& out) {
  try {
    out = windows::wideToUtf8(wide);
    return true;
  } catch (const windows::WindowsSystemError& error) {
    if (error.code().value() != ERROR_NO_UNICODE_TRANSLATION) throw;
    UWF_LOG_W("registry") << "skipping registry " << kind << " with unrepresentable UTF-16 name";
    return false;
  }
}

void enumerateSubkeys(const HKEY opened, const std::function<void(const std::string&)>& discover, const std::stop_token stop) {
  std::array<wchar_t, kRegistryKeyNameBufChars> name{};
  for (DWORD i = 0;; ++i) {
    if (stop.stop_requested()) break;
    DWORD len = static_cast<DWORD>(name.size());
    const LONG status = RegEnumKeyExW(opened, i, name.data(), &len, nullptr, nullptr, nullptr, nullptr);
    if (status == ERROR_NO_MORE_ITEMS) break;
    if (status != ERROR_SUCCESS) throwRegistryProbeError(status, "enumerate registry subkeys");
    std::string decoded;
    if (!tryDecodeRegistryName(std::wstring_view(name.data(), len), "subkey", decoded)) continue;
    discover(decoded);
  }
}

void enumerateValues(const HKEY opened, const std::function<void(const std::string&)>& discover, const std::stop_token stop) {
  std::wstring name(kRegistryValueNameBufChars, L'\0');
  for (DWORD i = 0;; ++i) {
    if (stop.stop_requested()) break;
    DWORD len = static_cast<DWORD>(name.size());
    const LONG status = RegEnumValueW(opened, i, name.data(), &len, nullptr, nullptr, nullptr, nullptr);
    if (status == ERROR_NO_MORE_ITEMS) break;
    if (status != ERROR_SUCCESS) throwRegistryProbeError(status, "enumerate registry value names");
    std::string decoded;
    if (!tryDecodeRegistryName(std::wstring_view(name.data(), len), "value", decoded)) continue;
    discover(decoded);
  }
}

RegistryHandle createOrOpenForWriteNoLinks(const RegistryAddress& address, const std::string_view operation) {
  const auto parsed = splitSubkeySegments(address.subkey);
  if (!parsed) throwRegistryProbeError(ERROR_INVALID_PARAMETER, operation);
  const auto& segments = *parsed;
  if (segments.empty()) {
    RegistryHandle rootKey;
    const LONG status = RegOpenKeyExW(address.root, L"", 0, KEY_SET_VALUE | kRegistryView, rootKey.put());
    if (status != ERROR_SUCCESS) throwRegistryProbeError(status, operation);
    return rootKey;
  }

  // Walk existing segments without following non-canonical links, creating missing tail segments safely.
  HKEY current = address.root;
  RegistryHandle ownedCurrent;
  std::size_t index = 0;
  for (; index < segments.size(); ++index) {
    const bool isFinal = index + 1 == segments.size();
    const bool isCanonicalLink = !isFinal && isCanonicalOsRegistryLink(address.root, segments, index);
    const DWORD options = isCanonicalLink ? 0 : REG_OPTION_OPEN_LINK;
    const REGSAM access = isFinal ? (KEY_QUERY_VALUE | KEY_SET_VALUE | kRegistryView) : (KEY_QUERY_VALUE | kRegistryView);
    RegistryHandle next;
    const LONG status = RegOpenKeyExW(current, segments[index].c_str(), options, access, next.put());
    if (isNotFound(status)) break;
    if (status != ERROR_SUCCESS) throwRegistryProbeError(status, operation);
    if (!isCanonicalLink && isOpenedSymbolicLink(next.get())) throwRegistryProbeError(ERROR_CANT_RESOLVE_FILENAME, operation);
    if (isFinal) return next;
    ownedCurrent = std::move(next);
    current = ownedCurrent.get();
  }

  // Reopen the deepest existing parent with KEY_CREATE_SUB_KEY so missing children can be created.
  if (index > 0) {
    RegistryAddress parentAddress{address.root, {}};
    for (std::size_t part = 0; part < index; ++part) {
      if (part > 0) parentAddress.subkey += L'\\';
      parentAddress.subkey += segments[part];
    }
    RegistryHandle creatableParent;
    const auto parentStatus = openNoLinks(parentAddress, KEY_QUERY_VALUE | KEY_CREATE_SUB_KEY | kRegistryView, operation, creatableParent);
    if (parentStatus == OpenNoLinkStatus::SymbolicLink) throwRegistryProbeError(ERROR_CANT_RESOLVE_FILENAME, operation);
    if (parentStatus != OpenNoLinkStatus::Opened) throwRegistryProbeError(ERROR_PATH_NOT_FOUND, operation);
    ownedCurrent = std::move(creatableParent);
    current = ownedCurrent.get();
  }

  for (; index < segments.size(); ++index) {
    const bool isFinal = index + 1 == segments.size();
    const REGSAM access = isFinal ? (KEY_QUERY_VALUE | KEY_SET_VALUE | kRegistryView) : (KEY_QUERY_VALUE | KEY_CREATE_SUB_KEY | kRegistryView);
    RegistryHandle next;
    const LONG status = RegCreateKeyExW(current, segments[index].c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE, access, nullptr, next.put(), nullptr);
    if (status != ERROR_SUCCESS) throwRegistryProbeError(status, operation);
    const bool isCanonicalLink = !isFinal && isCanonicalOsRegistryLink(address.root, segments, index);
    if (!isCanonicalLink) {
      // RegCreateKeyExW follows existing or dangling symbolic links (and may
      // report REG_CREATED_NEW_KEY when a dangling symlink creates its target).
      // Always reopen via REG_OPTION_OPEN_LINK using the full target access,
      // reject symlinks on that exact handle, and continue exclusively with it.
      RegistryHandle verified;
      const LONG probeStatus = RegOpenKeyExW(current, segments[index].c_str(), REG_OPTION_OPEN_LINK, access, verified.put());
      if (probeStatus != ERROR_SUCCESS) throwRegistryProbeError(probeStatus, operation);
      rejectSymbolicLink(verified.get(), operation);
      next = std::move(verified);
    }
    if (isFinal) return next;
    ownedCurrent = std::move(next);
    current = ownedCurrent.get();
  }
  throwRegistryProbeError(ERROR_PATH_NOT_FOUND, operation);
}

void collectSubtree(const std::string& rootKey, std::vector<std::string>& out) {
  struct Frame {
    std::string path;
    bool expanded = false;
  };
  std::vector<Frame> stack;
  stack.push_back({rootKey, false});
  std::array<wchar_t, kRegistryKeyNameBufChars> name{};
  while (!stack.empty()) {
    auto frame = std::move(stack.back());
    stack.pop_back();
    if (frame.expanded) {
      out.push_back(std::move(frame.path));
      continue;
    }
    RegistryHandle opened;
    if (!openForTraversal(frame.path, opened)) continue;
    std::vector<std::string> children;
    for (DWORD index = 0;; ++index) {
      DWORD length = static_cast<DWORD>(name.size());
      const LONG status = RegEnumKeyExW(opened.get(), index, name.data(), &length, nullptr, nullptr, nullptr, nullptr);
      if (status == ERROR_NO_MORE_ITEMS) break;
      if (status != ERROR_SUCCESS) throwRegistryProbeError(status, "enumerate registry subkeys");
      std::string decoded;
      if (!tryDecodeRegistryName(std::wstring_view(name.data(), length), "subkey", decoded)) continue;
      children.push_back(frame.path.ends_with('\\') ? frame.path + decoded : frame.path + '\\' + decoded);
    }
    stack.push_back({std::move(frame.path), true});
    for (auto it = children.rbegin(); it != children.rend(); ++it) stack.push_back({std::move(*it), false});
  }
}

std::vector<std::wstring> enumerateDirectSubkeyNamesWide(const HKEY opened) {
  std::vector<std::wstring> names;
  std::array<wchar_t, kRegistryKeyNameBufChars> buffer{};
  for (DWORD index = 0;; ++index) {
    DWORD length = static_cast<DWORD>(buffer.size());
    const LONG status = RegEnumKeyExW(opened, index, buffer.data(), &length, nullptr, nullptr, nullptr, nullptr);
    if (status == ERROR_NO_MORE_ITEMS) break;
    if (status != ERROR_SUCCESS) throwRegistryProbeError(status, "enumerate registry subkeys for recursive deletion");
    names.emplace_back(buffer.data(), length);
  }
  return names;
}

void verifySubtreeHasNoSymbolicLinks(const HKEY rootHandle) {
  constexpr REGSAM inspectAccess = KEY_ENUMERATE_SUB_KEYS | KEY_QUERY_VALUE | kRegistryView;
  struct Frame {
    RegistryHandle owned;
    HKEY handle = nullptr;
    std::vector<std::wstring> children;
    std::size_t next = 0;
  };
  std::vector<Frame> stack;
  stack.push_back(Frame{RegistryHandle{}, rootHandle, enumerateDirectSubkeyNamesWide(rootHandle), 0});
  while (!stack.empty()) {
    auto& current = stack.back();
    if (current.next >= current.children.size()) {
      stack.pop_back();
      continue;
    }
    const std::wstring childName = current.children[current.next++];
    RegistryHandle child;
    const LONG status = RegOpenKeyExW(current.handle, childName.c_str(), REG_OPTION_OPEN_LINK, inspectAccess, child.put());
    if (isNotFound(status)) continue;
    if (status != ERROR_SUCCESS) throwRegistryProbeError(status, "inspect registry descendant for recursive deletion");
    rejectSymbolicLink(child.get(), "recursively delete registry symbolic link");
    auto grandChildren = enumerateDirectSubkeyNamesWide(child.get());
    if (!grandChildren.empty()) {
      const HKEY childRaw = child.get();
      stack.push_back(Frame{std::move(child), childRaw, std::move(grandChildren), 0});
    }
  }
}

void deleteSubtreeWithoutFollowingLinks(const HKEY rootHandle) {
  constexpr REGSAM deleteWalkAccess = DELETE | KEY_ENUMERATE_SUB_KEYS | KEY_QUERY_VALUE | kRegistryView;
  struct Frame {
    RegistryHandle owned;
    HKEY handle = nullptr;
    std::wstring nameInParent;
    std::vector<std::wstring> children;
    std::size_t next = 0;
  };
  std::vector<Frame> stack;
  stack.push_back(Frame{RegistryHandle{}, rootHandle, {}, enumerateDirectSubkeyNamesWide(rootHandle), 0});
  while (!stack.empty()) {
    auto& current = stack.back();
    if (current.next < current.children.size()) {
      std::wstring childName = std::move(current.children[current.next++]);
      RegistryHandle child;
      const LONG status = RegOpenKeyExW(current.handle, childName.c_str(), REG_OPTION_OPEN_LINK, deleteWalkAccess, child.put());
      if (isNotFound(status)) continue;
      if (status != ERROR_SUCCESS) throwRegistryProbeError(status, "open registry descendant for recursive deletion");
      rejectSymbolicLink(child.get(), "recursively delete registry symbolic link");
      auto grandChildren = enumerateDirectSubkeyNamesWide(child.get());
      const HKEY childRaw = child.get();
      stack.push_back(Frame{std::move(child), childRaw, std::move(childName), std::move(grandChildren), 0});
      continue;
    }
    auto finished = std::move(stack.back());
    stack.pop_back();
    if (stack.empty()) break;
    // Close the child handle before deleting it from its parent key.
    finished.owned.reset();
    const LONG deleteStatus = RegDeleteKeyExW(stack.back().handle, finished.nameInParent.c_str(), kRegistryView, 0);
    if (deleteStatus != ERROR_SUCCESS && !isNotFound(deleteStatus)) throwRegistryProbeError(deleteStatus, "recursively delete registry subkey");
  }
}
}  // namespace

std::optional<std::string> readString(std::string_view key, std::string_view valueName) {
  auto data = readStringData(key, valueName, false);
  if (!data) return std::nullopt;
  while (!data->empty() && data->back() == L'\0') data->pop_back();
  return windows::wideToUtf8(*data);
}

std::optional<std::uint32_t> readDword(std::string_view key, std::string_view valueName) {
  const std::wstring wideValue = registryName(valueName);
  RegistryHandle opened;
  if (!openForTraversal(key, opened, false, KEY_QUERY_VALUE)) return std::nullopt;

  DWORD value = 0;
  DWORD type = 0;
  DWORD bytes = sizeof(value);
  const LONG status = RegQueryValueExW(opened.get(), wideValue.c_str(), nullptr, &type, reinterpret_cast<LPBYTE>(&value), &bytes);
  if (isNotFound(status)) return std::nullopt;
  if (status != ERROR_SUCCESS) throwRegistryProbeError(status, "read registry DWORD");
  if (type != REG_DWORD) throwRegistryTypeError(type, "REG_DWORD");
  if (bytes != sizeof(value)) throwRegistryProbeError(ERROR_INVALID_DATA, "read registry DWORD with an invalid byte length");
  return value;
}

std::optional<std::vector<std::string>> readMultiString(std::string_view key, std::string_view valueName) {
  const auto result = readStringData(key, valueName, true);
  if (!result) return std::nullopt;
  const auto& data = *result;
  const auto characters = data.size();
  if (characters == 1 && data.front() == L'\0') return std::vector<std::string>{};
  if (characters < 2) throwRegistryProbeError(ERROR_INVALID_DATA, "read registry multi-string with an invalid byte length");
  if (data[characters - 1] != L'\0' || data[characters - 2] != L'\0') {
    throwRegistryProbeError(ERROR_INVALID_DATA, "read registry multi-string without a double-NUL terminator");
  }

  std::vector<std::string> values;
  std::size_t offset = 0;
  while (offset + 1 < characters && data[offset] != L'\0') {
    const auto begin = data.cbegin() + static_cast<std::ptrdiff_t>(offset);
    const auto end = std::find(begin, data.cend(), L'\0');
    if (end == data.cend()) {
      throwRegistryProbeError(ERROR_INVALID_DATA, "read malformed registry multi-string");
    }
    values.push_back(windows::wideToUtf8(std::wstring_view(data.data() + offset, static_cast<std::size_t>(end - begin))));
    offset = static_cast<std::size_t>(end - data.cbegin()) + 1;
  }
  if (std::any_of(data.cbegin() + static_cast<std::ptrdiff_t>(offset), data.cend(), [](const wchar_t value) { return value != L'\0'; })) {
    throwRegistryProbeError(ERROR_INVALID_DATA, "read registry multi-string with data after its terminator");
  }
  return values;
}

void writeMultiString(std::string_view key, std::string_view valueName, const std::vector<std::string>& values) {
  RegistryAddress address;
  const LONG resolveStatus = resolveAddress(key, address);
  if (resolveStatus != ERROR_SUCCESS) throwRegistryProbeError(resolveStatus, "resolve registry key for writing");

  // Complete validation and serialization before the first mutating Win32 call.
  const std::wstring wideValue = registryName(valueName);
  std::vector<wchar_t> data;
  for (const auto& value : values) {
    if (value.empty()) throw std::invalid_argument("registry multi-string entries cannot be empty");
    if (value.find('\0') != std::string::npos) {
      throw std::invalid_argument("registry multi-string entries cannot contain NUL characters");
    }
    const std::wstring wide = windows::utf8ToWide(value);
    data.insert(data.end(), wide.begin(), wide.end());
    data.push_back(L'\0');
  }
  data.push_back(L'\0');
  if (values.empty()) data.push_back(L'\0');

  if (data.size() > std::numeric_limits<DWORD>::max() / sizeof(wchar_t)) {
    throw std::length_error("registry multi-string is too large");
  }
  const auto bytes = static_cast<DWORD>(data.size() * sizeof(wchar_t));
  const RegistryHandle opened = createOrOpenForWriteNoLinks(address, "create registry key for writing");
  const LONG setStatus = RegSetValueExW(opened.get(), wideValue.c_str(), 0, REG_MULTI_SZ, reinterpret_cast<const BYTE*>(data.data()), bytes);
  if (setStatus != ERROR_SUCCESS) throwRegistryProbeError(setStatus, "write registry multi-string");
}

void deleteTree(std::string_view key) {
  RegistryAddress address;
  const LONG resolveStatus = resolveAddress(key, address);
  if (resolveStatus != ERROR_SUCCESS) throwRegistryProbeError(resolveStatus, "resolve registry key for recursive deletion");
  if (address.subkey.find_first_not_of(L'\\') == std::wstring::npos) throw std::invalid_argument("a registry hive root cannot be recursively deleted");

  RegistryHandle target;
  RegistryHandle parent;
  std::wstring leafName;
  constexpr REGSAM access = DELETE | KEY_ENUMERATE_SUB_KEYS | KEY_QUERY_VALUE | kRegistryView;
  const auto status = openNoLinks(address, access, "open registry key for recursive deletion", target, &parent, &leafName, false);
  if (status == OpenNoLinkStatus::NotFound) return;
  if (status == OpenNoLinkStatus::SymbolicLink) throwRegistryProbeError(ERROR_CANT_RESOLVE_FILENAME, "recursively delete registry symbolic link");
  // Validate the entire subtree with REG_OPTION_OPEN_LINK before deleting any
  // key, then delete postorder without ever delegating to RegDeleteTreeW.
  verifySubtreeHasNoSymbolicLinks(target.get());
  deleteSubtreeWithoutFollowingLinks(target.get());
  target.reset();
  const HKEY deleteParent = parent.valid() ? parent.get() : address.root;
  const LONG deleteStatus = RegDeleteKeyExW(deleteParent, leafName.c_str(), kRegistryView, 0);
  if (isNotFound(deleteStatus)) return;
  if (deleteStatus != ERROR_SUCCESS) throwRegistryProbeError(deleteStatus, "recursively delete registry key");
}

bool isSymbolicLink(std::string_view key) { return probeKeyNoLinks(key) == ProbeStatus::SymbolicLink; }

ProbeStatus probeKeyNoLinks(std::string_view key) {
  RegistryAddress address;
  const LONG resolveStatus = resolveAddress(key, address);
  if (resolveStatus != ERROR_SUCCESS) throwRegistryProbeError(resolveStatus, "probe registry key existence");
  RegistryHandle opened;
  const auto status = openNoLinks(address, KEY_QUERY_VALUE | kRegistryView, "probe registry key existence", opened);
  if (status == OpenNoLinkStatus::NotFound) return ProbeStatus::Missing;
  if (status == OpenNoLinkStatus::SymbolicLink) return ProbeStatus::SymbolicLink;
  return ProbeStatus::Present;
}

ProbeStatus probeValueNoLinks(std::string_view key, std::string_view valueName) {
  const std::wstring wideValue = registryName(valueName);
  RegistryAddress address;
  const LONG resolveStatus = resolveAddress(key, address);
  if (resolveStatus != ERROR_SUCCESS) throwRegistryProbeError(resolveStatus, "probe registry value existence");
  RegistryHandle opened;
  const auto status = openNoLinks(address, KEY_QUERY_VALUE | kRegistryView, "probe registry value existence", opened);
  if (status == OpenNoLinkStatus::NotFound) return ProbeStatus::Missing;
  if (status == OpenNoLinkStatus::SymbolicLink) return ProbeStatus::SymbolicLink;
  const LONG queryStatus = RegQueryValueExW(opened.get(), wideValue.c_str(), nullptr, nullptr, nullptr, nullptr);
  if (isNotFound(queryStatus)) return ProbeStatus::Missing;
  if (queryStatus != ERROR_SUCCESS) throwRegistryProbeError(queryStatus, "probe registry value existence");
  return ProbeStatus::Present;
}

std::vector<std::string> subkeyNames(std::string_view key, const std::stop_token stop, const bool followLinks) {
  std::vector<std::string> out;
  visitSubkeyNames(key, [&](const std::string& name) { out.push_back(name); }, stop, followLinks);
  return out;
}
void visitSubkeyNames(std::string_view key, const std::function<void(const std::string&)>& discover, const std::stop_token stop, const bool followLinks) {
  RegistryHandle opened;
  if (!openForTraversal(key, opened, followLinks)) return;
  enumerateSubkeys(opened.get(), discover, stop);
}

bool hasSubkeys(std::string_view key, const bool followLinks) {
  RegistryHandle opened;
  if (!openForTraversal(key, opened, followLinks)) return false;
  DWORD subkeyCount = 0;
  const LONG rc = RegQueryInfoKeyW(opened.get(), nullptr, nullptr, nullptr, &subkeyCount, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
  if (rc != ERROR_SUCCESS) throwRegistryProbeError(rc, "read registry subkey count");
  return subkeyCount > 0;
}

std::vector<std::string> valueNames(std::string_view key, const std::stop_token stop) {
  std::vector<std::string> out;
  visitValueNames(key, [&](const std::string& name) { out.push_back(name); }, stop);
  return out;
}
void visitValueNames(std::string_view key, const std::function<void(const std::string&)>& discover, const std::stop_token stop) {
  RegistryHandle opened;
  if (!openForTraversal(key, opened)) return;
  enumerateValues(opened.get(), discover, stop);
}

void visitValuesAndSubkeys(std::string_view key, const std::function<void(const std::string&)>& discoverValue,
                           const std::function<void(const std::string&)>& discoverSubkey, const std::stop_token stop) {
  RegistryHandle opened;
  if (!openForTraversal(key, opened)) return;
  if (discoverValue) enumerateValues(opened.get(), discoverValue, stop);
  if (discoverSubkey) enumerateSubkeys(opened.get(), discoverSubkey, stop);
}

std::vector<RegistryRawValue> rawValues(std::string_view key, const std::stop_token stop, const bool followLinks) {
  constexpr DWORD kMaxPreviewValueBytes = 16 * 1024 * 1024;
  std::vector<RegistryRawValue> out;
  RegistryHandle opened;
  if (stop.stop_requested() || !openForTraversal(key, opened, followLinks)) return out;
  std::wstring name(kRegistryValueNameBufChars, L'\0');
  // Retry after growth; data from an ERROR_MORE_DATA call may be incomplete.
  std::vector<uint8_t> data(4096);
  for (DWORD i = 0;; ++i) {
    if (stop.stop_requested()) break;
    DWORD nameLen = static_cast<DWORD>(name.size());
    DWORD dataLen = static_cast<DWORD>(data.size());
    DWORD type = 0;
    LONG rc = RegEnumValueW(opened.get(), i, name.data(), &nameLen, nullptr, &type, data.data(), &dataLen);
    while (rc == ERROR_MORE_DATA) {
      if (stop.stop_requested()) return out;
      // Bound preview allocation while querying name and type without lpData so nameLen is guaranteed valid.
      if (dataLen > kMaxPreviewValueBytes) {
        DWORD metaNameLen = static_cast<DWORD>(name.size());
        DWORD metaType = 0;
        const LONG metaRc = RegEnumValueW(opened.get(), i, name.data(), &metaNameLen, nullptr, &metaType, nullptr, nullptr);
        if (metaRc == ERROR_NO_MORE_ITEMS) return out;
        if (metaRc != ERROR_SUCCESS) throwRegistryProbeError(metaRc, "enumerate registry values");
        std::string decoded;
        if (tryDecodeRegistryName(std::wstring_view(name.data(), metaNameLen), "value", decoded)) out.push_back({std::move(decoded), metaType, std::nullopt});
        break;
      }
      if (dataLen <= data.size()) throwRegistryProbeError(rc, "enumerate registry values");
      data.resize(dataLen);
      nameLen = static_cast<DWORD>(name.size());
      dataLen = static_cast<DWORD>(data.size());
      rc = RegEnumValueW(opened.get(), i, name.data(), &nameLen, nullptr, &type, data.data(), &dataLen);
    }
    if (rc == ERROR_MORE_DATA) continue;  // Metadata was retained without preview data.
    if (rc == ERROR_NO_MORE_ITEMS) break;
    if (rc != ERROR_SUCCESS) throwRegistryProbeError(rc, "enumerate registry values");
    std::string decoded;
    if (!tryDecodeRegistryName(std::wstring_view(name.data(), nameLen), "value", decoded)) continue;
    out.push_back({std::move(decoded), type, std::vector<uint8_t>(data.begin(), data.begin() + dataLen)});
  }
  return out;
}

std::vector<std::string> rootHiveLongNames() {
  std::vector<std::string> out;
  out.reserve(std::size(kHives));
  for (const auto& h : kHives) out.emplace_back(h.longForm);
  return out;
}

std::vector<std::string> collectKeyTree(const std::string& key) {
  std::vector<std::string> out;
  const std::string expanded = expandHive(key);
  collectSubtree(expanded, out);
  return out;
}

}  // namespace uwf::regkey
