// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/execution/MtaExecutor.h"

#include <condition_variable>
#include <deque>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <vector>

#include "infrastructure/windows/process/CrashHandler.h"
#include "infrastructure/windows/resources/ComApartment.h"

namespace uwf::windows {

struct MtaExecutor::State final {
  struct WorkerSlot final {
    std::condition_variable wake;
    std::unique_ptr<Task> assigned;
    bool idle = false;
  };

  State(const std::size_t workerCount, const WorkerExit onWorkerExit) {
    if (workerCount == 0) throw std::invalid_argument("An MTA executor requires at least one worker");
    std::vector<std::future<void>> initialization;
    initialization.reserve(workerCount);
    slots.reserve(workerCount);
    idleStack.reserve(workerCount);
    workers.reserve(workerCount);
    for (std::size_t index = 0; index < workerCount; ++index) slots.push_back(std::make_unique<WorkerSlot>());
    try {
      for (std::size_t index = 0; index < workerCount; ++index) {
        std::promise<void> ready;
        initialization.push_back(ready.get_future());
        WorkerSlot* slot = slots[index].get();
        workers.emplace_back([this, slot, onWorkerExit, ready = std::move(ready)]() mutable {
          CrashHandler::reserveCurrentThreadStack();
          const ScopedComApartment apartment(ComApartmentMode::Multithreaded);
          if (!apartment.initialized()) {
            ready.set_exception(std::make_exception_ptr(
                std::system_error(static_cast<int>(apartment.status()), std::system_category(), "Initialize MTA executor COM apartment")));
            return;
          }
          const WorkerMembership membership(this);
          {
            const std::lock_guard lock(mutex);
            slot->idle = true;
            idleStack.push_back(slot);
          }
          ready.set_value();
          drain(*slot);
          if (onWorkerExit) onWorkerExit();
        });
      }
      for (auto& ready : initialization) ready.get();
    } catch (...) {
      // Wake initialized workers on startup failure; jthread stop alone does
      // not wake these condition-variable slots.
      stopAndJoin();
      throw;
    }
  }

  ~State() { stopAndJoin(); }

  void stopAndJoin() noexcept {
    // Self-join violates the executor's owner-lifetime contract.
    if (current == this) std::terminate();
    {
      const std::lock_guard lock(mutex);
      accepting = false;
      idleStack.clear();
    }
    for (const auto& slot : slots) slot->wake.notify_one();
    for (auto& worker : workers)
      if (worker.joinable()) worker.join();
  }

  void enqueue(std::unique_ptr<Task> task) {
    // Dispatch to the most recently active idle worker (LIFO) so serial calls
    // reuse thread-local WMI connections and class caches instead of hopping.
    WorkerSlot* target = nullptr;
    {
      const std::lock_guard lock(mutex);
      if (!accepting) throw std::runtime_error("The MTA executor is stopping");
      if (!idleStack.empty()) {
        target = idleStack.back();
        idleStack.pop_back();
        target->idle = false;
        target->assigned = std::move(task);
      } else {
        pending.push_back(std::move(task));
      }
    }
    if (target) target->wake.notify_one();
  }

  void drain(WorkerSlot& slot) {
    for (;;) {
      std::unique_ptr<Task> task;
      {
        std::unique_lock lock(mutex);
        if (slot.assigned) {
          task = std::move(slot.assigned);
        } else if (!pending.empty()) {
          if (slot.idle) {
            std::erase(idleStack, &slot);
            slot.idle = false;
          }
          task = std::move(pending.front());
          pending.pop_front();
        } else if (!accepting) {
          slot.idle = false;
          return;
        } else {
          if (!slot.idle) {
            slot.idle = true;
            idleStack.push_back(&slot);
          }
          slot.wake.wait(lock, [&] { return slot.assigned != nullptr || !pending.empty() || !accepting; });
          if (slot.assigned) {
            task = std::move(slot.assigned);
          } else if (!pending.empty()) {
            if (slot.idle) {
              std::erase(idleStack, &slot);
              slot.idle = false;
            }
            task = std::move(pending.front());
            pending.pop_front();
          } else {
            slot.idle = false;
            return;
          }
        }
      }
      task->run();
      {
        // Return this warm worker to the LIFO idle stack before publishing the
        // future so a tight serial follow-up invoke() deterministically reuses it.
        const std::lock_guard lock(mutex);
        if (accepting && pending.empty() && !slot.assigned && !slot.idle) {
          slot.idle = true;
          idleStack.push_back(&slot);
        }
      }
      task->publish();
      task.reset();
    }
  }

  struct WorkerMembership final {
    explicit WorkerMembership(const State* state) : previous(current) { current = state; }
    ~WorkerMembership() { current = previous; }
    WorkerMembership(const WorkerMembership&) = delete;
    WorkerMembership& operator=(const WorkerMembership&) = delete;
    const State* previous;
  };
  inline static thread_local const State* current = nullptr;

  std::mutex mutex;
  std::vector<std::unique_ptr<WorkerSlot>> slots;
  std::vector<WorkerSlot*> idleStack;
  std::deque<std::unique_ptr<Task>> pending;
  bool accepting = true;
  // Declared last so destruction joins workers before releasing shared state.
  std::vector<std::jthread> workers;
};

MtaExecutor::MtaExecutor(const std::size_t workerCount, const WorkerExit onWorkerExit) : m_state(std::make_unique<State>(workerCount, onWorkerExit)) {}
MtaExecutor::~MtaExecutor() {
  // Keep membership observable while accepted callables and their captures are
  // drained. unique_ptr destruction can clear m_state before deleting State.
  m_state->stopAndJoin();
}
void MtaExecutor::enqueue(std::unique_ptr<Task> task) { m_state->enqueue(std::move(task)); }
bool MtaExecutor::isCurrentThread() const noexcept { return State::current == m_state.get(); }

}  // namespace uwf::windows
