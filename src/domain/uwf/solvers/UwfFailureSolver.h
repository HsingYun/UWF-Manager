// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <string>
#include <variant>

#include "domain/uwf/policies/RequestAdmissionRules.h"

namespace uwf::compat {
struct Continue {};
using SolverDecision = std::variant<Continue, Reject>;
struct ParameterAssessment {
  std::string operation;
  bool staticallyValid = true;
};
struct SolverEvaluation {
  Request arguments;
  SolverDecision decision;
  ParameterAssessment parameters;
};
// Pure partial-information inference. Continue never supplies execution facts
// or grants permission; every backend remains an independent implementation.
[[nodiscard]] SolverEvaluation solveUwfRequest(const Request& request, const UwfStateFacts& facts);
// The public boundary has already checked requestAdmissionFailure. An optional
// proof can end the operation before its transaction or provider lookup begins.
[[nodiscard]] std::optional<Reject> inferUwfRequestFailure(const Request& request, const UwfStateFacts& facts);
}  // namespace uwf::compat
