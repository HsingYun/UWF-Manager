// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <functional>

#include "application/files/contracts/TextFileIo.h"

namespace uwf::presentation {
class AsyncTask;
// Empty means success. File selection/cancellation and feedback belong to the view.
// Arguments remain owned while host I/O may destroy the originating view.
void startTextFileExport(AsyncTask& task, QString path, app::TextFileWriter writer, std::function<QString()> content, std::function<void(QString)> finished);
}  // namespace uwf::presentation
