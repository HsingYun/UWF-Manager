// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QString>
#include <exception>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "application/commit/contracts/CommitResult.h"
#include "application/operations/contracts/OperationError.h"
#include "foundation/logging/Log.h"

namespace uwf::app {

namespace detail {

struct ExistenceObservation {
  std::optional<bool> value;
  QString failure;
  bool unknownFailure = false;
};

template <typename ExistsFn, typename Target>
[[nodiscard]] ExistenceObservation observeExistence(ExistsFn& existsFn, const Target& target) {
  try {
    return {.value = existsFn(target), .failure = {}, .unknownFailure = false};
  } catch (const std::exception& error) {
    return {.value = std::nullopt, .failure = QString::fromUtf8(error.what()), .unknownFailure = false};
  } catch (...) {
    return {.value = std::nullopt, .failure = QStringLiteral("Unknown error while reading the target state."), .unknownFailure = true};
  }
}

}  // namespace detail

template <typename Target, typename CommitFn, typename ExistsFn = decltype(nullptr), typename Validate = decltype(nullptr)>
[[nodiscard]] CommitTargetResult executeCommitTarget(const Target& target, const QString& display, const CommitOperation operation, CommitFn& commitOne,
                                                     ExistsFn& existsFn, Validate validate = nullptr) {
  constexpr bool kHasExists = !std::is_same_v<ExistsFn, decltype(nullptr)>;
  if constexpr (!kHasExists) {
    if (operation == CommitOperation::DeleteAndPersist) throw std::invalid_argument("deletion verification requires a target existence observation");
  }
  std::optional<bool> existedBefore;
  std::optional<bool> existsAfter;
  if constexpr (kHasExists) {
    const auto observation = detail::observeExistence(existsFn, target);
    existedBefore = observation.value;
    if (!observation.value) {
      UWF_LOG_W("commit") << "target state unavailable before operation; continuing with provider call: target=" << display.toStdString()
                          << " error=" << observation.failure.toStdString();
    }
  }
  OperationDiagnostic diagnostic;
  QString failureDetail = {};
  QString authoritativeFailure = {};
  CommitMessage message{};
  auto verificationFailure = CommitVerificationFailure::None;
  QString verificationError = {};
  bool verificationErrorUnknown = false;
  bool succeeded = false;
  WriteEffect commitEffect = WriteEffect::None;
  WriteEffect failureEffect = WriteEffect::None;
  auto failureKind = OperationFailureKind::Other;
  bool dispatched = false;
  try {
    if constexpr (!std::is_same_v<Validate, decltype(nullptr)>) validate();
    dispatched = true;
    static_assert(std::is_same_v<std::invoke_result_t<CommitFn&, const Target&>, WriteEffect>, "executeCommitTarget commit callback must return WriteEffect");
    commitEffect = commitOne(target);
    succeeded = true;
  } catch (const CommitFailureError& error) {
    diagnostic = error.diagnostic();
    failureKind = error.failureKind();
    failureEffect = dispatched ? error.writeEffect() : WriteEffect::None;
    failureDetail = QString::fromUtf8(error.what());
    message = error.message();
  } catch (const OperationError& error) {
    diagnostic = error.diagnostic();
    failureKind = error.failureKind();
    failureEffect = dispatched ? error.writeEffect() : WriteEffect::None;
    failureDetail = QString::fromUtf8(error.what());
  } catch (const std::exception& error) {
    failureEffect = dispatched ? WriteEffect::Uncertain : WriteEffect::None;
    failureDetail = QString::fromUtf8(error.what());
  } catch (...) {
    failureEffect = dispatched ? WriteEffect::Uncertain : WriteEffect::None;
    failureDetail = QStringLiteral("The operation failed with an unknown error.");
    verificationFailure = CommitVerificationFailure::UnknownOperationError;
  }
  if constexpr (kHasExists) {
    const auto observation = detail::observeExistence(existsFn, target);
    existsAfter = observation.value;
    if (!observation.value) {
      // Current-view observations do not establish durable deletion.
      if (operation == CommitOperation::DeleteAndPersist && (succeeded || failureEffect != WriteEffect::None)) {
        const bool confirmed = succeeded && commitEffect == WriteEffect::Confirmed;
        if (succeeded) failureEffect = commitEffect;
        succeeded = false;
        verificationFailure = confirmed ? CommitVerificationFailure::AcceptedUnverified : CommitVerificationFailure::ResultUnverified;
        verificationError = observation.failure;
        verificationErrorUnknown = observation.unknownFailure;
        authoritativeFailure =
            confirmed ? QStringLiteral("The system accepted the deletion request, but the target state could not be verified: %1").arg(observation.failure)
                      : QStringLiteral("The target state could not be verified, so the operation result is unknown: %1").arg(observation.failure);
      }
    } else if (operation == CommitOperation::DeleteAndPersist && succeeded && *observation.value) {
      succeeded = false;
      failureEffect = commitEffect;
      verificationFailure = CommitVerificationFailure::StillExistsAfterDeletion;
      authoritativeFailure = QStringLiteral("The system accepted the deletion request, but the target still exists after verification.");
    }
  }

  return {.existedBefore = existedBefore,
          .existsAfter = existsAfter,
          .diagnostic = diagnostic,
          .failureDetail = std::move(failureDetail),
          .authoritativeFailure = std::move(authoritativeFailure),
          .succeeded = succeeded,
          .failureKind = failureKind,
          .failureEffect = failureEffect,
          .message = std::move(message),
          .verificationFailure = verificationFailure,
          .verificationError = std::move(verificationError),
          .verificationErrorUnknown = verificationErrorUnknown};
}

}  // namespace uwf::app
