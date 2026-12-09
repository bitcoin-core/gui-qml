// Copyright (c) 2024 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_CLIPBOARD_H
#define BITCOIN_QML_CLIPBOARD_H

#include <QObject>
#include <QClipboard>
#include <QGuiApplication>
#include <QImage>

class Clipboard : public QObject
{
    Q_OBJECT
    Q_PROPERTY(quint64 version READ version NOTIFY dataChanged)
    //! The clipboard text, for bindings; text() reads the same value.
    Q_PROPERTY(QString currentText READ text NOTIFY dataChanged)
    Q_PROPERTY(bool primarySelectionSupported READ primarySelectionSupported CONSTANT)
public:
    explicit Clipboard(QObject *parent = nullptr) : QObject(parent) {
        connect(QGuiApplication::clipboard(), &QClipboard::dataChanged,
                this, [this] { ++m_revision; Q_EMIT dataChanged(); });
    }
    quint64 version() const { return m_revision; }
    bool primarySelectionSupported() const { return QGuiApplication::clipboard()->supportsSelection(); }

Q_SIGNALS:
    void dataChanged();

public:
    Q_INVOKABLE void setText(const QString &text) {
        QGuiApplication::clipboard()->setText(text);
    }

    Q_INVOKABLE QString text() const {
        return QGuiApplication::clipboard()->text();
    }
    Q_INVOKABLE QString selectionText() const {
        return primarySelectionSupported() ? QGuiApplication::clipboard()->text(QClipboard::Selection) : QString{};
    }

    bool setImage(const QImage& image) {
        if (image.isNull()) return false;
        QGuiApplication::clipboard()->setImage(image);
        return true;
    }
private:
    quint64 m_revision{0};
};

#endif // BITCOIN_QML_CLIPBOARD_H
