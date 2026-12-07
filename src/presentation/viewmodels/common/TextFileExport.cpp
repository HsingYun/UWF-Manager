// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/viewmodels/common/TextFileExport.h"

#include <exception>
#include <utility>

#include "presentation/viewmodels/common/AsyncTask.h"
#include "presentation/viewmodels/common/PresentationText.h"

namespace uwf::presentation {
namespace {
struct WriteOutcome {
  bool missingWriter = false;
  app::TextFileWriteResult result;
};

QString formatExportOutcome(const WriteOutcome& outcome) {
  if (outcome.missingWriter) return PresentationText::tr("Export failed");
  using Failure = app::TextFileWriteResult::Failure;
  switch (outcome.result.failure) {
    case Failure::None:
      return {};
    case Failure::Open:
      return PresentationText::tr("Could not open file for writing: %1").arg(outcome.result.error);
    case Failure::Write:
      return PresentationText::tr("Could not write file: %1").arg(outcome.result.error);
  }
  return PresentationText::tr("Export failed");
}

WriteOutcome runTextFileWrite(const QString& path, const QString& text, const app::TextFileWriter& writer) {
  try {
    return {false, writer(path, text)};
  } catch (const std::exception& error) {
    return {false, {app::TextFileWriteResult::Failure::Write, QString::fromUtf8(error.what())}};
  }
}
}  // namespace

void startTextFileExport(AsyncTask& task, QString path, app::TextFileWriter writer, std::function<QString()> content, std::function<void(QString)> finished) {
  task.start(
      [path = std::move(path), writer = std::move(writer), content = std::move(content)](std::stop_token) {
        if (!writer) return WriteOutcome{true, {}};
        return runTextFileWrite(path, content(), writer);
      },
      [finished = std::move(finished)](AsyncResult<WriteOutcome> result) {
        if (const auto* failure = std::get_if<std::exception_ptr>(&result))
          finished(PresentationText::exceptionMessage(*failure));
        else
          finished(formatExportOutcome(std::get<WriteOutcome>(std::move(result))));
      });
}
}  // namespace uwf::presentation
