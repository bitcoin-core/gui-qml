// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <common/signmessage.h>
#include <key.h>
#include <key_io.h>
#include <qml/models/signverifymessagemodel.h>
#include <qml/walletsession.h>
#include <test/mocks/manualexecutor.h>
#include <test/mocks/mockwallet.h>
#include <test/qt_test_registry.h>

#include <QSignalSpy>
#include <QtTest/QtTest>

namespace {

class FakeSignWallet : public MockWallet
{
public:
    CKey key;
    bool crypted{false};
    bool locked{false};
    std::string expected_passphrase{"correct-pass"};
    std::string last_signed_message;
    int sign_calls{0};

    FakeSignWallet()
    {
        key.MakeNewKey(/*fCompressed=*/true);
    }

    QString p2pkhAddress() const
    {
        return QString::fromStdString(EncodeDestination(PKHash(key.GetPubKey())));
    }

    bool isCrypted() override { return crypted; }
    bool isLocked() override { return locked; }
    bool lock() override
    {
        if (crypted) locked = true;
        return true;
    }
    util::Expected<void, wallet::WalletError> unlock(const SecureString& passphrase) override
    {
        if (!crypted) return {};
        if (std::string(passphrase.begin(), passphrase.end()) == expected_passphrase) {
            locked = false;
            return {};
        }
        return util::Unexpected{wallet::WalletError{wallet::WalletErrorCode::PassphraseIncorrect, Untranslated("wrong passphrase")}};
    }
    SigningResult signMessage(const std::string& message, const PKHash& pkhash, std::string& signature) override
    {
        ++sign_calls;
        last_signed_message = message;
        if (pkhash != PKHash(key.GetPubKey())) return SigningResult::PRIVATE_KEY_NOT_AVAILABLE;
        if (locked) return SigningResult::SIGNING_FAILED;
        return MessageSign(key, message, signature) ? SigningResult::OK : SigningResult::SIGNING_FAILED;
    }
};

} // namespace

class SignVerifyMessageModelTests : public QObject
{
    Q_OBJECT

private:
    ECC_Context m_ecc_context;

private Q_SLOTS:
    void failedUnlockAndCancelRetainsEarlierSignatureAndClearsError()
    {
        ManualExecutor executor;
        auto fake = std::make_unique<FakeSignWallet>();
        auto* fake_ptr = fake.get();
        const QString address = fake_ptr->p2pkhAddress();
        auto session = WalletSession::Create(executor, std::move(fake));
        SignVerifyMessageModel model{session};
        QSignalSpy finished_spy{&model, &SignVerifyMessageModel::signingFinished};

        // Sign once while unlocked.
        QVERIFY(model.signMessage(address, QStringLiteral("first message")));
        executor.drain();
        QTRY_COMPARE(finished_spy.count(), 1);
        QCOMPARE(finished_spy.at(0).at(0).toBool(), true);
        const QString first_sig = model.signature();
        QVERIFY(!first_sig.isEmpty());

        // Lock wallet and attempt signing with wrong passphrase (#1069).
        fake_ptr->crypted = true;
        fake_ptr->locked = true;
        QVERIFY(model.signMessageWithPassphrase(address, QStringLiteral("second message"), QStringLiteral("wrong")));
        executor.drain();
        QTRY_COMPARE(finished_spy.count(), 2);
        QCOMPARE(finished_spy.at(1).at(0).toBool(), false);
        QVERIFY(!model.signingError().isEmpty());
        // Earlier signature must be preserved when signing fails/cancels.
        QCOMPARE(model.signature(), first_sig);

        // Cancelling clears the incorrect-password error while keeping signature.
        model.clearSigningStatus();
        QVERIFY(model.signingError().isEmpty());
        QCOMPARE(model.signature(), first_sig);
    }

    void nonBreakingSpacesSurviveSignAndVerifyExactBytes()
    {
        ManualExecutor executor;
        auto fake = std::make_unique<FakeSignWallet>();
        auto* fake_ptr = fake.get();
        const QString address = fake_ptr->p2pkhAddress();
        auto session = WalletSession::Create(executor, std::move(fake));
        SignVerifyMessageModel model{session};
        QSignalSpy finished_spy{&model, &SignVerifyMessageModel::signingFinished};

        // Exact U+00A0 (NBSP) must not be converted to ASCII space (#1091).
        const QString nbsp_msg = QStringLiteral("pay\u00A0Alice\u00A01\u00A0BTC");
        const QString space_msg = QStringLiteral("pay Alice 1 BTC");

        QVERIFY(model.signMessage(address, nbsp_msg));
        executor.drain();
        QTRY_COMPARE(finished_spy.count(), 1);
        QCOMPARE(finished_spy.at(0).at(0).toBool(), true);
        QCOMPARE(fake_ptr->last_signed_message, nbsp_msg.toStdString());

        const QString sig = model.signature();
        QVERIFY(model.verifyMessage(address, nbsp_msg, sig));
        QVERIFY(!model.verifyMessage(address, space_msg, sig));
    }

    void rejectsConcurrentSignWhileBusy()
    {
        ManualExecutor executor;
        auto fake = std::make_unique<FakeSignWallet>();
        const QString address = fake->p2pkhAddress();
        auto session = WalletSession::Create(executor, std::move(fake));
        SignVerifyMessageModel model{session};

        QVERIFY(model.signMessage(address, QStringLiteral("hello")));
        QVERIFY(model.signing());
        QVERIFY(!model.signMessage(address, QStringLiteral("world")));

        executor.drain();
        QTRY_VERIFY(!model.signing());
    }
};

BITCOINQML_REGISTER_QT_TEST(SignVerifyMessageModelTests)
#include <test_signverifymessagemodel.moc>
