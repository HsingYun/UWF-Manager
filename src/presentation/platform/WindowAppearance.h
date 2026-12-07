// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QSize>
#include <QtTypes>
#include <functional>

class QPoint;
class QWidget;

namespace uwf::ui {

namespace design {
enum class Color;
}

enum class WindowSystemCommand { Restore, Move, Size, Minimize, Maximize, Close };

struct WindowMenuState {
  bool canRestore = false;
  bool canMove = false;
  bool canSize = false;
  bool canMinimize = false;
  bool canMaximize = false;
  bool canClose = true;
};

using WindowMenuPresenter =
    std::function<void(QWidget* window, const QPoint& position, const WindowMenuState& state, std::function<void(WindowSystemCommand)> invoke)>;

struct WindowResizeConstraint {
  std::function<bool()> active;
  std::function<QSize(QSize requestedClientSize, bool anchorBottom)> constrain;
  std::function<void()> endResize;
};

using WindowResizeConstraintProvider = std::function<WindowResizeConstraint(QWidget* window)>;
using WindowCloseAvailability = std::function<bool()>;

void setWindowMenuPresenter(WindowMenuPresenter presenter);
void setWindowResizeConstraintProvider(WindowResizeConstraintProvider provider);
void setWindowCloseAvailability(QWidget* window, WindowCloseAvailability canClose);

void installWindowShadow(QWidget* window);
void applyWindowAppearance(QWidget* window, design::Color caption);
void applyWindowAppearance(QWidget* window);
// Prepare before HWND creation. Application windows/dialogs opt in;
// menus, tooltips and the HUB retain their own surfaces.
void prepareWindowBackdrop(QWidget* window);
void refreshWindowBackdrop(QWidget* window);
void startWindowDrag(QWidget* window);
bool handleWindowResize(QWidget* window, void* message, qintptr* result);
void showWindowMenu(QWidget* window, const QPoint& position);
bool handleWindowMenu(QWidget* window, void* message, qintptr* result);

}  // namespace uwf::ui
