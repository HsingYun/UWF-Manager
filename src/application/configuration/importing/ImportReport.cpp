// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/configuration/importing/ImportReport.h"

#include <cstdint>
#include <limits>
#include <utility>

#include "application/localization/ApplicationText.h"

namespace uwf::app {

ImportTotals& ImportTotals::operator+=(const ImportTotals& other) {
  success += other.success;
  duplicate += other.duplicate;
  failed += other.failed;
  unsupported += other.unsupported;
  batches += other.batches;
  return *this;
}
ImportReport::ImportReport(QList<ImportResult> entries) : rows(std::move(entries)) {
  totals.batches = 1;
  for (const auto& row : std::as_const(rows)) {
    switch (row.status) {
      case ImportResult::Status::Success:
        ++totals.success;
        break;
      case ImportResult::Status::Duplicate:
        ++totals.duplicate;
        break;
      case ImportResult::Status::Failed:
        ++totals.failed;
        break;
      case ImportResult::Status::Unsupported:
        ++totals.unsupported;
        break;
    }
  }
}
QString parseErrorMessage(app::ParseError e, const QString& errorContext) {
  switch (e) {
    case app::ParseError::None:
    case app::ParseError::Comment:
      return {};
    case app::ParseError::Incomplete:
      return ApplicationText::tr("Incomplete uwfmgr command");
    case app::ParseError::MissingSizeArg:
      return ApplicationText::tr("Missing size argument (MB)");
    case app::ParseError::InvalidSize:
      return ApplicationText::tr("Enter a whole number from 0 to %1 MB. Maximum overlay size must be at least 1 MB.")
          .arg(std::numeric_limits<std::uint32_t>::max());
    case app::ParseError::MissingTypeArg:
      return ApplicationText::tr("Missing overlay type argument (RAM or Disk)");
    case app::ParseError::UnknownType:
      return ApplicationText::tr("Unknown overlay type %1 (expected RAM or Disk)").arg(errorContext);
    case app::ParseError::MissingVolumeArg:
      return ApplicationText::tr("Missing volume argument (e.g. C:)");
    case app::ParseError::InvalidVolume:
      return ApplicationText::tr("Use a drive letter (%1), a volume GUID path (%2), or a device path (%3).")
          .arg(QStringLiteral("C:"), QStringLiteral(R"(\\?\Volume{GUID})"), QStringLiteral(R"(\\?\GLOBALROOT\Device\HarddiskVolumeN)"));
    case app::ParseError::MissingPathArg:
      return ApplicationText::tr("Missing path argument");
    case app::ParseError::MissingRegistryKeyArg:
      return ApplicationText::tr("Missing registry key argument");
    case app::ParseError::MalformedQuoting:
      return ApplicationText::tr("Unclosed double quote in command");
    case app::ParseError::UnexpectedArgument:
      return ApplicationText::tr("Unexpected extra argument: %1").arg(errorContext);
    case app::ParseError::Unsupported:
      return ApplicationText::tr("This uwfmgr command cannot be imported.");
  }
  return {};
}

}  // namespace uwf::app
