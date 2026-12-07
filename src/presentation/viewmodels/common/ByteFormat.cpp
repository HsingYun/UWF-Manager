// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/viewmodels/common/ByteFormat.h"

#include <format>

namespace uwf::presentation {
namespace {
struct BinaryUnit {
  quint64 bytes;
  const char* suffix;
  int precision;
};
constexpr BinaryUnit byte{1, " B", 0};
constexpr BinaryUnit kb{1024, " KB", 1};
constexpr BinaryUnit mb{1024 * kb.bytes, " MB", 1};
constexpr BinaryUnit gb{1024 * mb.bytes, " GB", 2};
constexpr BinaryUnit tb{1024 * gb.bytes, " TB", 2};
constexpr BinaryUnit pb{1024 * tb.bytes, " PB", 2};

BinaryUnit displayUnit(quint64 bytes, ByteDisplay display) {
  if (display != ByteDisplay::OverlayColumn) {
    if (bytes >= tb.bytes) return tb;
    if (bytes >= gb.bytes) return gb;
  }
  if (bytes >= mb.bytes) return mb;
  if (display == ByteDisplay::OverlayColumn) return {kb.bytes, kb.suffix, 0};
  return bytes >= kb.bytes ? kb : byte;
}
}  // namespace

QString formatBytes(quint64 bytes, ByteDisplay display, const QLocale& locale) {
  const auto unit = displayUnit(bytes, display);
  const double value = static_cast<double>(bytes) / static_cast<double>(unit.bytes);
  // The capacity label abbreviates GB/TB values that round to a whole unit.
  const bool wholeCapacity = display == ByteDisplay::VolumeCapacity && unit.precision == 2 && qRound64(value * 100) % 100 == 0;
  return locale.toString(value, 'f', wholeCapacity ? 0 : unit.precision) + QLatin1StringView(unit.suffix);
}

QString formatMb(quint32 megabytes, const QLocale& locale) {
  const quint64 bytes = static_cast<quint64>(megabytes) * mb.bytes;
  if (bytes < gb.bytes) return locale.toString(megabytes) + QLatin1StringView(mb.suffix);
  for (const auto unit : {pb, tb, gb}) {
    if (bytes % unit.bytes == 0) return locale.toString(bytes / unit.bytes) + QLatin1StringView(unit.suffix);
  }
  const auto unit = bytes >= pb.bytes ? pb : displayUnit(bytes, ByteDisplay::Detailed);
  return locale.toString(static_cast<double>(bytes) / static_cast<double>(unit.bytes), 'f', unit.precision) + QLatin1StringView(unit.suffix);
}

QString formatExportBytes(quint64 bytes) {
  const auto unit = displayUnit(bytes, ByteDisplay::Detailed);
  const double value = static_cast<double>(bytes) / static_cast<double>(unit.bytes);
  return QString::fromStdString(std::format("{:.{}f}{}", value, unit.precision, unit.suffix));
}
}  // namespace uwf::presentation
