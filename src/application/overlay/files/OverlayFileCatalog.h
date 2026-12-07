// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include "application/overlay/contracts/OverlayFilesTypes.h"

namespace uwf::app {

struct OverlayFileCatalog {
  QVector<OverlayFileEntry> entries;
  qulonglong totalBytes = 0;
};

// Merge NTFS streams per object, retain the first raw name, and sort by absolute path.
[[nodiscard]] OverlayFileCatalog buildOverlayFileCatalog(const QString& driveLetter, QVector<OverlayFileEntry> entries);

}  // namespace uwf::app
