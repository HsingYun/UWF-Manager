// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/tables/TableText.h"

#include <QItemSelectionModel>
#include <QStringList>
#include <QTableView>
#include <algorithm>
#include <vector>

#include "presentation/models/ItemRoles.h"

namespace uwf::ui {
namespace {
QString cellText(const QModelIndex& index) {
  const auto full = index.data(presentation::FullTextRole);
  return (full.isValid() ? full : index.data()).toString();
}
}  // namespace

QString tableSelectionToText(const QTableView* t) {
  if (!t || !t->model() || !t->selectionModel()) return {};
  const auto* model = t->model();
  const int rowCount = model->rowCount();
  const int columnCount = model->columnCount();
  const auto ranges = t->selectionModel()->selection();
  if (ranges.isEmpty() || rowCount <= 0 || columnCount <= 0) return {};
  std::vector<int> rows;
  for (const auto& range : ranges) {
    const int top = std::max(0, range.top());
    const int bottom = std::min(rowCount - 1, range.bottom());
    for (int r = top; r <= bottom; ++r)
      if (!t->isRowHidden(r)) rows.push_back(r);
  }
  std::sort(rows.begin(), rows.end());
  rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
  if (rows.empty()) return {};
  QString txt;
  std::vector<int> cols;
  for (const int r : rows) {
    cols.clear();
    for (const auto& range : ranges) {
      if (r < range.top() || r > range.bottom()) continue;
      const int left = std::max(0, range.left());
      const int right = std::min(columnCount - 1, range.right());
      for (int c = left; c <= right; ++c)
        if (!t->isColumnHidden(c)) cols.push_back(c);
    }
    std::sort(cols.begin(), cols.end());
    cols.erase(std::unique(cols.begin(), cols.end()), cols.end());
    if (cols.empty()) continue;
    QStringList cells;
    cells.reserve(static_cast<qsizetype>(cols.size()));
    for (const int c : cols) cells << cellText(model->index(r, c));
    txt += cells.join(u'\t') + u'\n';
  }
  return txt;
}

QString tableRowsToText(const QTableView* t, const int firstRow, const int endRow) {
  if (!t || !t->model()) return {};
  const auto* model = t->model();
  const int columnCount = model->columnCount();
  std::vector<int> cols;
  for (int c = 0; c < columnCount; ++c)
    if (!t->isColumnHidden(c)) cols.push_back(c);
  if (cols.empty()) return {};
  QString txt;
  QStringList header;
  header.reserve(static_cast<qsizetype>(cols.size()));
  for (const int c : cols) header << model->headerData(c, Qt::Horizontal).toString();
  txt += header.join(u'\t') + u'\n';
  const int begin = std::max(0, firstRow);
  const int finish = std::min(endRow, model->rowCount());
  for (int r = begin; r < finish; ++r) {
    if (t->isRowHidden(r)) continue;
    QStringList cells;
    cells.reserve(static_cast<qsizetype>(cols.size()));
    for (const int c : cols) cells << cellText(model->index(r, c));
    txt += cells.join(u'\t') + u'\n';
  }
  return txt;
}

}  // namespace uwf::ui
