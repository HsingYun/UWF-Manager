// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/process/CrashHandler.h"

#if !defined(UWF_SANITIZE)
// MinGW's dbghelp.h requires Win32 declarations first.
// clang-format off
#include <windows.h>
#include <dbghelp.h>
#include <strsafe.h>
// clang-format on

#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iterator>
#include <string>

#include "infrastructure/windows/compatibility/NativeWindowsVersion.h"
#include "infrastructure/windows/filesystem/ProtectedProgramData.h"
#include "uwf_version.h"
#endif

namespace uwf::windows {

#if defined(UWF_SANITIZE)

void CrashHandler::install() {}
void CrashHandler::reserveCurrentThreadStack() noexcept {}

#else

namespace {

constexpr DWORD kTerminateException = 0xE0000001UL;
constexpr DWORD kAbortException = 0xE0000002UL;
constexpr DWORD kInvalidParameterException = 0xE0000003UL;
constexpr DWORD kPureCallException = 0xE0000004UL;
constexpr std::size_t kPathCapacity = 32768;
constexpr std::size_t kMaximumFrames = 128;
constexpr DWORD kConcurrentCrashWaitMs = 10'000;
constexpr DWORD kHelperDumpWaitMs = 15'000;

wchar_t g_crashDirectory[kPathCapacity]{};
wchar_t g_textPath[kPathCapacity]{};
wchar_t g_dumpPath[kPathCapacity]{};
wchar_t g_modulePath[kPathCapacity]{};
char g_windowsVersion[64]{"unavailable"};
volatile LONG g_crashStarted = 0;
HANDLE g_crashFinishedEvent = nullptr;
HANDLE g_dumpRequestEvent = nullptr;
HANDLE g_dumpDoneEvent = nullptr;
HANDLE g_dumpHelperThread = nullptr;

struct PendingCrashDump {
  EXCEPTION_POINTERS* exceptionPointers = nullptr;
  DWORD faultingThreadId = 0;
  HANDLE dumpFile = INVALID_HANDLE_VALUE;
  DWORD error = ERROR_SUCCESS;
  BOOL succeeded = FALSE;
};
PendingCrashDump g_pendingDump{};

void initializeWindowsVersion() noexcept {
  try {
    const auto& version = nativeWindowsVersion();
    if (!version.observed || (version.major == 0 && version.minor == 0 && version.build == 0)) return;
    (void)StringCchPrintfA(g_windowsVersion, std::size(g_windowsVersion), "%lu.%lu.%lu.%lu", static_cast<unsigned long>(version.major),
                           static_cast<unsigned long>(version.minor), static_cast<unsigned long>(version.build), static_cast<unsigned long>(version.revision));
  } catch (...) {
    // Optional version metadata must not prevent crash-handler installation.
  }
}

void writeBytes(const HANDLE file, const char* const data, const DWORD size) {
  if (file == INVALID_HANDLE_VALUE || !data || size == 0) return;
  DWORD offset = 0;
  while (offset < size) {
    DWORD written = 0;
    if (!WriteFile(file, data + offset, size - offset, &written, nullptr) || written == 0) return;
    offset += written;
  }
}

void writeText(const HANDLE file, const char* const text) {
  if (!text) return;
  const std::size_t length = strnlen(text, 16384);
  writeBytes(file, text, static_cast<DWORD>(length));
}

void writeWin32Error(const HANDLE file, const char* const operation, const DWORD error) {
  char line[256]{};
  (void)StringCchPrintfA(line, std::size(line), "%s failed; win32=%lu\r\n", operation, static_cast<unsigned long>(error));
  writeText(file, line);
}

DWORD64 moduleName(const DWORD64 address, char* const output, const int outputSize) {
  if (!output || outputSize <= 0) return 0;
  output[0] = '\0';
  HMODULE module = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCWSTR>(static_cast<std::uintptr_t>(address)), &module))
    return 0;

  g_modulePath[0] = L'\0';
  if (GetModuleFileNameW(module, g_modulePath, static_cast<DWORD>(std::size(g_modulePath))) == 0) return reinterpret_cast<DWORD64>(module);
  const wchar_t* name = g_modulePath;
  for (const wchar_t* cursor = g_modulePath; *cursor; ++cursor) {
    if (*cursor == L'\\' || *cursor == L'/') name = cursor + 1;
  }
  const int written = WideCharToMultiByte(CP_UTF8, 0, name, -1, output, outputSize, nullptr, nullptr);
  if (written <= 0) output[0] = '\0';
  output[outputSize - 1] = '\0';
  return reinterpret_cast<DWORD64>(module);
}

