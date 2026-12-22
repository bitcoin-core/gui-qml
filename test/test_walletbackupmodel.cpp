// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/models/walletbackupmodel.h>
#include <qml/walletsession.h>
#include <test/mocks/manualexecutor.h>
#include <test/mocks/mockwallet.h>
#include <test/qt_test_registry.h>

#include <QDir>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace {

bool WriteBytes(const QString& path, const QByteArray& bytes)
{
    QFile file{path};
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

QByteArray ReadBytes(const QString& path)
{
    QFile file{path};
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}

class FakeBackupWallet : public MockWallet
{
public:
    std::string wallet_name{"mywallet"};
    QByteArray payload{"fresh-backup-bytes"};
    int backup_calls{0};
    bool fail_backup{false};

    std::string getWalletName() override { return wallet_name; }
    bool backupWallet(const std::string& path) override
    {
        ++backup_calls;
        if (fail_backup) return false;
        return WriteBytes(QString::fromStdString(path), payload);
    }
};

} // namespace

class WalletBackupModelTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void appendedSuffixCollisionRequiresOverwriteConfirmation()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString existing = dir.filePath("archive.bak");
        QVERIFY(WriteBytes(existing, "original-backup"));

        ManualExecutor executor;
        auto fake = std::make_unique<FakeBackupWallet>();
        auto* fake_ptr = fake.get();
        auto session = WalletSession::Create(executor, std::move(fake));
        WalletBackupModel model{session};
        QSignalSpy finished_spy{&model, &WalletBackupModel::backupFinished};

        // User chooses "archive" without extension -> Inspect appends ".bak"
        // and detects an existing file (#1082). Must pause for confirmation.
        QVERIFY(model.backupWallet(dir.filePath("archive")));
        executor.drain();
        QTRY_VERIFY(model.overwriteConfirmationPending());
        QCOMPARE(model.pendingOverwritePath(), existing);
        QCOMPARE(fake_ptr->backup_calls, 0);
        QCOMPARE(finished_spy.count(), 0);
        QCOMPARE(ReadBytes(existing), QByteArray("original-backup"));

        // Cancelling leaves the existing file untouched.
        model.cancelOverwrite();
        QVERIFY(!model.overwriteConfirmationPending());
        QCOMPARE(ReadBytes(existing), QByteArray("original-backup"));

        // Re-trigger and explicitly confirm overwrite.
        QVERIFY(model.backupWallet(dir.filePath("archive")));
        executor.drain();
        QTRY_VERIFY(model.overwriteConfirmationPending());
        QVERIFY(model.confirmOverwrite());
        QVERIFY(!model.overwriteConfirmationPending());
        executor.drain();
        QTRY_COMPARE(finished_spy.count(), 1);
        QCOMPARE(finished_spy.at(0).at(0).toBool(), true);
        QCOMPARE(fake_ptr->backup_calls, 1);
        QCOMPARE(ReadBytes(existing), QByteArray("fresh-backup-bytes"));
    }

    void liveWalletDatabaseDestinationIsRefused()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString live_db = dir.filePath("wallet.dat");
        QVERIFY(WriteBytes(live_db, "live-wallet-db"));

        auto guard = std::make_shared<backup::FileGuard>();
        guard->wallet_files = [live_db] { return std::vector<std::string>{live_db.toStdString()}; };

        ManualExecutor executor;
        auto fake = std::make_unique<FakeBackupWallet>();
        auto* fake_ptr = fake.get();
        auto session = WalletSession::Create(executor, std::move(fake));
        WalletBackupModel model{session, nullptr, guard};
        QSignalSpy finished_spy{&model, &WalletBackupModel::backupFinished};

        QVERIFY(model.backupWallet(live_db));
        executor.drain();
        QTRY_COMPARE(finished_spy.count(), 1);
        QCOMPARE(finished_spy.at(0).at(0).toBool(), false);
        QVERIFY(!model.error().isEmpty());
        QVERIFY(!model.overwriteConfirmationPending());
        QCOMPARE(fake_ptr->backup_calls, 0);
        QCOMPARE(ReadBytes(live_db), QByteArray("live-wallet-db"));
    }

    void rejectsConcurrentBackupWhileBusy()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        ManualExecutor executor;
        auto fake = std::make_unique<FakeBackupWallet>();
        auto* fake_ptr = fake.get();
        auto session = WalletSession::Create(executor, std::move(fake));
        WalletBackupModel model{session};

        QVERIFY(model.backupWallet(dir.filePath("first.bak")));
        QVERIFY(model.busy());
        QVERIFY(!model.backupWallet(dir.filePath("second.bak")));

        executor.drain();
        QTRY_VERIFY(!model.busy());
        QCOMPARE(fake_ptr->backup_calls, 1);
        QVERIFY(QFileInfo::exists(dir.filePath("first.bak")));
        QVERIFY(!QFileInfo::exists(dir.filePath("second.bak")));
    }
};

BITCOINQML_REGISTER_QT_TEST(WalletBackupModelTests)
#include <test_walletbackupmodel.moc>
