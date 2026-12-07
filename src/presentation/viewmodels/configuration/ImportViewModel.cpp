// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/viewmodels/configuration/ImportViewModel.h"

#include <QFileInfo>
#include <QPointer>
#include <QStringList>
#include <algorithm>
#include <optional>
#include <utility>

#include "application/configuration/commands/UwfmgrCommandCodec.h"
#include "foundation/text/Utf8.h"
#include "presentation/models/ItemRoles.h"
#include "presentation/viewmodels/common/PresentationText.h"

namespace uwf::presentation {
namespace {
void appendCommandWithComment(QString& block, const QString& comment, const QString& command) {
  block += QStringLiteral(":: ");
  block += comment;
  block += QChar('\n');
  block += command;
  block += QChar('\n');
}

void appendSectionHeader(QString& block, const QString& title) {
  block += QStringLiteral(":: -- ");
  block += title;
  block += QStringLiteral(" --\n");
}

struct ImportWarning {
  QString title;
  QString body;
};

ImportWarning invalidInput() { return {PresentationText::tr("Import failed"), app::parseErrorMessage(app::ParseError::Unsupported, {})}; }

struct ImportedFiles {
  QString text;
  QList<ImportWarning> warnings;
};

struct ImportFileTemplates {
  QString fileTooLargeTitle;
  QString fileTooLargePattern;
  QString cannotReadTitle;
  QString cannotReadPattern;
  QString invalidEncodingPattern;
  QString fileHeaderPattern;
  QString noCommandsFound;
};

ImportFileTemplates captureImportFileTemplates() {
  return {
      .fileTooLargeTitle = PresentationText::tr("File too large"),
      .fileTooLargePattern = PresentationText::tr("File %1 is larger than 5 MB and was not parsed. Please filter it manually first."),
      .cannotReadTitle = PresentationText::tr("Cannot read file"),
      .cannotReadPattern = PresentationText::tr("Could not open file %1: %2"),
      .invalidEncodingPattern = PresentationText::tr("File %1 is not valid UTF-8 text and could not be imported."),
      .fileHeaderPattern = PresentationText::tr("File: %1"),
      .noCommandsFound = PresentationText::tr("No uwfmgr commands found in the input."),
  };
}

void appendImportedFile(ImportedFiles& files, const QString& path, const app::TextFileReader& read, const ImportFileTemplates& templates) {
  constexpr qint64 kMaxBytes = qint64{5} * 1024 * 1024;
  const auto result = read(path, kMaxBytes);
  const auto name = QFileInfo(path).fileName();
  using Failure = app::TextFileReadResult::Failure;
  if (result.failure == Failure::TooLarge) {
    files.warnings.append({templates.fileTooLargeTitle, templates.fileTooLargePattern.arg(name)});
    return;
  }
  if (result.failure != Failure::None) {
    files.warnings.append({templates.cannotReadTitle, templates.cannotReadPattern.arg(name, result.error)});
    return;
  }
  const auto& bytes = result.bytes;
  const auto decoded = utf8ToUtf16(std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())));
  if (!decoded || decoded->find(u'\0') != std::u16string::npos) {
    files.warnings.append({templates.cannotReadTitle, templates.invalidEncodingPattern.arg(name)});
    return;
  }

  auto content = QString::fromStdU16String(*decoded);
  if (content.startsWith(QChar::ByteOrderMark)) content.remove(0, 1);
  const auto lines = content.split('\n');
  // The script wrapper carries percent-escaping and encoding semantics.
  const bool generatedScript = std::ranges::any_of(lines, [](const auto& line) { return app::isUwfmgrScriptMarker(line.toUtf8().toStdString()); });
  files.text += QStringLiteral("# %1\n").arg(templates.fileHeaderPattern.arg(name));
  bool found = false;
  for (const auto& line : lines) {
    if (generatedScript || app::isImportableUwfmgrLine(line.toUtf8().toStdString())) {
      files.text += line;
      files.text += u'\n';
      found = true;
    }
  }
  if (!found) files.text += QStringLiteral("# %1\n").arg(templates.noCommandsFound);
}

enum class ImportParseFailure { InvalidInput, Empty };

using Commands = QList<app::UwfmgrCommand>;

std::optional<Commands> parseImport(const QString& text) {
  if (text.contains(QChar::Null) || !isValidUtf16(QStringView(text))) return std::nullopt;
  auto parsed = app::parseUwfmgrText(text.toStdString());
  Commands commands;
  commands.reserve(static_cast<qsizetype>(parsed.size()));
  for (auto& command : parsed)
    if (command.parseError != app::ParseError::Comment) commands.append(std::move(command));
  return commands;
}

}  // namespace

void ImportViewModel::setPreparing(const bool preparing) {
  if (m_preparing == preparing) return;
  m_preparing = preparing;
  emit availabilityChanged();
}

void ImportViewModel::setReviewAllowed(const bool allowed) {
  if (m_reviewAllowed == allowed) return;
  m_reviewAllowed = allowed;
  emit availabilityChanged();
}