struct ImageIdentity {
  DWORD timestamp = 0;
  DWORD size = 0;
};

ImageIdentity executableIdentity() {
  const auto* const base = reinterpret_cast<const std::byte*>(GetModuleHandleW(nullptr));
  if (!base) return {};
  const auto* const dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) return {};
  const auto* const nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE) return {};
  return {nt->FileHeader.TimeDateStamp, nt->OptionalHeader.SizeOfImage};
}

bool formatCrashArtifactPath(wchar_t* const output, const wchar_t* const directory, const SYSTEMTIME& time, const DWORD processId,
                             const wchar_t* const suffix) {
  if (!output || !directory || !suffix) return false;
  return SUCCEEDED(StringCchPrintfW(output, kPathCapacity, L"%sUWF.%hs.crash.%04u%02u%02u-%02u%02u%02u-%03u.pid%lu%s", directory, UWF_VER_STRING,
                                    static_cast<unsigned int>(time.wYear), static_cast<unsigned int>(time.wMonth), static_cast<unsigned int>(time.wDay),
                                    static_cast<unsigned int>(time.wHour), static_cast<unsigned int>(time.wMinute), static_cast<unsigned int>(time.wSecond),
                                    static_cast<unsigned int>(time.wMilliseconds), static_cast<unsigned long>(processId), suffix));
}

