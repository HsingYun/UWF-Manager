// SPDX-License-Identifier: GPL-3.0-or-later
#include "application/paths/contracts/WindowsPathOperations.h"

#include <QDir>
#include <QFileInfo>

namespace uwf::app::paths::platform {
namespace {
bool isDriveLetter(const QChar ch) { return (ch >= u'A' && ch <= u'Z') || (ch >= u'a' && ch <= u'z'); }
bool drivePrefix(const QString& path) { return path.size() >= 2 && path[1] == u':'; }
bool driveAbsolute(const QString& path) { return path.size() >= 3 && isDriveLetter(path[0]) && path[1] == u':' && (path[2] == u'/' || path[2] == u'\\'); }
bool uncPortable(const QString& portable) { return portable.startsWith(QLatin1String("//")) && portable.size() > 2 && portable[2] != u'/'; }
bool uncShare(const QString& portable) {
  if (!uncPortable(portable)) return false;
  const qsizetype serverEnd = portable.indexOf(u'/', 2);
  return serverEnd > 2 && serverEnd + 1 < portable.size() && portable[serverEnd + 1] != u'/';
}
qsizetype uncRootLength(const QString& portable) {
  // //server/share -> return end index of share (or entire string if incomplete).
  const qsizetype serverEnd = portable.indexOf(u'/', 2);
  if (serverEnd < 0) return portable.size();
  const qsizetype shareEnd = portable.indexOf(u'/', serverEnd + 1);
  return shareEnd < 0 ? portable.size() : shareEnd;
}
}  // namespace
QString nativeSeparators(const QString& path) {
  auto result = path;
  return result.replace(u'/', u'\\');
}
QString portableSeparators(const QString& path) {
  auto result = path;
  return result.replace(u'\\', u'/');
}
QString clean(const QString& path) {
  const auto portable = portableSeparators(path);
  if (driveAbsolute(portable)) return portable.left(2) + QDir::cleanPath(portable.mid(2));
  auto result = QDir::cleanPath(portable);
  if (uncPortable(portable) && !result.startsWith(QLatin1String("//"))) result.prepend(u'/');
  return result;
}
bool fullyQualified(const QString& path) { return driveAbsolute(path) || uncShare(portableSeparators(path)); }
bool absolute(const QString& path) { return drivePrefix(path) || path.startsWith(u':') || path.startsWith(u'/') || path.startsWith(u'\\'); }
QString fileName(const QString& path) {
  const auto address = portableSeparators(path);
  const auto slash = address.lastIndexOf(u'/');
  return address.mid(slash < 0 && drivePrefix(address) ? 2 : slash + 1);
}
QString parent(const QString& path) {
  auto address = portableSeparators(path);
  if (drivePrefix(address) && !driveAbsolute(address)) {
    // The simulated host has no per-drive working directories.
    address.insert(2, u'/');
  }
  if (driveAbsolute(address) || uncPortable(address)) {
    const auto root = driveAbsolute(address) ? qsizetype{2} : uncRootLength(address);
    auto tail = QDir::cleanPath(address.mid(root));
    while (tail.startsWith(QLatin1String("/../"))) tail.remove(0, 3);
    if (tail == QLatin1String("/..")) tail = QStringLiteral("/");
    auto normalized = address.left(root) + tail;
    if (uncPortable(address) && normalized.endsWith(u'/')) normalized.chop(1);
    if (address.endsWith(u'/')) return normalized;
    return normalized.left(qMax<qsizetype>(driveAbsolute(address) ? 3 : root, normalized.lastIndexOf(u'/')));
  }
  return QFileInfo(address).absolutePath();
}
QString join(const QString& directory, const QString& path) {
  const auto base = QDir(portableSeparators(directory));
  if (absolute(path)) {
    const auto portablePath = portableSeparators(path);
    if (portablePath.startsWith(u'/') && !portablePath.startsWith(QLatin1String("//"))) {
      const auto basePath = base.path();
      if (drivePrefix(basePath)) return basePath.left(2) + path;
      if (uncPortable(basePath)) return basePath.left(uncRootLength(basePath)) + path;
    }
    return path;
  }
  return base.filePath(path);
}
QString resolve(const QString& directory, const QString& path) {
  const auto portableDir = portableSeparators(directory);
  return join(absolute(portableDir) ? portableDir : QDir(portableDir).absolutePath(), path);
}
}  // namespace uwf::app::paths::platform
