// SPDX-License-Identifier: GPL-3.0-or-later
#include "PreviewRegistry.h"

#include <algorithm>
#include <array>
#include <stdexcept>

#include "foundation/paths/RegistryPath.h"
#include "foundation/text/StringUtil.h"

namespace uwf::preview {
namespace {
constexpr auto sampleKey = R"(HKEY_LOCAL_MACHINE\SOFTWARE\MyApp)";
constexpr std::uint32_t regSz = 1;
constexpr std::uint32_t regBinary = 3;
constexpr std::uint32_t regDword = 4;
struct SampleValue {
  const char* name;
  std::uint32_t type;
  std::string contents;
};
const std::array<SampleValue, 3> sampleValues = [] {
  std::string installPath;
  for (const char16_t unit : u"C:\\Program Files\\MyApp") {
    installPath.push_back(static_cast<char>(unit & 0xff));
    installPath.push_back(static_cast<char>(unit >> 8));
  }
  return std::array<SampleValue, 3>{{{"", regSz, {}}, {"Enabled", regDword, std::string("\1\0\0\0", 4)}, {"InstallPath", regSz, std::move(installPath)}}};
}();
}  // namespace

void seedPreviewRegistry(simulation::FakeUwfBackend::State& state) {
  for (const auto& hive : regkey::kRegistryHiveNames) state.durable.registryKeys.insert(hive.longForm);
  for (const auto subkey : {R"(SOFTWARE)", R"(SYSTEM)", R"(SECURITY)", R"(SOFTWARE\Microsoft)", R"(SOFTWARE\Policies)", R"(SOFTWARE\MyApp)",
                            R"(SOFTWARE\MyApp\Settings)", R"(SOFTWARE\MyApp\Data)"})
    state.durable.registryKeys.insert(std::string(R"(HKEY_LOCAL_MACHINE\)") + subkey);
  for (const auto& value : sampleValues) state.durable.registry.emplace(simulation::FakeUwfBackend::RegistryAddress{sampleKey, value.name}, value.contents);
}

PreviewRegistryBrowser::PreviewRegistryBrowser(std::shared_ptr<const simulation::FakeUwfBackend> system, bool failSampleRead)
    : m_system(std::move(system)), m_failSampleRead(failSampleRead) {}

std::vector<std::string> PreviewRegistryBrowser::rootHiveLongNames(std::stop_token stop) const {
  std::vector<std::string> names;
  for (const auto& hive : regkey::kRegistryHiveNames) {
    if (stop.stop_requested()) break;
    if (m_system->visibleRegistryKey(hive.longForm)) names.emplace_back(hive.longForm);
  }
  return names;
}
std::vector<std::string> PreviewRegistryBrowser::subkeyNames(std::string_view key, std::stop_token stop) const {
  if (stop.stop_requested()) return {};
  const auto contents = m_system->visibleRegistryContents(std::string(key));
  return {contents.subkeys.begin(), contents.subkeys.end()};
}
bool PreviewRegistryBrowser::hasSubkeys(std::string_view key, std::stop_token stop) const { return !subkeyNames(key, stop).empty(); }
std::vector<app::RegistryValueInfo> PreviewRegistryBrowser::values(std::string_view key, std::stop_token stop) const {
  if (stop.stop_requested()) return {};
  const bool sample = equalAsciiInsensitive(regkey::expandHive(std::string(key)), sampleKey);
  if (sample && m_failSampleRead) throw std::runtime_error("拒绝访问 · 0x80070005");
  std::vector<app::RegistryValueInfo> result;
  for (const auto& [name, bytes] : m_system->visibleRegistryContents(std::string(key)).values) {
    auto type = regBinary;
    if (sample) {
      const auto value = std::ranges::find_if(sampleValues, [&](const auto& entry) { return equalAsciiInsensitive(entry.name, name); });
      if (value != sampleValues.end()) type = value->type;
    }
    result.push_back({name, type, std::vector<std::uint8_t>(bytes.begin(), bytes.end())});
  }
  return result;
}
}  // namespace uwf::preview
