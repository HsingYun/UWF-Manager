// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#include <future>

#include "infrastructure/windows/filesystem/WindowsTextFileIo.h"

namespace {
using Outcome = uwf::app::TextFileCreationResult::Outcome;

QStringList entries(const QString& directory) { return QDir(directory).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System); }

class WindowsTextFileCreationTests final : public QObject {
  Q_OBJECT

 private slots:
  void createsCompleteUtf8TextWithoutTemporaryArtifacts() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto parent = directory.filePath(QStringLiteral("配置 目录"));
    QVERIFY(QDir().mkdir(parent));
    const auto path = QDir(parent).filePath(QStringLiteral("UWF.ini"));
    const QString text = QStringLiteral("[UI]\nTheme=dark\nLanguage=zh_CN\nHubVisible=false\n; Unicode 内容\n");
    const auto result = uwf::windows::createUtf8TextFile(path, text);
    QVERIFY2(result.outcome == Outcome::Created, qUtf8Printable(result.error));
    QVERIFY(result.error.isEmpty());
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), text.toUtf8());
    QCOMPARE(entries(parent), QStringList{QStringLiteral("UWF.ini")});
  }

  void existingEntriesAreNeverOverwritten_data() {
    QTest::addColumn<bool>("directoryTarget");
    QTest::newRow("file") << false;
    QTest::newRow("directory") << true;
  }

  void existingEntriesAreNeverOverwritten() {
    QFETCH(bool, directoryTarget);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = directory.filePath(QStringLiteral("UWF.ini"));
    if (directoryTarget) QVERIFY(QDir().mkdir(path));
    const auto preservedPath = directoryTarget ? QDir(path).filePath(QStringLiteral("preserve.txt")) : path;
    const QByteArray original("user-maintained contents\n");
    QFile preserved(preservedPath);
    QVERIFY(preserved.open(QIODevice::WriteOnly));
    QCOMPARE(preserved.write(original), original.size());
    preserved.close();
    const auto modified = QFileInfo(preservedPath).lastModified();

    const auto result = uwf::windows::createUtf8TextFile(path, QStringLiteral("replacement"));
    QCOMPARE(result.outcome, Outcome::AlreadyExists);
    QCOMPARE(QFileInfo(path).isDir(), directoryTarget);
    QCOMPARE(QFileInfo(preservedPath).lastModified(), modified);
    QVERIFY(preserved.open(QIODevice::ReadOnly));
    QCOMPARE(preserved.readAll(), original);
    QCOMPARE(entries(directory.path()), QStringList{QStringLiteral("UWF.ini")});
    if (directoryTarget) QCOMPARE(entries(path), QStringList{QStringLiteral("preserve.txt")});
  }

  void concurrentCreatorsPublishExactlyOneCompleteFile() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = directory.filePath(QStringLiteral("UWF.ini"));
    const QString firstText = QStringLiteral("Creator A · 第一份\n").repeated(4096);
    const QString secondText = QStringLiteral("Creator B · 第二份\n").repeated(4096);
    std::promise<void> ready;
    const auto start = ready.get_future().share();
    auto first = std::async(std::launch::async, [path, firstText, start] {
      start.wait();
      return uwf::windows::createUtf8TextFile(path, firstText);
    });
    auto second = std::async(std::launch::async, [path, secondText, start] {
      start.wait();
      return uwf::windows::createUtf8TextFile(path, secondText);
    });
    ready.set_value();
    const auto firstResult = first.get();
    const auto secondResult = second.get();
    QVERIFY2((firstResult.outcome == Outcome::Created && secondResult.outcome == Outcome::AlreadyExists) ||
                 (firstResult.outcome == Outcome::AlreadyExists && secondResult.outcome == Outcome::Created),
             qUtf8Printable(QStringLiteral("First creator: %1; second creator: %2").arg(firstResult.error, secondResult.error)));
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), (firstResult.outcome == Outcome::Created ? firstText : secondText).toUtf8());
    QCOMPARE(entries(directory.path()), QStringList{QStringLiteral("UWF.ini")});
  }

  void missingParentFailsWithoutCreatingDirectoriesOrPartialFiles() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto result = uwf::windows::createUtf8TextFile(directory.filePath(QStringLiteral("missing/nested/UWF.ini")), QStringLiteral("contents"));
    QCOMPARE(result.outcome, Outcome::Failed);
    QVERIFY(!result.error.isEmpty());
    QVERIFY(entries(directory.path()).isEmpty());
  }

  void rejectsRelativePaths_data() {
    QTest::addColumn<QString>("path");
    QTest::newRow("empty") << QString{};
    QTest::newRow("current-directory") << QStringLiteral(".");
    QTest::newRow("filename") << QStringLiteral("UWF.ini");
    QTest::newRow("relative-directory") << QStringLiteral("relative/UWF.ini");
    QTest::newRow("drive-relative") << QStringLiteral("C:UWF.ini");
  }

  void rejectsRelativePaths() {
    QFETCH(QString, path);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto previous = QDir::currentPath();
    const auto restore = qScopeGuard([&] { QDir::setCurrent(previous); });
    QVERIFY(QDir::setCurrent(directory.path()));
    const auto result = uwf::windows::createUtf8TextFile(path, QStringLiteral("contents"));
    QCOMPARE(result.outcome, Outcome::Failed);
    QVERIFY(!result.error.isEmpty());
    QVERIFY(entries(directory.path()).isEmpty());
  }

  void replacingExistingFilePreservesCustomNtfsAcl() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = directory.filePath(QStringLiteral("acl-preserved.cmd"));
    const auto created = uwf::windows::createUtf8TextFile(path, QStringLiteral("initial\n"));
    QCOMPARE(created.outcome, Outcome::Created);

    const std::wstring nativePath = QDir::toNativeSeparators(path).toStdWString();
    PSECURITY_DESCRIPTOR currentSd = nullptr;
    PACL currentDacl = nullptr;
    const DWORD queryStatus =
        GetNamedSecurityInfoW(nativePath.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &currentDacl, nullptr, &currentSd);
    QCOMPARE(queryStatus, static_cast<DWORD>(ERROR_SUCCESS));
    const auto freeCurrentSd = qScopeGuard([&] {
      if (currentSd) LocalFree(currentSd);
    });

    PSID guestsSid = nullptr;
    QVERIFY(ConvertStringSidToSidW(L"S-1-5-32-546", &guestsSid));
    const auto freeGuestsSid = qScopeGuard([&] {
      if (guestsSid) LocalFree(guestsSid);
    });
    EXPLICIT_ACCESS_W entry{};
    entry.grfAccessPermissions = GENERIC_READ;
    entry.grfAccessMode = GRANT_ACCESS;
    entry.grfInheritance = NO_INHERITANCE;
    entry.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    entry.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
    entry.Trustee.ptstrName = reinterpret_cast<LPWSTR>(guestsSid);

    PACL customDacl = nullptr;
    QCOMPARE(SetEntriesInAclW(1, &entry, currentDacl, &customDacl), static_cast<DWORD>(ERROR_SUCCESS));
    const auto freeCustomDacl = qScopeGuard([&] {
      if (customDacl) LocalFree(customDacl);
    });
    QCOMPARE(SetNamedSecurityInfoW(const_cast<LPWSTR>(nativePath.c_str()), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, customDacl, nullptr),
             static_cast<DWORD>(ERROR_SUCCESS));

    const auto readSddl = [&]() -> QString {
      PSECURITY_DESCRIPTOR sd = nullptr;
      const DWORD status = GetNamedSecurityInfoW(nativePath.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, nullptr, nullptr, &sd);
      if (status != ERROR_SUCCESS || !sd) return {};
      const auto freeSd = qScopeGuard([&] { LocalFree(sd); });
      LPWSTR text = nullptr;
      if (!ConvertSecurityDescriptorToStringSecurityDescriptorW(sd, SDDL_REVISION_1, DACL_SECURITY_INFORMATION, &text, nullptr) || !text) return {};
      const auto freeText = qScopeGuard([&] { LocalFree(text); });
      return QString::fromWCharArray(text);
    };
    const QString beforeSddl = readSddl();
    QVERIFY(!beforeSddl.isEmpty());
    QVERIFY(beforeSddl.contains(QStringLiteral("BG")));

    const QString replacement = QStringLiteral("replaced content\n");
    const auto replaced = uwf::windows::writeUtf8TextFile(path, replacement);
    QCOMPARE(replaced.failure, uwf::app::TextFileWriteResult::Failure::None);
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), replacement.toUtf8());
    QCOMPARE(readSddl(), beforeSddl);
    QCOMPARE(entries(directory.path()), QStringList{QStringLiteral("acl-preserved.cmd")});
  }

  void readBoundedTextFileEnforcesExactLimitAndRejectsDirectories() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = directory.filePath(QStringLiteral("bounded.txt"));
    const auto created = uwf::windows::createUtf8TextFile(path, QStringLiteral("12345"));
    QCOMPARE(created.outcome, Outcome::Created);

    const auto exact = uwf::windows::readBoundedTextFile(path, 5);
    QCOMPARE(exact.failure, uwf::app::TextFileReadResult::Failure::None);
    QCOMPARE(exact.bytes, QByteArray("12345"));

    const auto tooLarge = uwf::windows::readBoundedTextFile(path, 4);
    QCOMPARE(tooLarge.failure, uwf::app::TextFileReadResult::Failure::TooLarge);
    QVERIFY(tooLarge.bytes.isEmpty());

    const auto directoryRead = uwf::windows::readBoundedTextFile(directory.path(), 64);
    QCOMPARE(directoryRead.failure, uwf::app::TextFileReadResult::Failure::Open);
  }
};
}  // namespace

QTEST_APPLESS_MAIN(WindowsTextFileCreationTests)
#include "WindowsTextFileCreationTests.moc"