HANDLE openSafeNonReparseDirectory(const wchar_t* const directory) noexcept {
  if (!directory || directory[0] == L'\0') return INVALID_HANDLE_VALUE;
  const HANDLE handle = CreateFileW(directory, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (handle == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;
  BY_HANDLE_FILE_INFORMATION info{};
  if (!GetFileInformationByHandle(handle, &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    (void)CloseHandle(handle);
    return INVALID_HANDLE_VALUE;
  }
  return handle;
}

bool initializeCrashDirectory() {
  g_crashDirectory[0] = L'\0';
  const std::wstring dir = protectedDiagnosticDirectory(DiagnosticDirectory::CrashDumps);
  if (dir.empty()) return false;
  if (FAILED(StringCchPrintfW(g_crashDirectory, std::size(g_crashDirectory), L"%s\\", dir.c_str()))) {
    g_crashDirectory[0] = L'\0';
    return false;
  }
  return true;
}

struct CrashFiles {
  HANDLE text = INVALID_HANDLE_VALUE;
  HANDLE dump = INVALID_HANDLE_VALUE;
  DWORD textError = ERROR_SUCCESS;
  DWORD dumpError = ERROR_SUCCESS;
};

CrashFiles createCrashFiles(const wchar_t* const directory, const SYSTEMTIME& time, const DWORD processId) {
  const HANDLE dirHandle = openSafeNonReparseDirectory(directory);
  if (dirHandle == INVALID_HANDLE_VALUE) {
    return {INVALID_HANDLE_VALUE, INVALID_HANDLE_VALUE, ERROR_INVALID_NAME, ERROR_INVALID_NAME};
  }
  if (!formatCrashArtifactPath(g_textPath, directory, time, processId, L".txt") || !formatCrashArtifactPath(g_dumpPath, directory, time, processId, L".dmp")) {
    (void)CloseHandle(dirHandle);
    return {INVALID_HANDLE_VALUE, INVALID_HANDLE_VALUE, ERROR_INVALID_NAME, ERROR_INVALID_NAME};
  }
  constexpr DWORD kCreateFlags = FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT;
  CrashFiles files;
  files.text = CreateFileW(g_textPath, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, kCreateFlags, nullptr);
  if (files.text == INVALID_HANDLE_VALUE) files.textError = GetLastError();
  files.dump = CreateFileW(g_dumpPath, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, kCreateFlags, nullptr);
  if (files.dump == INVALID_HANDLE_VALUE) files.dumpError = GetLastError();
  (void)CloseHandle(dirHandle);
  return files;
}

#if defined(_M_AMD64) || defined(__x86_64__) || defined(_M_ARM64) || defined(__aarch64__)
enum class UnwindStep { Unwound, Leaf, Faulted };

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wlanguage-extension-token"
#endif
UnwindStep tryUnwindFrame(const DWORD64 address, CONTEXT* const context) noexcept {
#if defined(_MSC_VER) || defined(__clang__)
  __try {
#endif
    DWORD64 imageBase = 0;
    const PRUNTIME_FUNCTION function = RtlLookupFunctionEntry(address, &imageBase, nullptr);
    if (!function) return UnwindStep::Leaf;
    PVOID handlerData = nullptr;
    DWORD64 establisherFrame = 0;
    (void)RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, address, function, context, &handlerData, &establisherFrame, nullptr);
    return UnwindStep::Unwound;
#if defined(_MSC_VER) || defined(__clang__)
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return UnwindStep::Faulted;
  }
#endif
}
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
#endif

void writeStackTrace(const HANDLE file, const EXCEPTION_POINTERS* const exceptionPointers) {
  if (!exceptionPointers || !exceptionPointers->ContextRecord) {
    writeText(file, "stack unavailable: no exception context\r\n");
    return;
  }
  CONTEXT context = *exceptionPointers->ContextRecord;
  writeText(file, "\r\nStack:\r\n");

  const auto writeFrame = [file](const std::size_t index, const DWORD64 address) {
    char module[1024]{};
    const DWORD64 moduleBase = moduleName(address, module, static_cast<int>(std::size(module)));
    char line[2048]{};
    (void)StringCchPrintfA(line, std::size(line), "#%03zu 0x%016llX %s+0x%llX\r\n", index, static_cast<unsigned long long>(address),
                           module[0] ? module : "<unknown>", static_cast<unsigned long long>(moduleBase && address >= moduleBase ? address - moduleBase : 0));
    writeText(file, line);
  };

#if defined(_M_AMD64) || defined(__x86_64__)
  for (std::size_t index = 0; index < kMaximumFrames; ++index) {
    const DWORD64 address = context.Rip;
    if (address == 0) break;
    writeFrame(index, address);

    const DWORD64 previousStack = context.Rsp;
    const UnwindStep step = tryUnwindFrame(address, &context);
    if (step == UnwindStep::Faulted) {
      writeText(file, "<stack unwind interrupted by fault>\r\n");
      break;
    }
    if (step == UnwindStep::Leaf) {
      DWORD64 returnAddress = 0;
      SIZE_T bytesRead = 0;
      if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(static_cast<std::uintptr_t>(context.Rsp)), &returnAddress,
                             sizeof(returnAddress), &bytesRead) ||
          bytesRead != sizeof(returnAddress))
        break;
      context.Rsp += sizeof(returnAddress);
      context.Rip = returnAddress;
    }
    if (context.Rsp <= previousStack) break;
  }
#elif defined(_M_ARM64) || defined(__aarch64__)
  for (std::size_t index = 0; index < kMaximumFrames; ++index) {
    const DWORD64 address = context.Pc;
    if (address == 0) break;
    writeFrame(index, address);

    const DWORD64 previousStack = context.Sp;
    const UnwindStep step = tryUnwindFrame(address, &context);
    if (step == UnwindStep::Faulted) {
      writeText(file, "<stack unwind interrupted by fault>\r\n");
      break;
    }
    if (step == UnwindStep::Leaf) {
      if (context.Lr == 0 || context.Lr == address) break;
      context.Pc = context.Lr;
      context.Lr = 0;
    }
    if (context.Sp < previousStack || (context.Sp == previousStack && context.Pc == address)) break;
  }
#else
  writeText(file, "stack unavailable: unsupported architecture\r\n");
#endif
}

void writeMiniDumpDirect(PendingCrashDump& request) noexcept {
  constexpr MINIDUMP_TYPE dumpType =
      static_cast<MINIDUMP_TYPE>(static_cast<unsigned int>(MiniDumpWithThreadInfo) | static_cast<unsigned int>(MiniDumpWithIndirectlyReferencedMemory) |
                                 static_cast<unsigned int>(MiniDumpScanMemory) | static_cast<unsigned int>(MiniDumpWithUnloadedModules));
  MINIDUMP_EXCEPTION_INFORMATION exceptionInfo{request.faultingThreadId, request.exceptionPointers, FALSE};
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wlanguage-extension-token"
#endif
#if defined(_MSC_VER) || defined(__clang__)
  __try {
#endif
    request.succeeded = MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), request.dumpFile, dumpType,
                                          request.exceptionPointers ? &exceptionInfo : nullptr, nullptr, nullptr);
    request.error = request.succeeded ? ERROR_SUCCESS : GetLastError();
