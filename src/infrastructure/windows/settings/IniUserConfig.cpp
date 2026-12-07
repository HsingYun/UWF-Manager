// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/settings/IniUserConfig.h"

#include <QStringView>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "foundation/logging/Log.h"
#include "foundation/text/Utf8.h"
#include "infrastructure/windows/filesystem/WindowsFileSystem.h"

namespace uwf::windows {
namespace {
constexpr std::uint64_t kMaximumConfigBytes = 64u * 1024u;

struct ParsedValue {
  QString text;
  bool singleString = true;
};

struct ParsedEntry {
  QString fullKey;
  ParsedValue value;
};

bool isQtVariantEncoding(const QStringView raw) {
  // Reject Qt QSettings serialized values (@ByteArray(...), @Invalid(), @Variant(...), etc.)
  // without ever invoking QSettings/QDataStream deserializers.
  if (raw.size() < 3 || !raw.startsWith(u'@')) return false;
  const auto open = raw.indexOf(u'(');
  return open > 1 && raw.endsWith(u')');
}

ParsedValue parseIniValue(const QStringView raw) {
  const auto trimmed = raw.trimmed();
  if (trimmed.isEmpty()) return {QString{}, true};
  if (trimmed.startsWith(u'"')) {
    QString unquoted;
    unquoted.reserve(trimmed.size());
    qsizetype i = 1;
    bool closed = false;
    for (; i < trimmed.size(); ++i) {
      if (trimmed[i] == u'"') {
        closed = true;
        ++i;
        break;
      }
      if (trimmed[i] == u'\\') {
        if (i + 1 >= trimmed.size()) return {{}, false};
        const QChar next = trimmed[++i];
        switch (next.unicode()) {
          case 'n':
            unquoted.append(u'\n');
            break;
          case 'r':
            unquoted.append(u'\r');
            break;
          case 't':
            unquoted.append(u'\t');
            break;
          case '\\':
          case '"':
            unquoted.append(next);
            break;
          default:
            unquoted.append(u'\\');
            unquoted.append(next);
            break;
        }
      } else {
        unquoted.append(trimmed[i]);
      }
    }
    if (!closed || !trimmed.sliced(i).trimmed().isEmpty()) return {{}, false};
    return {std::move(unquoted), true};
  }
  if (isQtVariantEncoding(trimmed)) return {{}, false};
  if (trimmed.contains(u',')) return {{}, false};
  return {trimmed.toString(), true};
}

bool parseIniDocument(const QString& content, std::vector<ParsedEntry>& entries) {
  QString currentSection;
  qsizetype pos = 0;
  const qsizetype size = content.size();
  if (size > 0 && content[0] == QChar(0xFEFF)) pos = 1;  // Strip UTF-8 BOM.
  while (pos < size) {
    qsizetype end = content.indexOf(u'\n', pos);
    if (end < 0) end = size;
    qsizetype lineEnd = end;
    if (lineEnd > pos && content[lineEnd - 1] == u'\r') --lineEnd;
    const QStringView line = QStringView(content).sliced(pos, lineEnd - pos).trimmed();
    pos = end < size ? end + 1 : size;
    if (line.isEmpty() || line.startsWith(u';') || line.startsWith(u'#')) continue;
    if (line.startsWith(u'[')) {
      if (!line.endsWith(u']') || line.size() < 3) return false;
      currentSection = line.sliced(1, line.size() - 2).trimmed().toString();
      if (currentSection.isEmpty()) return false;
      continue;
    }
    const qsizetype equals = line.indexOf(u'=');
    if (equals <= 0) return false;
    const QString key = line.sliced(0, equals).trimmed().toString();
    if (key.isEmpty()) return false;
    const QString fullKey = currentSection.isEmpty() ? key : currentSection + u'/' + key;
    entries.push_back({fullKey, parseIniValue(line.sliced(equals + 1))});
  }
  return true;
}
}  // namespace

app::UserConfig readIniUserConfig(const QString& applicationDirectory) {
  const QString path = app::userConfigPath(applicationDirectory);
  const std::filesystem::path nativePath(path.toStdWString());
  std::optional<std::string> rawBytes;
  winfs::FileIoResult io;
  try {
    io = winfs::readRegularFileBounded(nativePath, kMaximumConfigBytes, rawBytes);
  } catch (const std::exception&) {
    UWF_LOG_W("config") << "user configuration ignored: path=" << path.toStdString() << " reason=read-failed";
    return {};
  }
  if (io.failure != winfs::FileIoFailure::None) {
    UWF_LOG_W("config") << "user configuration ignored: path=" << path.toStdString() << " reason=read-failed";
    return {};
  }
  if (!rawBytes) return {};
  if (rawBytes->find('\0') != std::string::npos || !isValidUtf8(*rawBytes)) {
    UWF_LOG_W("config") << "user configuration ignored: path=" << path.toStdString() << " reason=invalid-ini";
    return {};
  }
  const QString content = QString::fromUtf8(rawBytes->data(), static_cast<qsizetype>(rawBytes->size()));
  std::vector<ParsedEntry> entries;
  if (!parseIniDocument(content, entries)) {
    UWF_LOG_W("config") << "user configuration ignored: path=" << path.toStdString() << " reason=invalid-ini";
    return {};
  }
  std::optional<QString> theme;
  std::optional<QString> language;
  std::optional<QString> hubVisible;
  for (const auto& entry : entries) {
    const auto assign = [&](std::optional<QString>& target, const char* canonicalKey) {
      if (!entry.value.singleString) {
        UWF_LOG_W("config") << "configuration option ignored: path=" << path.toStdString() << " key=" << canonicalKey << " reason=expected-single-string";
        target.reset();
      } else {
        target = entry.value.text;
      }
    };
    if (entry.fullKey.compare(QStringLiteral("UI/Theme"), Qt::CaseInsensitive) == 0)
      assign(theme, "UI/Theme");
    else if (entry.fullKey.compare(QStringLiteral("UI/Language"), Qt::CaseInsensitive) == 0)
      assign(language, "UI/Language");
    else if (entry.fullKey.compare(QStringLiteral("UI/HubVisible"), Qt::CaseInsensitive) == 0)
      assign(hubVisible, "UI/HubVisible");
    else
      UWF_LOG_W("config") << "unknown configuration key ignored: path=" << path.toStdString() << " key=" << entry.fullKey.toStdString();
  }
  return app::interpretUserConfig({std::move(theme), std::move(language), std::move(hubVisible)}, path);
}
}  // namespace uwf::windows
