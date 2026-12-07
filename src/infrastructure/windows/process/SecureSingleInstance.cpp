// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/process/SecureSingleInstance.h"

// MinGW's sddl.h requires Win32 declarations first.
// clang-format off
#include <windows.h>
#include <sddl.h>
// clang-format on

#include <QByteArray>
#include <QCryptographicHash>
#include <QMetaObject>
#include <QPointer>
#include <QScopeGuard>
#include <QString>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "infrastructure/windows/errors/WindowsSystemError.h"
#include "infrastructure/windows/ipc/ApplicationCommandProtocol.h"
#include "infrastructure/windows/ipc/NamedPipeIo.h"
#include "infrastructure/windows/process/CrashHandler.h"
#include "infrastructure/windows/resources/UniqueHandle.h"
#include "infrastructure/windows/security/ExecutableIdentity.h"
#include "infrastructure/windows/security/TokenSecurity.h"

namespace uwf::windows {

namespace {
QString errorText(const DWORD code) { return QString::fromStdString(windowsErrorMessage(code)); }

constexpr DWORD kPipeBufferSize = 4096;
constexpr DWORD kClientPipeAccess = FILE_GENERIC_READ | FILE_WRITE_DATA;

struct ProcessIdentity {
  std::vector<BYTE> userBuffer;
  DWORD integrityRid = 0;
  DWORD sessionId = 0;
  bool elevated = false;

  [[nodiscard]] PSID userSid() const {
    if (userBuffer.empty()) return nullptr;
    return reinterpret_cast<const TOKEN_USER*>(userBuffer.data())->User.Sid;
  }
};

bool readProcessIdentity(const HANDLE process, ProcessIdentity& identity) {
  HANDLE rawToken = nullptr;
  if (!OpenProcessToken(process, TOKEN_QUERY, &rawToken)) return false;
  const UniqueHandle token(rawToken);

  identity.userBuffer = tokenUserBuffer(token.get());
  if (identity.userBuffer.empty()) return false;

  const auto elevated = isTokenElevated(token.get());
  if (!elevated) return false;
  identity.elevated = *elevated;

  const auto integrity = tokenIntegrityRid(token.get());
  if (!integrity) return false;
  identity.integrityRid = *integrity;
  return ProcessIdToSessionId(GetProcessId(process), &identity.sessionId) != FALSE;
}

bool isTrustedPeerProcess(const DWORD processId) {
  if (processId == 0 || processId == GetCurrentProcessId()) return false;
  const UniqueHandle peer(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId));
  if (!peer.valid()) return false;

