// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/models/backupio.h>
#include <test/qt_test_registry.h>
#include <util/fs.h>

#include <QDir>
#include <QFile>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QUrl>
#include <QtTest/QtTest>

#include <array>
#include <string>
#include <thread>
#include <vector>
#ifndef WIN32
#include <unistd.h>
#endif

namespace {

bool Save(const QString& path, const QByteArray& bytes)
{
    QFile file{path};
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

QByteArray Load(const QString& path)
{
    QFile file{path};
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}

//! Root ignores file permissions, so a permission-denied setup denies nothing.
bool PermissionsDenyThisUser()
{
#ifndef WIN32
    return geteuid() != 0;
#else
    return true;
#endif
}

bool HardLink(const QString& target, const QString& link)
{
    std::error_code error;
    const auto t = target.toUtf8();
    const auto l = link.toUtf8();
    fs::create_hard_link(
        fs::PathFromString(std::string(t.constData(), static_cast<size_t>(t.size()))),
        fs::PathFromString(std::string(l.constData(), static_cast<size_t>(l.size()))),
        error);
    return !error;
}

} // namespace

class BackupPolicyTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void destinationNormalization_data()
    {
        QTest::addColumn<QString>("selected");
        QTest::addColumn<QString>("final");
        QTest::addColumn<bool>("renamed");
        QTest::newRow("bak") << "archive.bak" << "archive.bak" << false;
        QTest::newRow("dat") << "archive.dat" << "archive.dat" << false;
        QTest::newRow("uppercase") << "archive.BAK" << "archive.BAK" << false;
        QTest::newRow("bare") << "archive" << "archive.bak" << true;
        QTest::newRow("other-suffix") << "archive.v1" << "archive.v1.bak" << true;
        QTest::newRow("trailing-dot") << "archive." << "archive..bak" << true;
        QTest::newRow("unicode") << QString::fromUtf8("备份.bak") << QString::fromUtf8("备份.bak") << false;
        QTest::newRow("whitespace-name") << "a b.bak" << "a b.bak" << false;
    }

    void destinationNormalization()
    {
        QFETCH(QString, selected);
        QFETCH(QString, final);
        QFETCH(bool, renamed);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto proposal = backup::Inspect(dir.filePath(selected), QStringLiteral("wallet"));
        QCOMPARE(proposal.path, dir.filePath(final));
        QCOMPARE(proposal.renamed, renamed);
        QVERIFY(!proposal.exists);
        QCOMPARE(proposal.error, backup::Error::None);
        const auto url = backup::Inspect(QUrl::fromLocalFile(dir.filePath(selected)).toString(), QStringLiteral("wallet"));
        QCOMPARE(url.path, proposal.path);
        QCOMPARE(url.error, backup::Error::None);
    }

