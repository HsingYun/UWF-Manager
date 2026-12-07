// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "domain/uwf/solvers/UwfFailureSolver.h"

#include <type_traits>
#include <utility>

namespace uwf::compat {
std::optional<Reject> inferUwfRequestFailure(const Request& request, const UwfStateFacts& facts) {
  return std::visit(
      [&](const auto& operation) -> std::optional<Reject> {
        using R = std::decay_t<decltype(operation)>;
        if constexpr (std::is_same_v<R, SetVolume> || std::is_same_v<R, CreateSwapfile>) {
          // A rejected first step has no effect. Later failures can follow a successful registration.
          if (const auto first = requiredVolumeRegistration(operation, volumePresence(facts.next, operation.volume)))
            return requestAdmissionFailure(*first, facts);
        }
        return {};
      },
      request);
}
SolverEvaluation solveUwfRequest(const Request& request, const UwfStateFacts& facts) {
  SolverEvaluation result{request, Continue{}, {operationName(request), true}};
  auto rejection = requestAdmissionFailure(request, facts);
  if (!rejection) rejection = inferUwfRequestFailure(request, facts);
  if (rejection) {
    result.parameters.staticallyValid = rejection->rule != RuleId::InvalidRequest;
    result.decision = std::move(*rejection);
  }
  return result;
}
}  // namespace uwf::compat
