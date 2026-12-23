// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/models/bumptransactionmodel.h>

#include <interfaces/wallet.h>
#include <qml/bitcoinamount.h>
#include <qml/models/walletunlock.h>
#include <qml/util.h>
#include <wallet/coincontrol.h>

namespace {
QString FormatFee(CAmount amount, int display_unit)
{
    BitcoinAmount bitcoin_amount;
    bitcoin_amount.setUnit(static_cast<BitcoinAmount::Unit>(display_unit));
    bitcoin_amount.setSatoshi(amount);
    return bitcoin_amount.localizedDisplayWithUnit();
}
} // namespace

BumpTransactionModel::BumpTransactionModel(std::shared_ptr<WalletSession> session, QObject* parent)
    : QObject(parent)
    , m_session(std::move(session))
{
    if (m_session) {
        m_task = std::make_unique<execution::AsyncTask>(
            m_session->coreStrand(), execution::SingleFlightPolicy::RejectIfBusy);
    }
}

BumpTransactionModel::~BumpTransactionModel()
{
    detachWallet();
}

void BumpTransactionModel::detachWallet()
{
    if (m_task) m_task->stop();
    m_session.reset();
}

QString BumpTransactionModel::oldFee() const
{
    return FormatFee(m_old_fee, m_display_unit);
}

QString BumpTransactionModel::newFee() const
{
    return FormatFee(m_new_fee, m_display_unit);
}

QString BumpTransactionModel::feeIncrease() const
{
    return FormatFee(m_new_fee - m_old_fee, m_display_unit);
}

void BumpTransactionModel::setDisplayUnit(int unit)
{
    if (m_display_unit == unit) return;
    m_display_unit = unit;
    Q_EMIT resultChanged();
}

QString BumpTransactionModel::oldTxid() const
{
    return QString::fromStdString(m_original_txid.GetHex());
}

void BumpTransactionModel::setState(State state)
{
    if (m_state != state) {
        m_state = state;
        Q_EMIT stateChanged();
    }
}

void BumpTransactionModel::setActionType(ActionType type)
{
    if (m_action_type != type) {
        m_action_type = type;
        Q_EMIT actionTypeChanged();
    }
}

void BumpTransactionModel::setNeedsUnlock(bool needs_unlock)
{
    if (m_needs_unlock != needs_unlock) {
        m_needs_unlock = needs_unlock;
        Q_EMIT needsUnlockChanged();
    }
}

void BumpTransactionModel::setError(const QString& error)
{
    m_error = error;
    setNeedsUnlock(false);
    setState(Failed);
    Q_EMIT resultChanged();
}

void BumpTransactionModel::setUnlockRequired(const QString& error)
{
    m_error = error;
    setNeedsUnlock(true);
    Q_EMIT resultChanged();
}

void BumpTransactionModel::setSecurityStateChangedFn(std::function<void()> fn)
{
    m_security_state_changed_fn = std::move(fn);
}

void BumpTransactionModel::prepareFeeBump(const QString& txid, unsigned int targetBlocks)
{
    if (!m_session || !m_task) {
        setError(tr("No wallet available."));
        return;
    }

    auto parsed = uint256::FromHex(txid.toStdString());
    if (!parsed) {
        setError(tr("Invalid transaction ID."));
        return;
    }

    setActionType(SpeedUp);
    setNeedsUnlock(false);
    setState(Preparing);

    struct PrepareResult {
        bool ok{false};
        QString error;
        Txid original_txid;
        CAmount old_fee{0};
        CAmount new_fee{0};
        CMutableTransaction mtx;
    };

    const Txid original_txid = Txid::FromUint256(*parsed);
    if (!m_session->run(*m_task, [original_txid, targetBlocks](interfaces::Wallet& wallet) -> PrepareResult {
        PrepareResult out;
        out.original_txid = original_txid;
        wallet::CCoinControl coin_control;
        coin_control.m_signal_bip125_rbf = true;
        coin_control.m_confirm_target = targetBlocks;
        std::vector<bilingual_str> errors;
        if (!wallet.createBumpTransaction(original_txid, coin_control, errors, out.old_fee, out.new_fee, out.mtx)) {
            out.error = errors.empty()
                ? tr("Failed to create bump transaction.")
                : QString::fromStdString(errors[0].translated);
            return out;
        }
        out.ok = true;
        return out;
    }, [this](PrepareResult out) {
        if (!out.ok) {
            setError(out.error);
            return;
        }
        m_original_txid = out.original_txid;
        m_old_fee = out.old_fee;
        m_new_fee = out.new_fee;
        m_bump_mtx = std::move(out.mtx);
        setState(NeedsConfirmation);
        Q_EMIT resultChanged();
    }, [this](std::exception_ptr) {
        setError(tr("Failed to create bump transaction."));
    })) {
        setError(tr("Another fee bump operation is already in progress."));
    }
}

