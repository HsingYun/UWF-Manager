// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/service/EnhancedModeAgentHost.h"

#include "infrastructure/windows/process/CrashHandler.h"

// MinGW's sddl.h requires Win32 declarations first.
// clang-format off
#include <sddl.h>
#include <userenv.h>
#include <wtsapi32.h>
// clang-format on

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "foundation/logging/Log.h"
#include "infrastructure/windows/errors/WindowsSystemError.h"
#include "infrastructure/windows/ipc/EnhancedModeProtocol.h"
#include "infrastructure/windows/ipc/NamedPipeIo.h"
#include "infrastructure/windows/resources/UniqueHandle.h"
#include "infrastructure/windows/security/ExecutableIdentity.h"
#include "infrastructure/windows/security/TokenSecurity.h"
#include "infrastructure/windows/service/AgentSupervision.h"
#include "infrastructure/windows/service/PreshutdownCommitGate.h"

namespace uwf::windows {
namespace {

using EnvironmentBlock = UniqueWin32Resource<&DestroyEnvironmentBlock, void*>;

struct AuthenticatedAgent {
  DWORD processId = 0;
  DWORD sessionId = 0;
  UniqueHandle process;
};

std::vector<DWORD> activeInteractiveSessionIds() {
  std::vector<DWORD> result;
  const DWORD console = WTSGetActiveConsoleSessionId();
  UniqueWin32Resource<&WTSFreeMemory, PWTS_SESSION_INFOW> sessions;
  DWORD count = 0;
  if (!WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, sessions.put(), &count)) {
    if (console != 0 && console != std::numeric_limits<DWORD>::max()) result.push_back(console);
    return result;
  }
  for (DWORD index = 0; index < count; ++index) {
    const auto& session = sessions.get()[index];
    if (session.SessionId == 0 || session.State != WTSActive) continue;
    if (session.SessionId == console) {
      result.insert(result.begin(), session.SessionId);
    } else {
      result.push_back(session.SessionId);
    }
  }
  return result;
}

bool isActiveInteractiveSession(const DWORD sessionId) {
  if (sessionId == 0 || sessionId == std::numeric_limits<DWORD>::max()) return false;
  const auto active = activeInteractiveSessionIds();
  return std::find(active.begin(), active.end(), sessionId) != active.end();
}

std::optional<AuthenticatedAgent> authenticateAgent(const HANDLE pipe) {
  ULONG processId = 0;
  if (!GetNamedPipeClientProcessId(pipe, &processId) || processId == 0) return std::nullopt;
  UniqueHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, static_cast<DWORD>(processId)));
  if (!process.valid()) return std::nullopt;

  const std::wstring clientImage = windows::processImagePath(process.get());
  const std::wstring selfImage = windows::processImagePath(GetCurrentProcess());
  if (clientImage.empty() || selfImage.empty() || !windows::sameFile(clientImage, selfImage)) {
    return std::nullopt;
  }

  DWORD sessionId = 0;
  if (!ProcessIdToSessionId(static_cast<DWORD>(processId), &sessionId) || !isActiveInteractiveSession(sessionId)) {
    return std::nullopt;
  }
  HANDLE rawToken = nullptr;
  if (!OpenProcessToken(process.get(), TOKEN_QUERY, &rawToken)) return std::nullopt;
  const UniqueHandle token(rawToken);
  return isTokenElevatedAdministrator(token.get()) ? std::optional{AuthenticatedAgent{static_cast<DWORD>(processId), sessionId, std::move(process)}}
                                                   : std::nullopt;
}

