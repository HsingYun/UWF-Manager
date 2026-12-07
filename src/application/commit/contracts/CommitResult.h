// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QString>
#include <optional>
#include <string>
#include <system_error>
#include <utility>

#include "application/operations/contracts/OperationError.h"

namespace uwf::app {

enum class CommitOperation { Persist, DeleteAndPersist };
enum class CommitTargetKind { File, Folder, RegistryKey, RegistryValue };

enum class CommitMessageKind {
  None,
  InvalidArgument,
  UnknownError,
  TargetNotFound,
  FileTypeChanged,
  DirectoryTypeChanged,
  DirectoryCaseCollision,
  RegistryTargetNotPreserved,
  RegistryAlreadyPersistentDeletion,
  RegistryFilterMissing,
  RegistryExcluded,
  VolumeRootDeletion,
  FileAlreadyPersistentDeletion,
  VolumeRecordMissing,
  FileExcluded,
  FolderNotEmpty,
  RegistryKeyHasSubkeys,
  RegistryKeyHasNewValues
};

struct CommitMessage {
  CommitMessageKind kind = CommitMessageKind::None;
  QString first{};
  QString second{};
  bool operator==(const CommitMessage&) const = default;
};

enum class CommitVerificationFailure { None, UnknownOperationError, AcceptedUnverified, ResultUnverified, StillExistsAfterDeletion };

class CommitFailureError final : public OperationError {
 public:
  CommitFailureError(const std::errc code, CommitMessage message, std::string neutralDetail)
      : OperationError(std::make_error_code(code), std::move(neutralDetail)), m_message(std::move(message)) {}
  [[nodiscard]] const CommitMessage& message() const { return m_message; }

 private:
  CommitMessage m_message;
};

struct CommitTargetResult {
  std::optional<bool> existedBefore;
  std::optional<bool> existsAfter;
  OperationDiagnostic diagnostic{};
  QString failureDetail = {};
  QString authoritativeFailure = {};
  bool succeeded = false;
  OperationFailureKind failureKind = OperationFailureKind::Other;
  WriteEffect failureEffect = WriteEffect::None;
  CommitMessage message{};
  CommitVerificationFailure verificationFailure = CommitVerificationFailure::None;
  QString verificationError = {};
  bool verificationErrorUnknown = false;
};

}  // namespace uwf::app
