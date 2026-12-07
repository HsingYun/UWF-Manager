// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/paths/ExclusionCoverage.h"

#include <QStringView>
#include <optional>
#include <stdexcept>
#include <string_view>

#include "application/identity/contracts/ObjectIdentity.h"
#include "application/localization/ApplicationText.h"
#include "domain/uwf/policies/ExclusionPolicy.h"
#include "foundation/paths/DriveLetter.h"

namespace uwf::app {
namespace {
std::u16string_view view(const QString& text) { return {QStringView(text).utf16(), static_cast<std::size_t>(text.size())}; }
template <class Effects>
ExclusionCoverage coverage(const QStringList& entries, const QString& target, Effects effects) {
  ExclusionCoverage result;
  for (const auto& pattern : entries) {
    const auto matched = effects(pattern, target);
    if (!result.writesBypass() && matched.driverBypassesWrites) result.directWriteExclusion = pattern;
    if (!result.commitSkipped() && matched.managementSkipsCommit) result.commitSkipExclusion = pattern;
    if (result.writesBypass() && result.commitSkipped()) break;
  }
  return result;
}
}  // namespace
QString qualifyFileExclusionPath(const QString& path, const QString& driveLetter) {
  const auto drive = QString::fromStdString(drive::normalize(driveLetter.toStdString()));
  if (drive.isEmpty() || path.isEmpty()) return path;
  if ((path.startsWith(u'\\') && !path.startsWith(QStringLiteral("\\\\"))) || (path.startsWith(u'/') && !path.startsWith(QStringLiteral("//"))))
    return drive + path;
  return path;
}
namespace {
QString unreliableCommitReasonText() {
  return QStringLiteral("UWF exclusion settings prevent a reliable commit of this target. Remove the conflicting exclusion and restart before committing it.");
}
}  // namespace
QString ExclusionCoverage::unreliableCommitReason() const { return commitSkipped() && !writesBypass() ? unreliableCommitReasonText() : QString{}; }
QString ExclusionCoverage::unconfirmedBypassReason() {
  return QStringLiteral("Exclusions cannot be confirmed to persist writes while Current overlay flags are unsupported.");
}
QString localizeExclusionCommitReason(const QString& detail) {
  if (detail == unreliableCommitReasonText()) {
    return ApplicationText::tr(
        "UWF exclusion settings prevent a reliable commit of this target. Remove the conflicting exclusion and restart before "
        "committing it.");
  }
  if (detail == ExclusionCoverage::unconfirmedBypassReason()) {
    return ApplicationText::tr("Exclusions cannot be confirmed to persist writes while Current overlay flags are unsupported.");
  }
  return detail;
}
namespace {
bool isPlainRelative(const QString& path) { return path.startsWith(u'\\') && (path.size() == 1 || (path[1] != u'\\' && path[1] != u':')); }
struct PreparedFileTarget {
  QString actual;
  std::optional<paths::VolumeFilePath> resolved;
  std::optional<paths::VolumeFilePath> split;
  bool hasDrive = false;
  bool plainRelative = false;

