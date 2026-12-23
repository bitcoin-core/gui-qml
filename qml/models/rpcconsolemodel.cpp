// Copyright (c) 2022-2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/models/rpcconsolemodel.h>

#include <interfaces/node.h>
#include <qml/models/rpccommandexecutor.h>
#include <univalue.h>

#include <algorithm>
#include <string>
#include <utility>

#include <QDateTime>
#include <QString>
#include <QStringList>

static constexpr int HISTORY_MAX = 50;

// ---------------------------------------------------------------------------
// RpcOutputListModel
// ---------------------------------------------------------------------------

RpcOutputListModel::RpcOutputListModel(execution::Executor* drop_executor, QObject* parent)
    : QAbstractListModel(parent), m_drop_executor(drop_executor)
{
}

RpcOutputListModel::~RpcOutputListModel()
{
    if (m_drop_executor && !m_rows.isEmpty()) {
        execution::DropOffGui(*m_drop_executor, std::move(m_rows));
    }
}

int RpcOutputListModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : m_rows.size();
}

QVariant RpcOutputListModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_rows.size()) return {};
    const Row& r = m_rows.at(index.row());
    switch (role) {
    case TimestampRole: return r.timestamp;
    case ContentRole:   return r.contentHtml;
    case CategoryRole:  return r.category;
    }
    return {};
}

QHash<int, QByteArray> RpcOutputListModel::roleNames() const
{
    return {
        {TimestampRole, "timestamp"},
        {ContentRole,   "content"},
        {CategoryRole,  "category"},
    };
}

void RpcOutputListModel::appendRow(const QString& timestamp, const QString& contentHtml, int category)
{
    if (m_rows.size() >= kMaxRows) {
        const int to_remove = m_rows.size() - kMaxRows + 1;
        beginRemoveRows({}, 0, to_remove - 1);
        m_rows.remove(0, to_remove);
        endRemoveRows();
    }
    beginInsertRows({}, m_rows.size(), m_rows.size());
    m_rows.append(Row{timestamp, contentHtml, category});
    endInsertRows();
    Q_EMIT countChanged();
}

void RpcOutputListModel::resetAll()
{
    if (m_rows.isEmpty()) return;
    beginResetModel();
    QVector<Row> dropped;
    dropped.swap(m_rows);
    endResetModel();
    if (m_drop_executor) {
        execution::DropOffGui(*m_drop_executor, std::move(dropped));
    }
    Q_EMIT countChanged();
}

// ---------------------------------------------------------------------------
// Reply formatting helpers
// ---------------------------------------------------------------------------

