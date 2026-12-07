// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/platform/WindowAppearance.h"

#include <QWidget>
#include <QWindow>

#include "presentation/platform/WindowAppearanceCommon.h"

namespace uwf::ui {

void applyWindowAppearance(QWidget*, design::Color) {}
void applyWindowAppearance(QWidget*) {}
void prepareWindowBackdrop(QWidget*) {}
void refreshWindowBackdrop(QWidget*) {}

void startWindowDrag(QWidget* window) {
  if (window && window->windowHandle()) window->windowHandle()->startSystemMove();
}

bool handleWindowResize(QWidget*, void*, qintptr*) { return false; }
bool handleWindowMenu(QWidget*, void*, qintptr*) { return false; }

void showWindowMenu(QWidget* window, const QPoint& position) { detail::presentWindowMenu(window, position); }

}  // namespace uwf::ui
