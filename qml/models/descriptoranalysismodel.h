// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_MODELS_DESCRIPTORANALYSISMODEL_H
#define BITCOIN_QML_MODELS_DESCRIPTORANALYSISMODEL_H

#include <interfaces/wallet.h>

#include <functional>
#include <optional>

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantList>

/** Backs the "Verify multisig descriptor" page: analyzes a descriptor received
 *  from a coordinator against this wallet (interfaces::Wallet::analyzeDescriptor)
 *  and exposes the result as plain values. Nothing is imported or stored. */
class DescriptorAnalysisModel : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool hasResult READ hasResult NOTIFY resultChanged)
    Q_PROPERTY(QString errorText READ errorText NOTIFY errorTextChanged)
    Q_PROPERTY(bool needsPassphrase READ needsPassphrase NOTIFY errorTextChanged)
    Q_PROPERTY(bool recognized READ recognized NOTIFY resultChanged)
    Q_PROPERTY(QString addressType READ addressType NOTIFY resultChanged)
    Q_PROPERTY(int threshold READ threshold NOTIFY resultChanged)
    Q_PROPERTY(int cosignerCount READ cosignerCount NOTIFY resultChanged)
    Q_PROPERTY(bool sorted READ sorted NOTIFY resultChanged)
    Q_PROPERTY(QString keyPath READ keyPath NOTIFY resultChanged)
    Q_PROPERTY(SignState signState READ signState NOTIFY resultChanged)
    Q_PROPERTY(int mineCount READ mineCount NOTIFY resultChanged)
    Q_PROPERTY(bool hasUnknownKeys READ hasUnknownKeys NOTIFY resultChanged)
    Q_PROPERTY(bool hasPrivateKeys READ hasPrivateKeys NOTIFY resultChanged)
    Q_PROPERTY(QVariantList keys READ keys NOTIFY resultChanged)
    Q_PROPERTY(QVariantList firstAddresses READ firstAddresses NOTIFY resultChanged)
    Q_PROPERTY(QStringList issues READ issues NOTIFY resultChanged)

public:
    //! Whether this wallet can sign for the descriptor.
    enum class SignState { No, Yes, Unknown };
    Q_ENUM(SignState)

    //! Whether a key belongs to this wallet. Matches WalletDescriptorAnalysis::KeyMatch.
    enum class Ownership { NotMine, Mine, WatchOnly, Unknown };
    Q_ENUM(Ownership)

    using SecurityStateChangedFn = std::function<void()>;

    explicit DescriptorAnalysisModel(interfaces::Wallet* wallet = nullptr, QObject* parent = nullptr);

    bool hasResult() const { return m_has_result; }
    QString errorText() const { return m_error_text; }
    bool needsPassphrase() const { return m_needs_passphrase; }
    bool recognized() const { return m_recognized; }
    QString addressType() const { return m_address_type; }
    int threshold() const { return m_threshold; }
    int cosignerCount() const { return m_cosigner_count; }
    bool sorted() const { return m_sorted; }
    QString keyPath() const { return m_key_path; }
    SignState signState() const { return m_sign_state; }
    int mineCount() const { return m_mine_count; }
    bool hasUnknownKeys() const { return m_has_unknown_keys; }
    bool hasPrivateKeys() const { return m_has_private_keys; }
    QVariantList keys() const { return m_keys; }
    QVariantList firstAddresses() const { return m_first_addresses; }
    QStringList issues() const { return m_issues; }

    void setWallet(interfaces::Wallet* wallet);
    void setSecurityStateChangedFn(SecurityStateChangedFn fn);

    //! Analyze without unlocking: on a locked wallet, keys that need a private
    //! key to check are reported as unknown.
    Q_INVOKABLE bool analyze(const QString& descriptor);
    //! Unlock with the passphrase, analyze, and lock again if it was locked.
    Q_INVOKABLE bool analyzeWithPassphrase(const QString& descriptor, const QString& passphrase);
    Q_INVOKABLE void clear();

Q_SIGNALS:
    void resultChanged();
    void errorTextChanged();

private:
    bool analyzeInternal(const QString& descriptor, const std::optional<QString>& passphrase);
    void setResult(const wallet::WalletDescriptorAnalysis& result);
    void setError(const QString& error, bool needs_passphrase = false);
    void notifySecurityStateChanged();

    interfaces::Wallet* m_wallet{nullptr};
    SecurityStateChangedFn m_security_state_changed;

    QString m_error_text;
    bool m_needs_passphrase{false};
    bool m_has_result{false};
    bool m_recognized{false};
    QString m_address_type;
    int m_threshold{0};
    int m_cosigner_count{0};
    bool m_sorted{false};
    QString m_key_path;
    SignState m_sign_state{SignState::No};
    int m_mine_count{0};
    bool m_has_unknown_keys{false};
    bool m_has_private_keys{false};
    QVariantList m_keys;
    QVariantList m_first_addresses;
    QStringList m_issues;
};

#endif // BITCOIN_QML_MODELS_DESCRIPTORANALYSISMODEL_H