void ImportViewModel::loadFiles(const QStringList& paths) {
  if (paths.isEmpty() || !canLoadFiles()) return;
  auto templates = captureImportFileTemplates();
  m_task.start(
      [paths, reader = m_textFileReader, templates = std::move(templates)](std::stop_token stop) {
        // Pre-captured templates allow the worker to assemble multi-file text
        // and warnings completely off the UI thread.
        ImportedFiles files;
        for (const auto& path : paths) {
          if (stop.stop_requested()) break;
          appendImportedFile(files, path, reader, templates);
        }
        return files;
      },
      [this](AsyncResult<ImportedFiles> result) {
        const QPointer self(this);
        emit availabilityChanged();
        if (!self) return;
        if (const auto* files = std::get_if<ImportedFiles>(&result)) {
          if (!files->text.isEmpty()) emit textBlockReady(files->text);
          for (const auto& warning : files->warnings) {
            if (!self) return;
            emit warningRaised(warning.title, warning.body);
          }
        } else {
          emit warningRaised(PresentationText::tr("Import failed"), PresentationText::exceptionMessage(std::get<std::exception_ptr>(result)));
        }
      });
  emit availabilityChanged();
}

QList<ImportViewModel::RecommendedGroup> ImportViewModel::recommendedGroups() const {
  QList<RecommendedGroup> groups;
  groups.reserve(static_cast<qsizetype>(m_recommendations.size()));
  for (const auto& group : m_recommendations) groups.append({group.section, PresentationText::tr(group.title)});
  return groups;
}

QString ImportViewModel::defaultRulesText(const int sections) const {
  QString block;
  block += QStringLiteral(":: ==== ");
  block += PresentationText::tr("Microsoft recommended UWF exclusions");
  block += QStringLiteral(" ====\n");
  block += QStringLiteral(":: ");
  block += PresentationText::tr("Review these recommendations before importing.");
  block += QStringLiteral("\n");
  block += QStringLiteral(":: ");
  block += PresentationText::tr("Source: Microsoft official UWF documentation, including common write filter exclusions and antimalware support.");
  block += QStringLiteral("\n\n");
  for (const auto& group : m_recommendations) {
    if ((sections & group.section) == 0) continue;
    appendSectionHeader(block, PresentationText::tr(group.title));
    for (const auto& entry : group.entries)
      appendCommandWithComment(block, PresentationText::tr(entry.description), QString::fromStdString(app::renderUwfmgrCommand(entry.command)));
    if (group.note) block += QStringLiteral(":: ") + PresentationText::tr(group.note) + u'\n';
    block += u'\n';
  }
  return block;
}

void ImportViewModel::importText(QString text) {
  if (busy() || m_preparing) return;
  auto operation = m_importSource ? m_importSource() : app::ImportOperation{};
  if (!operation) {
    emit warningRaised(PresentationText::tr("Import failed"), PresentationText::tr("Command import is not ready."));
    return;
  }
  using Result = std::variant<ImportParseFailure, app::PreparedImport>;
  m_task.start(
      [text = std::move(text), operation = std::move(operation)](const std::stop_token stop) -> Result {
        const auto commands = parseImport(text);
        if (!commands) return ImportParseFailure::InvalidInput;
        if (commands->isEmpty()) return ImportParseFailure::Empty;
        return operation(*commands, stop);
      },
      [this](AsyncResult<Result> result) {
        const QPointer self(this);
        if (const auto* failure = std::get_if<std::exception_ptr>(&result)) {
          emit availabilityChanged();
          if (self) emit warningRaised(PresentationText::tr("Import failed"), PresentationText::exceptionMessage(*failure));
          return;
        }
        auto& value = std::get<Result>(result);
        if (const auto* parseFailure = std::get_if<ImportParseFailure>(&value)) {
          const auto warning = *parseFailure == ImportParseFailure::InvalidInput
                                   ? invalidInput()
                                   : ImportWarning{PresentationText::tr("Nothing to import"), PresentationText::tr("No uwfmgr commands found in the input.")};
          emit availabilityChanged();
          if (self) emit warningRaised(warning.title, warning.body);
          return;
        }
        if (m_preparing) {
          emit availabilityChanged();
          if (self) emit warningRaised(PresentationText::tr("Import failed"), PresentationText::tr("Command import is not ready."));
          return;
        }
        auto report = std::get<app::PreparedImport>(value)();
        if (!self) return;
        if (report) {
          publishReport(std::move(*report), true);
        } else {
          emit availabilityChanged();
          if (self)
            emit warningRaised(PresentationText::tr("Import failed"),
                               PresentationText::tr("The configuration changed. Review the latest values and try again."));
        }
      });
  emit availabilityChanged();
}

