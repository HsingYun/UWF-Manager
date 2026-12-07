// SPDX-License-Identifier: GPL-3.0-or-later
#include "PreviewFileSystem.h"

#include <QThread>
#include <set>
#include <utility>

namespace uwf::preview {
void seedPreviewFiles(simulation::FakeUwfBackend::State& state, const std::vector<core::VolumeInfo>& volumes) {
  // Existing browser samples live in Documents on the system volume and at the data volume's root.
  for (const auto& volume : volumes) {
    if (volume.volumeName.empty()) continue;
    const auto id = compat::normalizeVolumeId(volume.volumeName);
    state.durable.directories.insert({id, "\\"});
    const bool systemDrive = state.runtime.host.systemVolumeId == id;
    if (!systemDrive && volume.driveLetter != "D:") continue;
    const std::string base = systemDrive ? R"(\Users\User\Documents\)" : "\\";
    if (systemDrive)
      for (const auto path : {R"(\Users\User\AppData)", R"(\Users\User\Desktop)", R"(\Users\User\Downloads)"}) state.durable.directories.insert({id, path});
    for (const auto directory : {"项目资料", "配置备份"}) state.durable.directories.insert({id, base + directory});
    for (const auto file : {"uwf-settings.txt", "uwf-startup.ps1", "uwf-exclusions.cmd", "工作记录.txt"})
      state.durable.files.try_emplace({id, base + file}, 2048, ' ');
  }
  // A seeded file or directory also supplies the parent folders needed to navigate to it.
  const auto addParents = [&state](const simulation::FakeUwfBackend::FileAddress& entry) {
    for (auto pos = entry.path.find('\\', 1); pos != std::string::npos; pos = entry.path.find('\\', pos + 1))
      state.durable.directories.insert({entry.volume, entry.path.substr(0, pos)});
  };
  for (const auto& [entry, contents] : state.durable.files) addParents(entry);
  for (const auto& [entry, contents] : state.overlay.files) addParents(entry);
  for (const auto& [entry, present] : state.overlay.directories) addParents(entry);
  for (const auto& entry : state.durable.directories) addParents(entry);
}

PreviewFileSystem::PreviewFileSystem(const std::vector<core::VolumeInfo>& volumes, std::shared_ptr<const simulation::FakeUwfBackend> system,
                                     QString pickerScenario)
    : m_system(std::move(system)), m_pickerScenario(std::move(pickerScenario)) {
  for (const auto& volume : volumes)
    if (!volume.driveLetter.empty()) m_volumes.emplace(QString::fromStdString(volume.driveLetter), compat::normalizeVolumeId(volume.volumeName));
}

app::FileBrowserEntry PreviewFileSystem::inspect(const QString& path) const {
  app::FileBrowserEntry entry{path, app::paths::fileName(path), false, 0, {}, false};
  const auto target = app::paths::resolveVolumeFilePath(app::paths::windowsSeparators(path), m_volumes);
  if (!target) return entry;
  const auto relative = target->relativePath.toStdString();
  entry.directory = m_system->visibleDirectory(target->volume, relative);
  if (!entry.directory) {
    const auto contents = m_system->visibleFile(target->volume, relative);
    if (!contents) return entry;
    entry.size = static_cast<qint64>(contents->size());
  }
  entry.exists = true;
  entry.modified = QDateTime(QDate(2026, 10, 25), QTime(14, 20));
  return entry;
}

QVector<app::FileBrowserEntry> PreviewFileSystem::children(const QString& directory, const std::stop_token stop) const {
  const auto folder = resolveFileTarget(directory);
  const auto prefix = folder.relativePath.endsWith(u'\\') ? folder.relativePath : folder.relativePath + u'\\';
  const auto state = m_system->snapshot();
  std::set<QString, app::ObjectNameLess> names;
  const auto add = [&](const simulation::FakeUwfBackend::FileAddress& entry) {
    if (folder.volumeId != entry.volume) return;
    const auto path = QString::fromStdString(entry.path);
    if (path.size() <= prefix.size() || !app::equalObjectNames(QStringView(path).first(prefix.size()), prefix)) return;
    const auto name = path.sliced(prefix.size());
    if (!name.contains(u'\\')) names.insert(name);
  };
  for (const auto& [entry, contents] : state.durable.files) add(entry);
  for (const auto& [entry, contents] : state.overlay.files) add(entry);
  for (const auto& entry : state.durable.directories) add(entry);
  for (const auto& [entry, present] : state.overlay.directories) add(entry);
  QVector<app::FileBrowserEntry> result;
  for (const auto& name : names) {
    if (stop.stop_requested()) break;
    auto entry = inspect(app::paths::joinFilePath(directory, name));
    if (entry.exists) result.push_back(std::move(entry));
  }
  return result;
}

QVector<app::FileBrowserEntry> PreviewFileSystem::list(const QString& path, const std::stop_token stop) const {
  if (m_pickerScenario == QLatin1String("loading"))
    while (!stop.stop_requested()) QThread::msleep(10);
  if (m_pickerScenario == QLatin1String("error")) throw std::runtime_error("拒绝访问 · 0x80070005");
  if (m_pickerScenario == QLatin1String("error-long"))
    throw std::runtime_error(
        "Access denied: C:/Enterprise deployment/Managed application data/<literal & complete>/Protected directory\n"
        "Original provider details are retained completely.\nPlease check directory permissions and retry.");
  if (m_pickerScenario == QLatin1String("empty") || stop.stop_requested()) return {};
  if (!inspect(path).directory) throw app::FileBrowserError(app::FileBrowserErrorCode::MissingDirectory);
  return children(path, stop);
}

QVector<app::FileBrowserPlace> PreviewFileSystem::places() const {
  using Kind = app::FileBrowserPlaceKind;
  QString systemDrive = QStringLiteral("C:");
  const auto systemId = m_system ? m_system->snapshot().runtime.host.systemVolumeId.value_or(std::string{}) : std::string{};
  for (const auto& [letter, id] : m_volumes) {
    if (!systemId.empty() && id == systemId) {
      systemDrive = letter;
      break;
    }
  }
  QVector<app::FileBrowserPlace> result{{QStringLiteral("Home"), systemDrive + QStringLiteral("/Users/User"), false, false, Kind::Home},
                                        {QStringLiteral("AppData"), systemDrive + QStringLiteral("/Users/User/AppData")},
                                        {QStringLiteral("Desktop"), systemDrive + QStringLiteral("/Users/User/Desktop"), false, false, Kind::Desktop},
                                        {QStringLiteral("Downloads"), systemDrive + QStringLiteral("/Users/User/Downloads"), false, false, Kind::Downloads},
                                        {QStringLiteral("Documents"), systemDrive + QStringLiteral("/Users/User/Documents"), false, false, Kind::Documents}};
  for (const auto& [letter, id] : m_volumes) {
    const bool system = !systemId.empty() ? (id == systemId) : (letter.compare(systemDrive, Qt::CaseInsensitive) == 0);
    const auto title = system ? QStringLiteral("本地磁盘 (%1)").arg(letter) : QStringLiteral("数据 (%1)").arg(letter);
    result.append({title, letter + u'/', true, system});
  }
  return result;
}

void PreviewFileSystem::createDirectory(const QString&) const { throw app::FileBrowserError(app::FileBrowserErrorCode::CreateDirectoryFailed); }

std::optional<app::CommitNode> PreviewFileSystem::inspect(const app::CommitNode& target) const {
  if (target.kind == app::CommitTargetKind::RegistryKey) return m_system->visibleRegistryKey(target.path.toStdString()) ? std::optional{target} : std::nullopt;
  if (target.kind == app::CommitTargetKind::RegistryValue)
    return m_system->visibleRegistryValue(target.path.toStdString(), target.valueName.toStdString()) ? std::optional{target} : std::nullopt;
  const auto entry = inspect(target.path);
  if (!entry.exists) return {};
  auto node = app::bindFileCommitTarget(*this, target);
  node.kind = entry.directory ? app::CommitTargetKind::Folder : app::CommitTargetKind::File;
  return node;
}
bool PreviewFileSystem::exists(const app::CommitNode& target) const { return inspect(target).has_value(); }

std::string PreviewFileSystem::driveLetterForPath(const QString& path) const {
  const auto target = resolveFileTarget(path);
  for (const auto& [letter, id] : m_volumes)
    if (target.volumeId == id) return letter.toStdString();
  return {};
}

app::FileCommitTarget PreviewFileSystem::resolveFileTarget(const QString& path) const {
  const auto target = app::paths::resolveVolumeFilePath(app::paths::windowsSeparators(path), m_volumes);
  if (!target) throw std::runtime_error("The preview path has no observed volume binding");
  return {target->volume, target->relativePath};
}

app::CommitEnumerationError PreviewFileSystem::enumerateChildren(const app::CommitNode& target, const std::stop_token stop,
                                                                 const app::CommitNodeVisitor& discover) const {
  if (target.kind == app::CommitTargetKind::RegistryKey) {
    const auto contents = m_system->visibleRegistryContents(target.path.toStdString());
    for (const auto& value : contents.values) {
      if (stop.stop_requested()) return {};
      discover({app::CommitTargetKind::RegistryValue, target.path, QString::fromStdString(value.first), {}});
    }
    for (const auto& name : contents.subkeys) {
      if (stop.stop_requested()) return {};
      discover({app::CommitTargetKind::RegistryKey, target.path + u'\\' + QString::fromStdString(name), {}, {}});
    }
  } else if (target.kind == app::CommitTargetKind::Folder) {
    const auto entries = children(target.path, stop);
    for (const auto& entry : entries) {
      if (stop.stop_requested()) break;
      discover({entry.directory ? app::CommitTargetKind::Folder : app::CommitTargetKind::File, entry.path, {}, {}});
    }
  }
  return {};
}
}  // namespace uwf::preview