  ProcessIdentity selfIdentity;
  ProcessIdentity peerIdentity;
  if (!readProcessIdentity(GetCurrentProcess(), selfIdentity) || !readProcessIdentity(peer.get(), peerIdentity) || !selfIdentity.userSid() ||
      !peerIdentity.userSid()) {
    return false;
  }
  if (!EqualSid(selfIdentity.userSid(), peerIdentity.userSid()) || selfIdentity.elevated != peerIdentity.elevated ||
      selfIdentity.integrityRid != peerIdentity.integrityRid || selfIdentity.sessionId != peerIdentity.sessionId) {
    return false;
  }
  const std::wstring selfPath = windows::processImagePath(GetCurrentProcess());
  const std::wstring peerPath = windows::processImagePath(peer.get());
  if (selfPath.empty() || peerPath.empty()) return false;
  return windows::sameFile(selfPath, peerPath);
}

QString formatSidHex(const PSID sid) {
  if (!sid) return {};
  const DWORD sidLength = GetLengthSid(sid);
  if (sidLength == 0) return {};
  const auto* sidBytes = static_cast<const char*>(sid);
  return QString::fromLatin1(QByteArray(sidBytes, static_cast<qsizetype>(sidLength)).toHex());
}

// Scope instances by token SID, session, elevation, and integrity RID so
// instances with different tokens use separate endpoints.
QString instanceServerName(const QString& discriminator) {
  ProcessIdentity identity;
  const bool hasIdentity = readProcessIdentity(GetCurrentProcess(), identity);
  DWORD sessionId = identity.sessionId;
  if (!hasIdentity) ProcessIdToSessionId(GetCurrentProcessId(), &sessionId);
  const QString sid = hasIdentity ? formatSidHex(identity.userSid()) : QString{};
  const QString elevationTag = hasIdentity ? (identity.elevated ? QStringLiteral("e1") : QStringLiteral("e0")) : QStringLiteral("eu");
  const QString integrityTag = hasIdentity ? QString::number(identity.integrityRid, 16) : QStringLiteral("u");
  QString name = QStringLiteral("UWFManager.SingleInstance.%1.%2.%3.%4")
                     .arg(sid.isEmpty() ? QStringLiteral("UnknownSid") : sid)
                     .arg(sessionId)
                     .arg(elevationTag, integrityTag);
  if (!discriminator.isEmpty()) {
    const QByteArray digest = QCryptographicHash::hash(discriminator.toUtf8(), QCryptographicHash::Sha256).toHex();
    name += QLatin1Char('.') + QString::fromLatin1(digest);
  }
  return name;
}

bool buildPipeSecurityDescriptor(LocalMemory<void>& descriptor) {
  ProcessIdentity identity;
  if (!readProcessIdentity(GetCurrentProcess(), identity) || !identity.userSid()) return false;
  LocalMemory<wchar_t> sidText;
  if (!ConvertSidToStringSidW(identity.userSid(), sidText.put()) || !sidText.get()) return false;
  // Grant the current user only FILE_GENERIC_READ | FILE_WRITE_DATA (0x12008b),
  // withholding FILE_CREATE_PIPE_INSTANCE (0x0004) to prevent pipe squatting.
  std::wstring sddl = std::wstring(L"D:P(A;;GA;;;SY)(A;;0x12008b;;;") + sidText.get() + L")";
  // Block lower-integrity processes from both writing and reading/opening this
  // single-instance pipe (preventing same-user Medium-IL DoS of a High-IL pipe).
  if (identity.integrityRid >= SECURITY_MANDATORY_SYSTEM_RID)
    sddl += L"S:(ML;;NWNR;;;SI)";
  else if (identity.integrityRid >= SECURITY_MANDATORY_HIGH_RID)
    sddl += L"S:(ML;;NWNR;;;HI)";
  else if (identity.integrityRid >= SECURITY_MANDATORY_MEDIUM_RID)
    sddl += L"S:(ML;;NWNR;;;ME)";
  return ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, descriptor.put(), nullptr) != FALSE;
}

std::optional<QByteArray> readProtocolFrame(const HANDLE pipe, const NamedPipeIoContext& context, const bool expectPeerClose) {
  QByteArray bytes(static_cast<qsizetype>(kApplicationCommandHeaderSize), Qt::Uninitialized);
  if (readNamedPipe(pipe, std::as_writable_bytes(std::span{bytes.data(), static_cast<std::size_t>(bytes.size())}), context) != NamedPipeIoResult::Completed)
    return std::nullopt;
  const auto expectedSize = applicationCommandFrameSize(bytes);
  if (expectedSize < kApplicationCommandHeaderSize || expectedSize > kApplicationCommandMaximumFrameSize) return std::nullopt;
  if (expectedSize > kApplicationCommandHeaderSize) {
    bytes.resize(static_cast<qsizetype>(expectedSize));
    const auto body = std::span{bytes.data(), static_cast<std::size_t>(bytes.size())}.subspan(kApplicationCommandHeaderSize);
    if (readNamedPipe(pipe, std::as_writable_bytes(body), context) != NamedPipeIoResult::Completed) return std::nullopt;
  }
  if (expectPeerClose) {
    // One exchange per connection; peer closure rejects trailing bytes within
    // the same deadline.
    std::byte trailing{};
    if (readNamedPipe(pipe, std::span{&trailing, 1}, context) != NamedPipeIoResult::Disconnected) return std::nullopt;
  }
  return bytes;
}