int ImportViewModel::rowCount(const QModelIndex& parent) const { return parent.isValid() || m_batchEnds.isEmpty() ? 0 : m_batchEnds.back(); }
ImportViewModel::Row ImportViewModel::locate(int row) const {
  const auto batch = static_cast<int>(std::upper_bound(m_batchEnds.cbegin(), m_batchEnds.cend(), row) - m_batchEnds.cbegin());
  const auto previousEnd = batch == 0 ? 0 : m_batchEnds[batch - 1];
  const auto firstEntry = previousEnd + (previousEnd > 0 ? 1 : 0);  // Each non-empty batch after visible rows starts with a separator.
  return {batch, row - firstEntry};
}
int ImportViewModel::columnCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : 4; }
Qt::ItemFlags ImportViewModel::flags(const QModelIndex& index) const {
  if (!index.isValid() || index.model() != this || index.row() < 0 || index.row() >= rowCount()) return Qt::NoItemFlags;
  return locate(index.row()).entry < 0 ? Qt::ItemFlags(Qt::ItemIsEnabled) : Qt::ItemFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
}
QVariant ImportViewModel::headerData(int section, Qt::Orientation orientation, int role) const {
  if (orientation != Qt::Horizontal || role != Qt::DisplayRole || section < 0 || section >= 4) return {};
  const QStringList headers{PresentationText::tr("Line"), PresentationText::tr("Status"), PresentationText::tr("Original command"),
                            PresentationText::tr("Processing result")};
  return headers[section];
}
QVariant ImportViewModel::data(const QModelIndex& index, int role) const {
  if (!index.isValid() || index.model() != this || index.row() < 0 || index.row() >= rowCount() || index.column() < 0 || index.column() >= 4) return {};
  const auto location = locate(index.row());
  if (location.entry < 0) {
    if (role == SeparatorRole) return true;
    if (role == Qt::TextAlignmentRole) return static_cast<int>(Qt::AlignCenter);
    if (role == StatusRole) return static_cast<int>(ItemStatus::Muted);
    if (role == Qt::DisplayRole && index.column() == 0) return PresentationText::tr("── Batch %1 ──").arg(location.batch + 1);
    return {};
  }
  const auto& row = m_batches[location.batch][location.entry];
  if (role == Qt::TextAlignmentRole) return static_cast<int>(Qt::AlignLeft | Qt::AlignVCenter);
  if (role == StatusBadgeRole) return index.column() == 1;
  if (role == MonospaceRole) return index.column() == 2;
  if (role == FullTextRole) return index.column() == 2 ? row.lineText : index.column() == 3 ? QVariant(row.detail) : QVariant{};
  if (role == StatusRole && (index.column() == 0 || index.column() == 3)) return static_cast<int>(ItemStatus::Muted);
  if (role == StatusRole && index.column() == 1) {
    switch (row.status) {
      case app::ImportResult::Status::Success:
        return static_cast<int>(ItemStatus::Success);
      case app::ImportResult::Status::Duplicate:
        return static_cast<int>(ItemStatus::Muted);
      case app::ImportResult::Status::Failed:
        return static_cast<int>(ItemStatus::Failed);
      case app::ImportResult::Status::Unsupported:
        return static_cast<int>(ItemStatus::Unsupported);
    }
  }
  if (role == Qt::ToolTipRole && index.column() >= 2) return index.column() == 2 ? row.lineText : row.detail;
  if (role != Qt::DisplayRole) return {};
  if (index.column() == 0) return QString::number(row.lineNo);
  if (index.column() == 2) return row.lineText;
  if (index.column() == 3) return row.detail;
  switch (row.status) {
    case app::ImportResult::Status::Success:
      return PresentationText::tr("Imported");
    case app::ImportResult::Status::Duplicate:
      return PresentationText::tr("Duplicate");
    case app::ImportResult::Status::Failed:
      return PresentationText::tr("Failed");
    case app::ImportResult::Status::Unsupported:
      return PresentationText::tr("Unsupported");
  }
  return {};
}
void ImportViewModel::appendReport(const QList<app::ImportResult>& rows) { publishReport(app::ImportReport(rows), false); }
void ImportViewModel::publishReport(app::ImportReport report, const bool alwaysNotifyAvailability) {
  m_reportGate.publish(this, PendingReport{std::move(report), alwaysNotifyAvailability}, [this](PendingReport next) {
    const QPointer self(this);
    const auto& rows = next.report.rows;
    const int currentRows = rowCount();
    const int extra = rows.isEmpty() ? 0 : static_cast<int>(rows.size()) + (currentRows > 0 ? 1 : 0);
    if (extra > 0) beginInsertRows({}, currentRows, currentRows + extra - 1);
    if (!self) return;
    const bool reviewCouldChange = m_totals.success == 0 && next.report.totals.success > 0;
    m_totals += next.report.totals;
    m_batches.append(rows);
    m_batchEnds.append(currentRows + extra);
    if (extra > 0) endInsertRows();
    if (!self) return;
    if (next.notifyAvailability || reviewCouldChange) {
      emit availabilityChanged();
      if (!self) return;
    }
    emit reportAppended(rows);
  });
}

}  // namespace uwf::presentation

#include "moc_ImportViewModel.cpp"
