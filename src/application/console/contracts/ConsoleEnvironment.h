// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <string>

namespace uwf::app {

struct ConsoleVolumeTarget {
  std::string id;
  std::string driveLetter;
  bool bindByDriveLetter = false;
};

struct ConsoleFileTarget {
  std::string volume;
  // Original body after the explicit CLI volume root. An omitted body is
  // empty, not "\\"; each complete UWF operation validates its own target.
  std::string path;
};

// Resolves user-facing paths without introducing platform APIs into command
// semantics. Failures retain typed UWF errors and original platform diagnostics.
class ConsoleEnvironment {
 public:
  virtual ~ConsoleEnvironment() = default;
  [[nodiscard]] virtual ConsoleVolumeTarget resolveVolume(const std::string& operand) const = 0;
  [[nodiscard]] virtual ConsoleFileTarget resolveFile(const std::string& operand) const = 0;
};

}  // namespace uwf::app
