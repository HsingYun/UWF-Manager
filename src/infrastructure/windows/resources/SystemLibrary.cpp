// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/resources/SystemLibrary.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <span>

namespace uwf::windows {
namespace {
// LoadLibraryExW has validated the PE headers. Only read import data within
// the containing mapped section; a table or a string ends at its section boundary.
std::span<const std::byte> sectionAt(const std::byte* base, const IMAGE_NT_HEADERS& headers, const std::size_t rva) noexcept {
  const auto imageSize = headers.OptionalHeader.SizeOfImage;
  if (rva >= imageSize) return {};
  const auto sections = std::span(IMAGE_FIRST_SECTION(&headers), headers.FileHeader.NumberOfSections);
  for (const auto& section : sections) {
    const auto start = section.VirtualAddress;
    const auto size = section.Misc.VirtualSize ? section.Misc.VirtualSize : section.SizeOfRawData;
    if (rva >= start && rva - start < size && (section.Characteristics & IMAGE_SCN_MEM_READ)) {
      return {base + rva, std::min<std::size_t>(size - (rva - start), imageSize - rva)};
    }
  }
  return {};
}

template <typename T>
std::span<const T> objects(const std::span<const std::byte> bytes) noexcept {
  return {reinterpret_cast<const T*>(bytes.data()), bytes.size() / sizeof(T)};
}

std::string_view imageString(const std::span<const std::byte> bytes) noexcept {
  if (bytes.empty()) return {};
  const auto* begin = reinterpret_cast<const char*>(bytes.data());
  const auto* end = static_cast<const char*>(std::memchr(begin, 0, bytes.size()));
  return end ? std::string_view(begin, static_cast<std::size_t>(end - begin)) : std::string_view{};
}
}  // namespace

SystemLibrary::SystemLibrary(const wchar_t* name) noexcept : m_module(LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
  if (!m_module) m_error = GetLastError();
}
FARPROC SystemLibrary::resolve(const char* name) const noexcept { return m_module ? GetProcAddress(m_module.get(), name) : nullptr; }
FARPROC SystemLibrary::importedSymbol(const std::string_view name) const noexcept {
  if (!m_module) return nullptr;
  const auto* base = reinterpret_cast<const std::byte*>(m_module.get());
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  const auto& headers = *reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
  if (headers.OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_IMPORT) return nullptr;
  const auto imports = headers.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
  const auto section = [&](const std::size_t rva) { return sectionAt(base, headers, rva); };
  const auto directory = section(imports.VirtualAddress);
  if (imports.Size > directory.size()) return nullptr;

  FARPROC found = nullptr;
  for (const auto& descriptor : objects<IMAGE_IMPORT_DESCRIPTOR>(directory.first(imports.Size))) {
    if (!descriptor.Name) break;
    if (!descriptor.OriginalFirstThunk || !descriptor.FirstThunk) continue;
    const auto lookup = objects<IMAGE_THUNK_DATA>(section(descriptor.OriginalFirstThunk));
    const auto bound = objects<IMAGE_THUNK_DATA>(section(descriptor.FirstThunk));
    for (std::size_t i = 0; i < std::min(lookup.size(), bound.size()); ++i) {
      const auto symbol = lookup[i].u1.AddressOfData;
      if (!symbol) break;
      if (IMAGE_SNAP_BY_ORDINAL(symbol)) continue;
      const auto named = section(symbol);
      constexpr auto nameOffset = offsetof(IMAGE_IMPORT_BY_NAME, Name);
      if (named.size() <= nameOffset || imageString(named.subspan(nameOffset)) != name) continue;
      const auto function = reinterpret_cast<FARPROC>(static_cast<ULONG_PTR>(bound[i].u1.Function));
      if (!function || (found && found != function)) return nullptr;
      found = function;
    }
  }
  return found;
}
}  // namespace uwf::windows
