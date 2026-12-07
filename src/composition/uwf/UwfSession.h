// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "application/uwf/UwfRequestPrecheck.h"

namespace uwf::composition {
std::shared_ptr<compat::Uwf> makeUwfSession(std::shared_ptr<compat::UwfTransport> transport, app::UwfStateRefresh refresh);
}  // namespace uwf::composition
