// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/overlay/files/OverlayFileCatalog.h"

#include <QStringView>
#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <string_view>
#include <utility>

#include "application/identity/contracts/ObjectIdentity.h"
#include "application/paths/PathPolicy.h"

namespace uwf::app {
namespace {
constexpr std::array<std::u16string_view, 11> ntfsRootMetadataNames{u"$MFT",  u"$MFTMirr", u"$LogFile", u"$Volume", u"$AttrDef", u"$Bitmap",
                                                                    u"$Boot", u"$BadClus", u"$Secure",  u"$UpCase", u"$Extend"};
bool ntfsMetadataPath(const QString& path) {
  const auto split = paths::splitVolumeFilePath(path);
  QStringView relative;
  if (split) {
    if (!split->relativePath.startsWith(u'\\')) return false;
    relative = QStringView(split->relativePath).sliced(1);
  } else if (path.startsWith(u'\\') && !path.startsWith(QLatin1String("\\\\"))) {
    relative = QStringView(path).sliced(1);
  } else {
    return false;
  }
  const auto separator = relative.indexOf(u'\\');
  const auto rootName = separator < 0 ? relative : relative.first(separator);
  return std::ranges::any_of(ntfsRootMetadataNames,
                             [rootName](const auto name) { return equalObjectNames(rootName, QStringView(name.data(), static_cast<qsizetype>(name.size()))); });
}
qulonglong saturatingSizeSum(const qulonglong left, const qulonglong right) {
  const auto maximum = std::numeric_limits<qulonglong>::max();
  return right > maximum - left ? maximum : left + right;
}

// Remove NTFS stream suffixes from the final path component.
// The index-allocation stream identifies a directory; only known root metadata names are diagnostic-only.
void normalizeOverlayEntry(const QString& driveLetter, OverlayFileEntry& e) {
  QString s = paths::windowsSeparators(e.rawName);

  if (s.endsWith(QStringLiteral(":$INDEX_ALLOCATION"), Qt::CaseInsensitive)) {
    e.isDirectory = true;
  }

  const qsizetype lastSlash = s.lastIndexOf(QChar('\\'));
  // Never confuse a drive-letter colon (index 1, e.g. "C:file.txt") with an ADS stream separator,
  // while still stripping root-directory streams such as "\:$INDEX_ALLOCATION" or "C:\:$INDEX_ALLOCATION".
  const qsizetype minSearch = (lastSlash >= 0) ? lastSlash + 1 : ((s.size() >= 2 && s[1] == u':') ? 2 : 0);
  const qsizetype streamColon = s.indexOf(QChar(':'), minSearch);
  if (streamColon >= minSearch && (lastSlash >= 0 || streamColon > minSearch)) s = s.left(streamColon);

  if (s.startsWith(QChar('\\')) && !s.startsWith(QLatin1String("\\\\")) && !driveLetter.isEmpty()) s = driveLetter + s;
  e.absolutePath = std::move(s);

  e.isSystemMetadata = ntfsMetadataPath(e.absolutePath);
}

}  // namespace

OverlayFileCatalog buildOverlayFileCatalog(const QString& driveLetter, QVector<OverlayFileEntry> entries) {
  for (auto& e : entries) normalizeOverlayEntry(driveLetter, e);

  // Merge streams by object identity in sorted key order, retaining the first raw name and combined size/flags.
  std::map<QString, OverlayFileEntry, ObjectNameLess> merged;
  OverlayFileCatalog catalog;
  for (auto& e : entries) {
    catalog.totalBytes = saturatingSizeSum(catalog.totalBytes, e.fileSize);
    auto key = e.absolutePath;
    auto [it, inserted] = merged.try_emplace(std::move(key), std::move(e));
    if (!inserted) {
      it->second.fileSize = saturatingSizeSum(it->second.fileSize, e.fileSize);
      if (e.isDirectory) it->second.isDirectory = true;
      if (e.isSystemMetadata) it->second.isSystemMetadata = true;
    }
  }
  catalog.entries.reserve(static_cast<qsizetype>(merged.size()));
  for (auto& [key, entry] : merged) catalog.entries.append(std::move(entry));

  return catalog;
}
}  // namespace uwf::app
