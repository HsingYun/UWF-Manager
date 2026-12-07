// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "application/configuration/importing/ImportReport.h"

namespace uwf::test {
// Stand-in for a prepared draft. Test assertions and QObject observations in
// the publisher run on the owning thread, just as a real draft installation does.
auto importReports(auto publish) {
  return [publish] {
    return [publish](const QList<app::UwfmgrCommand>& commands, std::stop_token) -> app::PreparedImport {
      return [publish, commands] { return app::ImportReport(publish(commands)); };
    };
  };
}
}  // namespace uwf::test
