// Copyright (c) 2024-2025 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_BITCOINAMOUNT_H
#define BITCOIN_QML_BITCOINAMOUNT_H

#include <consensus/amount.h>

#include <QObject>
#include <QString>

class BitcoinAmount : public QObject
{
    Q_OBJECT
    Q_PROPERTY(Unit unit READ unit WRITE setUnit NOTIFY unitChanged)
    Q_PROPERTY(QString unitLabel READ unitLabel NOTIFY displayWithUnitChanged)
    Q_PROPERTY(QString display READ toDisplay WRITE fromDisplay NOTIFY displayChanged)
    Q_PROPERTY(QString displayWithUnit READ displayWithUnit NOTIFY displayWithUnitChanged)
    Q_PROPERTY(QString localizedDisplay READ localizedDisplay NOTIFY displayChanged)
    Q_PROPERTY(QString localizedDisplayWithUnit READ localizedDisplayWithUnit NOTIFY displayWithUnitChanged)
    Q_PROPERTY(qint64 satoshi READ satoshi WRITE setSatoshi NOTIFY amountChanged)

public:
    // QML only exposes enum names that begin with an uppercase letter.
    enum class Unit {
        BTC,
        MilliBTC,
        MicroBTC,
        SAT
    };
    Q_ENUM(Unit)

    explicit BitcoinAmount(QObject *parent = nullptr);

    Unit unit() const;
    void setUnit(Unit unit);
    QString unitLabel() const;

    QString toDisplay() const;
    QString displayWithUnit() const;
    QString localizedDisplay() const;
    QString localizedDisplayWithUnit() const;
    void fromDisplay(const QString& new_amount);
    qint64 satoshi() const;
    void setSatoshi(qint64 new_amount);

    bool isSet() const { return m_isSet; }

    Q_INVOKABLE void format();
    Q_INVOKABLE qint64 parseDisplayToSatoshi(const QString& text) const;

    static QString satsToBtcString(qint64 sat);

public Q_SLOTS:
    void flipUnit();
    void clear();

Q_SIGNALS:
    void unitChanged();
    void amountChanged();
    void displayChanged();
    void displayWithUnitChanged();

private:
    QString sanitize(const QString& text) const;
    qint64 displayToSats(const QString& sanitized) const;

    qint64 m_satoshi{0};
    bool m_isSet{false};
    Unit m_unit{Unit::BTC};
};

#endif // BITCOIN_QML_BITCOINAMOUNT_H
