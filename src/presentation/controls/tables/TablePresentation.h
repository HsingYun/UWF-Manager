// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QAbstractItemView>
#include <QSize>

class QTableView;

namespace uwf::ui {

struct ReportTableOptions {
  QAbstractItemView::SelectionMode selectionMode = QAbstractItemView::SingleSelection;
  int rowHeight = 0;  // Zero leaves the vertical header default section size unchanged.
  QSize iconSize = QSize(14, 14);
  bool clearSelectionOnBlankClick = false;
};

void configureReportTable(QTableView* table, const ReportTableOptions& options = {});

}  // namespace uwf::ui