    void malformedAndUnsupportedPaths()
    {
        for (const QString& raw : std::array<QString, 9>{
                 QString{},
                 QStringLiteral("  "),
                 QString(32'769, QLatin1Char('x')),
                 QString::fromLatin1("a\0b", 3),
                 QStringLiteral("https://remote/backup"),
                 QStringLiteral("file:invalid%zz"),
                 QStringLiteral("file://"),
                 QStringLiteral("file://[invalid"),
                 QStringLiteral("file:///tmp/invalid%00.bak"),
             }) {
            QCOMPARE(backup::Inspect(raw, QStringLiteral("wallet")).error, backup::Error::InvalidPath);
        }
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QCOMPARE(backup::Inspect(dir.filePath("missing/a.bak"), QStringLiteral("wallet")).error, backup::Error::Inspection);
        const auto directory = backup::Inspect(dir.path(), QStringLiteral("folder/wallet\\name"));
        QCOMPARE(directory.path, dir.filePath("folder_wallet_name.bak"));
        QVERIFY(!directory.renamed);
        QCOMPARE(backup::Inspect(dir.path(), QString{}).path, dir.filePath("wallet.bak"));
        QVERIFY(Save(dir.filePath("target.bak"), "original"));
        QCOMPARE(backup::Inspect(dir.filePath("target.bak/child.bak"), QStringLiteral("wallet")).error, backup::Error::Inspection);
        QVERIFY(QFile::link(dir.filePath("target.bak"), dir.filePath("link.bak")));
        QCOMPARE(backup::Inspect(dir.filePath("link.bak"), QStringLiteral("wallet")).error, backup::Error::UnsupportedTarget);
    }

    void writeRequiresUnchangedApprovedDestination_data()
    {
        QTest::addColumn<bool>("exists");
        QTest::addColumn<bool>("approve");
        QTest::addColumn<bool>("change");
        QTest::newRow("new-file") << false << false << false;
        QTest::newRow("new-file-created-before-write") << false << false << true;
        QTest::newRow("existing-unapproved") << true << false << false;
        QTest::newRow("existing-approved") << true << true << false;
    }

    void writeRequiresUnchangedApprovedDestination()
    {
        QFETCH(bool, exists);
        QFETCH(bool, approve);
        QFETCH(bool, change);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("archive.bak");
        if (exists) QVERIFY(Save(path, "original"));
        const auto proposal = backup::Inspect(path, QStringLiteral("wallet"));
        if (change) QVERIFY(Save(path, "interloper"));
        backup::FileGuard guard;
        int calls{0};
        const auto err = backup::Write(proposal, approve, [&](const std::string& staged) {
            ++calls;
            return Save(QString::fromUtf8(staged.data(), static_cast<qsizetype>(staged.size())), "new-backup");
        }, guard);
        const bool success = (!exists || approve) && !change;
        QCOMPARE(err, success ? backup::Error::None : backup::Error::Changed);
        QCOMPARE(calls, exists && !approve ? 0 : 1);
        QCOMPARE(Load(path), success ? QByteArray("new-backup") : change ? QByteArray("interloper") : QByteArray("original"));
        QCOMPARE(QDir{dir.path()}.entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot).size(), 1);
    }

    void producerFailureAndInvalidStaging_data()
    {
        QTest::addColumn<int>("kind");
        for (int i = 0; i < 4; ++i) QTest::newRow(qPrintable(QString("failure-%1").arg(i))) << i;
    }

