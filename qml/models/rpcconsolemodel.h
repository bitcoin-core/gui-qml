// Copyright (c) 2022-2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_MODELS_RPCCONSOLEMODEL_H
#define BITCOIN_QML_MODELS_RPCCONSOLEMODEL_H

#include <qml/asynctask.h>
#include <qml/nodesession.h>

#include <QAbstractListModel>
#include <QColor>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

#include <atomic>
#include <memory>
#include <optional>

class RpcOutputListModel : public QAbstractListModel
{
    Q_OBJECT
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)

public:
    enum Role {
        TimestampRole = Qt::UserRole + 1,
        ContentRole,
        CategoryRole,
    };

    static constexpr int kMaxRows = 5000;

    explicit RpcOutputListModel(execution::Executor* drop_executor = nullptr, QObject* parent = nullptr);
    ~RpcOutputListModel() override;

    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;

    void appendRow(const QString& timestamp, const QString& contentHtml, int category);
    void resetAll();

Q_SIGNALS:
    void countChanged();

private:
    struct Row {
        QString timestamp;
        QString contentHtml;
        int category;
    };
    execution::Executor* m_drop_executor{nullptr};
    QVector<Row> m_rows;
};

class RpcConsoleModel : public QObject
{
    Q_OBJECT

    Q_PROPERTY(bool executing READ executing NOTIFY executingChanged)
    Q_PROPERTY(QStringList availableCommands READ availableCommands NOTIFY availableCommandsChanged)
    Q_PROPERTY(QAbstractListModel* outputModel READ outputModel CONSTANT)
    Q_PROPERTY(QString recallWarning READ recallWarning NOTIFY recallWarningChanged)
    Q_PROPERTY(QColor requestColor MEMBER m_request_color)
    Q_PROPERTY(QColor replyColor   MEMBER m_reply_color)
    Q_PROPERTY(QColor errorColor   MEMBER m_error_color)
    Q_PROPERTY(QColor keyColor     MEMBER m_key_color)

public:
    enum MessageCategory {
        CMD_REQUEST = 0,
        CMD_REPLY   = 1,
        CMD_ERROR   = 2
    };
    Q_ENUM(MessageCategory)

    explicit RpcConsoleModel(NodeSession& session, QObject* parent = nullptr);
    ~RpcConsoleModel() override;
    void beginShutdown();

    bool executing() const { return m_executing; }
    QStringList availableCommands() const { return m_available_commands; }
    QAbstractListModel* outputModel() { return &m_output_model; }
    QString recallWarning() const { return m_recall_warning; }

    Q_INVOKABLE bool submitCommand(const QString& command, const QString& wallet_name = {});
    Q_INVOKABLE QString browseHistory(int direction, const QString& currentText);
    Q_INVOKABLE void resetHistoryNavigation();
    Q_INVOKABLE void clear();

public Q_SLOTS:
    void onNodeInitialized();

Q_SIGNALS:
    void drained();
    void executingChanged();
    void availableCommandsChanged();
    void recallWarningChanged();

private:
    struct HistoryEntry {
        QString command;
        QString wallet_name;
    };

    void appendFormattedRow(const QString& time, int category, const QString& rawText);
    void setExecuting(bool executing);
    void setRecallWarning(const QString& warning);

    NodeSession& m_session;
    execution::Strand m_strand;
    std::shared_ptr<std::atomic<RpcConsoleModel*>> m_drain_target;
    execution::AsyncTask m_command_task;
    execution::AsyncTask m_commands_list_task;
    RpcOutputListModel m_output_model;
    QStringList m_available_commands;
    QVector<HistoryEntry> m_history;
    int m_history_idx{-1};
    QString m_pending_text;
    std::optional<QString> m_recalled_wallet_name;
    QString m_recall_warning;
    QString m_last_wallet_name;
    bool m_executing{false};
    bool m_stopping{false};
    QColor m_request_color{QStringLiteral("#3B82F6")};
    QColor m_reply_color{QStringLiteral("#E5E7EB")};
    QColor m_error_color{QStringLiteral("#EF4444")};
    QColor m_key_color{QStringLiteral("#93C5FD")};
};

#endif // BITCOIN_QML_MODELS_RPCCONSOLEMODEL_H
