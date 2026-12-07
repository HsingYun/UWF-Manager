// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QByteArray>
#include <QString>
#include <functional>
#include <optional>

namespace uwf::app {
struct TextFileCreationResult {
  enum class Outcome { Created, AlreadyExists, Failed };
  Outcome outcome = Outcome::Created;
  QString error;
  // Backing volume GUID path (\\?\Volume{guid}\...) of the newly created file,
  // resolving ancestor mount points and junctions when available.
  std::optional<QString> finalVolumePath{};
};
// Publishes complete UTF-8 text only when no file-system entry already occupies the absolute target path.
using TextFileCreator = std::function<TextFileCreationResult(const QString& path, const QString& text)>;

struct TextFileReadResult {
  enum class Failure { None, Open, Read, TooLarge };
  Failure failure = Failure::None;
  QString error;
  QByteArray bytes;
};
using TextFileReader = std::function<TextFileReadResult(const QString& path, qint64 maximumBytes)>;

struct TextFileWriteResult {
  enum class Failure { None, Open, Write };
  Failure failure = Failure::None;
  QString error;
};
using TextFileWriter = std::function<TextFileWriteResult(const QString& path, const QString& text)>;
}  // namespace uwf::app