namespace {

QString EscapeAndConvertWhitespace(const QString& text)
{
    const QString escaped = text.toHtmlEscaped();
    QString out;
    out.reserve(escaped.size());
    bool at_line_start = true;
    for (const QChar c : escaped) {
        if (c == QLatin1Char('\n')) {
            out.append(QStringLiteral("<br>"));
            at_line_start = true;
        } else if (c == QLatin1Char(' ') && at_line_start) {
            out.append(QStringLiteral("&nbsp;"));
        } else {
            out.append(c);
            if (c != QLatin1Char(' ')) at_line_start = false;
        }
    }
    return out;
}

void AppendIndent(QString& out, int depth)
{
    for (int i = 0; i < depth * 2; ++i) out.append(QStringLiteral("&nbsp;"));
}

void AppendValue(QString& out, const UniValue& v, int depth, const QString& key_color_hex);

void AppendObject(QString& out, const UniValue& obj, int depth, const QString& key_color_hex)
{
    if (obj.empty()) { out.append(QStringLiteral("{}")); return; }
    out.append(QStringLiteral("{<br>"));
    const std::vector<std::string>& keys = obj.getKeys();
    const std::vector<UniValue>& vals = obj.getValues();
    for (size_t i = 0; i < keys.size(); ++i) {
        AppendIndent(out, depth + 1);
        out.append(QStringLiteral("<span style='color:"));
        out.append(key_color_hex);
        out.append(QStringLiteral("'>\""));
        out.append(QString::fromStdString(keys[i]).toHtmlEscaped());
        out.append(QStringLiteral("\"</span>: "));
        AppendValue(out, vals[i], depth + 1, key_color_hex);
        if (i + 1 < keys.size()) out.append(QLatin1Char(','));
        out.append(QStringLiteral("<br>"));
    }
    AppendIndent(out, depth);
    out.append(QLatin1Char('}'));
}

void AppendArray(QString& out, const UniValue& arr, int depth, const QString& key_color_hex)
{
    if (arr.empty()) { out.append(QStringLiteral("[]")); return; }
    out.append(QStringLiteral("[<br>"));
    for (size_t i = 0; i < arr.size(); ++i) {
        AppendIndent(out, depth + 1);
        AppendValue(out, arr[i], depth + 1, key_color_hex);
        if (i + 1 < arr.size()) out.append(QLatin1Char(','));
        out.append(QStringLiteral("<br>"));
    }
    AppendIndent(out, depth);
    out.append(QLatin1Char(']'));
}

void AppendValue(QString& out, const UniValue& v, int depth, const QString& key_color_hex)
{
    switch (v.getType()) {
    case UniValue::VOBJ: AppendObject(out, v, depth, key_color_hex); break;
    case UniValue::VARR: AppendArray(out, v, depth, key_color_hex); break;
    case UniValue::VSTR:
        out.append(QLatin1Char('"'));
        out.append(QString::fromStdString(v.get_str()).toHtmlEscaped());
        out.append(QLatin1Char('"'));
        break;
    case UniValue::VNUM:
        out.append(QString::fromStdString(v.getValStr()));
        break;
    case UniValue::VBOOL:
        out.append(v.get_bool() ? QStringLiteral("true") : QStringLiteral("false"));
        break;
    case UniValue::VNULL:
        out.append(QStringLiteral("null"));
        break;
    }
}

QString FormatJsonReply(const std::string& raw, const QString& key_color_hex)
{
    UniValue v;
    if (!v.read(raw) ||
        (v.getType() != UniValue::VOBJ && v.getType() != UniValue::VARR)) {
        return EscapeAndConvertWhitespace(QString::fromStdString(raw));
    }
    QString out;
    AppendValue(out, v, 0, key_color_hex);
    return out;
}

struct RpcExecutionResult {
    int category{RpcConsoleModel::CMD_REPLY};
    QString formatted_html;
};

RpcExecutionResult ExecuteAndFormatRpc(interfaces::Node& node,
                                       const QString& command,
                                       const QString& wallet_name,
                                       const QString& key_color_hex)
{
    try {
        std::string executable_command = command.toStdString() + "\n";

        if (command.trimmed().compare(QLatin1String("help-console"), Qt::CaseInsensitive) == 0) {
            const QString help = RpcConsoleModel::tr(
                "\n"
                "This console accepts RPC commands using the standard syntax.\n"
                "   example:    getblockhash 0\n\n"
                "This console can also accept RPC commands using the parenthesized syntax.\n"
                "   example:    getblockhash(0)\n\n"
                "Commands may be nested when specified with the parenthesized syntax.\n"
                "   example:    getblock(getblockhash(0) 1)\n\n"
                "A space or a comma can be used to delimit arguments for either syntax.\n"
                "   example:    getblockhash 0\n"
                "               getblockhash,0\n\n"
                "Named results can be queried with a non-quoted key string in brackets.\n"
                "   example:    getblock(getblockhash(0) 1)[tx]\n\n"
                "Results without keys can be queried with an integer in brackets.\n"
                "   example:    getblock(getblockhash(0),1)[tx][0]\n\n");
            return {RpcConsoleModel::CMD_REPLY, EscapeAndConvertWhitespace(help)};
        }

        std::string result;
        if (!RpcCommandExecutor::RPCExecuteCommandLine(node, result, executable_command, nullptr, wallet_name)) {
            return {RpcConsoleModel::CMD_ERROR,
                    EscapeAndConvertWhitespace(RpcConsoleModel::tr("Parse error: unbalanced ' or \""))};
        }
        static constexpr int MAX_RESULT_CHARS = 50'000;
        if (result.size() > MAX_RESULT_CHARS) {
            QString truncated = QString::fromStdString(result).left(MAX_RESULT_CHARS);
            truncated += QLatin1Char('\n') + RpcConsoleModel::tr(
                "[Output truncated at %1 characters. Use bitcoin-cli for the full result.]").arg(MAX_RESULT_CHARS);
            return {RpcConsoleModel::CMD_REPLY, EscapeAndConvertWhitespace(truncated)};
        }
        return {RpcConsoleModel::CMD_REPLY, FormatJsonReply(result, key_color_hex)};
    } catch (UniValue& obj_error) {
        try {
            const int code = obj_error.find_value("code").getInt<int>();
            const std::string message = obj_error.find_value("message").get_str();
            const QString msg = QString::fromStdString(message) + QStringLiteral(" (code ") + QString::number(code) + QLatin1Char(')');
            return {RpcConsoleModel::CMD_ERROR, EscapeAndConvertWhitespace(msg)};
        } catch (const std::runtime_error&) {
            return {RpcConsoleModel::CMD_ERROR, EscapeAndConvertWhitespace(QString::fromStdString(obj_error.write()))};
        }
    } catch (const std::exception& e) {
        return {RpcConsoleModel::CMD_ERROR,
                EscapeAndConvertWhitespace(RpcConsoleModel::tr("Error: %1").arg(QString::fromStdString(e.what())))};
    }
}

} // anonymous namespace

