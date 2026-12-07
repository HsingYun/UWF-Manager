// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/design/painting/RasterInkBounds.h"

#include <QImage>
#include <algorithm>

namespace uwf::ui {

QRect rasterInkBounds(const QImage& image) {
  if (image.isNull()) return {};
  // Ignore faint antialiasing fringes (0.12 * 255 = 30.6 -> alpha < 31 is bit-exact).
  constexpr int kMinimumAlpha = 31;
  const QImage converted = (image.format() == QImage::Format_ARGB32_Premultiplied || image.format() == QImage::Format_ARGB32)
                               ? QImage{}
                               : image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
  const QImage& pixels = converted.isNull() ? image : converted;
  const int width = pixels.width();
  const int height = pixels.height();
  int left = width, right = -1, first = height, last = -1;
  for (int y = 0; y < height; ++y) {
    const auto* row = reinterpret_cast<const QRgb*>(pixels.constScanLine(y));
    for (int x = 0; x < width; ++x) {
      if (qAlpha(row[x]) < kMinimumAlpha) continue;
      left = std::min(left, x);
      right = std::max(right, x);
      first = std::min(first, y);
      last = y;
    }
  }
  return right < left ? QRect{} : QRect(left, first, right - left + 1, last - first + 1);
}

}  // namespace uwf::ui
