// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/models/backupio.h>

#include <util/fs.h>
#include <util/fs_helpers.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QUrl>

#include <system_error>

namespace {

std::string Utf8(const QString& value)
{
    const auto bytes = value.toUtf8();
    return {bytes.constData(), static_cast<size_t>(bytes.size())};
}

backup::Proposal ReadTarget(const QString& path)
{
    backup::Proposal result;
    result.path = path;
    const QFileInfo info{path};
    if (info.isSymLink() || (info.exists() && !info.isFile())) {
        result.error = backup::Error::UnsupportedTarget;
        return result;
    }
    const QFileInfo parent{info.absolutePath()};
    if (!parent.exists() || !parent.isDir()) {
        result.error = backup::Error::Inspection;
        return result;
    }
    result.exists = info.exists();
    return result;
}

bool IsWalletFileLocked(const QString& path, const backup::FileGuard& guard)
{
    if (!guard.wallet_files) return false;
    const fs::path destination{fs::PathFromString(Utf8(path))};
    std::error_code error;
    for (const QString& file : guard.wallet_files()) {
        const std::string utf8 = Utf8(file);
        for (const fs::path& candidate : {fs::PathFromString(utf8), fs::PathFromString(utf8 + "-journal")}) {
            if (fs::equivalent(destination, candidate, error)) return true;
        }
    }
    return false;
}

backup::Proposal ScreenLocked(backup::Proposal proposal, const backup::FileGuard& guard)
{
    if (proposal.error == backup::Error::None && proposal.exists && IsWalletFileLocked(proposal.path, guard)) {
        proposal.error = backup::Error::WalletFile;
    }
    return proposal;
}

} // namespace

backup::Proposal backup::Inspect(const QString& raw, const QString& wallet_name)
{
    if (raw.isEmpty() || raw.size() > 32'768 || raw.contains(QChar{0})) {
        return {{}, false, false, Error::InvalidPath};
    }
    QString path = raw;
    if (path.trimmed().isEmpty()) {
        return {{}, false, false, Error::InvalidPath};
    }
    if (path.startsWith(QStringLiteral("file:"), Qt::CaseInsensitive)) {
        const QUrl url{path, QUrl::TolerantMode};
        if (!url.isValid() || !QDir::isAbsolutePath(url.toLocalFile())) {
            return {{}, false, false, Error::InvalidPath};
        }
        path = url.toLocalFile();
    } else if (path.contains(QStringLiteral("://"))) {
        return {{}, false, false, Error::InvalidPath};
    }
    if (path.contains(QChar{0})) {
        return {{}, false, false, Error::InvalidPath};
    }

    path = QDir::cleanPath(QFileInfo{path}.absoluteFilePath());
    const QString initial{path};
    const bool directory = QFileInfo{path}.isDir();
    if (directory) {
        QString name = wallet_name;
        name.replace(QLatin1Char('/'), QLatin1Char('_'));
        name.replace(QLatin1Char('\\'), QLatin1Char('_'));
        if (name.isEmpty()) name = QStringLiteral("wallet");
        path = QDir{path}.filePath(name + QStringLiteral(".bak"));
    } else if (!path.endsWith(QStringLiteral(".bak"), Qt::CaseInsensitive)
               && !path.endsWith(QStringLiteral(".dat"), Qt::CaseInsensitive)) {
        path += QStringLiteral(".bak");
    }

    auto result = ReadTarget(path);
    result.renamed = !directory && path != initial;
    return result;
}

backup::Proposal backup::Screen(Proposal proposal, FileGuard& guard)
{
    const std::lock_guard lock{guard.mutex};
    return ScreenLocked(std::move(proposal), guard);
}

backup::Error backup::Write(const Proposal& approved, bool overwrite_approved, const Producer& producer,
                            FileGuard& guard)
{
    if (approved.error != Error::None || approved.path.isEmpty() || (approved.exists && !overwrite_approved)) {
        return Error::Changed;
    }

    const QString parent = QFileInfo{approved.path}.absolutePath();
    QTemporaryDir staging{QDir{parent}.filePath(QStringLiteral(".bitcoin-backup-XXXXXX"))};
    if (!staging.isValid()) return Error::Staging;

    const QString staged_path = staging.filePath(QStringLiteral("wallet.backup"));
    if (!producer(Utf8(staged_path))) return Error::CoreBackup;

    const QFileInfo staged_info{staged_path};
    if (!staged_info.isFile() || staged_info.isSymLink()) return Error::CoreBackup;
#ifndef Q_OS_WIN
    if (!QFile::setPermissions(staged_path, QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
        return Error::Staging;
    }
#endif

    // Serialize the final identity check and install across application wallets.
    const std::lock_guard lock{guard.mutex};
    const auto current = ScreenLocked(ReadTarget(approved.path), guard);
    if (current.error != Error::None) return current.error;
    if (current.exists != approved.exists) return Error::Changed;

    const bool installed = approved.exists
        ? RenameOver(fs::PathFromString(Utf8(staged_path)), fs::PathFromString(Utf8(approved.path)))
        : QFile::rename(staged_path, approved.path);
    if (!installed) return Error::Install;

    DirectoryCommit(fs::PathFromString(Utf8(parent)));
    return Error::None;
}
