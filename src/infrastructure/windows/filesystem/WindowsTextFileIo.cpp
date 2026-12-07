// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/filesystem/WindowsTextFileIo.h"

#include <windows.h>

#include <filesystem>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

#include "infrastructure/windows/errors/WindowsSystemError.h"
#include "infrastructure/windows/filesystem/WindowsFileSystem.h"

namespace uwf::windows {
namespace {
QString errorText(const std::uint32_t code) { return QString::fromStdString(windowsErrorMessage(code)); }
}  // namespace

app::TextFileWriteResult writeUtf8TextFile(const QString& path, const QString& text) {
  using Failure = app::TextFileWriteResult::Failure;
  const auto encoded = text.toUtf8();
  try {
    const auto result =
        winfs::writeFile(std::filesystem::path(path.toStdWString()), std::as_bytes(std::span(encoded.constData(), static_cast<std::size_t>(encoded.size()))),
                         winfs::FilePublication::Replace);
    if (result.failure != winfs::FileIoFailure::None)
      return {result.failure == winfs::FileIoFailure::Open ? Failure::Open : Failure::Write, errorText(static_cast<std::uint32_t>(result.error.value()))};
  } catch (const std::system_error& error) {
    return {Failure::Open, QString::fromUtf8(error.what())};
  } catch (const std::invalid_argument& error) {
    return {Failure::Open, QString::fromUtf8(error.what())};
  }
  return {};
}

app::TextFileReadResult readBoundedTextFile(const QString& path, const qint64 maximumBytes) {
  if (maximumBytes < 0 || maximumBytes == std::numeric_limits<qint64>::max()) throw std::invalid_argument("invalid text read limit");
  using Failure = app::TextFileReadResult::Failure;
  std::optional<std::string> content;
  try {
    const auto result = winfs::readRegularFileBounded(std::filesystem::path(path.toStdWString()), static_cast<std::uint64_t>(maximumBytes), content,
                                                      winfs::SymbolicLinkPolicy::Follow);
    if (result.failure != winfs::FileIoFailure::None) {
      if (result.error.value() == static_cast<int>(ERROR_FILE_TOO_LARGE)) return {Failure::TooLarge, {}, {}};
      const auto failure = result.failure == winfs::FileIoFailure::Open ? Failure::Open : Failure::Read;
      return {failure, errorText(static_cast<std::uint32_t>(result.error.value())), {}};
    }
    if (!content) return {Failure::Open, errorText(ERROR_FILE_NOT_FOUND), {}};
  } catch (const std::system_error& error) {
    return {Failure::Open, QString::fromUtf8(error.what()), {}};
  } catch (const std::invalid_argument& error) {
    return {Failure::Open, QString::fromUtf8(error.what()), {}};
  }
  return {Failure::None, {}, QByteArray(content->data(), static_cast<qsizetype>(content->size()))};
}

app::TextFileCreationResult createUtf8TextFile(const QString& path, const QString& text) {
  using Outcome = app::TextFileCreationResult::Outcome;
  const std::filesystem::path target(path.toStdWString());
  if (!target.is_absolute() || path.contains(QChar::Null)) return {Outcome::Failed, QStringLiteral("Target path must be absolute and valid.")};
  const auto encoded = text.toUtf8();
  try {
    const auto result =
        winfs::writeFile(target, std::as_bytes(std::span(encoded.constData(), static_cast<std::size_t>(encoded.size()))), winfs::FilePublication::CreateNew);
    if (result.failure == winfs::FileIoFailure::AlreadyExists) return {Outcome::AlreadyExists, {}};
    if (result.failure != winfs::FileIoFailure::None) return {Outcome::Failed, errorText(static_cast<std::uint32_t>(result.error.value()))};
  } catch (const std::system_error& error) {
    return {Outcome::Failed, QString::fromUtf8(error.what())};
  } catch (const std::invalid_argument& error) {
    return {Outcome::Failed, QString::fromUtf8(error.what())};
  }
  app::TextFileCreationResult created{};
  if (const auto resolved = winfs::finalVolumePath(target)) created.finalVolumePath = QString::fromStdWString(*resolved);
  return created;
}

}  // namespace uwf::windows
