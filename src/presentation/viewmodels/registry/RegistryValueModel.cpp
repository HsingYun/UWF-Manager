// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/viewmodels/registry/RegistryValueModel.h"

#include <QPointer>
#include <algorithm>
#include <utility>

#include "application/identity/contracts/ObjectIdentity.h"
#include "application/registry/RegistryValueFormat.h"
#include "presentation/models/ItemRoles.h"
#include "presentation/viewmodels/common/PresentationText.h"

namespace uwf::presentation {
namespace {

QString formatValuePreview(const uint32_t type, const std::vector<uint8_t>& data) {
  const auto formatted = app::formatRegistryValuePreview(type, data);
  switch (formatted.kind) {
    case app::FormattedRegistryValue::Kind::ValueNotSet:
      return PresentationText::tr("(value not set)");
    case app::FormattedRegistryValue::Kind::Empty:
      return PresentationText::tr("(empty)");
    case app::FormattedRegistryValue::Kind::Text:
      return formatted.text;
  }
  return formatted.text;
}

}  // namespace
RegistryValueModel::RegistryValueModel(Selection selection, QObject* parent) : QAbstractTableModel(parent), m_selection(selection) {}
int RegistryValueModel::rowCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : static_cast<int>(m_rows.size()); }
int RegistryValueModel::columnCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : 3; }
QVariant RegistryValueModel::headerData(int section, Qt::Orientation orientation, int role) const {
  if (orientation != Qt::Horizontal || role != Qt::DisplayRole || section < 0 || section >= 3) return {};
  const QStringList headers{PresentationText::tr("Name"), PresentationText::tr("Type"), PresentationText::tr("Data")};
  return headers[section];
}
QVariant RegistryValueModel::data(const QModelIndex& index, int role) const {
  if (!index.isValid() || index.model() != this || index.row() < 0 || index.row() >= rowCount() || index.column() < 0 || index.column() >= 3) return {};
  const auto& row = m_rows[index.row()];
  if (role == NameRole && index.column() == 0) return row.name;
  if (role == MonospaceRole) return index.column() == 1;
  if (role == StatusRole && index.column() == 1) return static_cast<int>(ItemStatus::Muted);
  if (role != Qt::DisplayRole && role != Qt::ToolTipRole) return {};
  return index.column() == 0 ? row.displayName : index.column() == 1 ? row.type : row.preview;
}
Qt::ItemFlags RegistryValueModel::flags(const QModelIndex& index) const {
  if (!index.isValid() || index.model() != this || index.row() >= rowCount() || index.row() < 0 || index.column() < 0 || index.column() >= columnCount())
    return Qt::NoItemFlags;
  return selectable(m_rows[index.row()]) ? Qt::ItemIsEnabled | Qt::ItemIsSelectable : Qt::ItemIsEnabled;
}
bool RegistryValueModel::selectable(const Row& row) const {
  return row.kind == RowKind::ObservedValue && (m_selection == Selection::AllValues || (m_selection == Selection::NamedValues && !row.name.isEmpty()));
}
bool RegistryValueModel::canSelectValue(const QStringView name) const {
  return std::ranges::any_of(m_rows, [&](const Row& row) { return selectable(row) && app::equalObjectNames(row.name, name); });
}
void RegistryValueModel::clear() { publishRows({}); }
void RegistryValueModel::setValues(const std::vector<app::RegistryValueInfo>& values) {
  QList<Row> rows;
  rows.reserve(static_cast<qsizetype>(values.size()) + 1);
  for (const auto& value : values) {
    const QString name = QString::fromStdString(value.name);
    rows.append({name, name.isEmpty() ? PresentationText::tr("(Default)") : name, QString::fromStdString(app::valueTypeName(value.type)),
                 value.data ? formatValuePreview(value.type, *value.data) : PresentationText::tr("Preview unavailable (value is too large)"),
                 RowKind::ObservedValue});
  }
  const auto defaultValue = std::ranges::find_if(rows, [](const Row& row) { return row.name.isEmpty(); });
  if (defaultValue != rows.end())
    std::rotate(rows.begin(), defaultValue, defaultValue + 1);
  else
    rows.prepend({{},
                  PresentationText::tr("(Default)"),
                  QString::fromStdString(app::valueTypeName(static_cast<uint32_t>(app::RegistryValueType::String))),
                  PresentationText::tr("(value not set)"),
                  RowKind::DefaultPlaceholder});
  publishRows(std::move(rows));
}
void RegistryValueModel::publishRows(QList<Row> rows) {
  m_publishGate.publish(this, std::move(rows), [this](QList<Row> next) {
    const QPointer self(this);
    beginResetModel();
    if (!self) return;
    m_rows = std::move(next);
    endResetModel();
  });
}
}  // namespace uwf::presentation

#include "moc_RegistryValueModel.cpp"
