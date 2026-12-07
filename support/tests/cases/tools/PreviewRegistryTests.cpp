// SPDX-License-Identifier: GPL-3.0-or-later
#include <QTest>
#include <algorithm>

#include "application/commit/CommitPlanner.h"
#include "tools/preview/PreviewFileSystem.h"
#include "tools/preview/PreviewRegistry.h"

namespace {
using namespace uwf;
using Fake = simulation::FakeUwfBackend;
using Kind = app::CommitTargetKind;

class PreviewRegistryTests final : public QObject {
  Q_OBJECT
 private slots:
  void registryPickerAndRecursiveCommitFollowTheSameVisibleState() {
    Fake::State state;
    preview::seedPreviewRegistry(state);
    const auto system = std::make_shared<Fake>(state);
    const preview::PreviewRegistryBrowser browser(system);
    const preview::PreviewFileSystem traversal({}, system);
    const std::string key = R"(HKEY_LOCAL_MACHINE\SOFTWARE\MyApp)";
    const QString path = QString::fromStdString(key);
    const app::CommitNode root{Kind::RegistryKey, path, {}, {}};

    const auto hives = browser.rootHiveLongNames({});
    QVERIFY(std::ranges::find(hives, "HKEY_LOCAL_MACHINE") != hives.end());
    const auto software = browser.subkeyNames(R"(HKEY_LOCAL_MACHINE\SOFTWARE)", {});
    QVERIFY(std::ranges::find(software, "MyApp") != software.end());
    QVERIFY(traversal.exists(root));
    QCOMPARE(browser.subkeyNames(key, {}), (std::vector<std::string>{"Data", "Settings"}));
    const app::CommitNode defaultValue{Kind::RegistryValue, path, {}, {}};
    QVERIFY(traversal.exists(defaultValue));
    QVERIFY(std::ranges::any_of(browser.values(key, {}), [](const auto& value) { return value.name.empty() && value.data && value.data->empty(); }));

    state.overlay.registryKeys[key + "\\Data"] = false;
    state.overlay.registry[{key, "Enabled"}] = std::nullopt;
    state.overlay.registry[{key, ""}] = "updated";
    system->seed(std::move(state));
    const auto nestedKey = key + "\\Settings\\Nested";
    system->seedRegistryValue(nestedKey, "OverlayOnly", "new", Fake::Storage::Overlay);

    QCOMPARE(browser.subkeyNames(key, {}), (std::vector<std::string>{"Settings"}));
    QCOMPARE(browser.subkeyNames(key + "\\Settings", {}), (std::vector<std::string>{"Nested"}));
    const auto values = browser.values(key, {});
    QVERIFY(std::ranges::none_of(values, [](const auto& value) { return value.name == "Enabled"; }));
    const auto changed = std::ranges::find(values, std::string{}, &app::RegistryValueInfo::name);
    QVERIFY(changed != values.end() && changed->data);
    QCOMPARE(std::string(changed->data->begin(), changed->data->end()), std::string("updated"));
    QVERIFY(!traversal.exists({Kind::RegistryValue, path, QStringLiteral("Enabled"), {}}));
    QVERIFY(!traversal.exists({Kind::RegistryKey, path + QStringLiteral("\\Data"), {}, {}}));

    const auto plan = app::prepareCommit({.target = root}, traversal, {}, {}, {});
    QCOMPARE(plan.progress().failed, 0);
    const auto targets = plan.targets();
    QVERIFY(std::ranges::all_of(targets, [&](const auto& target) { return traversal.exists(target); }));
    const app::CommitNode installPath{Kind::RegistryValue, path, QStringLiteral("InstallPath"), {}};
    const app::CommitNode nestedValue{Kind::RegistryValue, QString::fromStdString(nestedKey), QStringLiteral("OverlayOnly"), {}};
    QCOMPARE(targets.size(), 3);
    for (const auto& expected : {defaultValue, installPath, nestedValue})
      QVERIFY(std::ranges::any_of(targets, [&](const auto& target) { return target.identity() == expected.identity(); }));
  }
};
}  // namespace

QTEST_APPLESS_MAIN(PreviewRegistryTests)
#include "PreviewRegistryTests.moc"
