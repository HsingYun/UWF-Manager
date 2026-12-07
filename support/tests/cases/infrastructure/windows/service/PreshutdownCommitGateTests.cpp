// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QTest>
#include <chrono>

#include "infrastructure/windows/service/PreshutdownCommitGate.h"

namespace {
using uwf::windows::PreshutdownCommitGate;
using Clock = PreshutdownCommitGate::Clock;

class PreshutdownCommitGateTests final : public QObject {
  Q_OBJECT
 private slots:
  void recentPrecommitSkipsExactlyOneServiceCommit() {
    PreshutdownCommitGate gate;
    const auto now = Clock::time_point{};
    QVERIFY(!gate.consumeHandled(now));
    gate.markHandled(now);
    QVERIFY(gate.consumeHandled(now));
    QVERIFY(!gate.consumeHandled(now));
  }

  void receiptExpiresAfterLifetime_data() {
    QTest::addColumn<qint64>("elapsedMilliseconds");
    QTest::addColumn<bool>("canSkip");
    const qint64 lifetime = std::chrono::duration_cast<std::chrono::milliseconds>(PreshutdownCommitGate::kReceiptLifetime).count();
    QTest::newRow("before-deadline") << lifetime - 1 << true;
    QTest::newRow("at-deadline") << lifetime << true;
    QTest::newRow("after-deadline") << lifetime + 1 << false;
  }
  void receiptExpiresAfterLifetime() {
    QFETCH(qint64, elapsedMilliseconds);
    QFETCH(bool, canSkip);
    PreshutdownCommitGate gate;
    const auto started = Clock::time_point{};
    gate.markHandled(started);
    const auto shutdown = started + std::chrono::milliseconds{elapsedMilliseconds};
    QCOMPARE(gate.consumeHandled(shutdown), canSkip);
    QVERIFY(!gate.consumeHandled(shutdown));
  }

  void aNewCompletedPrecommitRenewsTheWindow() {
    PreshutdownCommitGate gate;
    const auto started = Clock::time_point{};
    const auto step = PreshutdownCommitGate::kReceiptLifetime - std::chrono::seconds{10};
    gate.markHandled(started);
    gate.markHandled(started + step);
    QVERIFY(gate.consumeHandled(started + step + step));
    QVERIFY(!gate.consumeHandled(started + step + step));
  }

  void requiringCommitRevokesTheRecentReceipt() {
    PreshutdownCommitGate gate;
    const auto started = Clock::time_point{};
    gate.markHandled(started);
    gate.requireCommit();
    QVERIFY(!gate.consumeHandled(started + std::chrono::seconds{10}));
    gate.markHandled(started + std::chrono::seconds{20});
    QVERIFY(gate.consumeHandled(started + std::chrono::seconds{30}));
  }
};
}  // namespace

QTEST_APPLESS_MAIN(PreshutdownCommitGateTests)
#include "PreshutdownCommitGateTests.moc"
