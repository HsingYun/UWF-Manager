// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <functional>
#include <mutex>
#include <type_traits>

#include "FakeUwfBackend.h"

namespace uwf::simulation {
// Shared machine behind one or more simulated providers. The provider holds its lock across
// capability checks, primitive execution and receipt recording.
class FakeUwfBackend::System final {
 public:
  using Checkpoint = std::function<void(FaultTiming, compat::Effect)>;
  struct Failure {
    compat::ErrorKind kind;
    std::string message;
    compat::Effect effect = compat::Effect::None;
    std::int64_t code = 0;
    bool capturedStatus = false;
    // The control protocol can report NTSTATUS while the public DLL returns HRESULT.
    std::optional<std::int64_t> publicStatus = std::nullopt;
  };

  template <class R>
  static constexpr bool hasNoPrimitive = compat::isAllVolumeProtectionRequest<R> || std::is_same_v<R, compat::SetOverlayOption> ||
                                         std::is_same_v<R, compat::FindFileExclusion> || std::is_same_v<R, compat::FindRegistryExclusion>;

  explicit System(State initial);
  [[nodiscard]] bool configuredWithoutDriveLetter(const std::string& id) const;

 private:
  friend class FakeUwfBackend;
  [[nodiscard]] compat::Value dispatch(const compat::Request& request, const Checkpoint& checkpoint);
  std::mutex mutex;
  State state;
};
}  // namespace uwf::simulation
