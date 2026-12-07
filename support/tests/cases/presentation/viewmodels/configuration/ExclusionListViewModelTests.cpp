// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTest>
#include <QThread>
#include <QThreadPool>
#include <QTranslator>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "application/configuration/commands/UwfmgrCommandCodec.h"
#include "application/configuration/exclusions/ExclusionEditor.h"
#include "application/configuration/execution/ConfigurationExecutor.h"
#include "application/configuration/planning/ConfigurationScript.h"
#include "application/staging/contracts/FileStagingTypes.h"
#include "application/uwf/adapters/UwfConfigurationRepository.h"
#include "application/uwf/adapters/UwfReadState.h"
#include "cases/presentation/viewmodels/common/ViewModelStateFixture.h"
#include "presentation/viewmodels/configuration/ApplyPlanViewModel.h"
#include "presentation/viewmodels/configuration/ConfigurationViewModel.h"
#include "presentation/viewmodels/configuration/ExclusionListViewModel.h"
#include "simulation/app/SimulatedUwf.h"
#include "simulation/uwf/FakeUwfBackend.h"
#include "support/app/ReadOnlyFileBrowserFixture.h"
#include "support/app/WorkerGate.h"

namespace {
using namespace uwf;
using namespace uwf::test::viewmodels;

enum class FileTargetRegistration { Absent, CurrentOnly, Next };
enum class FileAdditionSource { Selected, Imported, RestoreCurrent };
enum class FileProtectionDraft { Unchanged, Protect, WithdrawProtect };
class ObservedFileBrowser final : public app::FileBrowser {
 public:
  explicit ObservedFileBrowser(QThread* receiverThread) : receiverThread(receiverThread) {}
  QThread* receiverThread;
  mutable std::atomic_int inspections{0};
  mutable std::atomic_int receiverInspections{0};
  std::atomic_bool directory{true};
  std::atomic_bool exists{true};
  std::atomic_bool fail{false};
  std::shared_ptr<test::WorkerGate> firstRead;
  app::FileBrowserEntry inspect(const QString& path) const override {
    const int call = ++inspections;
    if (QThread::currentThread() == receiverThread) ++receiverInspections;
    const bool observedDirectory = directory.load();
    const bool observedExists = exists.load();
    if (call == 1 && firstRead) firstRead->wait({}, false);
    if (fail.load()) throw std::runtime_error("Metadata read failed");
    return {.path = path, .name = {}, .directory = observedDirectory, .size = 0, .modified = {}, .exists = observedExists};
  }
  QVector<app::FileBrowserEntry> list(const QString&, std::stop_token) const override { throw std::logic_error("Unexpected enumeration"); }
  QVector<app::FileBrowserPlace> places() const override { throw std::logic_error("Unexpected places read"); }
  void createDirectory(const QString&) const override { throw std::logic_error("Unexpected write"); }
};

class ExclusionListViewModelTests final : public QObject {
  Q_OBJECT
 private slots:
  void unconfirmedMetadataCannotEnableCommit_data();
  void unconfirmedMetadataCannotEnableCommit();
  void persistenceMenuTracksDraftAndReadOnlyState();
  void unknownPersistTscalKeepsNeutralBadgeAndUnknownTooltip();
  void unknownTscalCanBeDisabledAndCoveredRemovalExplainsNextCoverage();
  void persistenceRowsKeepTheirIdentityWhenLabelsCoincide();
  void exclusionKindsResolveAgainstTheSelectedVolume();
  void fileMetadataReadsAreAsyncAndReusedAcrossDraftEdits();
  void fileMetadataFromAnOldBaselineCannotReplaceTheCurrentObservation();
  void configurationImportsPublishOneExclusionSnapshotPerTarget();
  void registryProtectionRefreshesWhenStagingChanges_data();
  void registryProtectionRefreshesWhenStagingChanges();
  void failedProbeProtectsTheWholeSelection();
  void exclusionCaseAndReversalSemanticsRemainStable();
  void fileAddressAliasesShareOneRowAndBothSessionStates();
  void mixedDraftPartitionsPreserveRepresentativeSpellingsAndSessionStates();
  void stagingRegistryTooltipExplainsTheDependencyWithoutChangingRemovalRules();
  void configuredExclusionSpellingsKeepSeparateSessionStates_data();
  void configuredExclusionSpellingsKeepSeparateSessionStates();
  void fileExclusionsRequireTheFinalNextRegistration_data();
  void fileExclusionsRequireTheFinalNextRegistration();
  void fileExclusionImportMaintainsCaseInsensitiveDeltas();
  void fileExclusionImportRejectsWrongVolumeAndUwfBlacklist();
  void registryExclusionImportsFollowTheEditingPolicy();
  void manualExclusionValidationAndSubmissionCoverFileRegistryAndUnletteredVolumes();
  void unknownCurrentVolumeBaselineKeepsNextExclusionsNeutralInsteadOfAdded();
};

void ExclusionListViewModelTests::fileAddressAliasesShareOneRowAndBothSessionStates() {
  const std::string volume = "Volume{11111111-2222-3333-4444-555555555555}";
  const QString drive = QStringLiteral("Z:\\Data\\state.bin");
  const QString guid = QString::fromStdString(compat::volumePath(volume)) + QStringLiteral("Data\\state.bin");
  auto editor = std::make_shared<app::ExclusionEditor>(app::ExclusionEditor::Kind::File);
  editor->setDriveLetter(QStringLiteral("Z:"));
  editor->setFileVolumeIdentity(volume);
  presentation::ExclusionListViewModel model(editor);
  editor->setBaseline({guid}, {drive, guid});
  QCOMPARE(model.rowCount(), 1);
  QCOMPARE(model.data(model.index(0), presentation::StatusRole).toInt(), static_cast<int>(presentation::ItemStatus::Normal));
  QCOMPARE(model.data(model.index(0), presentation::BadgeRole).toInt(), static_cast<int>(presentation::ItemBadge::None));
  QVERIFY(editor->removeSelection({{drive, std::nullopt}}));
  QCOMPARE(model.rowCount(), 1);
  QCOMPARE(editor->pendingRemoved().size(), 2);
  QCOMPARE(model.data(model.index(0), presentation::StatusRole).toInt(), static_cast<int>(presentation::ItemStatus::Removed));
  QVERIFY(editor->restoreSelection({{guid, std::nullopt}}));
  QCOMPARE(model.rowCount(), 1);
  QCOMPARE(model.data(model.index(0), presentation::StatusRole).toInt(), static_cast<int>(presentation::ItemStatus::Normal));
}

void ExclusionListViewModelTests::mixedDraftPartitionsPreserveRepresentativeSpellingsAndSessionStates() {
  const std::string volume = "Volume{11111111-2222-3333-4444-555555555555}";
  const QString root = QString::fromStdString(compat::volumePath(volume)) + QStringLiteral("Fixture\\");
  auto state = std::make_shared<app::ExclusionDraft>();
  auto editor = std::make_shared<app::ExclusionEditor>(app::ExclusionEditor::Kind::File, app::ExclusionEditorDependencies{.state = state});
  editor->setDriveLetter(QStringLiteral("Z:"));
  editor->setBaseline({root + QStringLiteral("Shared"), QStringLiteral("Z:\\Fixture\\CurrentOnly"), QStringLiteral("Z:\\Fixture\\Added")},
                      {QStringLiteral("z:\\fixture\\SHARED"), QStringLiteral("Z:\\Fixture\\NextOnly"), QStringLiteral("Z:\\Fixture\\Removed"),
                       root + QStringLiteral("REMOVED")});
  // Before volume binding these addresses are independent. Binding merges
  // their row identity without rewriting either captured source spelling.
  QCOMPARE(editor->importRemove(root + QStringLiteral("REMOVED")), app::ExclusionImportOutcome::Applied);
  editor->setFileVolumeIdentity(volume);
  QCOMPARE(editor->importAdd(root + QStringLiteral("ADDED")), app::ExclusionImportOutcome::Applied);
  QCOMPARE(editor->importAdd(QStringLiteral("Z:\\Fixture\\New")), app::ExclusionImportOutcome::Applied);
  presentation::ExclusionListViewModel model(editor);
  struct ExpectedRow {
    QString path;
    bool current;
    bool next;
    bool added;
    bool removed;
  };
  const std::array expected{
      ExpectedRow{root + QStringLiteral("Shared"), true, true, false, false},
      ExpectedRow{QStringLiteral("Z:\\Fixture\\CurrentOnly"), true, false, false, false},
      ExpectedRow{root + QStringLiteral("ADDED"), true, false, true, false},
      ExpectedRow{QStringLiteral("Z:\\Fixture\\NextOnly"), false, true, false, false},
      ExpectedRow{root + QStringLiteral("REMOVED"), false, true, false, true},
      ExpectedRow{QStringLiteral("Z:\\Fixture\\New"), false, false, true, false},
  };
  QCOMPARE(model.rowCount(), static_cast<int>(expected.size()));
  int previousRank = -1;
  for (int row = 0; row < model.rowCount(); ++row) {
    const auto index = model.index(row);
    const auto path = index.data(presentation::PathRole).toString();
    const auto found = std::ranges::find(expected, path, &ExpectedRow::path);
    QVERIFY(found != expected.end());
    const bool removed = found->removed || (!found->added && found->current && !found->next);
    const bool added = found->added || (!found->removed && !found->current && found->next);
    const auto status = removed ? presentation::ItemStatus::Removed : added ? presentation::ItemStatus::Added : presentation::ItemStatus::Normal;
    QCOMPARE(index.data(presentation::StatusRole).toInt(), static_cast<int>(status));
    const int rank = removed ? 0 : added ? 1 : 2;
    QVERIFY(rank >= previousRank);
    previousRank = rank;
    const auto tooltip = index.data(Qt::ToolTipRole).toString();
    QVERIFY(tooltip.contains(QStringLiteral("Current session: %1\nNext session: %2")
                                 .arg(found->current ? QStringLiteral("Excluded") : QStringLiteral("Not excluded"),
                                      found->next ? QStringLiteral("Excluded") : QStringLiteral("Not excluded"))));
    QCOMPARE(tooltip.contains(QStringLiteral("Pending change:")), found->added || found->removed);
  }
  editor->resetPending();
  const QSet<QString> remaining{root + QStringLiteral("Shared"), QStringLiteral("Z:\\Fixture\\CurrentOnly"), QStringLiteral("Z:\\Fixture\\Added"),
                                QStringLiteral("Z:\\Fixture\\NextOnly"), root + QStringLiteral("REMOVED")};
  QCOMPARE(model.rowCount(), static_cast<int>(remaining.size()));
  for (int row = 0; row < model.rowCount(); ++row) {
    const auto index = model.index(row);
    QVERIFY(remaining.contains(index.data(presentation::PathRole).toString()));
    QVERIFY(!index.data(Qt::ToolTipRole).toString().contains(QStringLiteral("Pending change:")));
  }
}

void ExclusionListViewModelTests::unconfirmedMetadataCannotEnableCommit_data() {
  QTest::addColumn<bool>("fail");
  QTest::newRow("missing") << false;
  QTest::newRow("failed") << true;
}
void ExclusionListViewModelTests::unconfirmedMetadataCannotEnableCommit() {
  QFETCH(bool, fail);
  auto browser = std::make_shared<ObservedFileBrowser>(QThread::currentThread());
  browser->exists = false;
  browser->fail = fail;
  auto editor = std::make_shared<app::ExclusionEditor>(app::ExclusionEditor::Kind::File, app::ExclusionEditorDependencies{.files = browser});
  presentation::ExclusionListViewModel model(editor);
  const QString path = QStringLiteral("Z:\\Data\\extensionless");
  editor->setBaseline({}, {path});
  model.setCommitAvailability(true);
  QSignalSpy availability(&model, &presentation::ExclusionListViewModel::commitAvailabilityChanged);
  QVERIFY(model.fileCommitState(path).visible);
  QVERIFY(!model.fileCommitState(path).enabled);
  QTRY_VERIFY(!availability.isEmpty());
  QVERIFY(!model.fileCommitState(path).visible);
  QVERIFY(!model.fileCommitState(path).enabled);
  QCOMPARE(model.index(0).data(presentation::IconResourceRole).toString(), QStringLiteral(":/icons/folder.svg"));
  QCOMPARE(browser->inspections.load(), 1);
  QCOMPARE(browser->receiverInspections.load(), 0);
}
void ExclusionListViewModelTests::persistenceMenuTracksDraftAndReadOnlyState() {
  using Item = app::ExclusionEditor::PersistenceItem;
  auto editor = std::make_shared<app::ExclusionEditor>(app::ExclusionEditor::Kind::Registry);
  presentation::ExclusionListViewModel model(editor);
  editor->setPersistBaseline(false, true, false, false);
  QVERIFY(!model.canEnablePersistence(Item::DomainSecretKey));
  QVERIFY(model.canEnablePersistence(Item::Tscal));
  model.enablePersistence(Item::Tscal);
  QVERIFY(!model.canEnablePersistence(Item::Tscal));
  QVERIFY(model.removeSelection({{QString{}, Item::Tscal}}));
  QVERIFY(model.canEnablePersistence(Item::Tscal));
  model.setReadOnly(true);
  QVERIFY(!model.canEnablePersistence(Item::DomainSecretKey));
  QVERIFY(!model.canEnablePersistence(Item::Tscal));
  presentation::ExclusionListViewModel files(std::make_shared<app::ExclusionEditor>(app::ExclusionEditor::Kind::File));
  QVERIFY(!files.canEnablePersistence(Item::Tscal));
}

void ExclusionListViewModelTests::unknownPersistTscalKeepsNeutralBadgeAndUnknownTooltip() {
  using Model = presentation::ExclusionListViewModel;
  auto editor = std::make_shared<app::ExclusionEditor>(app::ExclusionEditor::Kind::Registry);
  Model model(editor);

  // Current=true, Next=unknown: visible, neutral badge, tooltip shows Unknown (not Not excluded / Pending removal).
  editor->setPersistBaseline(false, false, true, std::nullopt);
  QCOMPARE(model.rowCount(), 1);
  auto idx = model.index(0);
  QCOMPARE(idx.data(presentation::PersistenceRole).toInt(), static_cast<int>(Model::PersistenceItem::Tscal));
  QCOMPARE(idx.data(presentation::BadgeRole).toInt(), static_cast<int>(presentation::ItemBadge::None));
  QCOMPARE(idx.data(presentation::StatusRole).toInt(), static_cast<int>(presentation::ItemStatus::Normal));
  QCOMPARE(idx.data(presentation::StatusTextRole).toString(), QStringLiteral("Configured"));
  auto tip = idx.data(Qt::ToolTipRole).toString();
  QVERIFY2(tip.contains(QStringLiteral("Current session: Excluded\nNext session: Unknown")), qPrintable(tip));
  QVERIFY(!tip.contains(QStringLiteral("Not excluded")));
  QVERIFY(!tip.contains(QStringLiteral("Pending change:")));

  // Selecting Remove on Current=true, Next=unknown records an explicit disable
  // (symmetric with enabling an unknown Next), and Restore cleanly cancels it.
  const QVector<Model::Selection> tscalSelection{{QString{}, Model::PersistenceItem::Tscal}};
  QVERIFY(model.removeSelection(tscalSelection));
  QCOMPARE(model.pendingPersistTSCAL(), std::optional<bool>{false});
  idx = model.index(0);
  QCOMPARE(idx.data(presentation::BadgeRole).toInt(), static_cast<int>(presentation::ItemBadge::Remove));
  QCOMPARE(idx.data(presentation::StatusRole).toInt(), static_cast<int>(presentation::ItemStatus::Removed));
  tip = idx.data(Qt::ToolTipRole).toString();
  QVERIFY2(tip.contains(QStringLiteral("Pending change: Remove")), qPrintable(tip));
  QVERIFY(model.restoreSelection(tscalSelection));
  QVERIFY(!model.pendingPersistTSCAL().has_value());
  idx = model.index(0);
  QCOMPARE(idx.data(presentation::BadgeRole).toInt(), static_cast<int>(presentation::ItemBadge::None));
  QCOMPARE(idx.data(presentation::StatusRole).toInt(), static_cast<int>(presentation::ItemStatus::Normal));

  // Reverse: Current=unknown, Next=true: also neutral (not Added).
  editor->setPersistBaseline(false, false, std::nullopt, true);
  QCOMPARE(model.rowCount(), 1);
  idx = model.index(0);
  QCOMPARE(idx.data(presentation::BadgeRole).toInt(), static_cast<int>(presentation::ItemBadge::None));
  QCOMPARE(idx.data(presentation::StatusRole).toInt(), static_cast<int>(presentation::ItemStatus::Normal));
  tip = idx.data(Qt::ToolTipRole).toString();
  QVERIFY2(tip.contains(QStringLiteral("Current session: Unknown\nNext session: Excluded")), qPrintable(tip));
  QVERIFY(!tip.contains(QStringLiteral("Not excluded")));

  // Both unknown: appears directly as an Unknown row; user can enable -> Add badge,
  // or remove -> Pending removal, with Unknown baseline tooltip.
  editor->setPersistBaseline(false, false, std::nullopt, std::nullopt);
  QCOMPARE(model.rowCount(), 1);
  idx = model.index(0);
  QCOMPARE(idx.data(presentation::BadgeRole).toInt(), static_cast<int>(presentation::ItemBadge::None));
  QCOMPARE(idx.data(presentation::StatusTextRole).toString(), QStringLiteral("Unknown"));
  model.enablePersistence(Model::PersistenceItem::Tscal);
  QCOMPARE(model.rowCount(), 1);
  idx = model.index(0);
  QCOMPARE(idx.data(presentation::BadgeRole).toInt(), static_cast<int>(presentation::ItemBadge::Add));
  QCOMPARE(idx.data(presentation::StatusRole).toInt(), static_cast<int>(presentation::ItemStatus::Added));
  tip = idx.data(Qt::ToolTipRole).toString();
  QVERIFY2(tip.contains(QStringLiteral("Current session: Unknown\nNext session: Unknown")), qPrintable(tip));
  QVERIFY2(tip.contains(QStringLiteral("Pending change: Add")), qPrintable(tip));
}

void ExclusionListViewModelTests::persistenceRowsKeepTheirIdentityWhenLabelsCoincide() {
  class Translator final : public QTranslator {
   public:
    bool isEmpty() const override { return false; }
    QString translate(const char* context, const char* source, const char*, int) const override {
      if (QByteArrayView(context) == "uwf" &&
          (QByteArrayView(source) == "Domain Secret Key persistence" || QByteArrayView(source) == "Terminal Services license persistence"))
        return QStringLiteral("HKLM\\Software\\Vendor");
      return {};
    }
  } translator;
  QVERIFY(QCoreApplication::installTranslator(&translator));
  const auto restore = qScopeGuard([&] { QCoreApplication::removeTranslator(&translator); });
  using Model = presentation::ExclusionListViewModel;
  auto editor = std::make_shared<app::ExclusionEditor>(app::ExclusionEditor::Kind::Registry);
  Model model(editor);
  const auto path = QStringLiteral("HKLM\\Software\\Vendor");
  editor->setBaseline({path}, {path});
  editor->setPersistBaseline(true, true, true, true);
  QCOMPARE(model.rowCount(), 3);
  QSet<int> switches;
  int realPaths = 0;
  for (int i = 0; i < model.rowCount(); ++i) {
    const auto index = model.index(i);
    QCOMPARE(index.data().toString(), path);
    const auto identity = index.data(presentation::PersistenceRole);
    if (identity.isValid()) {
      QVERIFY(index.data(presentation::PathRole).toString().isEmpty());
      switches.insert(identity.toInt());
    } else {
      QCOMPARE(index.data(presentation::PathRole).toString(), path);
      ++realPaths;
    }
  }
  QCOMPARE(realPaths, 1);
  QCOMPARE(switches, (QSet<int>{static_cast<int>(Model::PersistenceItem::DomainSecretKey), static_cast<int>(Model::PersistenceItem::Tscal)}));
}

void ExclusionListViewModelTests::exclusionKindsResolveAgainstTheSelectedVolume() {
  const QString folder = QStringLiteral("Z:\\Data\\folder.with.dot");
  const QString file = QStringLiteral("Z:\\Data\\extensionless");
  auto browser = std::make_shared<test::application::ReadOnlyFileBrowser>();
  browser->entries.emplace(
      folder, app::FileBrowserEntry{.path = folder, .name = QStringLiteral("folder.with.dot"), .directory = true, .size = 0, .modified = {}, .exists = true});
  browser->entries.emplace(
      file, app::FileBrowserEntry{.path = file, .name = QStringLiteral("extensionless"), .directory = false, .size = 0, .modified = {}, .exists = true});
  auto editor = std::make_shared<app::ExclusionEditor>(app::ExclusionEditor::Kind::File, app::ExclusionEditorDependencies{.files = browser});
  presentation::ExclusionListViewModel model(editor);
  editor->setDriveLetter(QStringLiteral("Z:"));
  editor->setBaseline({folder.mid(2), file.mid(2)}, {folder.mid(2), file.mid(2)});
  QCOMPARE(model.rowCount(), 2);
  QStringList observedPaths;
  for (int row = 0; row < model.rowCount(); ++row) {
    const auto index = model.index(row);
    const auto absolutePath = model.absoluteFilePath(index.data(presentation::PathRole).toString());
    QVERIFY(absolutePath == folder || absolutePath == file);
    observedPaths.append(absolutePath);
    QTRY_COMPARE(index.data(presentation::IconResourceRole).toString(),
                 absolutePath == folder ? QStringLiteral(":/icons/folder.svg") : QStringLiteral(":/icons/file.svg"));
  }
  QVERIFY(observedPaths.contains(folder));
  QVERIFY(observedPaths.contains(file));
  QVERIFY(browser->inspections.contains(folder));
  QVERIFY(browser->inspections.contains(file));
  QVERIFY(std::ranges::all_of(browser->inspections, [&](const auto& path) { return path == folder || path == file; }));
}

void ExclusionListViewModelTests::fileMetadataReadsAreAsyncAndReusedAcrossDraftEdits() {
  auto browser = std::make_shared<ObservedFileBrowser>(QThread::currentThread());
  auto editor = std::make_shared<app::ExclusionEditor>(app::ExclusionEditor::Kind::File, app::ExclusionEditorDependencies{.files = browser});
  editor->setDriveLetter(QStringLiteral("Z:"));
  presentation::ExclusionListViewModel model(editor);
  QSignalSpy resets(&model, &QAbstractItemModel::modelReset);
  QSignalSpy pending(editor.get(), &app::ExclusionEditor::pendingChanged);
  constexpr int count = 100;
  {
    const auto batch = editor->beginBatch();
    for (int i = 0; i < count; ++i) QCOMPARE(editor->importAdd(QStringLiteral("Z:\\Data\\folder%1.ext").arg(i)), app::ExclusionImportOutcome::Applied);
    QCOMPARE(resets.size(), 0);
  }
  QCOMPARE(resets.size(), 1);
  QCOMPARE(pending.size(), 1);
  QCOMPARE(model.rowCount(), count);
  QCOMPARE(browser->inspections.load(), 0);
  QTRY_COMPARE(model.index(0).data(presentation::IconResourceRole).toString(), QStringLiteral(":/icons/folder.svg"));
  QCOMPARE(browser->inspections.load(), count);
  QCOMPARE(browser->receiverInspections.load(), 0);
  const auto path = model.index(0).data(presentation::PathRole).toString();
  QCOMPARE(editor->importRemove(path), app::ExclusionImportOutcome::Applied);
  QCOMPARE(editor->importAdd(path), app::ExclusionImportOutcome::Applied);
  QCoreApplication::processEvents();
  QCOMPARE(browser->inspections.load(), count);

  // Menu admission reuses the confirmed observation. Execution owns revalidation.
  editor->setCommitEnabled(true);
  browser->exists = false;
  QCOMPARE(model.fileCommitState(path).kind, app::ExclusionEditor::FileEntryKind::Directory);
  QVERIFY(model.fileCommitState(path).enabled);
  QCOMPARE(browser->inspections.load(), count);
  QCOMPARE(browser->receiverInspections.load(), 0);
}

void ExclusionListViewModelTests::fileMetadataFromAnOldBaselineCannotReplaceTheCurrentObservation() {
  auto browser = std::make_shared<ObservedFileBrowser>(QThread::currentThread());
  auto gate = browser->firstRead = std::make_shared<test::WorkerGate>();
  const auto unblock = qScopeGuard([gate] { gate->release(); });
  auto editor = std::make_shared<app::ExclusionEditor>(app::ExclusionEditor::Kind::File, app::ExclusionEditorDependencies{.files = browser});
  editor->setDriveLetter(QStringLiteral("Z:"));
  presentation::ExclusionListViewModel model(editor);
  const QString path = QStringLiteral("Z:\\Data\\extensionless");
  editor->setBaseline({path}, {path});
  QTRY_COMPARE(gate->started.load(), 1);
  browser->directory = false;
  editor->setBaseline({path}, {path});
  QTRY_COMPARE(model.index(0).data(presentation::IconResourceRole).toString(), QStringLiteral(":/icons/file.svg"));
  gate->release();
  QVERIFY(QThreadPool::globalInstance()->waitForDone(2000));
  QCoreApplication::processEvents();
  QCOMPARE(model.index(0).data(presentation::IconResourceRole).toString(), QStringLiteral(":/icons/file.svg"));
  QCOMPARE(browser->inspections.load(), 2);
  QCOMPARE(browser->receiverInspections.load(), 0);
}

void ExclusionListViewModelTests::configurationImportsPublishOneExclusionSnapshotPerTarget() {
  presentation::ConfigurationViewModel configuration(0);
  auto volume = configuration.addVolume(disk(), true);
  auto baseline = snapshot();
  baseline.current.persistDomainSecretKey = baseline.next.persistDomainSecretKey = false;
  baseline.current.persistTSCAL = baseline.next.persistTSCAL = false;
  configuration.resetSnapshot(baseline);
  QSignalSpy fileResets(volume->files().get(), &QAbstractItemModel::modelReset);
  QSignalSpy registryResets(volume->registry().get(), &QAbstractItemModel::modelReset);
  QString text;
  constexpr int count = 100;
  for (int i = 0; i < count; ++i)
    text += QStringLiteral("uwfmgr file add-exclusion C:\\Data\\file%1.txt\nuwfmgr registry add-exclusion HKLM\\SOFTWARE\\Batch\\Key%1\n").arg(i);
  QList<app::UwfmgrCommand> commands;
  for (const auto& command : app::parseUwfmgrText(text.toStdString())) commands.append(command);
  const auto report = configuration.editSession().importCommands(commands);
  QCOMPARE(report.size(), count * 2);
  QVERIFY(std::ranges::all_of(report, [](const auto& row) { return row.status == app::ImportResult::Status::Success; }));
  QCOMPARE(fileResets.size(), 1);
  QCOMPARE(registryResets.size(), 1);
  QCOMPARE(volume->files()->rowCount(), count);
  QCOMPARE(volume->registry()->rowCount(), count);
}

void ExclusionListViewModelTests::registryProtectionRefreshesWhenStagingChanges_data() {
  QTest::addColumn<QStringList>("configured");
  const auto full = QString::fromStdString(std::string(app::kFileStagingRegistryRoot));
  const auto shortKey = QStringLiteral("HKLM") + full.mid(QStringLiteral("HKEY_LOCAL_MACHINE").size());
  QTest::newRow("long-hive") << QStringList{full};
  QTest::newRow("short-hive") << QStringList{shortKey};
  QTest::newRow("both-hives") << QStringList{full, shortKey};
}

void ExclusionListViewModelTests::registryProtectionRefreshesWhenStagingChanges() {
  QFETCH(QStringList, configured);
  presentation::ConfigurationViewModel model(16384);
  auto state = snapshot();
  state.current.registryExclusions.clear();
  for (const auto& key : configured) state.current.registryExclusions.push_back(key.toStdString());
  state.next.registryExclusions = state.current.registryExclusions;
  auto volume = model.addVolume(disk(), true);
  model.resetSnapshot(state);
  bool savedEntries = false;
  volume->registry()->editor()->setFileStagingDataProbe([&] { return savedEntries; });
  for (const auto& key : configured) QCOMPARE(volume->registry()->editor()->importRemove(key), app::ExclusionImportOutcome::Applied);
  QVERIFY(!model.editSession().pendingChanges().removeRegistryExclusions.empty());
  savedEntries = true;
  model.refreshStagingConstraints();
  QVERIFY(model.editSession().pendingChanges().removeRegistryExclusions.empty());
  QVERIFY(volume->registry()->draft().removed().isEmpty());
}

void ExclusionListViewModelTests::failedProbeProtectsTheWholeSelection() {
  auto editor = std::make_shared<app::ExclusionEditor>(app::ExclusionEditor::Kind::Registry);
  presentation::ExclusionListViewModel model(editor);
  const QString root = QString::fromStdString(std::string(app::kFileStagingRegistryRoot));
  const QString other = QStringLiteral("HKLM\\SOFTWARE\\Vendor");
  editor->setBaseline({root, other}, {root, other});
  editor->setFileStagingDataProbe([]() -> bool { throw std::runtime_error("mock storage failure"); });
  const QVector<presentation::ExclusionListViewModel::Selection> selection{{root, std::nullopt}, {other, std::nullopt}};
  QVERIFY(!model.removeSelection(selection));
  QVERIFY(model.pendingRemoved().isEmpty());
}

void ExclusionListViewModelTests::exclusionCaseAndReversalSemanticsRemainStable() {
  auto editor = std::make_shared<app::ExclusionEditor>(app::ExclusionEditor::Kind::Registry);
  presentation::ExclusionListViewModel model(editor);
  editor->setBaseline({}, {QStringLiteral("HKLM\\SOFTWARE\\Vendor")});
  QCOMPARE(editor->importRemove(QStringLiteral("hklm\\software\\vendor")), app::ExclusionImportOutcome::Applied);
  QCOMPARE(model.pendingRemoved().size(), 1);
  QCOMPARE(editor->importAdd(QStringLiteral("HKLM\\SOFTWARE\\VENDOR")), app::ExclusionImportOutcome::Applied);
  QVERIFY(model.pendingRemoved().isEmpty());
  QVERIFY(model.pendingAdded().isEmpty());
  const QString path = model.draft().next().constFirst();
  editor->setPersistBaseline(true, true, true, true);
  const QVector<presentation::ExclusionListViewModel::Selection> selected{{path, std::nullopt},
                                                                          {QString(), presentation::ExclusionListViewModel::PersistenceItem::DomainSecretKey},
                                                                          {QString(), presentation::ExclusionListViewModel::PersistenceItem::Tscal}};
  QVERIFY(model.removeSelection(selected));
  QCOMPARE(model.pendingRemoved().size(), 1);
  QCOMPARE(model.pendingPersistDomainSecretKey(), std::optional<bool>(false));
  QCOMPARE(model.pendingPersistTSCAL(), std::optional<bool>(false));
  model.setReadOnly(true);
  QVERIFY(!model.restoreSelection(selected));
  QCOMPARE(model.pendingRemoved().size(), 1);
  model.setReadOnly(false);
  QVERIFY(model.restoreSelection(selected));
  QVERIFY(model.pendingRemoved().isEmpty());
  QVERIFY(!model.pendingPersistDomainSecretKey().has_value());
  QVERIFY(!model.pendingPersistTSCAL().has_value());

  // Unobserved Next persistence (e.g. CSP-only DomainSecretKey or WinPE/Native TSCAL)
  // appears directly as a list row so disabling uses normal row removal rather than
  // stuffing Disable actions into the Add menu.
  editor->setPersistBaseline(true, std::nullopt, std::nullopt, std::nullopt);
  QVERIFY(editor->canEnablePersistence(app::ExclusionEditor::PersistenceItem::DomainSecretKey));
  QVERIFY(model.removeSelection({{QString(), presentation::ExclusionListViewModel::PersistenceItem::DomainSecretKey}}));
  QCOMPARE(model.pendingPersistDomainSecretKey(), std::optional<bool>(false));

  editor->setPersistBaseline(false, std::nullopt, false, false);
  bool foundUnknownRow = false;
  for (int row = 0; row < model.rowCount(); ++row) {
    const auto idx = model.index(row, 0);
    const auto persistence = idx.data(presentation::PersistenceRole);
    if (persistence.isValid() && persistence.toInt() == static_cast<int>(presentation::ExclusionListViewModel::PersistenceItem::DomainSecretKey)) {
      foundUnknownRow = true;
      QCOMPARE(idx.data(presentation::StatusTextRole).toString(), QStringLiteral("Unknown"));
    }
  }
  QVERIFY(foundUnknownRow);
  QVERIFY(model.removeSelection({{QString(), presentation::ExclusionListViewModel::PersistenceItem::DomainSecretKey}}));
  QCOMPARE(model.pendingPersistDomainSecretKey(), std::optional<bool>(false));
  QVERIFY(model.restoreSelection({{QString(), presentation::ExclusionListViewModel::PersistenceItem::DomainSecretKey}}));
  QVERIFY(!model.pendingPersistDomainSecretKey().has_value());
}

void ExclusionListViewModelTests::stagingRegistryTooltipExplainsTheDependencyWithoutChangingRemovalRules() {
  auto editor = std::make_shared<app::ExclusionEditor>(app::ExclusionEditor::Kind::Registry);
  presentation::ExclusionListViewModel model(editor);
  const QString root = QStringLiteral("hklm\\software\\hsingyun\\uwf manager");
  const QString sibling = root + QStringLiteral(" Backup");
  editor->setBaseline({}, {root, sibling});
  const QString dependency = QStringLiteral("File staging relies on this registry exclusion to preserve its list across restarts.");
  bool required = true;
  editor->setFileStagingDataProbe([&] { return required; });
  for (int row = 0; row < model.rowCount(); ++row) {
    const auto index = model.index(row, 0);
    const bool stagingRoot = index.data(presentation::PathRole).toString().endsWith(QStringLiteral("uwf manager"));
    QCOMPARE(index.data(presentation::RequiredRole).toBool(), stagingRoot);
    QCOMPARE(index.data(Qt::ToolTipRole).toString().contains(dependency), stagingRoot);
    QCOMPARE(index.data(presentation::BadgeRole).toInt(), static_cast<int>(presentation::ItemBadge::Add));
  }
  QVERIFY(!model.canRemoveSelection({root}));
  QVERIFY(model.canRemoveSelection({sibling}));
  required = false;
  editor->refreshFileStagingConstraints();
  QVERIFY(model.canRemoveSelection({root}));
  QCOMPARE(editor->importRemove(root), app::ExclusionImportOutcome::Applied);
  for (int row = 0; row < model.rowCount(); ++row) {
    const auto index = model.index(row, 0);
    if (!index.data(presentation::PathRole).toString().endsWith(QStringLiteral("uwf manager"))) continue;
    QCOMPARE(index.data(presentation::RequiredRole).toBool(), false);
    QCOMPARE(index.data(presentation::StatusTextRole).toString(), QStringLiteral("Pending removal"));
    QVERIFY(!index.data(Qt::ToolTipRole).toString().contains(dependency));
  }
}

void ExclusionListViewModelTests::configuredExclusionSpellingsKeepSeparateSessionStates_data() {
  QTest::addColumn<bool>("registry");
  QTest::addColumn<QString>("current");
  QTest::addColumn<QString>("next");
  for (const bool registry : {false, true}) {
    const auto root = registry ? QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\Identity\\") : QStringLiteral("Z:\\Data\\");
    QTest::newRow(registry ? "registry-non-ascii" : "file-non-ascii") << registry << root + QChar(0x00c4) << root + QChar(0x00e4);
  }
  QTest::newRow("registry-hive-aliases") << true << QStringLiteral("HKLM\\SOFTWARE\\Identity") << QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\Identity");
  QTest::newRow("file-trailing-separator") << false << QStringLiteral("Z:\\Data\\Identity") << QStringLiteral("Z:\\Data\\Identity\\");
}

void ExclusionListViewModelTests::configuredExclusionSpellingsKeepSeparateSessionStates() {
  QFETCH(bool, registry);
  QFETCH(QString, current);
  QFETCH(QString, next);
  using Model = presentation::ExclusionListViewModel;
  auto editor = std::make_shared<app::ExclusionEditor>(registry ? Model::Kind::Registry : Model::Kind::File);
  Model model(editor);
  editor->setDriveLetter(QStringLiteral("Z:"));
  editor->setBaseline({current}, {next});
  QCOMPARE(model.rowCount(), 2);
  for (int row = 0; row < model.rowCount(); ++row) {
    const auto item = model.index(row, 0);
    const auto path = item.data(presentation::PathRole).toString();
    QVERIFY(path == current || path == next);
    QCOMPARE(item.data(presentation::BadgeRole).toInt(), static_cast<int>(path == current ? presentation::ItemBadge::Remove : presentation::ItemBadge::Add));
  }
  QCOMPARE(editor->importAdd(current), Model::ImportOutcome::Applied);
  QCOMPARE(editor->importRemove(next), Model::ImportOutcome::Applied);
  QCOMPARE(model.pendingAdded(), QStringList{current});
  QCOMPARE(model.pendingRemoved(), QStringList{next});
  QCOMPARE(model.rowCount(), 2);
}

void ExclusionListViewModelTests::fileExclusionsRequireTheFinalNextRegistration_data() {
  QTest::addColumn<FileTargetRegistration>("registration");
  QTest::addColumn<FileAdditionSource>("source");
  QTest::addColumn<FileProtectionDraft>("protectionDraft");
  for (const auto [registration, name] : {std::pair{FileTargetRegistration::Absent, "absent"}, std::pair{FileTargetRegistration::CurrentOnly, "current-only"},
                                          std::pair{FileTargetRegistration::Next, "next"}})
    for (const auto [source, sourceName] : {std::pair{FileAdditionSource::Selected, "selected"}, std::pair{FileAdditionSource::Imported, "imported"},
                                            std::pair{FileAdditionSource::RestoreCurrent, "restore-current"}}) {
      if (source == FileAdditionSource::RestoreCurrent && registration != FileTargetRegistration::CurrentOnly) continue;
      for (const auto [draft, draftName] : {std::pair{FileProtectionDraft::Unchanged, "unchanged"}, std::pair{FileProtectionDraft::Protect, "protect"},
                                            std::pair{FileProtectionDraft::WithdrawProtect, "withdraw-protect"}})
        QTest::newRow(qUtf8Printable(QStringLiteral("%1/%2/%3").arg(name, sourceName, draftName))) << registration << source << draft;
    }
}

void ExclusionListViewModelTests::fileExclusionsRequireTheFinalNextRegistration() {
  QFETCH(FileTargetRegistration, registration);
  QFETCH(FileAdditionSource, source);
  QFETCH(FileProtectionDraft, protectionDraft);
  constexpr auto volumeId = "11111111-2222-3333-4444-555555555555";
  auto physical = disk();
  physical.volumeName = "Volume{" + std::string(volumeId) + '}';
  uwf::simulation::FakeUwfBackend::State initial;
  initial.runtime.host.physicalVolumes[volumeId] = {physical.physical.fixedMedia.value_or(false), core::canRegisterVolume(physical)};
  initial.runtime.host.fileMaintenancePrefixes[volumeId] = physical.driveLetter;
  const auto backend = std::make_shared<uwf::simulation::FakeUwfBackend>(std::move(initial));
  const auto system = uwf::simulation::makeSimulatedUwf(backend);
  const auto path = source == FileAdditionSource::RestoreCurrent ? QStringLiteral("C:\\Legacy\\data.bin") : QStringLiteral("C:\\Data\\fixture.bin");
  if (registration != FileTargetRegistration::Absent) {
    (void)compat::call(*system, compat::AddVolume{volumeId, "C:"});
    (void)compat::call(*system, compat::SetVolume{volumeId, compat::VolumeProperty::Protected, true});
    (void)compat::call(*system, compat::EditFileExclusion{volumeId, "\\Legacy\\data.bin", compat::ExclusionAction::Add});
    (void)compat::call(*system, compat::SetBoolean{compat::BooleanProperty::FilterEnabled, true});
    backend->simulateRestart();
    QVERIFY(system->refreshState().succeeded());
    if (registration == FileTargetRegistration::CurrentOnly)
      (void)compat::call(*system, compat::RemoveVolume{volumeId});
    else
      (void)compat::call(*system, compat::SetVolume{volumeId, compat::VolumeProperty::Protected, false});
  }
  const auto before = backend->snapshot();
  const auto baseline = app::publishedUwfSnapshot(system->state(), app::UwfCapability::Available, true, {});

  presentation::ConfigurationViewModel configuration(0);
  const auto volume = configuration.addVolume(physical, false);
  configuration.resetSnapshot(baseline);
  const auto files = volume->files();
  const bool registered = registration == FileTargetRegistration::Next;
  QCOMPARE(files->canAdd(), registered);
  if (!registered) QCOMPARE(files->additionHint(), QStringLiteral("Enable volume protection in this draft before adding file exclusions."));
  if (source == FileAdditionSource::RestoreCurrent) {
    QCOMPARE(files->rowCount(), 1);
    QVERIFY(!files->canRestoreSelection({{path, std::nullopt}}));
  }
  if (protectionDraft != FileProtectionDraft::Unchanged) QVERIFY(volume->status()->editProtection(true));
  const bool addAllowed = registered || protectionDraft != FileProtectionDraft::Unchanged;
  QCOMPARE(files->canAdd(), addAllowed);
  if (source == FileAdditionSource::Selected) {
    const auto result = files->addSelectedPath(path);
    QCOMPARE(result.outcome, addAllowed ? app::ExclusionImportOutcome::Applied : app::ExclusionImportOutcome::RejectedMissingVolume);
    if (!addAllowed) QCOMPARE(result.reason, files->additionHint());
  } else if (source == FileAdditionSource::Imported) {
    const auto text = std::string("uwfmgr.exe file add-exclusion ") + path.toStdString();
    QList<app::UwfmgrCommand> commands;
    for (const auto& command : app::parseUwfmgrText(text)) commands.append(command);
    const auto report = configuration.editSession().importCommands(commands);
    QCOMPARE(report.size(), 1);
    QCOMPARE(report.front().status, addAllowed ? app::ImportResult::Status::Success : app::ImportResult::Status::Failed);
    if (!addAllowed) QCOMPARE(report.front().detail, files->additionHint());
  } else {
    QCOMPARE(files->canRestoreSelection({{path, std::nullopt}}), addAllowed);
    QCOMPARE(files->restoreSelection({{path, std::nullopt}}), addAllowed);
  }
  QCOMPARE(files->pendingAdded(), addAllowed ? QStringList{path} : QStringList{});
  if (protectionDraft == FileProtectionDraft::WithdrawProtect) QVERIFY(volume->status()->editProtection(false));
  const bool targetAvailable = registered || protectionDraft == FileProtectionDraft::Protect;
  QCOMPARE(files->canAdd(), targetAvailable);
  QCOMPARE(files->pendingAdded(), addAllowed ? QStringList{path} : QStringList{});  // Preserve invalid user intent for correction.
  const auto plan = app::planConfiguration(configuration.editSession().pendingChanges(), baseline);
  const auto repository = app::uwfConfigurationRepository(system);
  const auto actions = std::make_shared<app::ConfigurationExecutor>(repository);
  presentation::ApplyPlanViewModel review(plan, actions, [](const QString&, const QString&) { return app::TextFileWriteResult{}; });
  backend->clearTrace();
  const bool conflict = addAllowed && !targetAvailable;
  QCOMPARE(review.canApply(), !conflict && plan.count() != 0);
  QCOMPARE(review.canExport(), !conflict && plan.count() != 0);
  QCOMPARE(review.canExport(presentation::ApplyPlanViewModel::ScriptScope::NextConfiguration), !conflict);
  if (conflict) {
    QCOMPARE(review.warning(), QStringLiteral("Enable volume protection in this draft before adding file exclusions."));
    QVERIFY_THROWS_EXCEPTION(std::invalid_argument, static_cast<void>(actions->prepareApply(plan)));
    const auto direct = repository->prepareSettings(app::ConfigurationSettingsPhase{.settings = plan.changes}, plan.snapshot.next.volumes);
    const auto skipped = direct();
    QCOMPARE(skipped.dependencySkippedOperations(), 1);
    QCOMPARE(skipped.succeededOperations(), 0);
    QCOMPARE(skipped.failedOperations(), 0);
    QCOMPARE(skipped.writeEffect(), app::WriteEffect::None);
    QVERIFY_THROWS_EXCEPTION(std::invalid_argument, static_cast<void>(app::configurationChangeScript(plan)));
    QVERIFY(backend->trace().empty());
    QVERIFY(backend->snapshot() == before);

    return;
  }
  const auto result = actions->apply(plan);
  QCOMPARE(result.failedOperations(), 0);

  const auto trace = backend->trace();
  const bool createsVolume = !registered && protectionDraft == FileProtectionDraft::Protect;
  QCOMPARE(std::ranges::count_if(trace, [](const auto& entry) { return std::holds_alternative<compat::AddVolume>(entry.request); }), createsVolume ? 1 : 0);
  if (!createsVolume)
    for (const auto& entry : trace) QVERIFY(compat::isWrite(entry.request));
  auto expected = before;
  if (protectionDraft == FileProtectionDraft::Protect) {
    if (!registered)
      expected.next.volumes.emplace(volumeId, uwf::simulation::FakeUwfBackend::VolumeConfiguration{
                                                  .volume = {volumeId, "C:", true, true, std::nullopt}, .fileExclusions = {}, .swapfileSize = 0});
    else
      expected.next.volumes.at(volumeId).volume.protectedVolume = true;
  }
  if (addAllowed) expected.next.volumes.at(volumeId).fileExclusions.push_back(app::toUwfFilePath(path.toStdString(), "C:"));
  QVERIFY(backend->snapshot() == expected);
  QVERIFY(backend->snapshot().current == before.current);
  if (addAllowed && !registered) {
    const auto script = app::configurationChangeScript(plan);
    auto commands = app::parseUwfmgrText(app::renderConfigurationScript(script));
    std::erase_if(commands, [](const auto& command) { return command.parseError == app::ParseError::Comment; });
    QCOMPARE(commands.size(), std::size_t{2});
    QCOMPARE(commands[0].parseError, app::ParseError::None);
    QCOMPARE(commands[0].kind, app::UwfmgrKind::VolumeProtect);
    QCOMPARE(commands[0].args, std::vector<std::string>{"C:"});
    QVERIFY(!commands[0].requiresPrevious);
    QCOMPARE(commands[1].parseError, app::ParseError::None);
    QCOMPARE(commands[1].kind, app::UwfmgrKind::FileAddExclusion);
    QCOMPARE(commands[1].args, std::vector<std::string>{path.toStdString()});
    QVERIFY(commands[1].requiresPrevious);
  }
}

void ExclusionListViewModelTests::fileExclusionImportMaintainsCaseInsensitiveDeltas() {
  using Outcome = app::ExclusionImportOutcome;
  auto editor = std::make_shared<app::ExclusionEditor>(app::ExclusionEditor::Kind::File);
  presentation::ExclusionListViewModel list(editor);
  editor->setDriveLetter(QStringLiteral("Z:"));
  editor->setBaseline({QStringLiteral("Z:\\Current")}, {QStringLiteral("Z:\\Keep"), QStringLiteral("Z:\\Remove")});

  QCOMPARE(editor->importAdd(QStringLiteral("z:\\New Folder")), Outcome::Applied);
  QCOMPARE(list.pendingAdded(), QStringList({QStringLiteral("z:\\New Folder")}));
  QCOMPARE(editor->importAdd(QStringLiteral("Z:\\NEW FOLDER")), Outcome::NoOp);
  QCOMPARE(editor->importRemove(QStringLiteral("Z:\\new folder")), Outcome::Applied);
  QVERIFY(list.pendingAdded().isEmpty());

  QCOMPARE(editor->importRemove(QStringLiteral("z:\\remove")), Outcome::Applied);
  // Lookup is case-insensitive; the operation retains the observed source
  // spelling so grouping an address alias never replaces the stored pattern.
  QCOMPARE(list.pendingRemoved(), QStringList({QStringLiteral("Z:\\Remove")}));
  QCOMPARE(editor->importRemove(QStringLiteral("Z:\\REMOVE")), Outcome::NoOp);
  QCOMPARE(editor->importAdd(QStringLiteral("Z:\\Remove")), Outcome::Applied);
  QVERIFY(list.pendingRemoved().isEmpty());

  editor->resetPending();
  QVERIFY(list.pendingAdded().isEmpty());
  QVERIFY(list.pendingRemoved().isEmpty());
  // A Current-only exclusion still needs an explicit Next addition.
  QCOMPARE(editor->importAdd(QStringLiteral("z:\\current")), Outcome::Applied);
  QCOMPARE(list.pendingAdded(), QStringList({QStringLiteral("z:\\current")}));
  QCOMPARE(editor->importAdd(QStringLiteral("Z:\\CURRENT")), Outcome::NoOp);
  QCOMPARE(editor->importRemove(QStringLiteral("Z:\\Current")), Outcome::Applied);
  QVERIFY(list.pendingAdded().isEmpty());
}

void ExclusionListViewModelTests::fileExclusionImportRejectsWrongVolumeAndUwfBlacklist() {
  using Outcome = app::ExclusionImportOutcome;
  auto editor = std::make_shared<app::ExclusionEditor>(app::ExclusionEditor::Kind::File);
  presentation::ExclusionListViewModel list(editor);
  editor->setDriveLetter(QStringLiteral("Z:"));
  editor->setBaseline({}, {});

  QCOMPARE(editor->importAdd(QStringLiteral("Y:\\Data")), Outcome::RejectedNotOnVolume);
  QCOMPARE(editor->importAdd(QStringLiteral("Z:")), Outcome::RejectedForbidden);
  QCOMPARE(editor->importAdd(QStringLiteral("Z:\\pagefile.sys")), Outcome::RejectedForbidden);
  QCOMPARE(editor->importAdd(QStringLiteral("Z:\\Data\\Cache")), Outcome::Applied);
  QCOMPARE(list.pendingAdded(), QStringList({QStringLiteral("Z:\\Data\\Cache")}));
}

void ExclusionListViewModelTests::registryExclusionImportsFollowTheEditingPolicy() {
  using Outcome = app::ExclusionImportOutcome;
  auto editor = std::make_shared<uwf::app::ExclusionEditor>(uwf::app::ExclusionEditor::Kind::Registry);
  presentation::ExclusionListViewModel list(editor);
  const QString stagingRoot = QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\HsingYun\\UWF Manager");
  editor->setBaseline({}, {QStringLiteral("HKLM\\SYSTEM\\Existing"), stagingRoot});

  QCOMPARE(editor->importAdd(QStringLiteral("hklm\\software\\Vendor\\Product")), Outcome::Applied);
  QCOMPARE(list.pendingAdded(), QStringList({QStringLiteral("hklm\\software\\Vendor\\Product")}));
  QCOMPARE(editor->importAdd(QStringLiteral("HKLM\\SOFTWARE\\VENDOR\\PRODUCT")), Outcome::NoOp);
  QCOMPARE(editor->importAdd(QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\VENDOR\\PRODUCT")), Outcome::Applied);
  QCOMPARE(list.pendingAdded().size(), 2);
  QCOMPARE(editor->importAdd(QStringLiteral("HKCU\\Software\\Vendor")), Outcome::RejectedForbidden);
  QCOMPARE(editor->importAdd(QStringLiteral("HKLM\\SECURITY\\Policy\\Secrets\\$MACHINE.ACC")), Outcome::RejectedForbidden);

  QCOMPARE(editor->importRemove(QStringLiteral("hklm\\system\\existing")), Outcome::Applied);
  QCOMPARE(list.pendingRemoved(), QStringList({QStringLiteral("hklm\\system\\existing")}));

  bool stagingHasData = true;
  editor->setFileStagingDataProbe([&stagingHasData] { return stagingHasData; });
  QCOMPARE(editor->importRemove(stagingRoot), Outcome::RejectedRequired);
  QCOMPARE(list.pendingRemoved(), QStringList({QStringLiteral("hklm\\system\\existing")}));

  // Staging data cancels the pending dependency removal; clearing staging does not restore that intent.
  stagingHasData = false;
  QCOMPARE(editor->importRemove(stagingRoot), Outcome::Applied);
  QVERIFY(list.pendingRemoved().contains(stagingRoot, Qt::CaseInsensitive));
  stagingHasData = true;
  editor->refreshFileStagingConstraints();
  QVERIFY(!list.pendingRemoved().contains(stagingRoot, Qt::CaseInsensitive));
  stagingHasData = false;
  QVERIFY(!list.pendingRemoved().contains(stagingRoot, Qt::CaseInsensitive));
  editor->setBaseline({QStringLiteral("HKLM\\SOFTWARE\\Current")}, {});
  QCOMPARE(editor->importAdd(QStringLiteral("hklm\\software\\current")), Outcome::Applied);
  QCOMPARE(list.pendingAdded(), QStringList({QStringLiteral("hklm\\software\\current")}));
}

void ExclusionListViewModelTests::unknownTscalCanBeDisabledAndCoveredRemovalExplainsNextCoverage() {
  using Item = presentation::ExclusionListViewModel::PersistenceItem;
  auto registryEditor = std::make_shared<app::ExclusionEditor>(app::ExclusionEditor::Kind::Registry);
  presentation::ExclusionListViewModel registry(registryEditor);
  registryEditor->setPersistBaseline(false, false, std::nullopt, std::nullopt);
  QCOMPARE(registry.rowCount(), 1);
  QCOMPARE(registry.index(0, 0).data(presentation::StatusTextRole).toString(), QStringLiteral("Unknown"));
  QVERIFY(registry.removeSelection({{QString(), Item::Tscal}}));
  QCOMPARE(registry.pendingPersistTSCAL(), std::optional<bool>{false});
  QCOMPARE(registry.index(0, 0).data(presentation::StatusTextRole).toString(), QStringLiteral("Pending removal"));
  QVERIFY(registry.restoreSelection({{QString(), Item::Tscal}}));
  QVERIFY(!registry.pendingPersistTSCAL().has_value());
  QCOMPARE(registry.index(0, 0).data(presentation::StatusTextRole).toString(), QStringLiteral("Unknown"));

  auto filesEditor = std::make_shared<app::ExclusionEditor>(app::ExclusionEditor::Kind::File);
  presentation::ExclusionListViewModel files(filesEditor);
  filesEditor->setDriveLetter(QStringLiteral("C:"));
  filesEditor->setBaseline({QStringLiteral("C:\\Logs"), QStringLiteral("C:\\Logs\\app.log")},
                           {QStringLiteral("C:\\Logs"), QStringLiteral("C:\\Logs\\app.log")});
  QVERIFY(files.removeSelection({{QStringLiteral("C:\\Logs\\app.log"), std::nullopt}}));
  bool foundCoveredTooltip = false;
  for (int row = 0; row < files.rowCount(); ++row) {
    const auto idx = files.index(row, 0);
    if (idx.data(presentation::PathRole).toString() == QStringLiteral("C:\\Logs\\app.log")) {
      foundCoveredTooltip = idx.data(Qt::ToolTipRole).toString().contains(QStringLiteral("Next session: Still covered by C:\\Logs"));
    }
  }
  QVERIFY(foundCoveredTooltip);

  // Trailing-backslash parent exclusion (C:\Logs\) only skips commits and does NOT bypass
  // overlay writes; removing C:\Logs\app.log must NOT claim it is still covered.
  auto trailingEditor = std::make_shared<app::ExclusionEditor>(app::ExclusionEditor::Kind::File);
  presentation::ExclusionListViewModel trailingFiles(trailingEditor);
  trailingEditor->setDriveLetter(QStringLiteral("C:"));
  trailingEditor->setBaseline({QStringLiteral("C:\\Logs\\"), QStringLiteral("C:\\Logs\\app.log")},
                              {QStringLiteral("C:\\Logs\\"), QStringLiteral("C:\\Logs\\app.log")});
  QVERIFY(trailingFiles.removeSelection({{QStringLiteral("C:\\Logs\\app.log"), std::nullopt}}));
  bool foundRemovedRow = false;
  for (int row = 0; row < trailingFiles.rowCount(); ++row) {
    const auto idx = trailingFiles.index(row, 0);
    if (idx.data(presentation::PathRole).toString() == QStringLiteral("C:\\Logs\\app.log")) {
      foundRemovedRow = true;
      QVERIFY(!idx.data(Qt::ToolTipRole).toString().contains(QStringLiteral("Next session: Still covered by")));
    }
  }
  QVERIFY(foundRemovedRow);

  // Same for registry exclusions: trailing-backslash parent (HKLM\SOFTWARE\Vendor\) does
  // not bypass registry-filter writes, so removing a child must not claim it is still covered.
  auto trailingRegEditor = std::make_shared<app::ExclusionEditor>(app::ExclusionEditor::Kind::Registry);
  presentation::ExclusionListViewModel trailingReg(trailingRegEditor);
  trailingRegEditor->setBaseline({QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\Vendor\\"), QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\Vendor\\Child")},
                                 {QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\Vendor\\"), QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\Vendor\\Child")});
  QVERIFY(trailingReg.removeSelection({{QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\Vendor\\Child"), std::nullopt}}));
  bool foundRemovedRegRow = false;
  for (int row = 0; row < trailingReg.rowCount(); ++row) {
    const auto idx = trailingReg.index(row, 0);
    if (idx.data(presentation::PathRole).toString() == QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\Vendor\\Child")) {
      foundRemovedRegRow = true;
      QVERIFY(!idx.data(Qt::ToolTipRole).toString().contains(QStringLiteral("Next session: Still covered by")));
    }
  }
  QVERIFY(foundRemovedRegRow);
}

void ExclusionListViewModelTests::manualExclusionValidationAndSubmissionCoverFileRegistryAndUnletteredVolumes() {
  using Validation = presentation::ExclusionListViewModel::ManualPathValidation;
  using State = Validation::State;

  // 1. Lettered system volume file exclusions: live preview never mutates draft.
  app::FileStagingConflictPolicy conflicts;
  conflicts.setStagedEntries({{app::FileStagingKind::Directory, QStringLiteral("C:\\StagedDir")}});
  auto fileEditor = std::make_shared<app::ExclusionEditor>(app::ExclusionEditor::Kind::File, app::ExclusionEditorDependencies{.conflicts = &conflicts});
  fileEditor->setDriveLetter(QStringLiteral("C:"));
  fileEditor->setSystemDriveLetter(QStringLiteral("C:"));
  fileEditor->setBaseline({}, {QStringLiteral("C:\\Existing\\app.log")});
  presentation::ExclusionListViewModel files(fileEditor);

  QCOMPARE(files.validateManualPath({}).state, State::Empty);
  QVERIFY(!files.validateManualPath({}).canSubmit());

  const auto validFull = files.validateManualPath(QStringLiteral("C:\\FutureApp\\Logs"));
  QCOMPARE(validFull.state, State::Valid);
  QVERIFY(validFull.canSubmit());
  QCOMPARE(validFull.normalizedPath, QStringLiteral("C:\\FutureApp\\Logs"));
  QVERIFY(files.pendingAdded().isEmpty());

  const auto validRelative = files.validateManualPath(QStringLiteral("/FutureApp/Cache"));
  QCOMPARE(validRelative.state, State::Valid);
  QVERIFY(validRelative.canSubmit());
  QCOMPARE(validRelative.normalizedPath, QStringLiteral("C:\\FutureApp\\Cache"));

  const auto validQuoted = files.validateManualPath(QStringLiteral("\"C:\\Program Files\\FutureApp\""));
  QCOMPARE(validQuoted.state, State::Valid);
  QVERIFY(validQuoted.canSubmit());
  QCOMPARE(validQuoted.normalizedPath, QStringLiteral("C:\\Program Files\\FutureApp"));
  QCOMPARE(files.validateManualPath(QStringLiteral("\"\"")).state, State::Invalid);

  const auto trailingWarning = files.validateManualPath(QStringLiteral("\\FutureApp\\Logs\\"));
  QCOMPARE(trailingWarning.state, State::Warning);
  QVERIFY(trailingWarning.canSubmit());
  QCOMPARE(trailingWarning.normalizedPath, QStringLiteral("C:\\FutureApp\\Logs\\"));
  QVERIFY(trailingWarning.message.contains(QStringLiteral("trailing backslash")));

  const auto wrongVolume = files.validateManualPath(QStringLiteral("D:\\Other\\file.txt"));
  QCOMPARE(wrongVolume.state, State::Invalid);
  QVERIFY(!wrongVolume.canSubmit());
  QVERIFY(wrongVolume.message.contains(QStringLiteral("C:")));

  const auto forbiddenRoot = files.validateManualPath(QStringLiteral("C:\\"));
  QCOMPARE(forbiddenRoot.state, State::Invalid);
  QVERIFY(!forbiddenRoot.canSubmit());

  const auto forbiddenPagefile = files.validateManualPath(QStringLiteral("C:\\pagefile.sys"));
  QCOMPARE(forbiddenPagefile.state, State::Invalid);
  QVERIFY(!forbiddenPagefile.canSubmit());

  const auto forbiddenWindows = files.validateManualPath(QStringLiteral("\\Windows"));
  QCOMPARE(forbiddenWindows.state, State::Invalid);
  QVERIFY(!forbiddenWindows.canSubmit());

  const auto duplicate = files.validateManualPath(QStringLiteral("c:\\existing\\APP.LOG"));
  QCOMPARE(duplicate.state, State::Invalid);
  QVERIFY(!duplicate.canSubmit());
  QVERIFY(duplicate.message.contains(QStringLiteral("Already in the exclusion list")));

  const auto stagedConflict = files.validateManualPath(QStringLiteral("C:\\StagedDir\\nested.dat"));
  QCOMPARE(stagedConflict.state, State::Invalid);
  QVERIFY(!stagedConflict.canSubmit());
  QVERIFY(stagedConflict.message.contains(QStringLiteral("C:\\StagedDir")));

  const auto added = files.addManualPath(QStringLiteral("/FutureApp/NewDir"));
  QVERIFY(added.addedAny);
  QVERIFY(added.warningBody.isEmpty());
  QCOMPARE(files.pendingAdded(), QStringList{QStringLiteral("C:\\FutureApp\\NewDir")});
  QCOMPARE(files.validateManualPath(QStringLiteral("C:\\FutureApp\\NewDir")).state, State::Invalid);

  fileEditor->setFileAddTargetAvailable(false);
  QVERIFY(!files.canAdd());
  QCOMPARE(files.validateManualPath(QStringLiteral("C:\\Another")).state, State::Invalid);
  fileEditor->setFileAddTargetAvailable(true);
  files.setReadOnly(true);
  QVERIFY(!files.canAdd());
  QCOMPARE(files.validateManualPath(QStringLiteral("C:\\Another")).state, State::Invalid);

  // 2. Unlettered GUID-only volume: browsing is disabled, manual entry stays enabled.
  const std::string guid = "11111111-2222-3333-4444-555555555555";
  const QString guidPrefix = QString::fromStdString(compat::volumePath(guid));
  auto unletteredEditor = std::make_shared<app::ExclusionEditor>(app::ExclusionEditor::Kind::File);
  unletteredEditor->setFileVolumeIdentity(guid);
  unletteredEditor->setProviderBaseline({}, {QStringLiteral("\\Recovery\\Existing.log")});
  presentation::ExclusionListViewModel unlettered(unletteredEditor);

  QVERIFY(unlettered.canAdd());
  QVERIFY(!unlettered.canBrowseFiles());
  QCOMPARE(unlettered.volumeDisplayLabel(), QStringLiteral("Volume{11111111-2222-3333-4444-555555555555}"));

  const auto guidRelative = unlettered.validateManualPath(QStringLiteral("\\Recovery\\Future.log"));
  QCOMPARE(guidRelative.state, State::Valid);
  QVERIFY(guidRelative.canSubmit());
  QCOMPARE(guidRelative.normalizedPath, guidPrefix + QStringLiteral("Recovery\\Future.log"));

  const auto guidDuplicate = unlettered.validateManualPath(QStringLiteral("\\recovery\\existing.log"));
  QCOMPARE(guidDuplicate.state, State::Invalid);
  QVERIFY(!guidDuplicate.canSubmit());

  const auto guidWrongVolume = unlettered.validateManualPath(QStringLiteral("C:\\Recovery\\Future.log"));
  QCOMPARE(guidWrongVolume.state, State::Invalid);
  QVERIFY(!guidWrongVolume.canSubmit());
  QVERIFY(guidWrongVolume.message.contains(QStringLiteral("Volume{11111111-2222-3333-4444-555555555555}")));

  const auto guidAdded = unlettered.addManualPath(QStringLiteral("\\Recovery\\Future.log"));
  QVERIFY(guidAdded.addedAny);
  QCOMPARE(unlettered.pendingAdded(), QStringList{guidPrefix + QStringLiteral("Recovery\\Future.log")});

  // 3. Registry exclusions: hive expansion, constraints, short/long duplicate equivalence, pending-removal undo, trailing backslash warning.
  auto regEditor = std::make_shared<app::ExclusionEditor>(app::ExclusionEditor::Kind::Registry);
  regEditor->setBaseline({}, {QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\Existing"), QStringLiteral("HKLM\\SOFTWARE\\ShortExisting")});
  presentation::ExclusionListViewModel registry(regEditor);

  QCOMPARE(registry.validateManualPath({}).state, State::Empty);

  const auto regExpanded = registry.validateManualPath(QStringLiteral("HKLM\\SOFTWARE\\FutureApp"));
  QCOMPARE(regExpanded.state, State::Valid);
  QVERIFY(regExpanded.canSubmit());
  QCOMPARE(regExpanded.normalizedPath, QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\FutureApp"));

  const auto regTrailing = registry.validateManualPath(QStringLiteral("HKLM\\SOFTWARE\\FutureApp\\"));
  QCOMPARE(regTrailing.state, State::Warning);
  QVERIFY(regTrailing.canSubmit());
  QCOMPARE(regTrailing.normalizedPath, QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\FutureApp\\"));
  QVERIFY(regTrailing.message.contains(QStringLiteral("trailing backslash")));

  const auto regDuplicate = registry.validateManualPath(QStringLiteral("hklm\\software\\existing"));
  QCOMPARE(regDuplicate.state, State::Invalid);
  QVERIFY(!regDuplicate.canSubmit());
  QVERIFY(regDuplicate.message.contains(QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\Existing")));

  // Existing short-hive entry blocks both HKLM\ and HKEY_LOCAL_MACHINE\ manual additions.
  const auto regShortDup = registry.validateManualPath(QStringLiteral("HKLM\\SOFTWARE\\ShortExisting"));
  QCOMPARE(regShortDup.state, State::Invalid);
  QVERIFY(!regShortDup.canSubmit());
  QVERIFY(regShortDup.message.contains(QStringLiteral("HKLM\\SOFTWARE\\ShortExisting")));
  const auto regLongDupOfShort = registry.validateManualPath(QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\ShortExisting"));
  QCOMPARE(regLongDupOfShort.state, State::Invalid);
  QVERIFY(!regLongDupOfShort.canSubmit());
  QVERIFY(regLongDupOfShort.message.contains(QStringLiteral("HKLM\\SOFTWARE\\ShortExisting")));
  const auto regDupSubmit = registry.addManualPath(QStringLiteral("HKLM\\SOFTWARE\\ShortExisting"));
  QVERIFY(!regDupSubmit.addedAny);
  QCOMPARE(regDupSubmit.duplicateTarget, QStringLiteral("HKLM\\SOFTWARE\\ShortExisting"));
  QVERIFY(registry.pendingAdded().isEmpty());

  // Re-adding a pending-removed short-hive entry cancels its removal instead of adding a duplicate long-hive entry.
  QVERIFY(registry.removeSelection({{QStringLiteral("HKLM\\SOFTWARE\\ShortExisting"), std::nullopt}}));
  QCOMPARE(registry.pendingRemoved(), QStringList{QStringLiteral("HKLM\\SOFTWARE\\ShortExisting")});
  const auto undoPreview = registry.validateManualPath(QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\ShortExisting"));
  QCOMPARE(undoPreview.state, State::Valid);
  QCOMPARE(undoPreview.normalizedPath, QStringLiteral("HKLM\\SOFTWARE\\ShortExisting"));
  const auto undoSubmit = registry.addManualPath(QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\ShortExisting"));
  QVERIFY(undoSubmit.addedAny);
  QVERIFY(registry.pendingRemoved().isEmpty());
  QVERIFY(registry.pendingAdded().isEmpty());

  QCOMPARE(registry.validateManualPath(QStringLiteral("HKCU\\SOFTWARE\\FutureApp")).state, State::Invalid);
  QCOMPARE(registry.validateManualPath(QStringLiteral("HKLM\\SOFTWARE")).state, State::Invalid);
  QCOMPARE(registry.validateManualPath(QStringLiteral("HKLM\\SECURITY\\Policy\\Secrets\\$MACHINE.ACC")).state, State::Invalid);

  const auto regAdded = registry.addManualPath(QStringLiteral("HKLM\\SOFTWARE\\FutureApp"));
  QVERIFY(regAdded.addedAny);
  QCOMPARE(registry.pendingAdded(), QStringList{QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\FutureApp")});

  // 4. End-to-end: manual file exclusion on an unlettered GUID-only volume plans, exports, and applies cleanly.
  constexpr auto rawGuid = "22222222-3333-4444-5555-666666666666";
  core::VolumeInfo hiddenDisk;
  hiddenDisk.driveLetter = {};
  hiddenDisk.volumeName = "Volume{" + std::string(rawGuid) + '}';
  hiddenDisk.fileSystem = "NTFS";
  hiddenDisk.label = "Recovery";
  hiddenDisk.support = core::VolumeSupport::Supported;
  hiddenDisk.physical.fixedMedia = true;
  uwf::simulation::FakeUwfBackend::State initial;
  initial.runtime.host.physicalVolumes[rawGuid] = {true, true};
  const auto backend = std::make_shared<uwf::simulation::FakeUwfBackend>(std::move(initial));
  const auto system = uwf::simulation::makeSimulatedUwf(backend);
  (void)compat::call(*system, compat::AddVolume{rawGuid, {}});
  (void)compat::call(*system, compat::SetVolume{rawGuid, compat::VolumeProperty::Protected, true});
  QVERIFY(system->refreshState().succeeded());
  const auto baseline = app::publishedUwfSnapshot(system->state(), app::UwfCapability::Available, true, {});

  presentation::ConfigurationViewModel configuration(0);
  const auto hiddenVolume = configuration.addVolume(hiddenDisk, false);
  configuration.resetSnapshot(baseline);
  QVERIFY(hiddenVolume->files()->canAdd());
  QVERIFY(!hiddenVolume->files()->canBrowseFiles());
  const auto hiddenAdded = hiddenVolume->files()->addManualPath(QStringLiteral("\\Recovery\\Manual.log"));
  QVERIFY(hiddenAdded.addedAny);
  const auto plan = app::planConfiguration(configuration.editSession().pendingChanges(), baseline);
  const auto repository = app::uwfConfigurationRepository(system);
  const auto actions = std::make_shared<app::ConfigurationExecutor>(repository);
  presentation::ApplyPlanViewModel review(plan, actions, [](const QString&, const QString&) { return app::TextFileWriteResult{}; });
  QVERIFY(review.canApply());
  QVERIFY(review.canExport());
  const auto script = app::configurationChangeScript(plan);
  auto commands = app::parseUwfmgrText(app::renderConfigurationScript(script));
  std::erase_if(commands, [](const auto& command) { return command.parseError == app::ParseError::Comment; });
  QCOMPARE(commands.size(), std::size_t{1});
  QCOMPARE(commands.front().kind, app::UwfmgrKind::FileAddExclusion);
  QCOMPARE(commands.front().args, std::vector<std::string>{compat::volumePath(rawGuid) + "Recovery\\Manual.log"});
  const auto applyResult = actions->apply(plan);
  QCOMPARE(applyResult.failedOperations(), 0);
  const auto finalSnapshot = backend->snapshot();
  const auto& appliedExclusions = finalSnapshot.next.volumes.at(rawGuid).fileExclusions;
  QVERIFY(std::ranges::find(appliedExclusions, std::string("\\Recovery\\Manual.log")) != appliedExclusions.end());
}

void ExclusionListViewModelTests::unknownCurrentVolumeBaselineKeepsNextExclusionsNeutralInsteadOfAdded() {
  constexpr auto dGuid = "33333333-4444-5555-6666-777777777777";
  const std::string dName = "Volume{" + std::string(dGuid) + '}';
  core::VolumeInfo dataVolume;
  dataVolume.driveLetter = "D:";
  dataVolume.volumeName = compat::volumePath(dGuid);
  dataVolume.fileSystem = "NTFS";
  dataVolume.label = "Data";
  dataVolume.support = core::VolumeSupport::Supported;
  dataVolume.physical.fixedMedia = true;

  core::UwfSnapshot snapshot;
  snapshot.uwfAvailable = true;
  snapshot.elevated = true;
  snapshot.runtime.hormEnabled = false;
  snapshot.runtime.systemVolumeProtected = false;
  snapshot.current.filter.enabled = true;
  snapshot.next.filter.enabled = true;
  snapshot.current.volumeInventoryComplete = false;  // Partial Current inventory omits D:
  snapshot.next.volumeInventoryComplete = true;
  snapshot.next.volumes.push_back({dName, "D:", true, core::VolumeBinding::DriveLetter, std::string("D:")});
  snapshot.next.fileExclusions[dName] = {"\\Temp"};

  presentation::ConfigurationViewModel configuration(0);
  const auto volumeVm = configuration.addVolume(dataVolume, false);
  configuration.resetSnapshot(snapshot);
  const auto files = volumeVm->files();
  QVERIFY(files != nullptr);
  QCOMPARE(files->rowCount(), 1);
  const auto row = files->index(0);
  QCOMPARE(files->data(row, presentation::PathRole).toString(), QStringLiteral("D:\\Temp"));
  QCOMPARE(files->data(row, presentation::StatusRole).toInt(), static_cast<int>(presentation::ItemStatus::Normal));
  QCOMPARE(files->data(row, presentation::BadgeRole).toInt(), static_cast<int>(presentation::ItemBadge::None));
  const auto tooltip = files->data(row, Qt::ToolTipRole).toString();
  QVERIFY2(tooltip.contains(QStringLiteral("Current session: Unknown")), qPrintable(tooltip));
  QVERIFY2(tooltip.contains(QStringLiteral("Next session: Excluded")), qPrintable(tooltip));

  // Explicit draft edits on the same volume still show Added/Removed badges.
  QVERIFY(volumeVm->files()->removeSelection({{QStringLiteral("D:\\Temp"), std::nullopt}}));
  QCOMPARE(files->data(files->index(0), presentation::StatusRole).toInt(), static_cast<int>(presentation::ItemStatus::Removed));
  QCOMPARE(files->data(files->index(0), presentation::BadgeRole).toInt(), static_cast<int>(presentation::ItemBadge::Remove));
  const auto added = volumeVm->files()->addManualPath(QStringLiteral("D:\\DraftAdded"));
  QVERIFY(added.addedAny);
  bool foundDraftAdded = false;
  for (int i = 0; i < files->rowCount(); ++i) {
    const auto idx = files->index(i);
    if (files->data(idx, presentation::PathRole).toString() == QStringLiteral("D:\\DraftAdded")) {
      foundDraftAdded = true;
      QCOMPARE(files->data(idx, presentation::StatusRole).toInt(), static_cast<int>(presentation::ItemStatus::Added));
      QCOMPARE(files->data(idx, presentation::BadgeRole).toInt(), static_cast<int>(presentation::ItemBadge::Add));
    }
  }
  QVERIFY(foundDraftAdded);
}

}  // namespace

QTEST_GUILESS_MAIN(ExclusionListViewModelTests)
#include "ExclusionListViewModelTests.moc"
