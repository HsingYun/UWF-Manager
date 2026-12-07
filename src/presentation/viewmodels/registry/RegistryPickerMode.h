// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

namespace uwf::presentation {

enum class RegistryPickerMode {
  CommitValue,  // Exact values, including the default value, or a whole key.
  DeleteValue,  // Named values or a whole key; excludes default-value deletion.
  Exclusion,    // Key exclusions only.
};

}  // namespace uwf::presentation