std::optional<UniqueHandle> tryElevatedInteractiveToken(const DWORD sessionId) {
  HANDLE rawUserToken = nullptr;
  if (!WTSQueryUserToken(sessionId, &rawUserToken)) {
    const DWORD error = GetLastError();
    if (error == ERROR_NO_TOKEN || error == ERROR_NOT_LOGGED_ON || error == ERROR_FILE_NOT_FOUND) return std::nullopt;
    throw WindowsSystemError(error, "query interactive user token");
  }
  UniqueHandle userToken(rawUserToken);

  TOKEN_ELEVATION_TYPE elevationType = TokenElevationTypeDefault;
  DWORD bytes = static_cast<DWORD>(sizeof(elevationType));
  if (!GetTokenInformation(userToken.get(), TokenElevationType, &elevationType, static_cast<DWORD>(sizeof(elevationType)), &bytes)) {
    throwLastWindowsError("read interactive token elevation type");
  }

  HANDLE sourceToken = userToken.get();
  UniqueHandle linkedToken;
  if (elevationType == TokenElevationTypeLimited) {
    TOKEN_LINKED_TOKEN linked{};
    bytes = static_cast<DWORD>(sizeof(linked));
    if (!GetTokenInformation(userToken.get(), TokenLinkedToken, &linked, static_cast<DWORD>(sizeof(linked)), &bytes)) {
      throwLastWindowsError("read linked administrator token");
    }
    linkedToken.reset(linked.LinkedToken);
    sourceToken = linkedToken.get();
  }

  HANDLE duplicated = nullptr;
  if (!DuplicateTokenEx(sourceToken, TOKEN_ALL_ACCESS, nullptr, SecurityImpersonation, TokenPrimary, &duplicated)) {
    throwLastWindowsError("duplicate interactive token");
  }
  UniqueHandle elevatedToken(duplicated);
  if (!isTokenElevatedAdministrator(elevatedToken.get())) {
    return std::nullopt;
  }
  DWORD targetSessionId = sessionId;
  if (!SetTokenInformation(elevatedToken.get(), TokenSessionId, &targetSessionId, static_cast<DWORD>(sizeof(targetSessionId)))) {
    throwLastWindowsError("assign interactive token session");
  }
  return elevatedToken;
}

struct LaunchedAgent {
  UniqueHandle process;
  DWORD processId = 0;
  DWORD sessionId = 0;
};

std::optional<LaunchedAgent> launchInteractiveAgent() {
  const auto sessions = activeInteractiveSessionIds();
  if (sessions.empty()) return std::nullopt;
  DWORD selectedSession = std::numeric_limits<DWORD>::max();
  UniqueHandle token;
  {
    ScopedPrivilege tcb(SE_TCB_NAME);
    for (const DWORD sessionId : sessions) {
      try {
        if (auto candidate = tryElevatedInteractiveToken(sessionId)) {
          selectedSession = sessionId;
          token = std::move(*candidate);
          break;
        }
      } catch (const WindowsSystemError& error) {
        UWF_LOG_W("service") << "cannot inspect interactive session: session=" << sessionId << " error=" << error.what();
      }
    }
  }
  if (!token.valid()) return std::nullopt;

  const std::wstring image = currentExecutablePath();
  const std::wstring workingDirectory = std::filesystem::path(image).parent_path().native();
  std::wstring commandLine = L"\"" + image + L"\" --quiet";
  EnvironmentBlock environment;
  if (!CreateEnvironmentBlock(environment.put(), token.get(), FALSE)) throwLastWindowsError("create user environment");

  ScopedPrivilege assignPrimary(SE_ASSIGNPRIMARYTOKEN_NAME);
  ScopedPrivilege increaseQuota(SE_INCREASE_QUOTA_NAME);

  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  wchar_t desktop[] = L"winsta0\\default";
  startup.lpDesktop = desktop;
  PROCESS_INFORMATION process{};
  if (!CreateProcessAsUserW(token.get(), image.c_str(), commandLine.data(), nullptr, nullptr, FALSE, CREATE_UNICODE_ENVIRONMENT | CREATE_NEW_PROCESS_GROUP,
                            environment.get(), workingDirectory.empty() ? nullptr : workingDirectory.c_str(), &startup, &process)) {
    throwLastWindowsError("launch elevated UWF Manager agent");
  }
  UniqueHandle processHandle(process.hProcess);
  const UniqueHandle threadHandle(process.hThread);
  return LaunchedAgent{std::move(processHandle), process.dwProcessId, selectedSession};
}

DWORD clampWaitTimeout(const std::chrono::milliseconds duration) noexcept {
  return static_cast<DWORD>(std::clamp<std::int64_t>(duration.count(), 0, static_cast<std::int64_t>(std::numeric_limits<DWORD>::max() - 1)));
}

}  // namespace

