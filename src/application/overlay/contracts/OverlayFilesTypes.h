// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QString>
#include <QVector>
#include <functional>
#include <stop_token>
#include <string>
#include <utility>

#include "application/operations/contracts/OperationError.h"

namespace uwf::app {

// The read may still be executing in the provider. This is independent of
// mutation effects: enumeration remains read-only.
class OverlayFilesQueryUncertain final : public OperationError {
 public:
  explicit OverlayFilesQueryUncertain(std::string detail)
      : OperationError(std::make_error_code(std::errc::state_not_recoverable), detail), m_detail(std::move(detail)) {}
  const char* what() const noexcept override { return m_detail.empty() ? OperationError::what() : m_detail.c_str(); }

 private:
  std::string m_detail;
};

// Keep raw stream names for diagnostics; actions use stream-free absolute paths.
// Merged sizes saturate, and directory/metadata flags are combined.
struct OverlayFileEntry {
  QString rawName;
  QString absolutePath;
  bool isDirectory = false;
  bool isSystemMetadata = false;
  qulonglong fileSize = 0;
};

enum class OverlayFileKind { File, Directory, SystemMetadata };

[[nodiscard]] inline OverlayFileKind overlayFileKind(const OverlayFileEntry& entry) {
  return entry.isSystemMetadata ? OverlayFileKind::SystemMetadata : entry.isDirectory ? OverlayFileKind::Directory : OverlayFileKind::File;
}

// Stable diagnostic codes share the same classification as display and actions.
[[nodiscard]] inline const char* overlayFileKindCode(const OverlayFileKind kind) {
  switch (kind) {
    case OverlayFileKind::File:
      return "file";
    case OverlayFileKind::Directory:
      return "dir";
    case OverlayFileKind::SystemMetadata:
      return "metadata";
  }
  return "unknown";
}

// Receives a bound, canonical volume GUID, never a display drive letter.
using OverlayFileLoader = std::function<QVector<OverlayFileEntry>(const QString& volumeGuid, std::stop_token stopToken)>;

}  // namespace uwf::app
