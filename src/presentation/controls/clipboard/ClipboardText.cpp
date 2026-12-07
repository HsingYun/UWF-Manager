// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/clipboard/ClipboardText.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QThread>

#include "foundation/logging/Log.h"

namespace uwf::ui {

ClipboardWriteResult writeClipboardText(const QString& text) {
  auto* application = qobject_cast<QGuiApplication*>(QCoreApplication::instance());
  if (!application || QThread::currentThread() != application->thread()) {
    UWF_LOG_W("clipboard") << "event=write result=failed reason=gui-thread-required";
    return ClipboardWriteResult::Failed;
  }
  const auto characters = text.size();
  QGuiApplication::clipboard()->setText(text);
  UWF_LOG_I("clipboard") << "event=write result=submitted characters=" << characters;
  return ClipboardWriteResult::Submitted;
}

}  // namespace uwf::ui
