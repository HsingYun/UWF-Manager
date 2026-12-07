// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QDir>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTest>
#include <QTimer>
#include <stdexcept>

#include "presentation/viewmodels/settings/UserConfigExportViewModel.h"
#include "support/app/WorkerGate.h"

using namespace uwf;
using Outcome = app::TextFileCreationResult::Outcome;

class UserConfigExportViewModelTests final : public QObject {
  Q_OBJECT
 private slots:
  void exportsEachCurrentSnapshotThroughTheCreateOnlyPort() {
    QString observedPath;
    QString observedText;
    int calls = 0;
    const auto directory = QDir::tempPath();
    presentation::UserConfigExportViewModel model(directory, [&](const QString& path, const QString& text) {
      ++calls;
      observedPath = path;
      observedText = text;
      return app::TextFileCreationResult{};
    });
    app::UserConfig config;
    config.theme = app::Theme::Dark;
    config.language = app::LanguageId::Zh_CN;
    config.hubVisible = false;
    QSignalSpy finished(&model, &presentation::UserConfigExportViewModel::exportFinished);
    model.exportConfig(config);
    QTRY_COMPARE(finished.size(), 1);
    auto result = finished.takeFirst().constFirst().value<presentation::UserConfigExportViewModel::Result>();
    QCOMPARE(result.outcome, Outcome::Created);
    QCOMPARE(observedPath, app::userConfigPath(directory));
    QCOMPARE(result.path, observedPath);
    QVERIFY(result.error.isEmpty());
    QVERIFY(observedText.contains(QStringLiteral("Theme=dark")));
    QVERIFY(observedText.contains(QStringLiteral("Language=zh_CN")));
    QVERIFY(observedText.contains(QStringLiteral("HubVisible=false")));

    config.theme = app::Theme::Light;
    config.language = app::LanguageId::En;
    config.hubVisible = true;
    model.exportConfig(config);
    QTRY_COMPARE(finished.size(), 1);
    result = finished.takeFirst().constFirst().value<presentation::UserConfigExportViewModel::Result>();
    QCOMPARE(calls, 2);
    QCOMPARE(result.outcome, Outcome::Created);
    QVERIFY(observedText.contains(QStringLiteral("Theme=light")));
    QVERIFY(observedText.contains(QStringLiteral("Language=en")));
    QVERIFY(observedText.contains(QStringLiteral("HubVisible=true")));
  }

  void preservesPortOutcomesWithoutRetryingOrReplacing() {
    for (const auto outcome : {Outcome::AlreadyExists, Outcome::Failed}) {
      int calls = 0;
      presentation::UserConfigExportViewModel model(QDir::tempPath(), [&](const QString&, const QString&) {
        ++calls;
        return app::TextFileCreationResult{outcome, QStringLiteral("access denied")};
      });
      QSignalSpy finished(&model, &presentation::UserConfigExportViewModel::exportFinished);
      model.exportConfig({});
      QTRY_COMPARE(finished.size(), 1);
      const auto result = finished.front().front().value<presentation::UserConfigExportViewModel::Result>();
      QCOMPARE(calls, 1);
      QCOMPARE(result.outcome, outcome);
      QCOMPARE(result.error, QStringLiteral("access denied"));
    }
  }

  void translatesPortExceptionsIntoFailureResults() {
    presentation::UserConfigExportViewModel model(
        QDir::tempPath(), [](const QString&, const QString&) -> app::TextFileCreationResult { throw std::runtime_error("disk error"); });
    QSignalSpy finished(&model, &presentation::UserConfigExportViewModel::exportFinished);
    model.exportConfig({});
    QTRY_COMPARE(finished.size(), 1);
    const auto result = finished.front().front().value<presentation::UserConfigExportViewModel::Result>();
    QCOMPARE(result.outcome, Outcome::Failed);
    QCOMPARE(result.error, QStringLiteral("disk error"));
    QVERIFY(result.path.endsWith(QStringLiteral("/UWF.ini")));
  }

  void slowCreationLeavesTheUiResponsiveAndOutlivesTheDialog() {
    const auto gate = std::make_shared<test::WorkerGate>();
    const auto release = qScopeGuard([gate] { gate->release(); });
    auto model = std::make_unique<presentation::UserConfigExportViewModel>(QDir::tempPath(), [gate](const QString&, const QString&) {
      gate->wait();
      return app::TextFileCreationResult{};
    });
    model->exportConfig({});
    model->exportConfig({});
    bool processed = false;
    QTimer::singleShot(0, this, [&] { processed = true; });
    QTRY_VERIFY(processed && gate->started.load() == 1);
    QVERIFY(!model->canExport());
    model.reset();
    QCOMPARE(gate->finished.load(), 0);
    gate->release();
    QTRY_COMPARE(gate->finished.load(), 1);
  }

  void propagatesFinalVolumePathWhenCreated() {
    const QString volumePath = QStringLiteral("\\\\?\\Volume{22222222-2222-3333-4444-555555555555}\\App\\UWF.ini");
    presentation::UserConfigExportViewModel model(QDir::tempPath(), [volumePath](const QString&, const QString&) {
      return app::TextFileCreationResult{Outcome::Created, {}, volumePath};
    });
    QSignalSpy finished(&model, &presentation::UserConfigExportViewModel::exportFinished);
    model.exportConfig({});
    QTRY_COMPARE(finished.size(), 1);
    const auto result = finished.front().front().value<presentation::UserConfigExportViewModel::Result>();
    QCOMPARE(result.outcome, Outcome::Created);
    QCOMPARE(result.finalVolumePath, std::optional<QString>{volumePath});
  }

  void rejectsInvalidConstruction() {
    const app::TextFileCreator creator = [](const QString&, const QString&) { return app::TextFileCreationResult{}; };
    QVERIFY_THROWS_EXCEPTION(std::invalid_argument, presentation::UserConfigExportViewModel(QStringLiteral("relative"), creator));
    QVERIFY_THROWS_EXCEPTION(std::invalid_argument, presentation::UserConfigExportViewModel(QDir::tempPath(), {}));
  }
};

QTEST_GUILESS_MAIN(UserConfigExportViewModelTests)
#include "UserConfigExportViewModelTests.moc"
