// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/registry/WindowsRegistryBrowser.h"

#include <utility>

#include "infrastructure/windows/registry/RegistryKey.h"

namespace uwf::windows {
namespace {
class WindowsRegistryBrowser final : public app::RegistryBrowser {
 public:
  [[nodiscard]] std::vector<std::string> rootHiveLongNames(const std::stop_token stop = {}) const override {
    return stop.stop_requested() ? std::vector<std::string>{} : regkey::rootHiveLongNames();
  }
  [[nodiscard]] std::vector<std::string> subkeyNames(const std::string_view key, const std::stop_token stop = {}) const override {
    return stop.stop_requested() ? std::vector<std::string>{} : regkey::subkeyNames(key, stop, true);
  }
  [[nodiscard]] bool hasSubkeys(const std::string_view key, const std::stop_token stop = {}) const override {
    return !stop.stop_requested() && regkey::hasSubkeys(key, true);
  }
  [[nodiscard]] std::vector<app::RegistryValueInfo> values(const std::string_view key, const std::stop_token stop = {}) const override {
    auto raw = regkey::rawValues(key, stop, true);
    std::vector<app::RegistryValueInfo> result;
    result.reserve(raw.size());
    for (auto& entry : raw) result.push_back({std::move(entry.name), entry.type, std::move(entry.data)});
    return result;
  }
};

}  // namespace
std::shared_ptr<const app::RegistryBrowser> systemRegistryBrowser() {
  static const auto browser = std::make_shared<WindowsRegistryBrowser>();
  return browser;
}

}  // namespace uwf::windows