    void producerFailureAndInvalidStaging()
    {
        QFETCH(int, kind);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("archive.bak");
        QVERIFY(Save(path, "original"));
        const auto proposal = backup::Inspect(path, QStringLiteral("wallet"));
        backup::FileGuard guard;
        const auto err = backup::Write(proposal, true, [&](const std::string& staged) {
            const QString stage = QString::fromUtf8(staged.data(), static_cast<qsizetype>(staged.size()));
            if (kind == 0) return false;
            if (kind == 1) return true;
            if (kind == 2) return QDir{}.mkdir(stage);
            return QFile::link(path, stage);
        }, guard);
        QCOMPARE(err, backup::Error::CoreBackup);
        QCOMPARE(Load(path), QByteArray("original"));
        QCOMPARE(QDir{dir.path()}.entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot).size(), 1);
    }

    void failedPreparationPreservesDestination()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString parent = dir.filePath("gone");
        QVERIFY(QDir{}.mkdir(parent));
        const QString path = QDir{parent}.filePath("archive.bak");
        const auto proposal = backup::Inspect(path, QStringLiteral("wallet"));
        QVERIFY(QDir{}.rmdir(parent));
        backup::FileGuard guard;
        bool called{false};
        QCOMPARE(backup::Write(proposal, false, [&](const auto&) { called = true; return true; }, guard), backup::Error::Staging);
        QVERIFY(!called);
        backup::Proposal invalid;
        QCOMPARE(backup::Write(invalid, false, {}, guard), backup::Error::Changed);
        invalid.path = path;
        invalid.error = backup::Error::Inspection;
        QCOMPARE(backup::Write(invalid, false, {}, guard), backup::Error::Changed);
    }

    void targetMutationDuringCoreBackup_data()
    {
        QTest::addColumn<int>("mutation");
        QTest::addColumn<int>("expected");
        QTest::newRow("removed") << 0 << int(backup::Error::Changed);
        QTest::newRow("replaced-with-directory") << 1 << int(backup::Error::UnsupportedTarget);
        QTest::newRow("replaced-with-symlink") << 2 << int(backup::Error::UnsupportedTarget);
    }

    void targetMutationDuringCoreBackup()
    {
        QFETCH(int, mutation);
        QFETCH(int, expected);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("archive.bak");
        QVERIFY(Save(path, "original"));
        const auto proposal = backup::Inspect(path, QStringLiteral("wallet"));
        backup::FileGuard guard;
        const auto err = backup::Write(proposal, true, [&](const std::string& stage) {
            const QString staged = QString::fromUtf8(stage.data(), static_cast<qsizetype>(stage.size()));
            if (!Save(staged, "new-backup")) return false;
            if (!QFile::remove(path)) return false;
            if (mutation == 1) return QDir{}.mkdir(path);
            if (mutation == 2) return QFile::link(staged, path);
            return true;
        }, guard);
        QCOMPARE(err, backup::Error(expected));
        if (mutation == 0) QVERIFY(!QFileInfo::exists(path));
        if (mutation == 1) QVERIFY(QFileInfo{path}.isDir());
        if (mutation == 2) QVERIFY(QFileInfo{path}.isSymLink());
    }

    void failedInstallPreservesApprovedDestination_data()
    {
        QTest::addColumn<bool>("exists");
        QTest::newRow("new-file") << false;
        QTest::newRow("existing-file") << true;
    }

    void failedInstallPreservesApprovedDestination()
    {
        QFETCH(bool, exists);
        if (!PermissionsDenyThisUser()) QSKIP("Running as root: a directory without write permission still accepts the install.");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("archive.bak");
        if (exists) QVERIFY(Save(path, "original"));
        const auto proposal = backup::Inspect(path, QStringLiteral("wallet"));
        backup::FileGuard guard;
        QString stage;
        const auto permissions = qScopeGuard([&] { QFile::setPermissions(dir.path(), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner); });
        const auto err = backup::Write(proposal, exists, [&](const std::string& staged) {
            stage = QString::fromUtf8(staged.data(), static_cast<qsizetype>(staged.size()));
            return Save(stage, "new-backup") && QFile::setPermissions(dir.path(), QFile::ReadOwner | QFile::ExeOwner);
        }, guard);
        QVERIFY(QFile::setPermissions(dir.path(), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        QCOMPARE(err, backup::Error::Install);
        QCOMPARE(QFileInfo::exists(path), exists);
        if (exists) QCOMPARE(Load(path), QByteArray("original"));
        if (QFileInfo::exists(stage)) QVERIFY(QFile::remove(stage));
        QDir{}.rmdir(QFileInfo{stage}.absolutePath());
    }

    void walletDatabasesAreRefusedByFileIdentity_data()
    {
        QTest::addColumn<int>("target");
        QTest::newRow("database") << 0;
        QTest::newRow("hard-link") << 1;
        QTest::newRow("journal") << 2;
        QTest::newRow("other-file") << 3;
        QTest::newRow("new-file") << 4;
    }

    void walletDatabasesAreRefusedByFileIdentity()
    {
        QFETCH(int, target);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(QDir{dir.path()}.mkdir("wallet"));
        const QString database = dir.filePath("wallet/wallet.dat");
        QVERIFY(Save(database, "live wallet"));
        QVERIFY(Save(database + "-journal", "journal"));
        backup::FileGuard guard;
        guard.wallet_files = [database] { return std::vector<QString>{database}; };
        backup::Proposal proposal;
        if (target == 2) {
            proposal.path = database + "-journal";
            proposal.exists = true;
        } else {
            QString path = database;
            if (target == 1) { path = dir.filePath("alias.dat"); QVERIFY(HardLink(database, path)); }
            if (target == 3) { path = dir.filePath("archive.bak"); QVERIFY(Save(path, "older backup")); }
            if (target == 4) path = dir.filePath("fresh.bak");
            proposal = backup::Inspect(path, QStringLiteral("wallet"));
        }
        const bool refused = target <= 2;
        QCOMPARE(backup::Screen(proposal, guard).error, refused ? backup::Error::WalletFile : backup::Error::None);
        const auto err = backup::Write(proposal, true, [](const std::string& stage) {
            return Save(QString::fromUtf8(stage.data(), static_cast<qsizetype>(stage.size())), "backup");
        }, guard);
        QCOMPARE(err, refused ? backup::Error::WalletFile : backup::Error::None);
        QCOMPARE(Load(database), QByteArray("live wallet"));
        QCOMPARE(Load(database + "-journal"), QByteArray("journal"));
    }

    void approvedDestinationReplacedByAWalletLinkIsRefused()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString database = dir.filePath("wallet.dat");
        const QString path = dir.filePath("archive.bak");
        QVERIFY(Save(database, "same bytes"));
        QVERIFY(Save(path, "same bytes"));
        backup::FileGuard guard;
        guard.wallet_files = [database] { return std::vector<QString>{database}; };
        const auto proposal = backup::Screen(backup::Inspect(path, QStringLiteral("wallet")), guard);
        QCOMPARE(proposal.error, backup::Error::None);
        QVERIFY(proposal.exists);
        QVERIFY(QFile::remove(path));
        QVERIFY(HardLink(database, path));
        const auto err = backup::Write(proposal, true, [](const std::string& stage) {
            return Save(QString::fromUtf8(stage.data(), static_cast<qsizetype>(stage.size())), "backup");
        }, guard);
        QCOMPARE(err, backup::Error::WalletFile);
        QCOMPARE(Load(database), QByteArray("same bytes"));
    }

    void unrelatedSqliteFileWithApplicationIdIsNotModifiedByScreen()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("geo.bak");
        QByteArray original(512, '\0');
        original.replace(0, 16, QByteArray("SQLite format 3\0", 16));
        original.replace(16, 16, QByteArray::fromHex("02000101004020200000000300000001"));
        original.replace(32, 16, QByteArray::fromHex("00000000000000000000000100000000"));
        original.replace(48, 16, QByteArray::fromHex("0000000000000000000000000000283d"));
        original.replace(64, 16, QByteArray::fromHex("0000000047504b470000000000000000"));
        original.replace(80, 16, QByteArray::fromHex("00000000000000000000000000000003"));
        original.replace(96, 16, QByteArray::fromHex("002e7a710d0000000002000000000000"));
        QVERIFY(Save(path, original));

        backup::FileGuard guard;
        const auto proposal = backup::Inspect(path, QStringLiteral("wallet"));
        QVERIFY(proposal.exists);
        QCOMPARE(backup::Screen(proposal, guard).error, backup::Error::None);
        QCOMPARE(Load(path), original);
        QVERIFY(!QFile::exists(path + "-journal"));
    }

    void competingWalletsCannotOverwriteWithoutFreshConsent()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("archive.bak");
        const auto proposal = backup::Inspect(path, QStringLiteral("wallet"));
        backup::FileGuard guard;
        std::array<backup::Error, 2> results{};
        std::array<std::thread, 2> threads;
        for (size_t i = 0; i < threads.size(); ++i) {
            threads[i] = std::thread{[&, i] {
                results[i] = backup::Write(proposal, false, [i](const std::string& stage) {
                    return Save(QString::fromUtf8(stage.data(), static_cast<qsizetype>(stage.size())), i ? "wallet-B" : "wallet-A");
                }, guard);
            }};
        }
        for (auto& thread : threads) thread.join();
        QCOMPARE(int(results[0] == backup::Error::None) + int(results[1] == backup::Error::None), 1);
        QVERIFY(results[0] == backup::Error::Changed || results[1] == backup::Error::Changed);
        const auto bytes = Load(path);
        QVERIFY(bytes == "wallet-A" || bytes == "wallet-B");
    }

    void writtenBackupHasOwnerOnlyPermissions()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("owner-only.bak");
        const auto proposal = backup::Inspect(path, QStringLiteral("wallet"));
        backup::FileGuard guard;
        const auto err = backup::Write(proposal, false, [](const std::string& stage) {
            return Save(QString::fromUtf8(stage.data(), static_cast<qsizetype>(stage.size())), "secret-backup");
        }, guard);
        QCOMPARE(err, backup::Error::None);
#ifndef _WIN32
        const auto perms = QFile::permissions(path);
        QVERIFY(perms.testFlag(QFileDevice::ReadOwner));
        QVERIFY(perms.testFlag(QFileDevice::WriteOwner));
        QVERIFY(!perms.testFlag(QFileDevice::ReadGroup));
        QVERIFY(!perms.testFlag(QFileDevice::WriteGroup));
        QVERIFY(!perms.testFlag(QFileDevice::ReadOther));
        QVERIFY(!perms.testFlag(QFileDevice::WriteOther));
#endif
    }
};

BITCOINQML_REGISTER_QT_TEST(BackupPolicyTests)
#include <test_backupio.moc>
