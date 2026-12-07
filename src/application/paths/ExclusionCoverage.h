// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QString>
#include <QStringList>
#include <cstdint>
#include <functional>
#include <string>
#include <type_traits>
#include <vector>

#include "application/paths/PathPolicy.h"

namespace uwf::app {
// Add a drive only to volume-rooted patterns. Preserve the provider's spelling,
// including separators, dot components and trailing characters.
[[nodiscard]] QString qualifyFileExclusionPath(const QString& path, const QString& driveLetter);
enum class ExclusionCommitAction { Commit, SkipBypassed, UnreliableCommit, UnconfirmedBypass };

// Each nonempty field retains a stored entry proving that independent effect.
// Driver write bypass applies to ordinary mode, not ROM; management commit
// skipping does not prove persistence. Preserve stored patterns exactly,
// including separators and dot components. Only target paths may be normalized.
struct ExclusionCoverage {
  QString directWriteExclusion;
  QString commitSkipExclusion;
  [[nodiscard]] bool writesBypass() const { return !directWriteExclusion.isEmpty(); }
  [[nodiscard]] bool commitSkipped() const { return !commitSkipExclusion.isEmpty(); }
  [[nodiscard]] bool preventsCommit() const { return writesBypass() || commitSkipped(); }
  [[nodiscard]] ExclusionCommitAction commitAction(const bool exclusionsBypassWrites) const noexcept {
    if (writesBypass()) return exclusionsBypassWrites ? ExclusionCommitAction::SkipBypassed : ExclusionCommitAction::UnconfirmedBypass;
    if (commitSkipped()) return ExclusionCommitAction::UnreliableCommit;
    return ExclusionCommitAction::Commit;
  }
  [[nodiscard]] QString unreliableCommitReason() const;
  // Diagnostic emitted when exclusions cannot be trusted to bypass writes on a
  // commit path where OverlayFlags is proven unsupported (FullCommitActive does
  // not call commitAction()).
  [[nodiscard]] static QString unconfirmedBypassReason();
};
// Translate ExclusionCoverage::unreliableCommitReason() on the UI thread while
// leaving other provider details untouched.
[[nodiscard]] QString localizeExclusionCommitReason(const QString& detail);

namespace detail {
template <class T>
inline QString exclusionEntryText(const T& entry) {
  if constexpr (std::is_same_v<std::decay_t<T>, QString>)
    return entry;
  else
    return QString::fromStdString(entry);
}
[[nodiscard]] ExclusionCoverage fileExclusionCoverageList(const QStringList& exclusions, const QString& target, const paths::VolumeIdentities& volumes);
[[nodiscard]] ExclusionCoverage rawFileExclusionCoverageList(const QStringList& exclusions, const QString& relativeTarget);
[[nodiscard]] ExclusionCoverage registryExclusionCoverageList(const QStringList& exclusions, const QString& target,
                                                              const std::function<std::uint32_t()>& currentControlSet);
[[nodiscard]] QString fileCommitSkipExclusionList(const QStringList& exclusions, const QString& target, const paths::VolumeIdentities& volumes);
[[nodiscard]] QString rawFileCommitSkipExclusionList(const QStringList& exclusions, const QString& relativeTarget);
[[nodiscard]] QString registryCommitSkipExclusionList(const QStringList& exclusions, const QString& target);
[[nodiscard]] QString knownRegistryDirectWriteExclusionList(const QStringList& exclusions, const QString& target);
template <class Entries>
[[nodiscard]] QStringList toExclusionList(const Entries& exclusions) {
  if constexpr (std::is_same_v<std::decay_t<Entries>, QStringList>) {
    return exclusions;
  } else {
    QStringList list;
    list.reserve(static_cast<qsizetype>(exclusions.size()));
    for (const auto& entry : exclusions) list.append(exclusionEntryText(entry));
    return list;
  }
}
}  // namespace detail

template <class Entries>
[[nodiscard]] ExclusionCoverage fileExclusionCoverage(const Entries& exclusions, const QString& target, const paths::VolumeIdentities& volumes = {}) {
  if constexpr (std::is_same_v<std::decay_t<Entries>, QStringList>)
    return detail::fileExclusionCoverageList(exclusions, target, volumes);
  else
    return detail::fileExclusionCoverageList(detail::toExclusionList(exclusions), target, volumes);
}
// Match raw per-volume provider exclusion patterns directly against a
// volume-relative target. Apparent drive or GUID prefixes inside stored
// patterns are literal and are never stripped.
template <class Entries>
[[nodiscard]] ExclusionCoverage rawFileExclusionCoverage(const Entries& exclusions, const QString& relativeTarget) {
  if constexpr (std::is_same_v<std::decay_t<Entries>, QStringList>)
    return detail::rawFileExclusionCoverageList(exclusions, relativeTarget);
  else
    return detail::rawFileExclusionCoverageList(detail::toExclusionList(exclusions), relativeTarget);
}
// Resolve the current control set at most once, and only if driver coverage
// remains unresolved. Missing required observations throw.
template <class Entries>
[[nodiscard]] ExclusionCoverage registryExclusionCoverage(const Entries& exclusions, const QString& target,
                                                          const std::function<std::uint32_t()>& currentControlSet = {}) {
  if constexpr (std::is_same_v<std::decay_t<Entries>, QStringList>)
    return detail::registryExclusionCoverageList(exclusions, target, currentControlSet);
  else
    return detail::registryExclusionCoverageList(detail::toExclusionList(exclusions), target, currentControlSet);
}
// Return the original management-skip pattern, independent of driver state
// and CurrentControlSet. A match does not prove the target is persistent.
template <class Entries>
[[nodiscard]] QString fileCommitSkipExclusion(const Entries& exclusions, const QString& target, const paths::VolumeIdentities& volumes = {}) {
  if constexpr (std::is_same_v<std::decay_t<Entries>, QStringList>)
    return detail::fileCommitSkipExclusionList(exclusions, target, volumes);
  else
    return detail::fileCommitSkipExclusionList(detail::toExclusionList(exclusions), target, volumes);
}
// Return the original raw per-volume management-skip pattern directly against
// a volume-relative target, without stripping literal prefixes from patterns.
template <class Entries>
[[nodiscard]] QString rawFileCommitSkipExclusion(const Entries& exclusions, const QString& relativeTarget) {
  if constexpr (std::is_same_v<std::decay_t<Entries>, QStringList>)
    return detail::rawFileCommitSkipExclusionList(exclusions, relativeTarget);
  else
    return detail::rawFileCommitSkipExclusionList(detail::toExclusionList(exclusions), relativeTarget);
}
template <class Entries>
[[nodiscard]] QString registryCommitSkipExclusion(const Entries& exclusions, const QString& target) {
  if constexpr (std::is_same_v<std::decay_t<Entries>, QStringList>)
    return detail::registryCommitSkipExclusionList(exclusions, target);
  else
    return detail::registryCommitSkipExclusionList(detail::toExclusionList(exclusions), target);
}
// Return an exclusion confirmed to bypass driver writes without requiring
// CurrentControlSet (never throws; trailing-backslash patterns do not match).
template <class Entries>
[[nodiscard]] QString knownRegistryDirectWriteExclusion(const Entries& exclusions, const QString& target) {
  if constexpr (std::is_same_v<std::decay_t<Entries>, QStringList>)
    return detail::knownRegistryDirectWriteExclusionList(exclusions, target);
  else
    return detail::knownRegistryDirectWriteExclusionList(detail::toExclusionList(exclusions), target);
}
// Whether a pattern can prevent committing the selected directory or one of its
// descendants. File targets use fileExclusionCoverage instead.
[[nodiscard]] bool fileExclusionIntersectsDirectory(const QString& pattern, const QString& directory, const paths::VolumeIdentities& volumes = {});
}  // namespace uwf::app
