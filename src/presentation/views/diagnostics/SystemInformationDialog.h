// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <variant>

#include "presentation/dialogs/InformationDialog.h"
#include "presentation/viewmodels/diagnostics/DiagnosticReportViewModel.h"

namespace uwf::presentation {
class SystemInformationViewModel;
}

namespace uwf::ui {
class DialogLayout;

// Report keys remain in English; window controls use the interface language.
class SystemInformationDialog final : public InformationDialog {
  Q_OBJECT
 public:
  struct LiveRequest {
    presentation::SystemInformationViewModel& system;
    app::DiagnosticReportContext context;
  };
  using Source = std::variant<presentation::DiagnosticReportViewModel, LiveRequest>;
  explicit SystemInformationDialog(Source source, QWidget* parent = nullptr);

 private:
  void display(const presentation::DiagnosticReportViewModel& model);
  DialogLayout* m_frame;
};

}  // namespace uwf::ui
