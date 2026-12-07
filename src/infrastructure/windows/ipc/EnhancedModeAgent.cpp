// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/ipc/EnhancedModeAgent.h"

#include <windows.h>

#include <QScopeGuard>
#include <algorithm>
#include <array>
#include <chrono>
#include <exception>
#include <limits>
#include <optional>
#include <span>

#include "foundation/logging/Log.h"
#include "infrastructure/windows/errors/WindowsSystemError.h"
#include "infrastructure/windows/ipc/EnhancedModeProtocol.h"
#include "infrastructure/windows/ipc/NamedPipeIo.h"
#include "infrastructure/windows/process/CrashHandler.h"
#include "infrastructure/windows/resources/UniqueHandle.h"
#include "infrastructure/windows/security/ExecutableIdentity.h"
#include "infrastructure/windows/security/TokenSecurity.h"

namespace uwf::windows {

namespace {

constexpr auto kReconnectInitialDelay = std::chrono::milliseconds{250};
constexpr auto kReconnectMaximumDelay = std::chrono::seconds{5};
constexpr auto kConnectionFailureGrace = std::chrono::seconds{1};

bool isLocalSystemServiceProcess(const DWORD processId) {
  if (processId == 0) return false;
  const UniqueHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId));
  if (!process.valid() || !windows::sameFile(windows::processImagePath(process.get()), windows::processImagePath(GetCurrentProcess()))) return false;

  DWORD sessionId = std::numeric_limits<DWORD>::max();
  if (!ProcessIdToSessionId(processId, &sessionId) || sessionId != 0) return false;

  HANDLE rawToken = nullptr;
  if (!OpenProcessToken(process.get(), TOKEN_QUERY, &rawToken)) return false;
  const UniqueHandle token(rawToken);
  return isLocalSystemToken(token.get());
}

bool readAgentHandshake(const HANDLE pipe, const HANDLE stopEvent, const std::stop_token stopToken) {
  std::array<char, kEnhancedAgentHandshake.size()> received{};
  const NamedPipeIoContext context{stopEvent, std::chrono::steady_clock::now() + kEnhancedAgentExchangeTimeout};
  return readNamedPipe(pipe, std::as_writable_bytes(std::span{received}), context) == NamedPipeIoResult::Completed && !stopToken.stop_requested() &&
         received == kEnhancedAgentHandshake;
}

}  // namespace

struct EnhancedModeAgent::ControlChannel {
  ControlChannel() : stopEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {
    if (!stopEvent.valid()) throw WindowsSystemError(GetLastError(), "create enhanced mode agent stop event");
  }

  [[nodiscard]] bool send(EnhancedAgentControl control);

  std::mutex stateMutex;
  std::mutex requestMutex;
  std::condition_variable changed;
  UniqueHandle stopEvent;
  HANDLE pipe = nullptr;
  bool stopped = false;
  std::uint64_t generation = 0;
  std::uint64_t nextRequestId = 1;
  std::optional<EnhancedAgentControlMessage> lastAcknowledgement;
};

EnhancedModeAgent::EnhancedModeAgent(QObject* parent) : app::EnhancedModeAgentConnection(parent), m_control(std::make_shared<ControlChannel>()) {}

EnhancedModeAgent::~EnhancedModeAgent() { stop(); }

void EnhancedModeAgent::start() {
  if (m_thread.joinable()) {
    if (m_workerActive.load(std::memory_order_acquire)) return;
    m_thread.join();
  }
  {
    std::scoped_lock lock(m_control->stateMutex);
    m_control->stopped = false;
  }
  ResetEvent(m_control->stopEvent.get());
  m_workerActive.store(true, std::memory_order_release);
  try {
    m_thread = std::jthread([this](const std::stop_token stopToken) {
      CrashHandler::reserveCurrentThreadStack();
      const auto markStopped = qScopeGuard([this] { m_workerActive.store(false, std::memory_order_release); });
      try {
        run(stopToken);
      } catch (const std::exception& error) {
        UWF_LOG_E("service") << "enhanced mode identity agent stopped unexpectedly: error=" << error.what();
        if (!stopToken.stop_requested()) emit connectionStateChanged(false);
      } catch (...) {
        UWF_LOG_E("service") << "enhanced mode identity agent stopped unexpectedly: error=non-standard-exception";
        if (!stopToken.stop_requested()) emit connectionStateChanged(false);
      }
    });
  } catch (...) {
    m_workerActive.store(false, std::memory_order_release);
    throw;
  }
}