bool BumpTransactionModel::confirmFeeBump()
{
    return confirmFeeBumpInternal(std::nullopt);
}

bool BumpTransactionModel::confirmFeeBumpWithPassphrase(const QString& passphrase)
{
    return confirmFeeBumpInternal(std::optional<SecureString>{QmlUtil::SecureStringFromQString(passphrase)});
}

bool BumpTransactionModel::confirmFeeBumpInternal(std::optional<SecureString> passphrase)
{
    if (!m_session || !m_task || m_state != NeedsConfirmation) {
        if (passphrase.has_value()) {
            QmlUtil::ClearSecureString(*passphrase);
            passphrase.reset();
        }
        return false;
    }

    setNeedsUnlock(false);
    setState(Committing);

    struct CommitResult {
        enum class Outcome { Succeeded, NeedsUnlock, Failed } outcome{Outcome::Failed};
        QString new_txid;
        QString error;
        bool security_changed{false};
    };

    const Txid original_txid = m_original_txid;
    CMutableTransaction mtx = m_bump_mtx;
    auto shared_passphrase = std::make_shared<std::optional<SecureString>>(std::move(passphrase));

    if (!m_session->run(*m_task, [original_txid, mtx = std::move(mtx), shared_passphrase](interfaces::Wallet& wallet) mutable -> CommitResult {
        CommitResult out;
        auto clear_pass = [&] {
            if (shared_passphrase->has_value()) {
                QmlUtil::ClearSecureString(**shared_passphrase);
                shared_passphrase->reset();
            }
        };

        if (!wallet.privateKeysDisabled() && wallet.isCrypted() && wallet.isLocked() && !shared_passphrase->has_value()) {
            out.outcome = CommitResult::Outcome::NeedsUnlock;
            out.error = tr("Enter your wallet password to update this transaction.");
            return out;
        }

        bool relock{false};
        if (shared_passphrase->has_value()) {
            const auto unlock_res = TryUnlockWithPassphrase(wallet, **shared_passphrase);
            clear_pass();
            if (unlock_res == WalletUnlockResult::IncorrectPassphrase) {
                out.outcome = CommitResult::Outcome::NeedsUnlock;
                out.error = tr("The wallet password you entered was incorrect.");
                return out;
            }
            if (unlock_res == WalletUnlockResult::UnlockedNowRelockRequired) {
                relock = true;
                out.security_changed = true;
            }
        }

        WalletRelockGuard relock_guard{wallet, [&] { out.security_changed = true; }, relock};

        if (!wallet.transactionCanBeBumped(original_txid)) {
            relock_guard.relock();
            out.error = tr("Transaction can no longer be bumped.");
            return out;
        }

        if (!wallet.signBumpTransaction(mtx)) {
            relock_guard.relock();
            out.error = tr("Failed to sign transaction.");
            return out;
        }

        std::vector<bilingual_str> errors;
        Txid bumped_txid;
        if (!wallet.commitBumpTransaction(original_txid, std::move(mtx), errors, bumped_txid)) {
            relock_guard.relock();
            out.error = errors.empty()
                ? tr("Failed to commit transaction.")
                : QString::fromStdString(errors[0].translated);
            return out;
        }

        relock_guard.relock();
        out.outcome = CommitResult::Outcome::Succeeded;
        out.new_txid = QString::fromStdString(bumped_txid.GetHex());
        return out;
    }, [this](CommitResult out) {
        if (out.security_changed && m_security_state_changed_fn) {
            m_security_state_changed_fn();
        }
        if (out.outcome == CommitResult::Outcome::NeedsUnlock) {
            setUnlockRequired(out.error);
            setState(NeedsConfirmation);
            return;
        }
        if (out.outcome == CommitResult::Outcome::Failed) {
            setError(out.error);
            return;
        }
        m_new_txid = std::move(out.new_txid);
        setState(Succeeded);
        Q_EMIT resultChanged();
    }, [this](std::exception_ptr) {
        setError(tr("Failed to commit transaction."));
    })) {
        if (shared_passphrase->has_value()) {
            QmlUtil::ClearSecureString(**shared_passphrase);
            shared_passphrase->reset();
        }
        setState(NeedsConfirmation);
        return false;
    }

    return true;
}

void BumpTransactionModel::reset()
{
    if (m_task) m_task->cancel();
    m_state = Idle;
    m_action_type = SpeedUp;
    m_old_fee = 0;
    m_new_fee = 0;
    m_bump_mtx = CMutableTransaction{};
    m_original_txid = Txid{};
    m_new_txid.clear();
    m_error.clear();
    m_needs_unlock = false;

    Q_EMIT stateChanged();
    Q_EMIT actionTypeChanged();
    Q_EMIT resultChanged();
    Q_EMIT needsUnlockChanged();
}
