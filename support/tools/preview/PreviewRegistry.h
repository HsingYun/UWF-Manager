// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "application/registry/contracts/RegistryBrowser.h"
#include "simulation/uwf/FakeUwfBackend.h"

namespace uwf::preview {
void seedPreviewRegistry(simulation::FakeUwfBackend::State& state);

class PreviewRegistryBrowser final : public app::RegistryBrowser {
 public:
  explicit PreviewRegistryBrowser(std::shared_ptr<const simulation::FakeUwfBackend> system, bool failSampleRead = false);
  std::vector<std::string> rootHiveLongNames(std::stop_token stop) const override;
  std::vector<std::string> subkeyNames(std::string_view key, std::stop_token stop) const override;
  bool hasSubkeys(std::string_view key, std::stop_token stop) const override;
  std::vector<app::RegistryValueInfo> values(std::string_view key, std::stop_token stop) const override;

 private:
  std::shared_ptr<const simulation::FakeUwfBackend> m_system;
  bool m_failSampleRead;
};
}  // namespace uwf::preview
