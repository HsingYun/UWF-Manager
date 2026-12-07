// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QJsonObject>
#include <QWidget>
#include <memory>
#include <vector>

#include "application/overlay/contracts/OverlayUsage.h"
#include "composition/desktop/DesktopComposition.h"

namespace uwf::simulation {
class FakeUwfBackend;
}

namespace uwf::preview::host {
bool defaultInteractive();
composition::DesktopPlatformPorts desktopPorts(std::vector<core::VolumeInfo> volumes, std::shared_ptr<const simulation::FakeUwfBackend> system, QString pickerScenario = {});
void activateForCapture(QWidget* root, QWidget* background, bool topmost);
void setCaptionStyle(QWidget* root, const QString& style);
bool isForeground(QWidget* root);
bool isMaximizeButton(QWidget* button);
QJsonObject materialProperties(QWidget* root);
void flushCompositor();
std::unique_ptr<QWidget> overlayComponent(const QString& component, const app::OverlayUsageEnabled& usage, bool taskbarHubSupported);
bool taskbarPresented();
}  // namespace uwf::preview::host
