// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)

#pragma once

class QApplication;
class QCoreApplication;

namespace uwf::app {
struct StartupOptions;
}

namespace uwf::composition {

void prepareDesktopApplication();
void configureCoreApplication(QCoreApplication& application);
void configureDesktopApplication(QApplication& application);

int runDesktopApplication(int argc, char* argv[], const app::StartupOptions& options);

}  // namespace uwf::composition