std::uint64_t nextWireRequestId() {
  static std::atomic_uint64_t sequence{1};
  return (static_cast<std::uint64_t>(GetCurrentProcessId()) << 32U) ^ sequence.fetch_add(1, std::memory_order_relaxed);
}

SecureSingleInstance::AcquireResult forwardToRunningInstance(const std::wstring& pipeName, const app::ApplicationCommandKind command, QString& error,
                                                             bool& pipeMissing) {
  using Result = SecureSingleInstance::AcquireResult;
  pipeMissing = false;
  constexpr DWORD kSecurityFlags = SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION | SECURITY_EFFECTIVE_ONLY;
  // Share one bounded exchange budget across busy-pipe contention and the
  // protocol round-trip. Persistent ERROR_PIPE_BUSY proves a primary listener
  // already owns the endpoint and must never downgrade to Unprotected.
  const auto exchangeDeadline = std::chrono::steady_clock::now() + kApplicationCommandExchangeTimeout;
  UniqueHandle pipe;
  for (;;) {
    pipe.reset(CreateFileW(pipeName.c_str(), kClientPipeAccess, 0, nullptr, OPEN_EXISTING, kSecurityFlags | FILE_FLAG_OVERLAPPED, nullptr));
    if (pipe.valid()) break;
    const DWORD openError = GetLastError();
    if (openError == ERROR_FILE_NOT_FOUND) {
      pipeMissing = true;
      error = errorText(openError);
      return Result::Unprotected;
    }
    if (openError != ERROR_PIPE_BUSY) {
      error = errorText(openError);
      return Result::Unprotected;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now >= exchangeDeadline) {
      error = errorText(ERROR_PIPE_BUSY);
      return Result::ExistingUnacknowledged;
    }
    const auto remainingMs = std::chrono::duration_cast<std::chrono::milliseconds>(exchangeDeadline - now).count();
    if (!WaitNamedPipeW(pipeName.c_str(), static_cast<DWORD>(std::max<std::int64_t>(1, remainingMs)))) {
      const DWORD waitError = GetLastError();
      if (waitError == ERROR_FILE_NOT_FOUND) {
        pipeMissing = true;
        error = errorText(waitError);
        return Result::Unprotected;
      }
      if (waitError != ERROR_SEM_TIMEOUT && waitError != ERROR_PIPE_BUSY) {
        error = errorText(waitError);
        return Result::Unprotected;
      }
    }
  }

  ULONG serverProcessId = 0;
  if (!GetNamedPipeServerProcessId(pipe.get(), &serverProcessId) || !isTrustedPeerProcess(static_cast<DWORD>(serverProcessId))) {
    error = QStringLiteral("Cannot authenticate the existing instance");
    return Result::Unprotected;
  }

  if (command == app::ApplicationCommandKind::Activate) AllowSetForegroundWindow(static_cast<DWORD>(serverProcessId));
  const std::uint64_t requestId = nextWireRequestId();
  const NamedPipeIoContext context{nullptr, exchangeDeadline};
  try {
    const auto request = encodeCommandRequest({command, requestId});
    if (writeNamedPipe(pipe.get(), std::as_bytes(std::span{request.constData(), static_cast<std::size_t>(request.size())}), context) ==
        NamedPipeIoResult::Completed) {
      const auto response = readProtocolFrame(pipe.get(), context, true);
      if (response && decodeCommandAcknowledgement(*response) == requestId) return Result::ForwardedExisting;
    }
    error = QStringLiteral("The existing instance did not acknowledge the command");
  } catch (const ApplicationCommandProtocolError& ex) {
    error = QString::fromUtf8(ex.what());
  } catch (const WindowsSystemError& ex) {
    error = QString::fromUtf8(ex.what());
  }
  return Result::ExistingUnacknowledged;
}

}  // namespace

class SecureSingleInstance::Impl final {
 public:
  explicit Impl(QString name) : serverName(std::move(name)), pipeName((QStringLiteral("\\\\.\\pipe\\") + serverName).toStdWString()) {}

