// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QList>
#include <QString>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <map>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "application/commit/contracts/CommitPlan.h"
#include "application/operations/contracts/OperationError.h"
#include "application/staging/contracts/AutomaticCommitDisposition.h"

namespace uwf::core {
struct UwfSnapshot;
}

namespace uwf::app {
struct OverlayPolicySnapshot;

inline constexpr std::string_view kFileStagingRegistryRoot = R"(HKEY_LOCAL_MACHINE\SOFTWARE\HsingYun\UWF Manager)";
inline constexpr std::string_view kFileStagingRegistryKey = R"(HKEY_LOCAL_MACHINE\SOFTWARE\HsingYun\UWF Manager\FileStaging)";
inline constexpr std::string_view kFileStagingEntriesValue = "Entries";
inline constexpr const char* kStagingListChangedError = "The saved file staging list changed after this plan was opened. Refresh and review the changes.";
inline constexpr const char* kStagingListMismatchError = "The saved file staging list does not match the accepted plan.";
inline constexpr const char* kStagingExclusionConflictError =
    "UWF exclusion settings prevent a reliable commit of the file staging list. Remove the conflicting exclusion and restart before applying this change.";

[[nodiscard]] bool isFileStagingRegistryRoot(const QString& key);
// Ownership recognition strips trailing separators so malformed variants still
// match this application-owned metadata key without treating them as valid
// driver exclusion coverage for descendants.
[[nodiscard]] bool isOwnedFileStagingRegistryRoot(const QString& key);
// Whether current UWF registry exclusions prevent a reliable durable commit of
// the file staging list when registry writes require explicit UWF commit.
[[nodiscard]] bool hasStagingRegistryExclusionConflict(const core::UwfSnapshot& snapshot, const OverlayPolicySnapshot& policy);
// Staging paths must preserve their exact Unicode identity through UTF-8
// persistence and management commands; malformed UTF-16 is never repaired.
// This is syntax admission, independent of mounts, existence and binding.
[[nodiscard]] bool isAbsoluteLocalFileStagingPath(const QString& path);

enum class FileStagingKind {
  File,
  Directory,
};

struct FileStagingEntry {
  FileStagingKind kind;
  QString path;
  // An observation for this editing/review session, never registry data. Keep
  // the user's path for display and re-resolve it before filesystem writes.
  std::optional<FileCommitTarget> fileTarget{};

  bool operator==(const FileStagingEntry& other) const { return kind == other.kind && path == other.path; }
};
using FileStagingVolumeIdentities = VolumeIdentities;

// Prepared host observations. Publishing a receipt must not resolve paths again.
struct FileStagingProjection {
  QList<FileStagingEntry> entries;
  FileStagingVolumeIdentities volumes;
  std::map<QString, QString, ObjectNameLess> drives;
  QList<FileStagingEntry> covered{};
};

struct FileStagingChanges {
  QList<FileStagingEntry> before;
  QList<FileStagingEntry> after;
  bool persistencePending = false;
  // A draft projects legacy storage into a logical set without scheduling a
  // repair write. Preserve its actual read alongside the reviewed logical
  // baseline so normalization cannot conceal a concurrent storage mutation.
  std::optional<QList<FileStagingEntry>> storedBefore{};
  // Mounted roots observed with the selected objects. Session registrations
  // take precedence; this also addresses a newly registered Next volume.
  FileStagingVolumeIdentities volumeIdentities{};
  [[nodiscard]] QList<FileStagingEntry> added() const;
  [[nodiscard]] QList<FileStagingEntry> removed() const;
  [[nodiscard]] std::size_t count() const;
};

struct FileStagingWriteResult {
  std::optional<QList<FileStagingEntry>> observed;
  std::exception_ptr failure;
  bool attempted = false;
  std::optional<FileStagingProjection> projection{};
  std::uint64_t revision = 0;
};
using FileStagingWriteOperation = std::function<FileStagingWriteResult()>;

enum class FileStagingCommitFailureKind {
  InvalidPath,
  ReparsePoint,
  PathInspectionFailed,
  FileTypeChanged,
  DirectoryTypeChanged,
  DirectoryEnumerationFailed,
  VolumeResolutionFailed,
  VolumeRoot,
  ProviderFailure,
  UnknownFailure,
};

struct FileStagingCommitFailure {
  QString path;
  FileStagingCommitFailureKind kind;
  QString detail;
  std::optional<OperationFailure> operation{};
};

// Equality describes the reviewed execution scope, not merely a file count.
// Identities retain volume binding and distinguish equally sized proposals.
struct AutomaticCommitProposal {
  std::vector<std::pair<CommitNodeIdentity, AutomaticCommitDisposition>> scopes{};
  std::vector<CommitNodeIdentity> files{};
  bool operator==(const AutomaticCommitProposal&) const = default;
};

struct FileStagingCommitResult {
  std::size_t discoveredFiles = 0;
  std::size_t committedFiles = 0;
  std::size_t skippedFiles = 0;
  std::size_t skippedEntries = 0;
  QList<FileStagingCommitFailure> failures;
  WriteEffect effect = WriteEffect::None;
  std::size_t pausedEntries = 0;
  std::size_t pausedFiles = 0;
  AutomaticCommitSummary automaticCommit{};

  [[nodiscard]] bool succeeded() const { return failures.isEmpty(); }
  [[nodiscard]] WriteEffect writeEffect() const {
    auto combined = effect;
    for (const auto& failure : failures)
      if (failure.operation) combined = combineWriteEffects(combined, failure.operation->effect);
    return combined;
  }
};

}  // namespace uwf::app
