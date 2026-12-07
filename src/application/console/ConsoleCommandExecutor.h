// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "application/configuration/commands/UwfmgrCommand.h"
#include "application/console/contracts/ConsoleEnvironment.h"
#include "domain/uwf/contracts/Backend.h"

namespace uwf::app {

struct ConsoleField {
  std::string name;
  std::string value;
  std::optional<compat::Failure> failure = {};
};
struct ConsoleSection {
  std::string title;
  std::vector<ConsoleField> fields;
  std::vector<std::string> items;
  std::vector<ConsoleSection> children = {};
};
struct ConsoleFailure {
  std::string operation;
  compat::Failure failure;
};
struct ConsoleReadProgress {
  std::size_t succeeded = 0;
  std::size_t failed = 0;
  bool interrupted = false;
};
struct ConsoleFailureSummary {
  compat::Failure primary;
  std::vector<ConsoleFailure> details{};
  std::string publicReason{};
};
struct ConsoleCommandResult {
  std::string title;
  std::vector<ConsoleSection> sections;
  std::vector<std::string> notes;
  std::vector<std::string> warnings;
  ConsoleReadProgress reads{};
  std::optional<ConsoleFailureSummary> failure{};
  std::vector<compat::Attempt> attempts;
  compat::Effect effect = compat::Effect::None;
  int exitCode = 0;
};

// No event loop, UI policy, automatic elevation or process-wide output belongs
// here. The supplied UWF port owns execution scheduling and provider selection.
[[nodiscard]] ConsoleCommandResult executeConsoleCommand(const UwfmgrCommand& command, const compat::Uwf& system, const ConsoleEnvironment& environment,
                                                         const compat::Context& context = {});
[[nodiscard]] bool consoleCommandRequiresInitialRefresh(UwfmgrKind kind) noexcept;
[[nodiscard]] int consoleFailureExitCode(compat::ErrorKind kind);
// Stable English presentation; original provider text remains in Failure.
[[nodiscard]] std::string_view consoleFailureSummary(compat::ErrorKind kind);
}  // namespace uwf::app