  ~Impl() { stopServer(); }

  void stopServer() {
    {
      const std::lock_guard lock(flushMutex);
      stopRequested = true;
      if (stopEvent.valid()) SetEvent(stopEvent.get());
      if (flushing && workerThreadHandle.valid()) (void)CancelSynchronousIo(workerThreadHandle.get());
    }
    if (listenerThread.joinable()) {
      while (workerExitedEvent.valid() && WaitForSingleObject(workerExitedEvent.get(), 10) == WAIT_TIMEOUT) {
        const std::lock_guard lock(flushMutex);
        if (flushing && workerThreadHandle.valid()) (void)CancelSynchronousIo(workerThreadHandle.get());
      }
      listenerThread.join();
    }
    {
      const std::lock_guard lock(flushMutex);
      workerThreadHandle.reset();
      flushing = false;
    }
    pipe.reset();
    stopEvent.reset();
    workerExitedEvent.reset();
  }

  void flushPipeBounded(const HANDLE targetPipe, const HANDLE stopHandle, const std::chrono::steady_clock::time_point deadline) {
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline || WaitForSingleObject(stopHandle, 0) == WAIT_OBJECT_0) return;

    struct CancelState {
      std::mutex* mutex;
      bool* flushing;
      HANDLE threadHandle;
    };
    CancelState cancelState{&flushMutex, &flushing, nullptr};
    {
      const std::lock_guard lock(flushMutex);
      if (stopRequested) return;
      flushing = true;
      cancelState.threadHandle = workerThreadHandle.get();
    }
    const auto clearFlushing = qScopeGuard([&] {
      const std::lock_guard lock(flushMutex);
      flushing = false;
    });

    PTP_TIMER timer = CreateThreadpoolTimer(
        [](PTP_CALLBACK_INSTANCE, PVOID context, PTP_TIMER) {
          auto* state = static_cast<CancelState*>(context);
          const std::lock_guard lock(*state->mutex);
          if (*state->flushing && state->threadHandle) (void)CancelSynchronousIo(state->threadHandle);
        },
        &cancelState, nullptr);
    const auto closeTimer = qScopeGuard([&] {
      if (!timer) return;
      SetThreadpoolTimer(timer, nullptr, 0, 0);
      WaitForThreadpoolTimerCallbacks(timer, TRUE);
      CloseThreadpoolTimer(timer);
    });
    if (!timer || !cancelState.threadHandle) return;
    const auto remaining100Ns = std::chrono::duration_cast<std::chrono::duration<std::int64_t, std::ratio<1, 10'000'000>>>(deadline - now).count();
    const std::int64_t relative = -std::max<std::int64_t>(1, remaining100Ns);
    FILETIME dueTime{static_cast<DWORD>(relative & 0xffffffffLL), static_cast<DWORD>((relative >> 32) & 0xffffffffLL)};
    // Repeat at 10ms after the deadline so a race right before kernel entry is still cancelled promptly.
    SetThreadpoolTimer(timer, &dueTime, 10, 0);