void EnhancedModeAgent::stop() {
  if (!m_thread.joinable()) return;
  m_thread.request_stop();
  SetEvent(m_control->stopEvent.get());
  {
    std::scoped_lock lock(m_waitMutex);
  }
  m_waitChanged.notify_all();
  {
    std::scoped_lock lock(m_control->stateMutex);
    m_control->stopped = true;
  }
  m_control->changed.notify_all();
  m_thread.join();
  m_workerActive.store(false, std::memory_order_release);
}

bool EnhancedModeAgent::running() const { return m_workerActive.load(std::memory_order_acquire); }

app::PreshutdownCommitControl EnhancedModeAgent::preparePreshutdownControl() const {
  const auto submit = [channel = m_control](const EnhancedAgentControl control) {
    return channel->send(control) ? app::PreshutdownControlResult::Acknowledged : app::PreshutdownControlResult::Unacknowledged;
  };
  return {[submit] { return submit(EnhancedAgentControl::PreshutdownCommitHandled); },
          [submit] { return submit(EnhancedAgentControl::PreshutdownCommitRequired); }};
}

bool EnhancedModeAgent::ControlChannel::send(const EnhancedAgentControl control) {
  std::scoped_lock requestLock(requestMutex);
  HANDLE rawDuplicate = nullptr;
  std::uint64_t requestGeneration = 0;
  EnhancedAgentControlMessage request;
  {
    std::scoped_lock stateLock(stateMutex);
    if (stopped || !pipe) return false;
    if (!DuplicateHandle(GetCurrentProcess(), pipe, GetCurrentProcess(), &rawDuplicate, 0, FALSE, DUPLICATE_SAME_ACCESS)) return false;
    requestGeneration = generation;
    request.control = control;
    request.requestId = nextRequestId;
    nextRequestId = request.requestId == std::numeric_limits<std::uint64_t>::max() ? 1 : request.requestId + 1;
  }
  const UniqueHandle output(rawDuplicate);
  const auto deadline = std::chrono::steady_clock::now() + kEnhancedAgentExchangeTimeout;
  const NamedPipeIoContext context{stopEvent.get(), deadline};
  const auto frame = encodeEnhancedAgentControl(request);
  try {
    if (writeNamedPipe(output.get(), std::as_bytes(std::span{frame}), context) != NamedPipeIoResult::Completed) return false;
  } catch (const WindowsSystemError& error) {
    UWF_LOG_W("service") << "enhanced mode control send failed: error=" << error.what();
    return false;
  }

  std::unique_lock stateLock(stateMutex);
  const bool acknowledged =
      changed.wait_until(stateLock, deadline, [&] { return stopped || generation != requestGeneration || lastAcknowledgement == request; });
  return acknowledged && !stopped && generation == requestGeneration && lastAcknowledgement == request;
}

bool EnhancedModeAgent::waitBeforeReconnect(const std::stop_token stopToken, const std::chrono::milliseconds delay) {
  std::unique_lock lock(m_waitMutex);
  m_waitChanged.wait_for(lock, delay, [&] { return stopToken.stop_requested(); });
  return !stopToken.stop_requested();
}

