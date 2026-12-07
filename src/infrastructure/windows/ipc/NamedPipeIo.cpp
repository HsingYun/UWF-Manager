// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/ipc/NamedPipeIo.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <stdexcept>

#include "infrastructure/windows/errors/WindowsSystemError.h"
#include "infrastructure/windows/resources/UniqueHandle.h"

namespace uwf::windows {
namespace {
bool disconnectedError(const DWORD error) {
  return error == ERROR_BROKEN_PIPE || error == ERROR_NO_DATA || error == ERROR_PIPE_NOT_CONNECTED || error == ERROR_PIPE_LISTENING || error == ERROR_BAD_PIPE;
}

bool stopped(const NamedPipeIoContext& context) {
  if (!context.stopEvent) return false;
  const auto wait = WaitForSingleObject(context.stopEvent, 0);
  if (wait == WAIT_FAILED) throwLastWindowsError("observe named pipe stop event");
  return wait == WAIT_OBJECT_0;
}

DWORD remainingWait(const NamedPipeIoContext& context) {
  if (!context.deadline) return INFINITE;
  const auto now = std::chrono::steady_clock::now();
  if (now >= *context.deadline) return 0;
  const auto milliseconds = std::chrono::ceil<std::chrono::milliseconds>(*context.deadline - now).count();
  return static_cast<DWORD>(std::min<std::int64_t>(milliseconds, std::numeric_limits<DWORD>::max() - 1));
}

struct CancelDrainResult {
  bool completed = false;
  DWORD transferred = 0;
};

CancelDrainResult cancelAndDrain(const HANDLE pipe, OVERLAPPED& overlapped) noexcept {
  // Cancellation is a request. The kernel still owns OVERLAPPED and buffers
  // until the final completion is collected, including a completion racing us.
  (void)CancelIoEx(pipe, &overlapped);
  DWORD transferred = 0;
  if (GetOverlappedResult(pipe, &overlapped, &transferred, TRUE) != FALSE) {
    return {true, transferred};
  }
  return {false, 0};
}

struct IoCompletion {
  NamedPipeIoResult result = NamedPipeIoResult::Completed;
  DWORD transferred = 0;
};

IoCompletion awaitPendingIo(const HANDLE pipe, OVERLAPPED& overlapped, const NamedPipeIoContext& context) {
  const std::array events{context.stopEvent, overlapped.hEvent};
  for (;;) {
    const DWORD wait = WaitForMultipleObjects(context.stopEvent ? 2 : 1, events.data() + (context.stopEvent ? 0 : 1), FALSE, remainingWait(context));
    if (context.stopEvent && wait == WAIT_OBJECT_0) {
      (void)cancelAndDrain(pipe, overlapped);
      return {NamedPipeIoResult::Stopped, 0};
    }
    if (wait == WAIT_TIMEOUT) {
      // A very distant deadline can require more than one DWORD-sized wait.
      if (remainingWait(context) != 0) continue;
      const auto drained = cancelAndDrain(pipe, overlapped);
      if (drained.completed) return {NamedPipeIoResult::Completed, drained.transferred};
      return {stopped(context) ? NamedPipeIoResult::Stopped : NamedPipeIoResult::TimedOut, 0};
    }
    if (wait != WAIT_OBJECT_0 + (context.stopEvent ? 1 : 0)) {
      const auto error = GetLastError();
      (void)cancelAndDrain(pipe, overlapped);
      throw WindowsSystemError(error, "wait for named pipe operation");
    }
    DWORD transferred = 0;
    if (!GetOverlappedResult(pipe, &overlapped, &transferred, FALSE)) {
      const DWORD error = GetLastError();
      if (disconnectedError(error)) return {NamedPipeIoResult::Disconnected, 0};
      if (error == ERROR_OPERATION_ABORTED) return {stopped(context) ? NamedPipeIoResult::Stopped : NamedPipeIoResult::Disconnected, 0};
      throw WindowsSystemError(error, "complete named pipe operation");
    }
    return {NamedPipeIoResult::Completed, transferred};
  }
}

template <typename Start>
IoCompletion runIo(const HANDLE pipe, const NamedPipeIoContext& context, Start&& start, const bool queryBytesOnSync = true) {
  if (stopped(context)) return {NamedPipeIoResult::Stopped, 0};
  if (remainingWait(context) == 0) return {NamedPipeIoResult::TimedOut, 0};
  UniqueHandle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
  if (!event.valid()) throwLastWindowsError("create named pipe operation event");
  OVERLAPPED overlapped{};
  overlapped.hEvent = event.get();
  if (start(overlapped)) {
    DWORD transferred = 0;
    if (queryBytesOnSync && !GetOverlappedResult(pipe, &overlapped, &transferred, FALSE)) {
      const DWORD error = GetLastError();
      if (disconnectedError(error)) return {NamedPipeIoResult::Disconnected, 0};
      throw WindowsSystemError(error, "collect synchronous named pipe result");
    }
    return {NamedPipeIoResult::Completed, transferred};
  }
  const DWORD error = GetLastError();
  if (error == ERROR_IO_PENDING) return awaitPendingIo(pipe, overlapped, context);
  if (disconnectedError(error)) return {NamedPipeIoResult::Disconnected, 0};
  throw WindowsSystemError(error, "start named pipe operation");
}
}  // namespace

NamedPipeIoResult connectNamedPipe(const HANDLE pipe, const NamedPipeIoContext& context) {
  return runIo(
             pipe, context,
             [&](OVERLAPPED& overlapped) {
               if (ConnectNamedPipe(pipe, &overlapped)) return true;
               return GetLastError() == ERROR_PIPE_CONNECTED;
             },
             false)
      .result;
}
NamedPipeIoResult readNamedPipe(const HANDLE pipe, std::span<std::byte> bytes, const NamedPipeIoContext& context) {
  std::size_t offset = 0;
  while (offset < bytes.size()) {
    const DWORD requested = static_cast<DWORD>(std::min(bytes.size() - offset, static_cast<std::size_t>(std::numeric_limits<DWORD>::max())));
    const auto completion =
        runIo(pipe, context, [&](OVERLAPPED& overlapped) { return ReadFile(pipe, bytes.data() + offset, requested, nullptr, &overlapped) != FALSE; });
    if (completion.result != NamedPipeIoResult::Completed) return completion.result;
    if (completion.transferred == 0) return NamedPipeIoResult::Disconnected;
    offset += completion.transferred;
  }
  return NamedPipeIoResult::Completed;
}
NamedPipeIoResult writeNamedPipe(const HANDLE pipe, std::span<const std::byte> bytes, const NamedPipeIoContext& context) {
  std::size_t offset = 0;
  while (offset < bytes.size()) {
    const DWORD requested = static_cast<DWORD>(std::min(bytes.size() - offset, static_cast<std::size_t>(std::numeric_limits<DWORD>::max())));
    const auto completion =
        runIo(pipe, context, [&](OVERLAPPED& overlapped) { return WriteFile(pipe, bytes.data() + offset, requested, nullptr, &overlapped) != FALSE; });
    if (completion.result != NamedPipeIoResult::Completed) return completion.result;
    if (completion.transferred == 0) return NamedPipeIoResult::Disconnected;
    offset += completion.transferred;
  }
  return NamedPipeIoResult::Completed;
}
NamedPipeFrameResult readNamedPipeFrame(const HANDLE pipe, std::span<std::byte> bytes, const HANDLE stopEvent,
                                        const std::chrono::milliseconds exchangeTimeout) {
  if (bytes.empty() || exchangeTimeout <= std::chrono::milliseconds::zero())
    throw std::invalid_argument("a named pipe frame requires bytes and a positive timeout");
  NamedPipeIoContext context{stopEvent};
  const DWORD requested = static_cast<DWORD>(std::min(bytes.size(), static_cast<std::size_t>(std::numeric_limits<DWORD>::max())));
  const auto first = runIo(pipe, context, [&](OVERLAPPED& overlapped) { return ReadFile(pipe, bytes.data(), requested, nullptr, &overlapped) != FALSE; });
  if (first.result != NamedPipeIoResult::Completed) return {first.result, context};
  if (first.transferred == 0) return {NamedPipeIoResult::Disconnected, context};
  context.deadline = std::chrono::steady_clock::now() + exchangeTimeout;
  if (first.transferred >= bytes.size()) return {NamedPipeIoResult::Completed, context};
  return {readNamedPipe(pipe, bytes.subspan(first.transferred), context), context};
}
}  // namespace uwf::windows