    (void)FlushFileBuffers(targetPipe);
  }

  void handleConnectedClient(SecureSingleInstance* const owner, const HANDLE targetPipe, const HANDLE stopHandle) {
    ULONG clientProcessId = 0;
    if (!GetNamedPipeClientProcessId(targetPipe, &clientProcessId) || !isTrustedPeerProcess(static_cast<DWORD>(clientProcessId))) return;

    const auto deadline = std::chrono::steady_clock::now() + kApplicationCommandExchangeTimeout;
    const NamedPipeIoContext context{stopHandle, deadline};
    try {
      const auto frame = readProtocolFrame(targetPipe, context, false);
      if (!frame) return;
      const auto request = decodeCommandRequest(*frame);
      if (!request) return;

      // Keep all pipe I/O off the UI thread while still requiring the primary's
      // Qt event loop to accept the command before acknowledging the peer.
      struct Handoff {
        UniqueHandle doneEvent{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
        std::atomic_flag claimed = ATOMIC_FLAG_INIT;
        std::atomic<bool> accepted{false};
      };
      auto handoff = std::make_shared<Handoff>();
      if (!handoff->doneEvent.valid()) return;
      const bool posted = QMetaObject::invokeMethod(
          owner,
          [owner = QPointer(owner), handoff, kind = request->kind] {
            if (!owner) {
              SetEvent(handoff->doneEvent.get());
              return;
            }
            if (!handoff->claimed.test_and_set(std::memory_order_acq_rel)) {
              if (kind == app::ApplicationCommandKind::Activate) owner->m_impl->activationPending = true;
              handoff->accepted.store(true, std::memory_order_release);
              SetEvent(handoff->doneEvent.get());
              owner->deliverPendingActivation();
            }
          },
          Qt::QueuedConnection);
      if (!posted) return;

      const auto now = std::chrono::steady_clock::now();
      const DWORD timeoutMs = now >= deadline ? 0 : static_cast<DWORD>(std::chrono::ceil<std::chrono::milliseconds>(deadline - now).count());
      const std::array waitHandles{stopHandle, handoff->doneEvent.get()};
      const DWORD wait = WaitForMultipleObjects(static_cast<DWORD>(waitHandles.size()), waitHandles.data(), FALSE, timeoutMs);
      if (wait != WAIT_OBJECT_0 + 1) {
        if (!handoff->claimed.test_and_set(std::memory_order_acq_rel)) return;
        // The UI thread claimed the handoff right as the wait ended; wait for
        // doneEvent (or stop) before reading accepted.
        if (wait == WAIT_OBJECT_0 || WaitForMultipleObjects(static_cast<DWORD>(waitHandles.size()), waitHandles.data(), FALSE, INFINITE) != WAIT_OBJECT_0 + 1)
          return;
      }
      if (!handoff->accepted.load(std::memory_order_acquire)) return;

      const auto acknowledgement = encodeCommandAcknowledgement(request->requestId);
      if (writeNamedPipe(targetPipe, std::as_bytes(std::span{acknowledgement.constData(), static_cast<std::size_t>(acknowledgement.size())}), context) ==
          NamedPipeIoResult::Completed) {
        flushPipeBounded(targetPipe, stopHandle, deadline);
      }
    } catch (const std::exception&) {
      // Reject malformed or aborted exchanges without disrupting the listener.
    }
  }

  void runListener(SecureSingleInstance* const owner) {
    CrashHandler::reserveCurrentThreadStack();
    const auto signalExit = qScopeGuard([this] {
      if (workerExitedEvent.valid()) SetEvent(workerExitedEvent.get());
    });
    HANDLE duplicated = nullptr;
    if (DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &duplicated, THREAD_TERMINATE, FALSE, 0)) {
      const std::lock_guard lock(flushMutex);
      workerThreadHandle.reset(duplicated);
    }
    const HANDLE targetPipe = pipe.get();
    const HANDLE stopHandle = stopEvent.get();
    while (WaitForSingleObject(stopHandle, 0) != WAIT_OBJECT_0) {
      NamedPipeIoResult connected = NamedPipeIoResult::Stopped;
      try {
        connected = connectNamedPipe(targetPipe, NamedPipeIoContext{stopHandle, std::nullopt});
      } catch (const std::exception&) {
        break;
      }
      if (connected == NamedPipeIoResult::Stopped) break;
      if (connected == NamedPipeIoResult::Completed) handleConnectedClient(owner, targetPipe, stopHandle);
      (void)DisconnectNamedPipe(targetPipe);
    }
  }

  QString serverName;
  std::wstring pipeName;
  QString error;
  UniqueHandle pipe;
  UniqueHandle stopEvent;
  UniqueHandle workerExitedEvent;
  std::mutex flushMutex;
  UniqueHandle workerThreadHandle;
  bool stopRequested = false;
  bool flushing = false;
  std::thread listenerThread;
  bool acquired = false;
  AcquireResult result = AcquireResult::Unprotected;
  bool notificationsEnabled = false;
  bool activationPending = false;
};