void EnhancedModeAgent::run(const std::stop_token stopToken) {
  auto retryDelay = kReconnectInitialDelay;
  const auto failureDeadline = std::chrono::steady_clock::now() + kConnectionFailureGrace;
  bool disconnectedPublished = false;
  const auto publishConnectionFailure = [&] {
    if (!disconnectedPublished && std::chrono::steady_clock::now() >= failureDeadline) {
      disconnectedPublished = true;
      emit connectionStateChanged(false);
    }
  };
  const auto waitForRetry = [&]() {
    if (!waitBeforeReconnect(stopToken, retryDelay)) return false;
    publishConnectionFailure();
    retryDelay = std::min(retryDelay * 2, std::chrono::duration_cast<std::chrono::milliseconds>(kReconnectMaximumDelay));
    return true;
  };

  while (!stopToken.stop_requested()) {
    constexpr DWORD kSecurityFlags = SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION | SECURITY_EFFECTIVE_ONLY;
    UniqueHandle pipe(
        CreateFileW(kEnhancedPipeName, FILE_GENERIC_READ | FILE_WRITE_DATA, 0, nullptr, OPEN_EXISTING, kSecurityFlags | FILE_FLAG_OVERLAPPED, nullptr));
    if (!pipe.valid()) {
      if (!waitForRetry()) return;
      continue;
    }

    ULONG serverProcessId = 0;
    if (!GetNamedPipeServerProcessId(pipe.get(), &serverProcessId) || !isLocalSystemServiceProcess(static_cast<DWORD>(serverProcessId))) {
      UWF_LOG_W("service") << "enhanced mode identity pipe rejected: reason=untrusted-server";
      if (!waitForRetry()) return;
      continue;
    }
    bool handshakeOk = false;
    try {
      handshakeOk = readAgentHandshake(pipe.get(), m_control->stopEvent.get(), stopToken);
    } catch (const WindowsSystemError& error) {
      UWF_LOG_W("service") << "enhanced mode identity handshake failed transiently: error=" << error.what();
    }
    if (!handshakeOk) {
      if (!waitForRetry()) return;
      continue;
    }

    retryDelay = kReconnectInitialDelay;
    disconnectedPublished = false;
    {
      {
        std::scoped_lock lock(m_control->stateMutex);
        m_control->pipe = pipe.get();
        m_control->lastAcknowledgement.reset();
        ++m_control->generation;
      }
      m_control->changed.notify_all();
      const auto releasePublishedPipe = qScopeGuard([this, handle = pipe.get()] {
        {
          std::scoped_lock lock(m_control->stateMutex);
          if (m_control->pipe != handle) return;
          m_control->pipe = nullptr;
          m_control->lastAcknowledgement.reset();
          ++m_control->generation;
        }
        m_control->changed.notify_all();
      });
      emit connectionStateChanged(true);

      // The channel maintains identity and acknowledges correlated changes to
      // the one-shot PRESHUTDOWN skip token after UI precommit.
      try {
        for (;;) {
          EnhancedAgentControlFrame frame{};
          if (readNamedPipeFrame(pipe.get(), std::as_writable_bytes(std::span{frame}), m_control->stopEvent.get(), kEnhancedAgentExchangeTimeout).result !=
              NamedPipeIoResult::Completed)
            break;
          const auto acknowledgement = decodeEnhancedAgentControl(frame);
          if (!acknowledgement) {
            UWF_LOG_W("service") << "enhanced mode identity channel rejected invalid control acknowledgement";
            break;
          }
          {
            std::scoped_lock lock(m_control->stateMutex);
            m_control->lastAcknowledgement = *acknowledgement;
          }
          m_control->changed.notify_all();
        }
      } catch (const WindowsSystemError& error) {
        UWF_LOG_W("service") << "enhanced mode identity channel failed transiently: error=" << error.what();
      }
    }
    if (stopToken.stop_requested()) return;
    disconnectedPublished = true;
    emit connectionStateChanged(false);
    if (!waitForRetry()) return;
  }
}

std::unique_ptr<app::EnhancedModeAgentConnection> createEnhancedModeAgent() { return std::make_unique<EnhancedModeAgent>(); }

}  // namespace uwf::windows

#include "moc_EnhancedModeAgent.cpp"