#if defined(_MSC_VER) || defined(__clang__)
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    request.succeeded = FALSE;
    request.error = GetExceptionCode();
  }
#endif
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
}

DWORD WINAPI dumpHelperThreadProc(LPVOID) {
  if (WaitForSingleObject(g_dumpRequestEvent, INFINITE) == WAIT_OBJECT_0) {
    writeMiniDumpDirect(g_pendingDump);
    if (g_dumpDoneEvent) (void)SetEvent(g_dumpDoneEvent);
  }
  return 0;
}

void writeCrashArtifactsBody(EXCEPTION_POINTERS* const exceptionPointers) {
  if (g_crashDirectory[0] == L'\0') return;
  SYSTEMTIME time{};
  GetLocalTime(&time);
  const DWORD processId = GetCurrentProcessId();
  const DWORD threadId = GetCurrentThreadId();
  const CrashFiles files = createCrashFiles(g_crashDirectory, time, processId);
  const HANDLE textFile = files.text;
  const HANDLE dumpFile = files.dump;

  if (textFile != INVALID_HANDLE_VALUE) {
    const DWORD exceptionCode = exceptionPointers && exceptionPointers->ExceptionRecord ? exceptionPointers->ExceptionRecord->ExceptionCode : 0;
    const void* const exceptionAddress =
        exceptionPointers && exceptionPointers->ExceptionRecord ? exceptionPointers->ExceptionRecord->ExceptionAddress : nullptr;
    const ImageIdentity identity = executableIdentity();
    char header[512]{};
    (void)StringCchPrintfA(header, std::size(header),
                           "UWF crash report\r\nversion=%s image_timestamp=0x%08lX image_size=0x%08lX\r\n"
                           "windows_version=%s\r\n"
                           "exception=0x%08lX address=%p\r\nprocess=%lu thread=%lu\r\n",
                           UWF_VER_STRING, static_cast<unsigned long>(identity.timestamp), static_cast<unsigned long>(identity.size), g_windowsVersion,
                           static_cast<unsigned long>(exceptionCode), exceptionAddress, static_cast<unsigned long>(processId),
                           static_cast<unsigned long>(threadId));
    writeText(textFile, header);
    if (dumpFile == INVALID_HANDLE_VALUE) writeWin32Error(textFile, "CreateFileW(dump)", files.dumpError);
    (void)FlushFileBuffers(textFile);
  }

  // Write the minidump on the pre-created helper thread's clean stack so
  // EXCEPTION_STACK_OVERFLOW and loader-lock faults cannot lose the .dmp artifact.
  if (dumpFile != INVALID_HANDLE_VALUE) {
    bool dumpSucceeded = false;
    DWORD dumpError = ERROR_SUCCESS;
    bool closeDump = true;
    g_pendingDump = {exceptionPointers, threadId, dumpFile, ERROR_SUCCESS, FALSE};
    if (g_dumpHelperThread && g_dumpRequestEvent && g_dumpDoneEvent && GetCurrentThreadId() != GetThreadId(g_dumpHelperThread)) {
      (void)SetEvent(g_dumpRequestEvent);
      const DWORD wait = WaitForSingleObject(g_dumpDoneEvent, kHelperDumpWaitMs);
      if (wait == WAIT_OBJECT_0) {
        dumpSucceeded = g_pendingDump.succeeded != FALSE;
        dumpError = g_pendingDump.error;
      } else {
        // The helper thread may still be executing MiniDumpWriteDump against
        // g_pendingDump and dumpFile; do not race on either and let TerminateProcess
        // close dumpFile cleanly.
        dumpSucceeded = false;
        dumpError = wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : GetLastError();
        closeDump = false;
      }
    } else {
      writeMiniDumpDirect(g_pendingDump);
      dumpSucceeded = g_pendingDump.succeeded != FALSE;
      dumpError = g_pendingDump.error;
    }
    if (!dumpSucceeded && textFile != INVALID_HANDLE_VALUE) {
      writeWin32Error(textFile, "MiniDumpWriteDump", dumpError);
    }
    if (closeDump) (void)CloseHandle(dumpFile);
  }

  if (textFile != INVALID_HANDLE_VALUE) {
    writeStackTrace(textFile, exceptionPointers);
    (void)FlushFileBuffers(textFile);
    (void)CloseHandle(textFile);
  }
}

