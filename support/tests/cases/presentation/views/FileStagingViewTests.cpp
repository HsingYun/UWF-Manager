// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QAction>
#include <QApplication>
#include <QContextMenuEvent>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMenu>
#include <QPushButton>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTest>
#include <QTimer>
#include <functional>

#include "application/staging/editing/FileStagingEditor.h"
#include "infrastructure/windows/commit/WindowsCommitTraversalSource.h"
#include "presentation/appearance/I18n.h"
#include "presentation/appearance/ThemeManager.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/views/configuration/exclusions/ExclusionListWidget.h"
#include "presentation/views/staging/FileStagingWidget.h"
#include "support/app/FileTargetFixture.h"
#include "support/ui/LocalFileDialogs.h"
#include "support/ui/StagingControls.h"

namespace {
class RecoveringStagingStore final : public uwf::app::FileStagingStore {
 public:
  bool failRead = true;
  QList<uwf::app::FileStagingEntry> load() const override {
    if (failRead) throw std::runtime_error("storage unavailable\nregistry access denied");
    return {{uwf::app::FileStagingKind::File, QStringLiteral("C:\\restored.bin")}};
  }
  void replace(const QList<uwf::app::FileStagingEntry>&) override {}
};

class DirectStagingEditing final : public uwf::app::FileStagingEditing {
 public:
  QList<uwf::app::FileStagingEntry> baseline;
  QList<uwf::app::FileStagingEntry> current;
  QString drive = QStringLiteral("C:");
  QString error;
  bool available = true;
  bool working = false;
  const QString& driveLetter() const override { return drive; }
  const QList<uwf::app::FileStagingEntry>& entries() const override { return current; }
  QList<uwf::app::FileStagingEntry> baselineEntries() const override { return baseline; }
  bool storageAvailable() const override { return available; }
  bool busy() const override { return working; }
  const QString& storageError() const override { return error; }
  void load() override { emit entriesChanged(); }
  uwf::app::FileStagingPreparation prepareAddEntries(const QList<uwf::app::FileStagingEntry>&) override { return {}; }
  uwf::app::FileStagingPreparation prepareRemovePaths(const QStringList&) override { return {}; }
  uwf::app::FileStagingPreparation prepareRestorePaths(const QStringList&) override { return {}; }
};

void openListContextMenu(QListView& list, const int row, const std::function<void(QMenu*)>& inspect) {
  const auto index = list.model()->index(row, 0);
  list.scrollTo(index);
  const QPoint local = list.visualRect(index).center();
  QTimer closeGuard;
  closeGuard.setSingleShot(true);
  QObject::connect(&closeGuard, &QTimer::timeout, &closeGuard, [] {
    if (auto* popup = QApplication::activePopupWidget()) popup->close();
  });
  QTimer inspectTimer;
  inspectTimer.setSingleShot(true);
  QObject::connect(&inspectTimer, &QTimer::timeout, &inspectTimer, [&closeGuard, inspect] {
    if (auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget())) {
      QObject::connect(menu, &QMenu::aboutToHide, &closeGuard, &QTimer::stop);
      inspect(menu);
    }
  });
  inspectTimer.start(0);
  closeGuard.start(300);
  QContextMenuEvent event(QContextMenuEvent::Mouse, local, list.viewport()->mapToGlobal(local));
  QApplication::sendEvent(list.viewport(), &event);
}

QAction* findMenuActionByObjectName(const QMenu& menu, const QString& objectName) {
  for (auto actions = menu.actions(); auto* action : std::as_const(actions))
    if (action->objectName() == objectName) return action;
  return nullptr;
}

bool hasConsecutiveSeparators(const QMenu& menu) {
  bool previousSeparator = false;
  for (auto actions = menu.actions(); auto* action : std::as_const(actions)) {
    if (action->isSeparator()) {
      if (previousSeparator) return true;
      previousSeparator = true;
    } else {
      previousSeparator = false;
    }
  }
  return false;
}
class FileStagingViewTests final : public QObject {
  Q_OBJECT

