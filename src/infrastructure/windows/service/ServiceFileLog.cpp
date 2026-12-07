// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/service/ServiceFileLog.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <mutex>
#include <string>
#include <string_view>

#include "foundation/logging/Log.h"
#include "infrastructure/windows/filesystem/ProtectedProgramData.h"
#include "infrastructure/windows/resources/UniqueHandle.h"

namespace uwf::windows {
namespace {
constexpr ULONGLONG kMaxServiceLogBytes = 2ULL * 1024ULL * 1024ULL;
constexpr auto kRotateFailureBackoff = std::chrono::seconds(60);

class ServiceFileLogger final {
 public:
  static ServiceFileLogger& instance() noexcept {
    // Immortal singleton avoids teardown races with late-exiting service threads.
    static auto* logger = new ServiceFileLogger();
    return *logger;
  }

  bool open() {
    std::scoped_lock lock(m_mutex);
    m_nextRotateAttempt = {};
    const std::wstring dir = protectedDiagnosticDirectory(DiagnosticDirectory::ServiceLogs);
    if (dir.empty()) return false;
    m_logPath = dir + L"\\service.log";
    m_backupPath = dir + L"\\service.log.1";
    openHandleLocked();
    return m_file.valid();
  }

  void close() noexcept {
    std::scoped_lock lock(m_mutex);
    m_file.reset();
    m_logPath.clear();
    m_backupPath.clear();
  }

  void writeLine(const std::string_view line) noexcept {
    std::scoped_lock lock(m_mutex);
    if (!m_file.valid()) return;
    rotateIfNeededLocked();
    if (!m_file.valid()) return;
    try {
      std::string framed;
      framed.reserve(line.size() + 2);
      framed.append(line);
      framed.append("\r\n", 2);
      std::size_t offset = 0;
      while (offset < framed.size()) {
        const auto chunk = static_cast<DWORD>(std::min<std::size_t>(framed.size() - offset, 64 * 1024));
        DWORD written = 0;
        if (!WriteFile(m_file.get(), framed.data() + offset, chunk, &written, nullptr) || written == 0) break;
        offset += written;
      }
    } catch (...) {
    }
  }

 private:
  static bool isRegularUnlinkedFile(const std::wstring& path) noexcept {
    const UniqueHandle handle(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                          FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!handle.valid()) {
      const DWORD error = GetLastError();
      return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle.get(), &info)) return false;
    return (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == 0 && info.nNumberOfLinks == 1;
  }

  void openHandleLocked() noexcept {
    m_file.reset(CreateFileW(m_logPath.c_str(), FILE_APPEND_DATA | FILE_READ_ATTRIBUTES, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!m_file.valid()) return;
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(m_file.get(), &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 || info.nNumberOfLinks != 1) {
      m_file.reset();
    }
  }

  void rotateIfNeededLocked() noexcept {
    const auto now = std::chrono::steady_clock::now();
    if (now < m_nextRotateAttempt) return;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(m_file.get(), &size) || static_cast<ULONGLONG>(size.QuadPart) < kMaxServiceLogBytes) return;
    m_file.reset();
    if (!isRegularUnlinkedFile(m_backupPath) || !MoveFileExW(m_logPath.c_str(), m_backupPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
      m_nextRotateAttempt = now + kRotateFailureBackoff;
    } else {
      m_nextRotateAttempt = {};
    }
    openHandleLocked();
  }

  std::mutex m_mutex;
  std::wstring m_logPath;
  std::wstring m_backupPath;
  UniqueHandle m_file;
  std::chrono::steady_clock::time_point m_nextRotateAttempt{};
};

void serviceLogSink(const std::string_view line) noexcept { ServiceFileLogger::instance().writeLine(line); }

}  // namespace

ServiceFileLog::ServiceFileLog() noexcept {
  try {
    if (ServiceFileLogger::instance().open()) setLogSink(&serviceLogSink);
  } catch (...) {
    // Service startup does not depend on optional file logging.
  }
}
ServiceFileLog::~ServiceFileLog() {
  setLogSink(nullptr);
  ServiceFileLogger::instance().close();
}
}  // namespace uwf::windows
