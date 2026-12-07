// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QList>
#include <QString>
#include <functional>
#include <optional>
#include <stop_token>

#include "application/configuration/commands/UwfmgrCommand.h"

namespace uwf::app {

struct ImportResult {
  enum class Status { Success, Duplicate, Failed, Unsupported };
  Status status = Status::Failed;
  int lineNo = 0;
  QString lineText;
  QString detail;
};

struct ImportTotals {
  int success = 0;
  int duplicate = 0;
  int failed = 0;
  int unsupported = 0;
  int batches = 0;
  [[nodiscard]] int total() const { return success + duplicate + failed + unsupported; }
  ImportTotals& operator+=(const ImportTotals& other);
};
struct ImportReport {
  explicit ImportReport(QList<ImportResult> rows);
  QList<ImportResult> rows;
  ImportTotals totals;
};

// The worker resolves external path targets. Only the editing session's owner
// thread evaluates and installs the batch; a changed baseline invalidates it.
using PreparedImport = std::function<std::optional<ImportReport>()>;
using ImportOperation = std::function<PreparedImport(const QList<UwfmgrCommand>&, std::stop_token)>;

// Localize the parse error while preserving the original offending argument.
QString parseErrorMessage(app::ParseError e, const QString& errorContext);

}  // namespace uwf::app
