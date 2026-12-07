// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

// Thread-safe in-memory logging with optional process-level sink hook.
// Oldest lines are evicted when the byte budget is exceeded.

#include <cstddef>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace uwf {

using LogSink = void (*)(std::string_view line) noexcept;

// Install or clear a secondary line sink (for example headless service file logging).
// The sink is invoked outside the in-memory ring mutex and must never re-enter logging.
void setLogSink(LogSink sink) noexcept;

void logLine(char level, std::string_view category, std::string_view message);

// Return a thread-safe snapshot in chronological order.
std::vector<std::string> recentLogLines();
// Limit the snapshot to recent lines and a separate UTF-8 byte budget per line.
std::vector<std::string> recentLogLines(std::size_t maxLines, std::size_t maxBytesPerLine);

void clearLogLines();

// Emit one line on destruction; allocation and formatting failures are contained.
class LogStream {
 public:
  LogStream(char lv, std::string_view cat) noexcept : m_level(lv) {
    try {
      m_category.emplace(cat);
      m_oss.emplace();
    } catch (...) {
      // Logging failure must not interrupt the caller.
      m_category.reset();
      m_oss.reset();
    }
  }
  LogStream(const LogStream&) = delete;
  LogStream& operator=(const LogStream&) = delete;
  LogStream(LogStream&&) = delete;
  LogStream& operator=(LogStream&&) = delete;
  ~LogStream() noexcept {
    try {
      if (m_category && m_oss) logLine(m_level, *m_category, m_oss->str());
    } catch (...) {
      // Destruction must remain safe during exception unwinding.
    }
  }

  void discard() noexcept { m_oss.reset(); }

  template <typename T>
  LogStream& operator<<(const T& v) noexcept {
    if (!m_oss) return *this;
    try {
      if constexpr (std::is_same_v<T, bool>) {
        *m_oss << (v ? "true" : "false");
      } else {
        *m_oss << v;
      }
    } catch (...) {
      // Discard the incomplete line rather than publish misleading partial text.
      m_oss.reset();
    }
    return *this;
  }

 private:
  char m_level;
  std::optional<std::string> m_category;
  std::optional<std::ostringstream> m_oss;
};

// Preserve diagnostic text on one physical line with quoted field boundaries.
void logQuoted(LogStream& log, std::string_view value) noexcept;

}  // namespace uwf

#define UWF_LOG_I(cat) ::uwf::LogStream('I', (cat))
#if defined(UWF_DEBUG_LOGGING)
#define UWF_LOG_D(cat) ::uwf::LogStream('D', (cat))
#else
// Disabled debug logging does not evaluate its arguments.
#define UWF_LOG_D(cat) \
  while (false) ::uwf::LogStream('D', (cat))
#endif
#define UWF_LOG_W(cat) ::uwf::LogStream('W', (cat))
#define UWF_LOG_E(cat) ::uwf::LogStream('E', (cat))
