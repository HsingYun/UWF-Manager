// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QLocale>
#include <QString>

namespace uwf::presentation {
enum class ByteDisplay { Detailed, VolumeCapacity, OverlayColumn };
[[nodiscard]] QString formatBytes(quint64 bytes, ByteDisplay display = ByteDisplay::Detailed, const QLocale& locale = {});
[[nodiscard]] QString formatMb(quint32 mb, const QLocale& locale = {});
// The TSV human-size column has fixed ASCII units, decimal point and rounding.
[[nodiscard]] QString formatExportBytes(quint64 bytes);
}  // namespace uwf::presentation