 private slots:
  void removedPathsUseTheSameRestorePresentation() {
    using namespace uwf;
    auto& language = ui::I18n::instance();
    const auto previousLanguage = language.lang();
    const auto restoreLanguage = qScopeGuard([&] { language.setLang(previousLanguage); });
    language.setLang(ui::I18n::Lang::En);
    auto store = std::make_shared<RecoveringStagingStore>();
    store->failRead = false;
    app::FileStagingDraft draft(store);
    auto stagingEditor = std::make_shared<app::FileStagingEditor>(QStringLiteral("C:"), draft, windows::systemCommitTraversalSource());
    auto stagingModel = std::make_shared<presentation::FileStagingViewModel>(stagingEditor);
    ui::FileStagingWidget staging(stagingModel, test::localFileDialogs());
    auto exclusionEditor = std::make_shared<app::ExclusionEditor>(app::ExclusionEditor::Kind::File);
    exclusionEditor->setDriveLetter(QStringLiteral("C:"));
    const QString path = QStringLiteral("C:\\restored.bin");
    exclusionEditor->setBaseline({path}, {path});
    auto exclusionModel = std::make_shared<presentation::ExclusionListViewModel>(exclusionEditor);
    ui::ExclusionListWidget exclusions(exclusionModel, test::localFileDialogs());
    staging.resize(600, 350);
    exclusions.resize(600, 350);
    staging.show();
    exclusions.show();
    QVERIFY(QTest::qWaitForWindowExposed(&staging));
    QVERIFY(QTest::qWaitForWindowExposed(&exclusions));
    QTRY_VERIFY(!stagingModel->busy());
    auto* stagingList = test::stagingEntryList(staging);
    auto* exclusionList = exclusions.findChild<QListView*>(QStringLiteral("exclusionList"));
    auto* stagingRemove = staging.findChild<QPushButton*>(QStringLiteral("dangerBtn"));
    auto* exclusionRemove = exclusions.findChild<QPushButton*>(QStringLiteral("dangerBtn"));
    QVERIFY(stagingList && exclusionList && stagingRemove && exclusionRemove);
    const auto selectRow = [](QListView& list) {
      list.selectionModel()->select(list.model()->index(0, 0), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    };
    auto& theme = ui::ThemeManager::instance();
    const auto previousTheme = theme.current();
    const auto restoreTheme = qScopeGuard([&] { theme.apply(previousTheme); });
    for (const auto mode : {app::Theme::Light, app::Theme::Dark}) {
      theme.apply(mode);
      selectRow(*stagingList);
      selectRow(*exclusionList);
      QVERIFY(stagingRemove->isEnabled() && exclusionRemove->isEnabled());
      QCOMPARE(ui::buttonRole(stagingRemove), ui::ButtonRole::DangerQuiet);
      QCOMPARE(ui::buttonRole(exclusionRemove), ui::buttonRole(stagingRemove));
      stagingRemove->click();
      exclusionRemove->click();
      QTRY_VERIFY(!stagingModel->busy());
      selectRow(*stagingList);
      selectRow(*exclusionList);
      QCOMPARE(ui::accessibleLabel(stagingRemove), QStringLiteral("Undo removal"));
      QCOMPARE(ui::accessibleLabel(exclusionRemove), ui::accessibleLabel(stagingRemove));
      QCOMPARE(ui::buttonRole(stagingRemove), ui::ButtonRole::Quiet);
      QCOMPARE(ui::buttonRole(exclusionRemove), ui::buttonRole(stagingRemove));
      staging.viewModel().setAvailability({.readOnly = true});
      exclusions.setReadOnly(true);
      QVERIFY(!stagingRemove->isEnabled() && !exclusionRemove->isEnabled());
      QCOMPARE(ui::buttonRole(stagingRemove), ui::ButtonRole::Quiet);
      QCOMPARE(ui::buttonRole(exclusionRemove), ui::buttonRole(stagingRemove));
      staging.viewModel().setAvailability({});
      exclusions.setReadOnly(false);
      stagingRemove->click();
      exclusionRemove->click();
      QTRY_VERIFY(!stagingModel->busy());
      selectRow(*stagingList);
      selectRow(*exclusionList);
      QCOMPARE(ui::buttonRole(stagingRemove), ui::ButtonRole::DangerQuiet);
      QCOMPARE(ui::buttonRole(exclusionRemove), ui::buttonRole(stagingRemove));
    }
  }

  void storageRecoveryRestoresExistingControlsAndKeepsFailureTextOnThemeChanges() {
    auto storeOwner = std::make_shared<RecoveringStagingStore>();
    auto& store = *storeOwner;
    uwf::app::FileStagingDraft draft(storeOwner);
    auto editor = std::make_shared<uwf::app::FileStagingEditor>(QStringLiteral("C:"), draft, uwf::windows::systemCommitTraversalSource());
    auto model = std::make_shared<uwf::presentation::FileStagingViewModel>(editor);
    uwf::ui::FileStagingWidget view(model, uwf::test::localFileDialogs());
    view.resize(600, 350);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QTRY_VERIFY(!model->busy());
    auto* list = uwf::test::stagingEntryList(view);
    auto* filter = view.findChild<QLineEdit*>(QStringLiteral("filterInput"));
    auto* summary = view.findChild<QLabel*>(QStringLiteral("paginationSummary"));
    auto* add = view.findChild<QPushButton*>(QStringLiteral("primaryBtn"));
    QVERIFY(list && filter && summary && add);
    QVERIFY(summary->isVisibleTo(&view));
    QVERIFY(!list->isEnabled() && !filter->isEnabled() && !add->isEnabled());
    const QString failure = summary->text();
    QVERIFY(!failure.isEmpty());
    QVERIFY(!failure.contains(u'\n'));
    QVERIFY(summary->toolTip().contains(model->storageError()));
    const auto size = view.size();
    auto& theme = uwf::ui::ThemeManager::instance();
    const auto previous = theme.current();
    const auto restoreTheme = qScopeGuard([&] { theme.apply(previous); });
    theme.toggle();
    QCOMPARE(summary->text(), failure);
    theme.apply(previous);
    store.failRead = false;
    model->load();
    QTRY_VERIFY(!model->busy());
    QVERIFY(list->isEnabled() && filter->isEnabled() && add->isEnabled());
    QCOMPARE(list->model()->rowCount(), 1);
    QVERIFY(model->storageError().isEmpty());
    QVERIFY(summary->text() != failure);
    QCOMPARE(view.size(), size);
  }

  void contextMenuShowsCommitForSingleEntryTracksLiveUpdatesAndHidesOnMultiSelect() {
    using namespace uwf;
    auto& language = ui::I18n::instance();
    const auto previousLanguage = language.lang();
    const auto restoreLanguage = qScopeGuard([&] { language.setLang(previousLanguage); });
    language.setLang(ui::I18n::Lang::En);

    auto editing = std::make_shared<DirectStagingEditing>();
    editing->baseline = editing->current = {
        {app::FileStagingKind::File, QStringLiteral("C:\\Data\\note.txt"), test::application::memoryFileTarget(QStringLiteral("C:\\Data\\note.txt"))},
        {app::FileStagingKind::Directory, QStringLiteral("C:\\Data\\Folder"), test::application::memoryFileTarget(QStringLiteral("C:\\Data\\Folder"))},
        {app::FileStagingKind::Directory, QStringLiteral("C:\\"), app::FileCommitTarget{test::application::fixtureVolumeId, QStringLiteral("\\")}},
    };
    auto model = std::make_shared<presentation::FileStagingViewModel>(editing);
    model->setAvailability({.commit = {.page = {.allowed = false, .restriction = QStringLiteral("Read-only media restriction")}}});

    ui::FileStagingWidget widget(model, test::localFileDialogs());
    widget.resize(640, 360);
    widget.show();
    QVERIFY(QTest::qWaitForWindowExposed(&widget));
    auto* list = test::stagingEntryList(widget);
    QVERIFY(list);
    QCOMPARE(list->model()->rowCount(), 3);
    QSignalSpy commitSpy(&widget, &ui::FileStagingWidget::commitFileRequested);

    // Single file row starts disabled with restriction tooltip, updates live when availability changes, and commits when triggered.
    bool checkedLiveEnable = false;
    openListContextMenu(*list, 0, [&](QMenu* menu) {
      const auto close = qScopeGuard([menu] { menu->close(); });
      QVERIFY(menu->toolTipsVisible());
      QVERIFY(!hasConsecutiveSeparators(*menu));
      auto* commit = findMenuActionByObjectName(*menu, QStringLiteral("commitStagedEntryAction"));
      QVERIFY(commit);
      QVERIFY(!commit->icon().isNull());
      QCOMPARE(commit->text(), QStringLiteral("Commit file changes to disk…"));
      QVERIFY(!commit->isEnabled());
      QCOMPARE(commit->toolTip(), QStringLiteral("Read-only media restriction"));
      model->setAvailability({.commit = {.page = {.allowed = true}}});
      QVERIFY(commit->isEnabled());
      QCOMPARE(commit->toolTip(), QStringLiteral("Commit file changes to disk"));
      checkedLiveEnable = true;
      commit->trigger();
    });
    QVERIFY(checkedLiveEnable);
    QCOMPARE(commitSpy.count(), 1);
    QCOMPARE(commitSpy.at(0).at(0).toString(), QStringLiteral("C:\\Data\\note.txt"));
    QCOMPARE(commitSpy.at(0).at(1).value<std::optional<app::FileCommitTarget>>(),
             (std::optional<app::FileCommitTarget>{{"11111111-2222-3333-4444-555555555555", QStringLiteral("\\Data\\note.txt")}}));
    QCOMPARE(commitSpy.at(0).at(2).value<std::optional<app::CommitTargetKind>>(), std::optional{app::CommitTargetKind::File});

    // Single directory row uses folder wording and commits its volume path.
    bool checkedFolder = false;
    openListContextMenu(*list, 1, [&](QMenu* menu) {
      const auto close = qScopeGuard([menu] { menu->close(); });
      auto* commit = findMenuActionByObjectName(*menu, QStringLiteral("commitStagedEntryAction"));
      QVERIFY(commit && commit->isEnabled());
      QCOMPARE(commit->text(), QStringLiteral("Commit folder changes to disk…"));
      checkedFolder = true;
      commit->trigger();
    });
    QVERIFY(checkedFolder);
    QCOMPARE(commitSpy.count(), 2);
    QCOMPARE(commitSpy.at(1).at(0).toString(), QStringLiteral("C:\\Data\\Folder"));
    QCOMPARE(commitSpy.at(1).at(1).value<std::optional<app::FileCommitTarget>>(),
             (std::optional<app::FileCommitTarget>{{"11111111-2222-3333-4444-555555555555", QStringLiteral("\\Data\\Folder")}}));
    QCOMPARE(commitSpy.at(1).at(2).value<std::optional<app::CommitTargetKind>>(), std::optional{app::CommitTargetKind::Folder});

    // Multi-selection hides commit action without leaving double separators.
    list->selectionModel()->select(list->model()->index(0, 0), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    list->selectionModel()->select(list->model()->index(1, 0), QItemSelectionModel::Select | QItemSelectionModel::Rows);
    bool checkedMultiSelect = false;
    openListContextMenu(*list, 0, [&](QMenu* menu) {
      const auto close = qScopeGuard([menu] { menu->close(); });
      QVERIFY(!findMenuActionByObjectName(*menu, QStringLiteral("commitStagedEntryAction")));
      QVERIFY(!hasConsecutiveSeparators(*menu));
      checkedMultiSelect = true;
    });
    QVERIFY(checkedMultiSelect);

    // Volume root hides commit action without leaving double separators.
    bool checkedRoot = false;
    openListContextMenu(*list, 2, [&](QMenu* menu) {
      const auto close = qScopeGuard([menu] { menu->close(); });
      QVERIFY(!findMenuActionByObjectName(*menu, QStringLiteral("commitStagedEntryAction")));
      QVERIFY(!hasConsecutiveSeparators(*menu));
      checkedRoot = true;
    });
    QVERIFY(checkedRoot);

    // Model reset while the context menu is open disables the stale commit action and blocks triggering.
    bool checkedResetWhileOpen = false;
    openListContextMenu(*list, 0, [&](QMenu* menu) {
      const auto close = qScopeGuard([menu] { menu->close(); });
      auto* commit = findMenuActionByObjectName(*menu, QStringLiteral("commitStagedEntryAction"));
      QVERIFY(commit && commit->isEnabled());
      editing->load();
      QVERIFY(!commit->isEnabled());
      commit->trigger();
      checkedResetWhileOpen = true;
    });
    QVERIFY(checkedResetWhileOpen);
    QCOMPARE(commitSpy.count(), 2);
  }

  void contextMenuCommitMapsFilteredSelectionToSourceRow() {
    using namespace uwf;
    auto& language = ui::I18n::instance();
    const auto previousLanguage = language.lang();
    const auto restoreLanguage = qScopeGuard([&] { language.setLang(previousLanguage); });
    language.setLang(ui::I18n::Lang::En);

    auto editing = std::make_shared<DirectStagingEditing>();
    editing->baseline = editing->current = {
        {app::FileStagingKind::File, QStringLiteral("C:\\Alpha\\first.bin"), test::application::memoryFileTarget(QStringLiteral("C:\\Alpha\\first.bin"))},
        {app::FileStagingKind::Directory, QStringLiteral("C:\\Zulu\\target-folder"),
         test::application::memoryFileTarget(QStringLiteral("C:\\Zulu\\target-folder"))},
    };
    auto model = std::make_shared<presentation::FileStagingViewModel>(editing);
    model->setAvailability({.commit = {.page = {.allowed = true}}});

    ui::FileStagingWidget widget(model, test::localFileDialogs());
    widget.resize(640, 360);
    widget.show();
    QVERIFY(QTest::qWaitForWindowExposed(&widget));
    auto* list = test::stagingEntryList(widget);
    auto* filter = widget.commandWidget()->findChild<QLineEdit*>(QStringLiteral("filterInput"));
    QVERIFY(list && filter);
    filter->setText(QStringLiteral("target-folder"));
    QCOMPARE(list->model()->rowCount(), 1);

    QSignalSpy commitSpy(&widget, &ui::FileStagingWidget::commitFileRequested);
    bool checked = false;
    openListContextMenu(*list, 0, [&](QMenu* menu) {
      const auto close = qScopeGuard([menu] { menu->close(); });
      auto* commit = findMenuActionByObjectName(*menu, QStringLiteral("commitStagedEntryAction"));
      QVERIFY(commit && commit->isEnabled());
      QCOMPARE(commit->text(), QStringLiteral("Commit folder changes to disk…"));
      checked = true;
      commit->trigger();
    });
    QVERIFY(checked);
    QCOMPARE(commitSpy.count(), 1);
    QCOMPARE(commitSpy.at(0).at(0).toString(), QStringLiteral("C:\\Zulu\\target-folder"));
    QCOMPARE(commitSpy.at(0).at(1).value<std::optional<app::FileCommitTarget>>(),
             (std::optional<app::FileCommitTarget>{{"11111111-2222-3333-4444-555555555555", QStringLiteral("\\Zulu\\target-folder")}}));
    QCOMPARE(commitSpy.at(0).at(2).value<std::optional<app::CommitTargetKind>>(), std::optional{app::CommitTargetKind::Folder});
  }
};

}  // namespace

QTEST_MAIN(FileStagingViewTests)
#include "FileStagingViewTests.moc"