void writeCrashArtifacts(EXCEPTION_POINTERS* const exceptionPointers) {
  if (InterlockedCompareExchange(&g_crashStarted, 1, 0) != 0) {
    // Wait for the primary crashing thread to finish writing crash artifacts
    // instead of letting a racing thread terminate the process mid-dump.
    if (g_crashFinishedEvent) (void)WaitForSingleObject(g_crashFinishedEvent, kConcurrentCrashWaitMs);
    return;
  }

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wlanguage-extension-token"
#endif
#if defined(_MSC_VER) || defined(__clang__)
  __try {
#endif
    writeCrashArtifactsBody(exceptionPointers);
#if defined(_MSC_VER) || defined(__clang__)
  } __except (EXCEPTION_EXECUTE_HANDLER) {
  }
#endif
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
  if (g_crashFinishedEvent) (void)SetEvent(g_crashFinishedEvent);
}

LONG WINAPI unhandledExceptionFilter(EXCEPTION_POINTERS* const exceptionPointers) {
  const DWORD exceptionCode = exceptionPointers && exceptionPointers->ExceptionRecord ? exceptionPointers->ExceptionRecord->ExceptionCode : kTerminateException;
  writeCrashArtifacts(exceptionPointers);
  TerminateProcess(GetCurrentProcess(), exceptionCode);
  return EXCEPTION_EXECUTE_HANDLER;
}

[[noreturn]] void raiseFatalCrash(const DWORD code) noexcept {
  // Capture the current context and write crash artifacts directly rather than
  // relying on RaiseException reaching UnhandledExceptionFilter, which COM/RPC
  // or OS SEH __except frames can intercept and swallow.
  CONTEXT context{};
  RtlCaptureContext(&context);
  EXCEPTION_RECORD record{};
  record.ExceptionCode = code;
  record.ExceptionFlags = EXCEPTION_NONCONTINUABLE;
#if defined(_M_AMD64) || defined(__x86_64__)
  record.ExceptionAddress = reinterpret_cast<PVOID>(context.Rip);
#elif defined(_M_ARM64) || defined(__aarch64__)
  record.ExceptionAddress = reinterpret_cast<PVOID>(context.Pc);
#elif defined(_M_IX86) || defined(__i386__)
  record.ExceptionAddress = reinterpret_cast<PVOID>(context.Eip);
#endif
  EXCEPTION_POINTERS pointers{&record, &context};
  writeCrashArtifacts(&pointers);
  (void)TerminateProcess(GetCurrentProcess(), code);
  std::_Exit(static_cast<int>(code));
}

void __cdecl invalidParameterHandler(const wchar_t*, const wchar_t*, const wchar_t*, unsigned int, uintptr_t) { raiseFatalCrash(kInvalidParameterException); }

void __cdecl purecallHandler() { raiseFatalCrash(kPureCallException); }

void __cdecl abortSignalHandler(int) { raiseFatalCrash(kAbortException); }

}  // namespace

void CrashHandler::reserveCurrentThreadStack() noexcept {
  ULONG stackGuarantee = 64 * 1024;
  (void)SetThreadStackGuarantee(&stackGuarantee);
}

void CrashHandler::install() {
  static volatile LONG installed = 0;
  if (InterlockedCompareExchange(&installed, 1, 0) != 0) return;

  reserveCurrentThreadStack();

  const bool hasCrashDirectory = initializeCrashDirectory();
  if (!hasCrashDirectory) return;

  initializeWindowsVersion();
  if (!g_crashFinishedEvent) g_crashFinishedEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!g_dumpRequestEvent) g_dumpRequestEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!g_dumpDoneEvent) g_dumpDoneEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!g_dumpHelperThread && g_dumpRequestEvent && g_dumpDoneEvent) {
    g_dumpHelperThread = CreateThread(nullptr, 256 * 1024, dumpHelperThreadProc, nullptr, 0, nullptr);
  }

  (void)SetUnhandledExceptionFilter(unhandledExceptionFilter);
  std::set_terminate([]() { raiseFatalCrash(kTerminateException); });
  (void)_set_invalid_parameter_handler(invalidParameterHandler);
  (void)_set_purecall_handler(purecallHandler);
  (void)_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
  (void)std::signal(SIGABRT, abortSignalHandler);
}

#endif

}  // namespace uwf::windows