// ---------------------------------------------------------------------------
// RpcConsoleModel
// ---------------------------------------------------------------------------

RpcConsoleModel::RpcConsoleModel(NodeSession& session, QObject* parent)
    : QObject(parent),
      m_session(session),
      m_strand(session.pool()),
      m_drain_target(std::make_shared<std::atomic<RpcConsoleModel*>>(this)),
      m_command_task(m_strand, execution::SingleFlightPolicy::RejectIfBusy),
      m_commands_list_task(m_strand, execution::SingleFlightPolicy::Coalesce),
      m_output_model(&session.pool())
{
}

RpcConsoleModel::~RpcConsoleModel()
{
    m_drain_target->store(nullptr, std::memory_order_release);
    m_command_task.stop();
    m_commands_list_task.stop();
    m_strand.close();
}

void RpcConsoleModel::appendFormattedRow(const QString& time, int category, const QString& rawText)
{
    m_output_model.appendRow(time, EscapeAndConvertWhitespace(rawText), category);
}

bool RpcConsoleModel::submitCommand(const QString& command, const QString& wallet_name)
{
    if (m_stopping) return false;
    const QString trimmed_command = command.trimmed();
    if (trimmed_command.isEmpty()) return false;

    std::string filtered;
    std::string dummy;
    const QString time = QDateTime::currentDateTime().toString(QStringLiteral("hh:mm:ss"));
    try {
        if (!RpcCommandExecutor::RPCParseCommandLine(nullptr, dummy, trimmed_command.toStdString() + "\n",
                                                     false, &filtered)) {
            appendFormattedRow(time, CMD_ERROR, tr("Parse error: unbalanced ' or \""));
            return true;
        }
    } catch (const std::runtime_error& e) {
        appendFormattedRow(time, CMD_ERROR,
                           tr("Error: %1").arg(QString::fromStdString(e.what())));
        return true;
    }
    const QString filtered_cmd = QString::fromStdString(filtered).trimmed();

    // "stop" runs off-GUI directly on the elastic ThreadPool so it can abort a
    // long-running RPC blocking m_strand without blocking the GUI thread.
    if (trimmed_command == QLatin1String("stop")) {
        m_session.postUrgent([cmd = trimmed_command.toStdString()](interfaces::Node& node) {
            try {
                std::string result;
                RpcCommandExecutor::RPCExecuteCommandLine(node, result, cmd);
            } catch (...) {
            }
        });
        return true;
    }

    if (m_executing) return false;

    if (m_recalled_wallet_name.has_value() && *m_recalled_wallet_name != wallet_name) {
        const QString previous_wallet = *m_recalled_wallet_name;
        m_recalled_wallet_name.reset();
        if (wallet_name.isEmpty()) {
            setRecallWarning(tr("Recalled command last ran in \"%1\", but no wallet is selected. Press Enter again to run without a wallet.")
                                 .arg(previous_wallet));
        } else if (previous_wallet.isEmpty()) {
            setRecallWarning(tr("Recalled command last ran without a wallet, but \"%1\" is selected. Press Enter again to run in \"%1\".")
                                 .arg(wallet_name));
        } else {
            setRecallWarning(tr("Recalled command last ran in \"%1\", not \"%2\". Press Enter again to run in \"%2\".")
                                 .arg(previous_wallet, wallet_name));
        }
        return false;
    }

    setRecallWarning(QString{});
    m_recalled_wallet_name.reset();

    if (m_history.isEmpty() || m_history.last().command != filtered_cmd || m_history.last().wallet_name != wallet_name) {
        m_history.append(HistoryEntry{filtered_cmd, wallet_name});
        if (m_history.size() > HISTORY_MAX) {
            m_history.removeFirst();
        }
    }
    m_history_idx = -1;
    m_pending_text.clear();

    if (m_last_wallet_name != wallet_name) {
        if (!wallet_name.isEmpty()) {
            appendFormattedRow(time, CMD_REQUEST,
                               tr("Executing command using \"%1\" wallet").arg(wallet_name));
        } else {
            appendFormattedRow(time, CMD_REQUEST, tr("Executing command without any wallet"));
        }
        m_last_wallet_name = wallet_name;
    }

    appendFormattedRow(time, CMD_REQUEST, filtered_cmd);
    setExecuting(true);

    const QString key_color_hex = m_key_color.name();
    const bool accepted = m_session.run(m_command_task,
        [trimmed_command, wallet_name, key_color_hex](interfaces::Node& node) {
            return ExecuteAndFormatRpc(node, trimmed_command, wallet_name, key_color_hex);
        },
        [this](RpcExecutionResult res) {
            if (m_stopping) return;
            const QString reply_time = QDateTime::currentDateTime().toString(QStringLiteral("hh:mm:ss"));
            m_output_model.appendRow(reply_time, res.formatted_html, res.category);
            setExecuting(false);
        },
        [this](std::exception_ptr) {
            if (!m_stopping) setExecuting(false);
        });
    if (!accepted) {
        setExecuting(false);
        return false;
    }
    return true;
}

