// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <cstddef>
#include <exception>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>
#include <variant>

namespace uwf::windows {

// Owns initialized COM MTA workers; startup propagates initialization failures.
// Destruction drains accepted work and joins workers, so the last owner must
// be released outside the pool. invoke does not pump caller GUI/COM events;
// work must not depend synchronously on that caller or return apartment-bound resources.
class MtaExecutor final {
 public:
  // Each initialized worker drains its queue, calls onWorkerExit, then releases COM.
  using WorkerExit = void (*)() noexcept;
  explicit MtaExecutor(std::size_t workerCount, WorkerExit onWorkerExit = nullptr);
  ~MtaExecutor();
  MtaExecutor(const MtaExecutor&) = delete;
  MtaExecutor& operator=(const MtaExecutor&) = delete;

  template <typename Work>
  [[nodiscard]] auto submit(Work work) -> std::future<std::invoke_result_t<Work>> {
    using Value = std::invoke_result_t<Work>;
    using Storage =
        std::conditional_t<std::is_void_v<Value>, std::monostate, std::conditional_t<std::is_reference_v<Value>, std::remove_reference_t<Value>*, Value>>;
    struct ConcreteTask final : Task {
      explicit ConcreteTask(Work callable) : work(std::move(callable)) {}
      void run() noexcept override {
        // A future may outlive the pool; release callable captures on the MTA
        // worker before the worker returns to the idle stack and wakes the future.
        auto current = std::move(work);
        work.reset();
        try {
          if constexpr (std::is_void_v<Value>) {
            std::invoke(std::move(*current));
            value.emplace();
          } else if constexpr (std::is_reference_v<Value>) {
            value.emplace(std::addressof(std::invoke(std::move(*current))));
          } else {
            value.emplace(std::invoke(std::move(*current)));
          }
        } catch (...) {
          failure = std::current_exception();
        }
      }
      void publish() noexcept override {
        try {
          if (failure) {
            promise.set_exception(std::move(failure));
          } else if constexpr (std::is_void_v<Value>) {
            promise.set_value();
          } else if constexpr (std::is_reference_v<Value>) {
            promise.set_value(**value);
          } else {
            promise.set_value(std::move(*value));
          }
        } catch (...) {
          try {
            promise.set_exception(std::current_exception());
          } catch (...) {
          }
        }
      }
      std::optional<Work> work;
      std::promise<Value> promise;
      std::optional<Storage> value;
      std::exception_ptr failure;
    };
    auto task = std::make_unique<ConcreteTask>(std::move(work));
    auto result = task->promise.get_future();
    enqueue(std::move(task));
    return result;
  }

  template <typename Work>
  auto invoke(Work work) -> std::invoke_result_t<Work> {
    // Inline reentry avoids waiting behind the current pool operation.
    if (isCurrentThread()) return std::invoke(std::move(work));
    return submit(std::move(work)).get();
  }

  [[nodiscard]] bool isCurrentThread() const noexcept;

 private:
  struct Task {
    virtual ~Task() = default;
    virtual void run() noexcept = 0;
    virtual void publish() noexcept = 0;
  };
  void enqueue(std::unique_ptr<Task> task);
  struct State;
  std::unique_ptr<State> m_state;
};

}  // namespace uwf::windows
