// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QAbstractItemModelTester>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QLocale>
#include <QPointer>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTest>
#include <QThread>
#include <QThreadPool>
#include <atomic>
#include <functional>
#include <stdexcept>

#include "presentation/models/ItemRoles.h"
#include "presentation/viewmodels/diagnostics/LogViewModel.h"
#include "presentation/viewmodels/overlay/OverlayFilesViewModel.h"
#include "support/app/WorkerGate.h"
#include "support/ui/OverlayFilesFixture.h"

namespace {
using namespace uwf;

class ControlledLogSource final : public app::LogSource {
 public:
  std::function<std::vector<std::string>()> read;
  int clears = 0;
  std::function<void()> clearOperation;
  std::vector<std::string> recentLines() const override { return read(); }
  void clear() override {
    ++clears;
    if (clearOperation) clearOperation();
  }
};

class AsyncModelTests final : public QObject {
  Q_OBJECT
 private slots:
  void overlayReloadDiscardsSupersededResults_data();
  void overlayReloadDiscardsSupersededResults();
  void logReloadDiscardsSupersededResults_data();
  void logReloadDiscardsSupersededResults();
  void reloadAndDestructionNeverJoinUncooperativeWorkers_data();
  void reloadAndDestructionNeverJoinUncooperativeWorkers();
  void logFailureRetainsTheLastCompleteSnapshot();
  void logLoadingNotificationMayRequestANewerSnapshot();
  void logDestructionDiscardsPendingDelivery();
  void backgroundResultsFollowModelThreadAffinity_data();
  void backgroundResultsFollowModelThreadAffinity();
  void cancellationDiscardsBufferedResults_data();
  void cancellationDiscardsBufferedResults();
  void completionMayStartANewerRequest_data();
  void completionMayStartANewerRequest();
  void logFilteringRetainsRawRecordsAndCompleteDetails();
  void logClearFailureRetainsTheLastCompleteSnapshot();
  void logClearCancelsInFlightLoadBeforeModelReset();
  void logClearObserversKeepOwnershipAndTheNewestRequest_data();
  void logClearObserversKeepOwnershipAndTheNewestRequest();
  void logClearDuringModelResetIsSerializedWithoutNestedReset();
  void cancelDuringPublicationSuppressesStaleCompletion();
};

void AsyncModelTests::logClearObserversKeepOwnershipAndTheNewestRequest_data() {
  QTest::addColumn<bool>("destroyOwner");
  QTest::addColumn<int>("failure");
  for (const bool destroyOwner : {false, true})
    for (const int failure : {0, 1, 2})
      QTest::newRow(qPrintable(QStringLiteral("%1-outcome-%2").arg(destroyOwner ? "destroy" : "reload").arg(failure))) << destroyOwner << failure;
}
void AsyncModelTests::logClearObserversKeepOwnershipAndTheNewestRequest() {
  QFETCH(bool, destroyOwner);
  QFETCH(int, failure);
  auto source = std::make_shared<ControlledLogSource>();
  source->read = [] { return std::vector<std::string>{"newest request"}; };
  auto owner = std::make_unique<presentation::LogViewModel>(source);
  const std::weak_ptr sourceLifetime(source);
  const QPointer alive(owner.get());
  int starts = 0, failures = 0, clearCalls = 0;
  connect(owner.get(), &presentation::LogViewModel::loadingStarted, this, [&] { ++starts; });
  connect(owner.get(), &presentation::LogViewModel::loadFailed, this, [&] { ++failures; });
  source->clearOperation = [&] {
    ++clearCalls;
    if (destroyOwner)
      owner.reset();
    else
      owner->reload();
    if (failure == 1) throw std::runtime_error("superseded clear failure");
    if (failure == 2) throw 7;
  };
  source.reset();
  owner->clear();
  QCOMPARE(clearCalls, 1);
  QCOMPARE(failures, 0);
  if (destroyOwner) {
    QVERIFY(!alive);
    QVERIFY(sourceLifetime.expired());
    QCOMPARE(starts, 0);
  } else {
    QCOMPARE(starts, 1);
    QCOMPARE(sourceLifetime.lock()->clears, 1);
    QTRY_VERIFY(!owner->loading());
    QCOMPARE(owner->entries().front()[3], QStringLiteral("newest request"));
    QCOMPARE(owner->loadState(), presentation::ContentLoadState::Ready);
    QCOMPARE(failures, 0);
  }
}

void AsyncModelTests::overlayReloadDiscardsSupersededResults_data() {
  QTest::addColumn<bool>("oldFailure");
  QTest::newRow("old-success") << false;
  QTest::newRow("old-failure") << true;
}
void AsyncModelTests::overlayReloadDiscardsSupersededResults() {
  QFETCH(bool, oldFailure);
  std::atomic<int> reads{0};
  const auto queries = test::overlayFilesQueryManager([&](const QString&, std::stop_token) {
    const int request = ++reads;
    if (request == 1 && oldFailure) throw std::runtime_error("superseded failure");
    return QVector<app::OverlayFileEntry>{{request == 1 ? QStringLiteral("\\old.txt") : QStringLiteral("\\current.txt"), {}, false, false, 8}};
  });
  presentation::OverlayFilesViewModel model(QStringLiteral("C:"), test::overlayFilesVolumeGuid(QStringLiteral("C:")), queries);
  QAbstractItemModelTester contract(&model, QAbstractItemModelTester::FailureReportingMode::QtTest);
  QSignalSpy loaded(&model, &presentation::OverlayFilesViewModel::entriesLoaded);
  QSignalSpy failed(&model, &presentation::OverlayFilesViewModel::loadFailed);
  QSignalSpy stopped(&model, &presentation::OverlayFilesViewModel::loadingStopped);
  QElapsedTimer elapsed;
  elapsed.start();
  model.startLoading();
  bool queryFinished = false;
  auto firstQuery =
      queries->subscribe(test::overlayFilesVolumeGuid(QStringLiteral("C:")), &model, [&](app::OverlayFilesQueryManager::Result) { queryFinished = true; });
  QTRY_VERIFY(queryFinished);
  QTRY_COMPARE(reads.load(), 1);
  model.startLoading();
  QTRY_COMPARE(reads.load(), 2);
  QTRY_VERIFY(!loaded.isEmpty());
  QCOMPARE(loaded.count(), 1);
  QCOMPARE(stopped.count(), 1);
  QVERIFY(failed.isEmpty());
  QCOMPARE(model.index(0, 0).data(presentation::PathRole).toString(), QStringLiteral("C:\\current.txt"));
  QVERIFY(elapsed.elapsed() >= 1000);
}

void AsyncModelTests::logReloadDiscardsSupersededResults_data() { overlayReloadDiscardsSupersededResults_data(); }
void AsyncModelTests::logReloadDiscardsSupersededResults() {
  QFETCH(bool, oldFailure);
  std::atomic<int> reads{0};
  auto source = std::make_shared<ControlledLogSource>();
  source->read = [&] {
    const int request = ++reads;
    if (request == 1 && oldFailure) throw std::runtime_error("superseded failure");
    return std::vector<std::string>{request == 1 ? "old" : "current"};
  };
  presentation::LogViewModel model(source);
  QAbstractItemModelTester contract(&model, QAbstractItemModelTester::FailureReportingMode::QtTest);
  connect(&model, &QAbstractItemModel::modelReset, this, [&] {
    QCOMPARE(model.rowCount(), 1);
    QCOMPARE(model.loadState(), presentation::ContentLoadState::Ready);
    QVERIFY(!model.loading());
  });
  QSignalSpy loaded(&model, &presentation::LogViewModel::loadingFinished);
  QSignalSpy failed(&model, &presentation::LogViewModel::loadFailed);
  QElapsedTimer elapsed;
  elapsed.start();
  model.reload();
  QTRY_COMPARE(reads.load(), 1);
  model.reload();
  QTRY_COMPARE(reads.load(), 2);
  QTRY_COMPARE(loaded.count(), 1);
  QVERIFY(failed.isEmpty());
  QCOMPARE(model.entries().front()[3], QStringLiteral("current"));
  QVERIFY(elapsed.elapsed() >= 1000);
}

void AsyncModelTests::reloadAndDestructionNeverJoinUncooperativeWorkers_data() { backgroundResultsFollowModelThreadAffinity_data(); }
void AsyncModelTests::reloadAndDestructionNeverJoinUncooperativeWorkers() {
  QFETCH(bool, overlay);
  auto gate = std::make_shared<test::WorkerGate>();
  const auto unblock = qScopeGuard([&] {
    gate->release();
    QThreadPool::globalInstance()->waitForDone(2000);
  });
  const auto block = [gate] { gate->wait({}, false); };
  std::unique_ptr<QAbstractItemModel> model;
  std::function<void()> load;
  if (overlay) {
    auto files = std::make_unique<presentation::OverlayFilesViewModel>(QStringLiteral("C:"), uwf::test::overlayFilesVolumeGuid(QStringLiteral("C:")),
                                                                       uwf::test::overlayFilesQueryManager([block](const QString&, std::stop_token) {
                                                                         block();
                                                                         return QVector<app::OverlayFileEntry>{};
                                                                       }));
    load = [target = files.get()] { target->startLoading(); };
    model = std::move(files);
  } else {
    auto source = std::make_shared<ControlledLogSource>();
    source->read = [block] {
      block();
      return std::vector<std::string>{};
    };
    auto logs = std::make_unique<presentation::LogViewModel>(source);
    load = [target = logs.get()] { target->reload(); };
    model = std::move(logs);
  }
  load();
  QTRY_COMPARE(gate->started.load(), 1);
  QElapsedTimer elapsed;
  elapsed.start();
  load();
  QVERIFY(elapsed.elapsed() < 100);
  QTRY_COMPARE(gate->started.load(), overlay ? 1 : 2);
  elapsed.restart();
  model.reset();
  QVERIFY(elapsed.elapsed() < 100);
}

void AsyncModelTests::logFailureRetainsTheLastCompleteSnapshot() {
  auto source = std::make_shared<ControlledLogSource>();
  source->read = [] { return std::vector<std::string>{"[12:00 I tag] message"}; };
  presentation::LogViewModel model(source);
  QSignalSpy loaded(&model, &presentation::LogViewModel::loadingFinished);
  QSignalSpy failed(&model, &presentation::LogViewModel::loadFailed);
  bool wrongThread = false;
  connect(&model, &QAbstractItemModel::modelReset, &model, [&] { wrongThread |= QThread::currentThread() != model.thread(); }, Qt::DirectConnection);
  model.reload();
  QTRY_COMPARE(loaded.count(), 1);
  QCOMPARE(model.rowCount(), 1);
  const auto complete = model.allRowsToText();
  source->read = []() -> std::vector<std::string> { throw std::runtime_error("read rejected"); };
  model.reload();
  QTRY_COMPARE(failed.count(), 1);
  QCOMPARE(loaded.count(), 1);
  QCOMPARE(model.allRowsToText(), complete);
  source->read = [] { return std::vector<std::string>{}; };
  model.clear();
  QTRY_COMPARE(loaded.count(), 2);
  QCOMPARE(source->clears, 1);
  QCOMPARE(model.rowCount(), 0);
  QVERIFY(!wrongThread);
}

void AsyncModelTests::logDestructionDiscardsPendingDelivery() {
  auto source = std::make_shared<ControlledLogSource>();
  source->read = [] { return std::vector<std::string>{"pending"}; };
  int delivered = 0;
  auto model = std::make_unique<presentation::LogViewModel>(source);
  connect(model.get(), &presentation::LogViewModel::loadingFinished, this, [&] { ++delivered; });
  model->reload();
  QVERIFY(QThreadPool::globalInstance()->waitForDone(2000));
  model.reset();
  QCoreApplication::sendPostedEvents();
  QCOMPARE(delivered, 0);
  QVERIFY(!model);
}

void AsyncModelTests::logLoadingNotificationMayRequestANewerSnapshot() {
  auto source = std::make_shared<ControlledLogSource>();
  source->read = [] { return std::vector<std::string>{"current"}; };
  presentation::LogViewModel model(source);
  bool restarted = false;
  connect(&model, &presentation::LogViewModel::loadingStarted, &model, [&] {
    if (restarted) return;
    restarted = true;
    model.reload();
  });
  QSignalSpy loaded(&model, &presentation::LogViewModel::loadingFinished);
  model.reload();
  QTRY_COMPARE(loaded.count(), 1);
  QCOMPARE(model.entries().front()[3], QStringLiteral("current"));
}

void AsyncModelTests::backgroundResultsFollowModelThreadAffinity_data() {
  QTest::addColumn<bool>("overlay");
  QTest::newRow("overlay-files") << true;
  QTest::newRow("log") << false;
}

void AsyncModelTests::backgroundResultsFollowModelThreadAffinity() {
  QFETCH(bool, overlay);
  QThread owner;
  owner.start();
  std::unique_ptr<QAbstractItemModel> model;
  std::function<void()> load;
  std::atomic<int> delivered{0};
  std::atomic<int> resets{0};
  const auto backgroundRead = std::make_shared<std::atomic<bool>>(false);
  std::atomic<bool> wrongThread{false};
  QStringList publishedPaths;
  bool firstIsMetadata = false;
  QString mergedSize;
  if (overlay) {
    auto queries = test::overlayFilesQueryManager([backgroundRead, ownerThread = &owner](const QString&, std::stop_token) {
      *backgroundRead = QThread::currentThread() != ownerThread;
      return QVector<app::OverlayFileEntry>{{QStringLiteral("\\z.txt"), {}, false, false, 4096},
                                            {QStringLiteral("\\Alpha.txt:extra:$DATA"), {}, false, false, 4096},
                                            {QStringLiteral("\\alpha.TXT"), {}, false, false, 8192},
                                            {QStringLiteral("\\$Mft"), {}, false, false, 4096}};
    });
    queries->moveToThread(&owner);
    auto files =
        std::make_unique<presentation::OverlayFilesViewModel>(QStringLiteral("C:"), test::overlayFilesVolumeGuid(QStringLiteral("C:")), std::move(queries));
    load = [target = files.get()] { target->startLoading(); };
    connect(
        files.get(), &presentation::OverlayFilesViewModel::entriesLoaded, this,
        [&, target = files.get()] {
          if (QThread::currentThread() != &owner) wrongThread = true;
          for (int row = 0; row < target->rowCount(); ++row) publishedPaths.append(target->index(row, 0).data(presentation::PathRole).toString());
          firstIsMetadata = target->index(0, 0).data(presentation::SystemMetadataRole).toBool();
          mergedSize = target->index(1, 2).data(presentation::FullTextRole).toString();
          ++delivered;
        },
        Qt::DirectConnection);
    model = std::move(files);
  } else {
    auto source = std::make_shared<ControlledLogSource>();
    source->read = [backgroundRead, ownerThread = &owner] {
      *backgroundRead = QThread::currentThread() != ownerThread;
      return std::vector<std::string>{"current"};
    };
    auto logs = std::make_unique<presentation::LogViewModel>(source);
    load = [target = logs.get()] { target->reload(); };
    connect(
        logs.get(), &presentation::LogViewModel::loadingFinished, this,
        [&] {
          if (QThread::currentThread() != &owner) wrongThread = true;
          ++delivered;
        },
        Qt::DirectConnection);
    model = std::move(logs);
  }
  connect(
      model.get(), &QAbstractItemModel::modelReset, this,
      [&] {
        if (QThread::currentThread() != &owner) wrongThread = true;
        ++resets;
      },
      Qt::DirectConnection);
  model->moveToThread(&owner);
  connect(model.get(), &QObject::destroyed, &owner, &QThread::quit, Qt::DirectConnection);
  const auto cleanup = qScopeGuard([&] {
    model.release()->deleteLater();
    if (!owner.wait(5000)) qFatal("The model owner thread did not finish cleanup within 5 seconds");
  });
  QVERIFY(QMetaObject::invokeMethod(model.get(), load, Qt::QueuedConnection));
  QTRY_COMPARE(delivered.load(), 1);
  QVERIFY(backgroundRead->load());
  QCOMPARE(resets.load(), 1);
  QVERIFY(!wrongThread.load());
  if (overlay) {
    QCOMPARE(publishedPaths, (QStringList{QStringLiteral("C:\\$Mft"), QStringLiteral("C:\\Alpha.txt"), QStringLiteral("C:\\z.txt")}));
    QVERIFY(firstIsMetadata);
    QCOMPARE(mergedSize, QLocale().toString(12.0, 'f', 1) + QStringLiteral(" KB"));
  }
}

void AsyncModelTests::cancellationDiscardsBufferedResults_data() { backgroundResultsFollowModelThreadAffinity_data(); }
void AsyncModelTests::cancellationDiscardsBufferedResults() {
  QFETCH(bool, overlay);
  std::atomic<int> reads{0};
  int delivered = 0;
  std::unique_ptr<QAbstractItemModel> model;
  std::function<void()> load;
  std::function<void()> cancel;
  std::function<bool()> loading;
  if (overlay) {
    auto files =
        std::make_unique<presentation::OverlayFilesViewModel>(QStringLiteral("C:"), uwf::test::overlayFilesVolumeGuid(QStringLiteral("C:")),
                                                              uwf::test::overlayFilesQueryManager([&](const QString&, std::stop_token) {
                                                                ++reads;
                                                                return QVector<app::OverlayFileEntry>{{QStringLiteral("\\current.txt"), {}, false, false, 8}};
                                                              }));
    load = [target = files.get()] { target->startLoading(); };
    cancel = [target = files.get()] { target->cancelLoading(); };
    loading = [target = files.get()] { return target->loading(); };
    connect(files.get(), &presentation::OverlayFilesViewModel::entriesLoaded, this, [&] { ++delivered; });
    model = std::move(files);
  } else {
    auto source = std::make_shared<ControlledLogSource>();
    source->read = [&] {
      ++reads;
      return std::vector<std::string>{"current"};
    };
    auto logs = std::make_unique<presentation::LogViewModel>(source);
    load = [target = logs.get()] { target->reload(); };
    cancel = [target = logs.get()] { target->cancelLoading(); };
    loading = [target = logs.get()] { return target->loading(); };
    connect(logs.get(), &presentation::LogViewModel::loadingFinished, this, [&] { ++delivered; });
    model = std::move(logs);
  }
  load();
  QVERIFY(loading());
  QTRY_COMPARE(reads.load(), 1);
  cancel();
  QVERIFY(!loading());
  QTest::qWait(1100);
  QCOMPARE(delivered, 0);
  QCOMPARE(model->rowCount(), 0);
  load();
  QTRY_COMPARE(delivered, 1);
  QVERIFY(!loading());
  QCOMPARE(model->rowCount(), 1);
}

void AsyncModelTests::completionMayStartANewerRequest_data() { backgroundResultsFollowModelThreadAffinity_data(); }
void AsyncModelTests::completionMayStartANewerRequest() {
  QFETCH(bool, overlay);
  std::atomic<int> reads{0};
  int delivered = 0;
  bool restarted = false;
  bool completedWhileLoading = false;
  std::unique_ptr<QAbstractItemModel> model;
  std::function<void()> load;
  if (overlay) {
    auto files = std::make_unique<presentation::OverlayFilesViewModel>(
        QStringLiteral("C:"), uwf::test::overlayFilesVolumeGuid(QStringLiteral("C:")),
        uwf::test::overlayFilesQueryManager([&](const QString&, std::stop_token) {
          const int request = ++reads;
          return QVector<app::OverlayFileEntry>{{request == 1 ? QStringLiteral("\\old.txt") : QStringLiteral("\\current.txt"), {}, false, false, 8}};
        }));
    load = [target = files.get()] { target->startLoading(); };
    connect(files.get(), &presentation::OverlayFilesViewModel::loadingStopped, this, [&] {
      if (restarted) return;
      restarted = true;
      load();
    });
    connect(files.get(), &presentation::OverlayFilesViewModel::entriesLoaded, this, [&, target = files.get()] {
      completedWhileLoading |= target->loading();
      ++delivered;
    });
    model = std::move(files);
  } else {
    auto source = std::make_shared<ControlledLogSource>();
    source->read = [&] { return std::vector<std::string>{++reads == 1 ? "old" : "current"}; };
    auto logs = std::make_unique<presentation::LogViewModel>(source);
    load = [target = logs.get()] { target->reload(); };
    connect(logs.get(), &presentation::LogViewModel::entriesChanged, this, [&] {
      if (restarted) return;
      restarted = true;
      load();
    });
    connect(logs.get(), &presentation::LogViewModel::loadingFinished, this, [&, target = logs.get()] {
      completedWhileLoading |= target->loading();
      ++delivered;
    });
    model = std::move(logs);
  }
  load();
  QTRY_VERIFY(restarted);
  QTRY_COMPARE(delivered, 1);
  QCOMPARE(reads.load(), 2);
  QVERIFY(!completedWhileLoading);
  const QString current = model->index(0, overlay ? 0 : 3).data().toString();
  QVERIFY2(current.contains(QStringLiteral("current")), qUtf8Printable(current));
}
void AsyncModelTests::logFilteringRetainsRawRecordsAndCompleteDetails() {
  auto source = std::make_shared<ControlledLogSource>();
  source->read = [] {
    return std::vector<std::string>{"[12:00 I main] Ready", "[12:01 E registry] denied\nHKEY_LOCAL_MACHINE\\SECURITY", "[12:02 F system] fatal",
                                    "unstructured"};
  };
  presentation::LogViewModel model(source);
  auto* filtered = model.filteredModel();
  QAbstractItemModelTester contract(filtered, QAbstractItemModelTester::FailureReportingMode::QtTest);
  QSignalSpy loaded(&model, &presentation::LogViewModel::loadingFinished);
  model.reload();
  QTRY_COMPARE(loaded.count(), 1);
  QCOMPARE(model.loadState(), presentation::ContentLoadState::Ready);
  QCOMPARE(filtered->rowCount(), 4);
  model.setLevelFilter(presentation::LogLevelFilter::Error);
  QCOMPARE(filtered->rowCount(), 2);
  model.setQuery(QStringLiteral("security"));
  QCOMPARE(filtered->rowCount(), 1);
  QCOMPARE(filtered->index(0, 1).data(presentation::FullTextRole).toString(), QStringLiteral("E"));
  QCOMPARE(filtered->index(0, 3).data().toString(), QStringLiteral("denied"));
  QVERIFY(filtered->index(0, 3).data(presentation::FullTextRole).toString().contains(QStringLiteral("HKEY_LOCAL_MACHINE\\SECURITY")));
  model.setQuery(QStringLiteral("ready"));
  QCOMPARE(filtered->rowCount(), 0);
  model.setLevelFilter(presentation::LogLevelFilter::All);
  QCOMPARE(filtered->rowCount(), 1);
  model.setQuery(QStringLiteral("MAIN"));
  QCOMPARE(filtered->rowCount(), 1);
  QVERIFY(model.allRowsToText().contains(QStringLiteral("\tF\t")));
  QVERIFY(model.allRowsToText().contains(QStringLiteral("denied\nHKEY_LOCAL_MACHINE\\SECURITY")));
  model.setQuery(QStringLiteral("fatal"));
  source->read = [] { return std::vector<std::string>{"[12:03 W replacement] fatal replacement"}; };
  model.reload();
  QTRY_COMPARE(loaded.count(), 2);
  QCOMPARE(model.query(), QStringLiteral("fatal"));
  QCOMPARE(filtered->rowCount(), 1);
  QCOMPARE(filtered->index(0, 3).data().toString(), QStringLiteral("fatal replacement"));
}
void AsyncModelTests::logClearFailureRetainsTheLastCompleteSnapshot() {
  auto source = std::make_shared<ControlledLogSource>();
  source->read = [] { return std::vector<std::string>{"[12:00 I main] complete"}; };
  presentation::LogViewModel model(source);
  QSignalSpy loaded(&model, &presentation::LogViewModel::loadingFinished);
  QSignalSpy failed(&model, &presentation::LogViewModel::loadFailed);
  model.reload();
  QTRY_COMPARE(loaded.count(), 1);
  const auto complete = model.allRowsToText();
  source->clearOperation = [] { throw std::runtime_error("clear rejected"); };
  model.clear();
  QCOMPARE(failed.count(), 1);
  QCOMPARE(model.loadState(), presentation::ContentLoadState::Failed);
  QVERIFY(model.errorText().contains(QStringLiteral("clear rejected")));
  QCOMPARE(model.allRowsToText(), complete);
  QVERIFY(!model.loading());
}
void AsyncModelTests::logClearCancelsInFlightLoadBeforeModelReset() {
  auto gate = std::make_shared<test::WorkerGate>();
  const auto release = qScopeGuard([&] {
    gate->release();
    QThreadPool::globalInstance()->waitForDone(2000);
  });
  auto source = std::make_shared<ControlledLogSource>();
  std::atomic_int reads{0};
  source->read = [&, gate] {
    if (++reads == 1) {
      gate->wait({}, false);
      return std::vector<std::string>{"[12:00 I main] stale"};
    }
    return std::vector<std::string>{};
  };
  presentation::LogViewModel model(source);
  QSignalSpy finished(&model, &presentation::LogViewModel::loadingFinished);
  model.reload();
  QTRY_COMPARE(gate->started.load(), 1);
  QVERIFY(model.loading());
  bool sawResetDuringClear = false;
  bool loadingDuringReset = true;
  connect(&model, &QAbstractItemModel::modelReset, this, [&] {
    if (!sawResetDuringClear) {
      sawResetDuringClear = true;
      loadingDuringReset = model.loading();
    }
  });
  model.clear();
  QVERIFY(sawResetDuringClear);
  QVERIFY(!loadingDuringReset);
  gate->release();
  QTRY_COMPARE(finished.count(), 1);
  QCOMPARE(model.rowCount(), 0);
  QCOMPARE(model.loadState(), presentation::ContentLoadState::Empty);
}
void AsyncModelTests::logClearDuringModelResetIsSerializedWithoutNestedReset() {
  auto source = std::make_shared<ControlledLogSource>();
  std::atomic_int reads{0};
  source->read = [&] {
    return ++reads == 1 ? std::vector<std::string>{"[12:00 I main] stale"} : std::vector<std::string>{};
  };
  presentation::LogViewModel model(source);
  QAbstractItemModelTester tester(&model, QAbstractItemModelTester::FailureReportingMode::QtTest);
  QSignalSpy finished(&model, &presentation::LogViewModel::loadingFinished);
  int resetDepth = 0;
  int maxResetDepth = 0;
  bool clearedOnce = false;
  connect(&model, &QAbstractItemModel::modelAboutToBeReset, this, [&] {
    maxResetDepth = std::max(maxResetDepth, ++resetDepth);
    if (!clearedOnce) {
      clearedOnce = true;
      model.clear();
    }
  });
  connect(&model, &QAbstractItemModel::modelReset, this, [&] { --resetDepth; });
  model.reload();
  QTRY_COMPARE(finished.count(), 1);
  QCOMPARE(resetDepth, 0);
  QCOMPARE(maxResetDepth, 1);
  QCOMPARE(source->clears, 1);
  QCOMPARE(model.rowCount(), 0);
  QCOMPARE(model.loadState(), presentation::ContentLoadState::Empty);
}
void AsyncModelTests::cancelDuringPublicationSuppressesStaleCompletion() {
  // 1. LogViewModel::cancelLoading() during modelAboutToBeReset aborts publication cleanly.
  {
    auto source = std::make_shared<ControlledLogSource>();
    source->read = [] { return std::vector<std::string>{"[12:00 I main] late"}; };
    presentation::LogViewModel model(source);
    QAbstractItemModelTester tester(&model, QAbstractItemModelTester::FailureReportingMode::QtTest);
    QSignalSpy finished(&model, &presentation::LogViewModel::loadingFinished);
    QSignalSpy canceled(&model, &presentation::LogViewModel::loadingCanceled);
    connect(&model, &QAbstractItemModel::modelAboutToBeReset, this, [&] { model.cancelLoading(); });
    model.reload();
    QTRY_COMPARE(canceled.count(), 1);
    QCoreApplication::sendPostedEvents();
    QCOMPARE(finished.count(), 0);
    QCOMPARE(model.rowCount(), 0);
    QCOMPARE(model.loadState(), presentation::ContentLoadState::Canceled);
  }
  // 2. OverlayFilesViewModel::cancelLoading() during modelAboutToBeReset aborts publication cleanly.
  {
    presentation::OverlayFilesViewModel model(
        QStringLiteral("C:"), uwf::test::overlayFilesVolumeGuid(QStringLiteral("C:")),
        uwf::test::overlayFilesQueryManager([](const QString&, std::stop_token) {
          return QVector<app::OverlayFileEntry>{{QStringLiteral("\\late.txt"), {}, false, false, 64}};
        }));
    QAbstractItemModelTester tester(&model, QAbstractItemModelTester::FailureReportingMode::QtTest);
    QSignalSpy loaded(&model, &presentation::OverlayFilesViewModel::entriesLoaded);
    QSignalSpy stopped(&model, &presentation::OverlayFilesViewModel::loadingStopped);
    connect(&model, &QAbstractItemModel::modelAboutToBeReset, this, [&] { model.cancelLoading(); });
    model.startLoading();
    QTRY_COMPARE(stopped.count(), 1);
    QCoreApplication::sendPostedEvents();
    QCOMPARE(loaded.count(), 0);
    QCOMPARE(model.rowCount(), 0);
    QCOMPARE(model.loadState(), presentation::ContentLoadState::Canceled);
  }
}
}  // namespace

QTEST_GUILESS_MAIN(AsyncModelTests)
#include "AsyncModelTests.moc"
