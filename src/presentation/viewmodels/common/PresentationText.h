// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QCoreApplication>
#include <exception>

namespace uwf::presentation {
class PresentationText {
  Q_DECLARE_TR_FUNCTIONS(uwf)

 public:
  [[nodiscard]] static QString exceptionMessage(const std::exception_ptr& failure) {
    try {
      std::rethrow_exception(failure);
    } catch (const std::exception& error) {
      return QString::fromUtf8(error.what());
    } catch (...) {
      return tr("The operation failed with an unknown error.");
    }
  }
};
}  // namespace uwf::presentation
