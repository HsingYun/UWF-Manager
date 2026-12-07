// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

// Confirmation dialogs focus Cancel by default.

#include <QString>

#include "presentation/dialogs/DialogAppearance.h"
#include "presentation/dialogs/FileDialogProvider.h"

class QWidget;

namespace uwf::ui::dialogs {

// Messages are literal unless the caller explicitly requests rich text.
void warning(QWidget* parent, const QString& title, const QString& text, Qt::TextFormat format = Qt::PlainText);
void information(QWidget* parent, const QString& title, const QString& text, Qt::TextFormat format = Qt::PlainText);

// Cancellation and window closure return false.
bool confirm(QWidget* parent, const QString& title, const QString& text, Qt::TextFormat format = Qt::PlainText);
struct Confirmation {
  QString title;
  QString text;
  QString acceptText;
  DialogAction action = DialogAction::Destructive;
  Qt::TextFormat format = Qt::PlainText;
};
bool confirm(QWidget* parent, const Confirmation& request);

}  // namespace uwf::ui::dialogs