QString RpcConsoleModel::browseHistory(int direction, const QString& currentText)
{
    if (m_history.isEmpty()) return currentText;

    if (m_history_idx == -1) {
        m_pending_text = currentText;
    }

    int new_idx = m_history_idx + direction;
    if (new_idx < 0) {
        m_history_idx = -1;
        m_recalled_wallet_name.reset();
        setRecallWarning(QString{});
        return m_pending_text;
    }
    if (new_idx >= m_history.size()) {
        new_idx = m_history.size() - 1;
    }
    m_history_idx = new_idx;
    const HistoryEntry& entry = m_history.at(m_history.size() - 1 - m_history_idx);
    m_recalled_wallet_name = entry.wallet_name;
    setRecallWarning(QString{});
    return entry.command;
}

void RpcConsoleModel::resetHistoryNavigation()
{
    m_history_idx = -1;
    m_pending_text.clear();
    m_recalled_wallet_name.reset();
    setRecallWarning(QString{});
}

void RpcConsoleModel::clear()
{
    m_output_model.resetAll();
}

void RpcConsoleModel::onNodeInitialized()
{
    if (m_stopping) return;
    m_session.run(m_commands_list_task,
        [](interfaces::Node& node) {
            std::vector<std::string> cmds = node.listRpcCommands();
            QStringList list;
            list.reserve(static_cast<int>(cmds.size() * 2 + 1));
            for (const auto& c : cmds) {
                const QString q = QString::fromStdString(c);
                list.append(q);
                list.append(QStringLiteral("help ") + q);
            }
            list.append(QStringLiteral("help-console"));
            list.sort(Qt::CaseInsensitive);
            list.removeDuplicates();
            return list;
        },
        [this](QStringList list) {
            if (m_stopping) return;
            m_available_commands = std::move(list);
            Q_EMIT availableCommandsChanged();
        });
}

void RpcConsoleModel::setExecuting(bool executing)
{
    if (m_executing != executing) {
        m_executing = executing;
        Q_EMIT executingChanged();
    }
}

void RpcConsoleModel::setRecallWarning(const QString& warning)
{
    if (m_recall_warning != warning) {
        m_recall_warning = warning;
        Q_EMIT recallWarningChanged();
    }
}

void RpcConsoleModel::beginShutdown()
{
    if (m_stopping) return;
    m_stopping = true;
    m_command_task.stop();
    m_commands_list_task.stop();
    m_strand.close();
    m_strand.whenDrained([target = m_drain_target] {
        guithread::PostToGui([target] {
            if (auto* self = target->load(std::memory_order_acquire)) {
                Q_EMIT self->drained();
            }
        });
    });
}
