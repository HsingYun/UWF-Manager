// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/uwf/adapters/UwfCall.h"

#include <algorithm>
#include <bit>
#include <format>
#include <utility>

#include "application/operations/contracts/OperationError.h"
#include "foundation/logging/Log.h"

namespace uwf::app {
WriteEffect uwfWriteEffect(const compat::Effect effect) {
  switch (effect) {
    case compat::Effect::None:
      return WriteEffect::None;
    case compat::Effect::Confirmed:
      return WriteEffect::Confirmed;
    case compat::Effect::Uncertain:
      return WriteEffect::Uncertain;
  }
  return WriteEffect::Uncertain;
}

OperationFailureKind uwfFailureKind(const compat::ErrorKind kind) {
  switch (kind) {
    case compat::ErrorKind::NotFound:
      return OperationFailureKind::NotFound;
    case compat::ErrorKind::InvalidArgument:
      return OperationFailureKind::InvalidArgument;
    case compat::ErrorKind::Canceled:
      return OperationFailureKind::Canceled;
    case compat::ErrorKind::ResourceExhausted:
      return OperationFailureKind::ResourceExhausted;
    case compat::ErrorKind::Unsupported:
      return OperationFailureKind::Unsupported;
    case compat::ErrorKind::Unavailable:
      return OperationFailureKind::Unavailable;
    case compat::ErrorKind::AccessDenied:
      return OperationFailureKind::AccessDenied;
    case compat::ErrorKind::Conflict:
      return OperationFailureKind::Conflict;
    case compat::ErrorKind::Protocol:
      return OperationFailureKind::Protocol;
    default:
      return OperationFailureKind::Failed;
  }
}

OperationFailure uwfOperationFailure(const compat::Failure& failure) {
  OperationFailure result{uwfFailureKind(failure.kind), uwfWriteEffect(failure.effect)};
  for (auto it = failure.diagnostics.rbegin(); it != failure.diagnostics.rend(); ++it) {
    if (it->code) {
      result.diagnostic = {std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(it->code)), 0};
      break;
    }
  }
  return result;
}

std::string uwfDiagnostics(const compat::Error& error) {
  std::vector<std::string> entries;
  const auto append = [&](const std::string& line) {
    if (!line.empty() && std::ranges::find(entries, line) == entries.end()) entries.push_back(line);
  };
  const auto appendFailure = [&](const compat::Failure& failure) {
    append(failure.message);
    for (const auto& diagnostic : failure.diagnostics) {
      const bool detailCovered =
          !diagnostic.detail.empty() &&
          (diagnostic.detail == failure.message || (!diagnostic.operation.empty() && failure.message == diagnostic.operation + ": " + diagnostic.detail));
      if (detailCovered) {
        if (diagnostic.code) append(std::format("{}: {} (code=0x{:X})", diagnostic.backend, diagnostic.operation, static_cast<std::uint32_t>(diagnostic.code)));
        continue;
      }
      append(std::format("{}: {} (code=0x{:X}) {}", diagnostic.backend, diagnostic.operation, static_cast<std::uint32_t>(diagnostic.code), diagnostic.detail));
    }
  };
  append(error.failure().message);
  for (const auto& attempt : error.attempts()) {
    if (attempt.capability.support == compat::Support::Unsupported || attempt.capability.support == compat::Support::Unavailable)
      append(attempt.backend + ": " + attempt.capability.reason);
    if (attempt.failure) {
      appendFailure(*attempt.failure);
    }
  }
  appendFailure(error.failure());
  std::string result;
  for (const auto& entry : entries) {
    if (!result.empty()) result += '\n';
    result += entry;
  }
  return result;
}

namespace {
class UwfOperationError final : public OperationError {
 public:
  explicit UwfOperationError(const compat::Error& error)
      : OperationError(operationErrorCode(uwfFailureKind(error.failure().kind)), error.failure().message, uwfWriteEffect(error.failure().effect)),
        m_failure(uwfOperationFailure(error.failure())),
        m_details(uwfDiagnostics(error)) {}
  const char* what() const noexcept override { return m_details.c_str(); }
  OperationFailureKind failureKind() const noexcept override { return m_failure.kind; }
  OperationDiagnostic diagnostic() const noexcept override { return m_failure.diagnostic; }

 private:
  OperationFailure m_failure;
  std::string m_details;
};
}  // namespace

[[noreturn]] void throwUwfOperationError(const compat::Error& error) { throw UwfOperationError(error); }
compat::Response uwfWriteResponse(const compat::Uwf& system, const compat::Request& request, const compat::Context& context) {
  try {
    auto response = system.execute(request, context);
    for (const auto& warning : response.warnings) UWF_LOG_W("uwf") << warning;
    return response;
  } catch (const compat::Error& error) {
    throwUwfOperationError(error);
  }
}
WriteEffect callUwfWrite(const compat::Uwf& system, const compat::Request& request, const compat::Context& context) {
  auto response = uwfWriteResponse(system, request, context);
  if (response.failure) throwUwfOperationError(compat::Error(std::move(*response.failure), std::move(response.attempts)));
  return uwfWriteEffect(response.effect);
}
void setUwfServicingMode(const compat::Uwf& system, const bool enabled, const std::stop_token stop) {
  const auto effect = callUwfWrite(system, compat::SetBoolean{compat::BooleanProperty::ServicingEnabled, enabled}, {.stop = stop});
  const auto state = system.stateSnapshot();
  if (!enabled && state->runtime.servicingStatus == compat::servicingStatus::failed)
    throw OperationError(operationErrorCode(OperationFailureKind::Failed), "Servicing exit failed to restore the previous UWF filter state", effect);
  if (state->next.servicingEnabled != enabled)
    throw OperationError(operationErrorCode(OperationFailureKind::Unavailable), "The next-session servicing state could not be confirmed", effect);
}
}  // namespace uwf::app
