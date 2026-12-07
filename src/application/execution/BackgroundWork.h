// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QFuture>
#include <QPromise>
#include <QThreadPool>
#include <atomic>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <system_error>
#include <type_traits>
#include <utility>
#include <variant>

#include "application/operations/contracts/OperationError.h"

namespace uwf::app {
using BackgroundThreadInitializer = void (*)() noexcept;

namespace detail {
inline std::atomic<BackgroundThreadInitializer>& backgroundThreadInitializer() noexcept {
  static std::atomic<BackgroundThreadInitializer> initializer{nullptr};
  return initializer;
}
inline void initializeCurrentBackgroundThread() noexcept {
  thread_local bool initialized = false;
  if (initialized) return;
  if (const auto init = backgroundThreadInitializer().load(std::memory_order_acquire)) {
    init();
    initialized = true;
  }
}
}  // namespace detail

inline void setBackgroundThreadInitializer(const BackgroundThreadInitializer initializer) noexcept {
  detail::backgroundThreadInitializer().store(initializer, std::memory_order_release);
}

template <typename Value>
using BackgroundResult = std::variant<Value, std::exception_ptr>;

// The caller supplies owned inputs and a cooperative stop token. Neither the
// future nor its destruction joins the worker; results contain no receiver.
template <typename Work>
auto launchBackground(Work work, const std::stop_token stop = {}) {
  using Outcome = BackgroundResult<std::invoke_result_t<Work, std::stop_token>>;
  auto promise = std::make_shared<QPromise<Outcome>>();
  promise->start();
  auto future = promise->future();
  try {
    auto* pool = QThreadPool::globalInstance();
    if (!pool)
      throw OperationError(std::make_error_code(std::errc::resource_unavailable_try_again), "Background thread pool is unavailable", WriteEffect::None);
    pool->start([promise, stop, task = std::optional<Work>(std::move(work))]() mutable {
      detail::initializeCurrentBackgroundThread();
      try {
        promise->addResult(Outcome{std::in_place_index<0>, std::invoke(*task, stop)});
      } catch (...) {
        promise->addResult(Outcome{std::in_place_index<1>, std::current_exception()});
      }
      // Release captured worker inputs before signaling completion to the receiver thread.
      task.reset();
      promise->finish();
    });
  } catch (...) {
    promise->addResult(Outcome{std::in_place_index<1>, std::current_exception()});
    promise->finish();
  }
  return future;
}

template <typename Value>
BackgroundResult<Value> takeBackgroundOutcome(QFuture<BackgroundResult<Value>> future) {
  if (future.isCanceled() || !future.isResultReadyAt(0))
    return std::make_exception_ptr(OperationError(std::make_error_code(std::errc::operation_canceled), "Background operation was canceled", WriteEffect::None));
  return future.takeResult();
}

template <typename Value>
Value takeBackgroundResult(QFuture<BackgroundResult<Value>> future) {
  auto result = takeBackgroundOutcome(std::move(future));
  if (const auto* error = std::get_if<std::exception_ptr>(&result)) std::rethrow_exception(*error);
  return std::get<Value>(std::move(result));
}
}  // namespace uwf::app