class EnhancedModeAgentHost::Impl final {
 public:
  explicit Impl(PreshutdownCommitGate& commitGate) : m_commitGate(commitGate) {
    m_stopEvent.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    m_agentNeededEvent.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    m_agentConnectedEvent.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    m_failureEvent.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!m_stopEvent.valid() || !m_agentNeededEvent.valid() || !m_agentConnectedEvent.valid() || !m_failureEvent.valid())
      throwLastWindowsError("create enhanced mode agent events");
  }
  ~Impl() { stop(); }

  void start() {
    m_acceptThread =
        std::jthread([this](const std::stop_token stopToken) { runInfrastructureThread("enhanced mode agent listener", [&] { acceptAgents(stopToken); }); });
    m_supervisorThread = std::jthread(
        [this](const std::stop_token stopToken) { runInfrastructureThread("enhanced mode agent supervisor", [&] { superviseAgent(stopToken); }); });
    requestAgent();
  }

  void requestAgent() { SetEvent(m_agentNeededEvent.get()); }
  [[nodiscard]] HANDLE failureEvent() const noexcept { return m_failureEvent.get(); }
  [[nodiscard]] std::uint32_t failureCode() const noexcept { return m_failureCode.load(std::memory_order_acquire); }

  void stop() {
    if (m_supervisorThread.joinable()) {
      m_supervisorThread.request_stop();
      SetEvent(m_stopEvent.get());
      m_supervisorThread.join();
    }
    if (m_acceptThread.joinable()) {
      m_acceptThread.request_stop();
      SetEvent(m_stopEvent.get());
      m_acceptThread.join();
    }
  }

 private:
  template <typename Work>
  void runInfrastructureThread(const char* operation, Work&& work) noexcept {
    CrashHandler::reserveCurrentThreadStack();
    try {
      std::forward<Work>(work)();
    } catch (const std::system_error& error) {
      const auto code = static_cast<DWORD>(error.code().value());
      stopForInfrastructureFailure(operation, code, error.what());
    } catch (const std::exception& error) {
      stopForInfrastructureFailure(operation, ERROR_GEN_FAILURE, error.what());
    } catch (...) {
      stopForInfrastructureFailure(operation, ERROR_GEN_FAILURE, "non-standard-exception");
    }
  }

  void acceptAgents(const std::stop_token stopToken) {
    // Administrators need FILE_GENERIC_READ and FILE_WRITE_DATA only (no FILE_CREATE_PIPE_INSTANCE);
    // require High Mandatory Integrity to block medium/low-IL clients before auth.
    LocalMemory<void> descriptor;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;GA;;;SY)(A;;0x12008b;;;BA)S:(ML;;NWNR;;;HI)", SDDL_REVISION_1, descriptor.put(),
                                                              nullptr)) {
      stopForInfrastructureFailure("create enhanced mode pipe security descriptor", GetLastError());
      return;
    }
    SECURITY_ATTRIBUTES security{sizeof(security), descriptor.get(), FALSE};
    m_pipe.reset(CreateNamedPipeW(kEnhancedPipeName, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                  PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 64 * 1024, 64 * 1024, 0, &security));
    if (!m_pipe.valid()) throwLastWindowsError("create enhanced mode agent pipe");

    while (!stopToken.stop_requested()) {
      try {
        const auto result = connectNamedPipe(m_pipe.get(), {m_stopEvent.get()});
        if (result == NamedPipeIoResult::Stopped) break;
        if (result == NamedPipeIoResult::Completed) serveAgent();
      } catch (const WindowsSystemError& error) {
        UWF_LOG_W("service") << "enhanced mode agent connection failed transiently: error=" << error.what();
      }
      std::scoped_lock lock(m_connectionMutex);
      DisconnectNamedPipe(m_pipe.get());
      m_agent.reset();
      ResetEvent(m_agentConnectedEvent.get());
    }
  }

  void serveAgent() {
    auto identity = authenticateAgent(m_pipe.get());
    if (!identity) return;
    const NamedPipeIoContext handshake{m_stopEvent.get(), std::chrono::steady_clock::now() + kEnhancedAgentExchangeTimeout};
    if (writeNamedPipe(m_pipe.get(), std::as_bytes(std::span{kEnhancedAgentHandshake}), handshake) != NamedPipeIoResult::Completed) return;
    {
      std::scoped_lock lock(m_connectionMutex);
      m_agent = std::move(identity);
      SetEvent(m_agentConnectedEvent.get());
    }

    for (;;) {
      EnhancedAgentControlFrame frame{};
      const auto received = readNamedPipeFrame(m_pipe.get(), std::as_writable_bytes(std::span{frame}), m_stopEvent.get(), kEnhancedAgentExchangeTimeout);
      if (received.result != NamedPipeIoResult::Completed) return;
      const auto message = decodeEnhancedAgentControl(frame);
      if (!message) {
        UWF_LOG_W("service") << "enhanced mode identity channel rejected invalid client control";
        return;
      }
      applyPreshutdownControl(message->control);
      if (writeNamedPipe(m_pipe.get(), std::as_bytes(std::span{frame}), received.exchange) != NamedPipeIoResult::Completed) return;
    }
  }

  void superviseAgent(const std::stop_token stopToken) {
    const auto launch = [this]() -> std::optional<AgentLaunch> {
      auto selected = launchInteractiveAgent();
      if (!selected) return std::nullopt;
      auto launched = std::make_shared<LaunchedAgent>(std::move(*selected));
      return AgentLaunch{launched->processId, launched->sessionId,
                         [this, launched = std::move(launched)](const std::chrono::milliseconds timeout) { return waitForLaunchedAgent(*launched, timeout); }};
    };
    const AgentSupervisionEnvironment environment{.now = [] { return std::chrono::steady_clock::now(); },
                                                  .sessionIsActive = isActiveInteractiveSession,
                                                  .healthyAgent = [this] { return healthyAgent(); },
                                                  .launch = launch,
                                                  .waitForRequest = [this] { return waitForAgentRequest(); },
                                                  .waitForLaunchOpportunity = [this](auto timeout) { return waitForLaunchOpportunity(timeout); }};
    runAgentSupervision(environment, stopToken);
  }

  AgentSupervisionEvent waitForAgentRequest() {
    const HANDLE events[] = {m_stopEvent.get(), m_agentNeededEvent.get()};
    const DWORD wait = WaitForMultipleObjects(2, events, FALSE, INFINITE);
    if (wait == WAIT_OBJECT_0) return AgentSupervisionEvent::Stopped;
    if (wait == WAIT_OBJECT_0 + 1) return AgentSupervisionEvent::Requested;
    throwLastWindowsError("wait for enhanced mode agent request");
  }

  AgentSupervisionEvent waitForLaunchOpportunity(const std::optional<std::chrono::milliseconds> timeout) {
    const HANDLE events[] = {m_stopEvent.get(), m_agentNeededEvent.get(), m_agentConnectedEvent.get()};
    const DWORD wait = WaitForMultipleObjects(3, events, FALSE, timeout ? clampWaitTimeout(*timeout) : INFINITE);
    if (wait == WAIT_OBJECT_0) return AgentSupervisionEvent::Stopped;
    if (wait == WAIT_OBJECT_0 + 1) return AgentSupervisionEvent::Requested;
    if (wait == WAIT_OBJECT_0 + 2) return AgentSupervisionEvent::Connected;
    if (wait == WAIT_TIMEOUT) return AgentSupervisionEvent::TimedOut;
    throwLastWindowsError("wait for an enhanced mode agent launch opportunity");
  }

  std::optional<std::uint32_t> healthyAgent() {
    DWORD pid = 0;
    DWORD sessionId = 0;
    {
      std::scoped_lock lock(m_connectionMutex);
      if (!m_agent) return std::nullopt;
      if (WaitForSingleObject(m_agent->process.get(), 0) != WAIT_TIMEOUT || !PeekNamedPipe(m_pipe.get(), nullptr, 0, nullptr, nullptr, nullptr)) {
        DisconnectNamedPipe(m_pipe.get());
        m_agent.reset();
        ResetEvent(m_agentConnectedEvent.get());
        return std::nullopt;
      }
      pid = m_agent->processId;
      sessionId = m_agent->sessionId;
    }
    // Query WTS outside m_connectionMutex so slow terminal-services IPC cannot
    // stall the accept thread's connection state transitions.
    if (isActiveInteractiveSession(sessionId)) return pid;
    std::scoped_lock lock(m_connectionMutex);
    if (!m_agent || m_agent->processId != pid) return std::nullopt;
    // Disconnect also retires reads that have not yet been submitted. The listener
    // owns the instance and will accept the next client after this session unwinds.
    DisconnectNamedPipe(m_pipe.get());
    m_agent.reset();
    ResetEvent(m_agentConnectedEvent.get());
    return std::nullopt;
  }

  AgentLaunchWaitResult waitForLaunchedAgent(const LaunchedAgent& launched, const std::chrono::milliseconds remaining) {
    const DWORD timeout = clampWaitTimeout(remaining);
    const HANDLE events[] = {m_stopEvent.get(), m_agentNeededEvent.get(), m_agentConnectedEvent.get(), launched.process.get()};
    const DWORD wait = WaitForMultipleObjects(4, events, FALSE, timeout);
    if (wait == WAIT_OBJECT_0) return {AgentSupervisionEvent::Stopped};
    if (wait == WAIT_OBJECT_0 + 1) return {AgentSupervisionEvent::Requested};
    if (wait == WAIT_OBJECT_0 + 2) return {AgentSupervisionEvent::Connected};
    if (wait == WAIT_OBJECT_0 + 3) {
      DWORD exitCode = 0;
      if (!GetExitCodeProcess(launched.process.get(), &exitCode)) exitCode = GetLastError();
      return {AgentSupervisionEvent::ProcessExited, exitCode};
    }
    if (wait == WAIT_TIMEOUT) return {AgentSupervisionEvent::TimedOut};
    throwLastWindowsError("wait for enhanced mode UI authentication");
  }

  void stopForInfrastructureFailure(const char* operation, const DWORD error, const std::string_view detail = {}) noexcept {
    const DWORD exitCode = error == NO_ERROR ? ERROR_GEN_FAILURE : error;
    DWORD expected = NO_ERROR;
    if (m_failureCode.compare_exchange_strong(expected, exitCode, std::memory_order_acq_rel)) {
      try {
        if (detail.empty())
          UWF_LOG_E("service") << operation << " failed: error=" << exitCode;
        else
          UWF_LOG_E("service") << operation << " failed: error=" << detail;
      } catch (...) {
      }
    }
    if (m_stopEvent.valid()) SetEvent(m_stopEvent.get());
    SetEvent(m_failureEvent.get());
  }

  void applyPreshutdownControl(const EnhancedAgentControl control) {
    switch (control) {
      case EnhancedAgentControl::PreshutdownCommitHandled:
        m_commitGate.markHandled();
        break;
      case EnhancedAgentControl::PreshutdownCommitRequired:
        m_commitGate.requireCommit();
        break;
    }
  }

  PreshutdownCommitGate& m_commitGate;
  std::atomic<DWORD> m_failureCode{NO_ERROR};
  UniqueHandle m_stopEvent;
  UniqueHandle m_agentNeededEvent;
  UniqueHandle m_agentConnectedEvent;
  UniqueHandle m_failureEvent;
  std::jthread m_acceptThread;
  std::jthread m_supervisorThread;
  std::mutex m_connectionMutex;
  UniqueHandle m_pipe;
  std::optional<AuthenticatedAgent> m_agent;
};

EnhancedModeAgentHost::EnhancedModeAgentHost(PreshutdownCommitGate& commitGate) : m_impl(std::make_unique<Impl>(commitGate)) { m_impl->start(); }
EnhancedModeAgentHost::~EnhancedModeAgentHost() = default;
void EnhancedModeAgentHost::requestAgent() { m_impl->requestAgent(); }
void EnhancedModeAgentHost::stop() { m_impl->stop(); }
HANDLE EnhancedModeAgentHost::failureEvent() const noexcept { return m_impl->failureEvent(); }
std::uint32_t EnhancedModeAgentHost::failureCode() const noexcept { return m_impl->failureCode(); }

}  // namespace uwf::windows
