// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/models/walletsecuritymodel.h>
#include <qml/walletsession.h>
#include <test/mocks/manualexecutor.h>
#include <test/mocks/mockwallet.h>
#include <test/qt_test_registry.h>

#include <QSignalSpy>
#include <QtTest/QtTest>

namespace {

class FakeSecurityWallet : public MockWallet
{
public:
    bool crypted{false};
    bool locked{false};
    bool fail_encrypt{false};
    std::string current_passphrase{"secret"};
    int encrypt_calls{0};
    int change_calls{0};

    bool isCrypted() override { return crypted; }
    bool isLocked() override { return locked; }
    bool encryptWallet(const SecureString& passphrase) override
    {
        ++encrypt_calls;
        if (fail_encrypt || crypted || passphrase.empty()) return false;
        crypted = true;
        locked = true;
        current_passphrase.assign(passphrase.begin(), passphrase.end());
        return true;
    }
    util::Expected<void, wallet::WalletError> changeWalletPassphrase(
        const SecureString& old_passphrase,
        const SecureString& new_passphrase) override
    {
        ++change_calls;
        const std::string old_str(old_passphrase.begin(), old_passphrase.end());
        if (!crypted || old_str != current_passphrase || new_passphrase.empty()) {
            return util::Unexpected{wallet::WalletError{wallet::WalletErrorCode::PassphraseIncorrect, Untranslated("wrong passphrase")}};
        }
        current_passphrase.assign(new_passphrase.begin(), new_passphrase.end());
        return {};
    }
};

} // namespace

class WalletSecurityModelTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void encryptWalletUpdatesStateAndRejectsConcurrentCalls()
    {
        ManualExecutor executor;
        auto fake = std::make_unique<FakeSecurityWallet>();
        auto* fake_ptr = fake.get();
        auto session = WalletSession::Create(executor, std::move(fake));
        WalletSecurityModel model{session};
        QSignalSpy finished_spy{&model, &WalletSecurityModel::encryptFinished};

        QVERIFY(!model.isEncrypted());
        QVERIFY(model.encryptWallet(QStringLiteral("strong-pass")));
        QVERIFY(model.busy());
        QVERIFY(!model.encryptWallet(QStringLiteral("second-pass")));

        executor.drain();
        QTRY_COMPARE(finished_spy.count(), 1);
        QCOMPARE(finished_spy.at(0).at(0).toBool(), true);
        QVERIFY(model.isEncrypted());
        QVERIFY(model.isLocked());
        QVERIFY(model.error().isEmpty());
        QCOMPARE(fake_ptr->encrypt_calls, 1);
        QCOMPARE(fake_ptr->current_passphrase, std::string("strong-pass"));
    }

    void changeWalletPassphraseSurfacesIncorrectPasswordAndSucceedsOnRetry()
    {
        ManualExecutor executor;
        auto fake = std::make_unique<FakeSecurityWallet>();
        fake->crypted = true;
        fake->locked = true;
        auto* fake_ptr = fake.get();
        auto session = WalletSession::Create(executor, std::move(fake));
        WalletSecurityModel model{session};
        executor.drain();
        QTRY_VERIFY(model.isEncrypted());

        QSignalSpy finished_spy{&model, &WalletSecurityModel::passphraseChangeFinished};
        QVERIFY(model.changeWalletPassphrase(QStringLiteral("wrong"), QStringLiteral("next-pass")));
        executor.drain();
        QTRY_COMPARE(finished_spy.count(), 1);
        QCOMPARE(finished_spy.at(0).at(0).toBool(), false);
        QVERIFY(!model.error().isEmpty());
        QCOMPARE(fake_ptr->current_passphrase, std::string("secret"));

        QVERIFY(model.changeWalletPassphrase(QStringLiteral("secret"), QStringLiteral("next-pass")));
        executor.drain();
        QTRY_COMPARE(finished_spy.count(), 2);
        QCOMPARE(finished_spy.at(1).at(0).toBool(), true);
        QVERIFY(model.error().isEmpty());
        QCOMPARE(fake_ptr->current_passphrase, std::string("next-pass"));
    }
};

BITCOINQML_REGISTER_QT_TEST(WalletSecurityModelTests)
#include <test_walletsecuritymodel.moc>
