#include "logic/transfers/TransferPresentation.hpp"

#include <QCoreApplication>
#include <QFileInfo>

QString transferName(const TransferTask &task) {
    const QString path =
        (task.type == TransferTask::Type::Upload) ? task.src : task.dst;
    QFileInfo taskFileInfo(path);
    if (!taskFileInfo.fileName().isEmpty())
        return taskFileInfo.fileName();

    const QString alternatePath =
        (task.type == TransferTask::Type::Upload) ? task.dst : task.src;
    QString trimmed = alternatePath;
    while (trimmed.endsWith('/'))
        trimmed.chop(1);
    const qsizetype slash = trimmed.lastIndexOf('/');
    if (slash >= 0 && slash + 1 < trimmed.size())
        return trimmed.mid(slash + 1);
    if (!trimmed.isEmpty())
        return trimmed;
    return QCoreApplication::translate("TransferQueueDialog", "(unnamed)");
}

QString transferStatusText(TransferTask::Status status) {
    switch (status) {
    case TransferTask::Status::Queued:
        return QCoreApplication::translate("TransferQueueDialog", "Queued");
    case TransferTask::Status::Running:
        return QCoreApplication::translate("TransferQueueDialog", "Running");
    case TransferTask::Status::Paused:
        return QCoreApplication::translate("TransferQueueDialog", "Paused");
    case TransferTask::Status::Done:
        return QCoreApplication::translate("TransferQueueDialog", "Completed");
    case TransferTask::Status::Error:
        return QCoreApplication::translate("TransferQueueDialog", "Error");
    case TransferTask::Status::Canceled:
        return QCoreApplication::translate("TransferQueueDialog", "Canceled");
    case TransferTask::Status::WaitingForConnection:
        return QCoreApplication::translate("TransferQueueDialog",
                                           "Waiting for connection");
    case TransferTask::Status::RetryWaiting:
        return QCoreApplication::translate("TransferQueueDialog", "Retrying");
    case TransferTask::Status::Skipped:
        return QCoreApplication::translate("TransferQueueDialog", "Skipped");
    case TransferTask::Status::Warning:
        return QCoreApplication::translate("TransferQueueDialog", "Warning");
    }
    return {};
}

QString transferIconPath(TransferTask::Type type) {
    switch (type) {
    case TransferTask::Type::Upload:
        return QStringLiteral(":/assets/icons/action-upload.svg");
    case TransferTask::Type::Download:
        return QStringLiteral(":/assets/icons/action-download.svg");
    case TransferTask::Type::CreateLocalDirectory:
    case TransferTask::Type::CreateRemoteDirectory:
        return QStringLiteral(":/assets/icons/action-new-folder.svg");
    case TransferTask::Type::DeleteLocalFile:
    case TransferTask::Type::DeleteLocalDirectory:
    case TransferTask::Type::DeleteRemoteFile:
    case TransferTask::Type::DeleteRemoteDirectory:
        break;
    }
    return QStringLiteral(":/assets/icons/action-delete.svg");
}