  PreparedFileTarget(const QString& target, const paths::VolumeIdentities& volumes) : actual(paths::windowsSeparators(target)) {
    plainRelative = isPlainRelative(actual);
    if (!plainRelative) {
      resolved = paths::resolveVolumeFilePath(target, volumes);
      split = paths::splitVolumeFilePath(actual);
      hasDrive = actual.size() >= 2 && actual[1] == u':';
    }
  }
};
core::ExclusionEffects fileEffects(const QString& pattern, const PreparedFileTarget& target, const paths::VolumeIdentities& volumes) {
  if (isPlainRelative(pattern)) {
    const auto actualView = target.hasDrive ? view(target.actual).substr(2) : view(target.actual);
    return core::fileExclusionEffects(view(pattern), actualView);
  }
  if (target.resolved) {
    if (const auto storedAddress = paths::resolveVolumeFilePath(pattern, volumes)) {
      if (storedAddress->volume != target.resolved->volume) return {};
      return core::fileExclusionEffects(view(storedAddress->relativePath), view(target.resolved->relativePath));
    }
  }
  const auto storedSplit = (target.split || (target.hasDrive && pattern.startsWith(u'\\'))) ? paths::splitVolumeFilePath(pattern) : std::nullopt;
  if (storedSplit && target.split) {
    if (storedSplit->volume != target.split->volume) return {};
    return core::fileExclusionEffects(view(storedSplit->relativePath), view(target.split->relativePath));
  }
  auto storedView = view(pattern);
  auto actualView = view(target.actual);
  const bool storedHasDrive = pattern.size() >= 2 && pattern[1] == u':';
  if (storedHasDrive && target.hasDrive) {
    if (!equalObjectNames(QStringView(pattern).first(2), QStringView(target.actual).first(2))) return {};
    storedView.remove_prefix(2);
    actualView.remove_prefix(2);
  } else if (target.hasDrive && !storedSplit && pattern.startsWith(u'\\')) {
    actualView.remove_prefix(2);
  }
  return core::fileExclusionEffects(storedView, actualView);
}
template <class SkipsCommit>
QString commitSkipExclusion(const QStringList& entries, const QString& target, SkipsCommit skipsCommit) {
  for (const auto& pattern : entries) {
    if (skipsCommit(pattern, target)) return pattern;
  }
  return {};
}
bool registrySkipsCommit(const QString& pattern, const QString& target) { return core::registryManagementSkipsCommit(view(pattern), view(target)); }
}  // namespace
namespace detail {
ExclusionCoverage fileExclusionCoverageList(const QStringList& exclusions, const QString& target, const paths::VolumeIdentities& volumes) {
  if (exclusions.isEmpty()) return {};
  const PreparedFileTarget prepared(target, volumes);
  return coverage(exclusions, target, [&](const auto& pattern, const auto&) { return fileEffects(pattern, prepared, volumes); });
}
ExclusionCoverage rawFileExclusionCoverageList(const QStringList& exclusions, const QString& relativeTarget) {
  if (exclusions.isEmpty()) return {};
  const auto actual = paths::windowsSeparators(relativeTarget);
  return coverage(exclusions, actual, [](const auto& pattern, const auto& target) { return core::fileExclusionEffects(view(pattern), view(target)); });
}
ExclusionCoverage registryExclusionCoverageList(const QStringList& exclusions, const QString& target, const std::function<std::uint32_t()>& currentControlSet) {
  ExclusionCoverage result;
  QStringList pending;
  for (const auto& pattern : exclusions) {
    if (!result.commitSkipped() && core::registryManagementSkipsCommit(view(pattern), view(target))) result.commitSkipExclusion = pattern;
    if (!result.writesBypass()) {
      if (core::registryExclusionNeedsCurrentControlSet(view(pattern), view(target)))
        pending.append(pattern);
      else if (core::registryExclusionEffects(view(pattern), view(target)).driverBypassesWrites)
        result.directWriteExclusion = pattern;
    }
    if (result.writesBypass() && result.commitSkipped()) break;
  }
  if (result.writesBypass() || pending.isEmpty()) return result;
  if (!currentControlSet) throw std::runtime_error("The current registry control set is unavailable");
  const auto selected = currentControlSet();
  for (const auto& pattern : std::as_const(pending)) {
    if (core::registryExclusionEffects(view(pattern), view(target), selected).driverBypassesWrites) {
      result.directWriteExclusion = pattern;
      break;
    }
  }
  return result;
}
QString fileCommitSkipExclusionList(const QStringList& exclusions, const QString& target, const paths::VolumeIdentities& volumes) {
  if (exclusions.isEmpty()) return {};
  const PreparedFileTarget prepared(target, volumes);
  return commitSkipExclusion(exclusions, target,
                             [&](const auto& pattern, const auto&) { return fileEffects(pattern, prepared, volumes).managementSkipsCommit; });
}
QString rawFileCommitSkipExclusionList(const QStringList& exclusions, const QString& relativeTarget) {
  if (exclusions.isEmpty()) return {};
  const auto actual = paths::windowsSeparators(relativeTarget);
  return commitSkipExclusion(exclusions, actual, [](const auto& pattern, const auto& target) {
    return core::fileExclusionEffects(view(pattern), view(target)).managementSkipsCommit;
  });
}
QString registryCommitSkipExclusionList(const QStringList& exclusions, const QString& target) {
  return commitSkipExclusion(exclusions, target, registrySkipsCommit);
}
QString knownRegistryDirectWriteExclusionList(const QStringList& exclusions, const QString& target) {
  for (const auto& pattern : exclusions) {
    if (!core::registryExclusionNeedsCurrentControlSet(view(pattern), view(target)) &&
        core::registryExclusionEffects(view(pattern), view(target)).driverBypassesWrites)
      return pattern;
  }
  return {};
}
}  // namespace detail
bool fileExclusionIntersectsDirectory(const QString& pattern, const QString& directory, const paths::VolumeIdentities& volumes) {
  const auto stored = paths::resolveVolumeFilePath(pattern, volumes);
  const auto target = paths::resolveVolumeFilePath(directory, volumes);
  if (stored && target) {
    if (stored->volume != target->volume) return false;
    return fileExclusionIntersectsDirectory(stored->relativePath, target->relativePath);
  }
  if (fileExclusionCoverage(QStringList{pattern}, directory, volumes).preventsCommit()) return true;
  // An actual descendant has a normal object name. A management precheck may
  // remove one final pattern separator; it must not clean repeated separators
  // or dot segments into a different exclusion.
  auto root = pattern;
  if (root.endsWith(u'\\')) root.chop(1);
  if (root != paths::normalize(root) || !paths::contains(directory, root)) return false;
  return true;
}
}  // namespace uwf::app