SecureSingleInstance::SecureSingleInstance(QObject* parent) : SecureSingleInstance(Scope{}, parent) {}

SecureSingleInstance::SecureSingleInstance(const Scope& scope, QObject* parent)
    : QObject(parent), m_impl(std::make_unique<Impl>(instanceServerName(scope.discriminator))) {}

SecureSingleInstance::~SecureSingleInstance() = default;

SecureSingleInstance::AcquireResult SecureSingleInstance::acquire(const app::ApplicationCommandKind command) {
  if (command != app::ApplicationCommandKind::Activate && command != app::ApplicationCommandKind::EnsureRunning)
    throw std::invalid_argument("The UI instance channel accepts only Activate or EnsureRunning");
  if (m_impl->acquired) return m_impl->result;
  m_impl->acquired = true;

  LocalMemory<void> pipeDescriptor;
  if (!buildPipeSecurityDescriptor(pipeDescriptor)) {
    m_impl->error = QStringLiteral("Cannot build security descriptor for single-instance endpoint");
    m_impl->result = AcquireResult::Unprotected;
    return m_impl->result;
  }
  SECURITY_ATTRIBUTES pipeSecurity{sizeof(pipeSecurity), pipeDescriptor.get(), FALSE};

  // Atomic kernel election via FILE_FLAG_FIRST_PIPE_INSTANCE + nMaxInstances=1
  // eliminates race-prone secondary event objects and blocks pipe squatting.
  for (int attempt = 0; attempt < 2; ++attempt) {
    UniqueHandle pipe(CreateNamedPipeW(m_impl->pipeName.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                       PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, kPipeBufferSize, kPipeBufferSize, 0,
                                       &pipeSecurity));
    if (pipe.valid()) {
      UniqueHandle stopEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
      UniqueHandle exitedEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
      if (!stopEvent.valid() || !exitedEvent.valid()) {
        m_impl->error = errorText(GetLastError());
        m_impl->result = AcquireResult::Unprotected;
        return m_impl->result;
      }
      m_impl->pipe = std::move(pipe);
      m_impl->stopEvent = std::move(stopEvent);
      m_impl->workerExitedEvent = std::move(exitedEvent);
      m_impl->stopRequested = false;
      m_impl->flushing = false;
      try {
        m_impl->listenerThread = std::thread([impl = m_impl.get(), owner = this] { impl->runListener(owner); });
      } catch (const std::exception& ex) {
        m_impl->error = QString::fromUtf8(ex.what());
        m_impl->stopServer();
        m_impl->result = AcquireResult::Unprotected;
        return m_impl->result;
      }
      m_impl->error.clear();
      m_impl->result = AcquireResult::Primary;
      return m_impl->result;
    }

    const DWORD createError = GetLastError();
    if (createError != ERROR_ACCESS_DENIED && createError != ERROR_PIPE_BUSY && createError != ERROR_ALREADY_EXISTS) {
      m_impl->error = errorText(createError);
      m_impl->result = AcquireResult::Unprotected;
      return m_impl->result;
    }

    bool pipeMissing = false;
    m_impl->result = forwardToRunningInstance(m_impl->pipeName, command, m_impl->error, pipeMissing);
    if (!pipeMissing) return m_impl->result;
  }
  return m_impl->result;
}

QString SecureSingleInstance::errorString() const { return m_impl->error; }

void SecureSingleInstance::enableCommandNotifications() {
  m_impl->notificationsEnabled = true;
  deliverPendingActivation();
}

void SecureSingleInstance::stop() { m_impl->stopServer(); }

void SecureSingleInstance::deliverPendingActivation() {
  if (!m_impl->notificationsEnabled) return;
  if (m_impl->activationPending) {
    m_impl->activationPending = false;
    emit activationRequested();
  }
}

}  // namespace uwf::windows

#include "moc_SecureSingleInstance.cpp"
