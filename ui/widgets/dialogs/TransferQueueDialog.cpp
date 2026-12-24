// Table with per-task state and actions (pause/resume/retry/clear).
#include "widgets/dialogs/TransferQueueDialog.hpp"

#include "logic/common/AppSettings.hpp"
#include "logic/common/RowSelection.hpp"
#include "logic/common/UiAlerts.hpp"
#include "logic/common/UiFormatters.hpp"
#include "logic/transfers/TransferAutoClear.hpp"
#include "widgets/common/HeaderColumnMenu.hpp"
#include "widgets/common/PaletteIcon.hpp"
#include "widgets/common/TwoLineItemDelegate.hpp"
#include "widgets/platform/PlatformPathActions.hpp"

#include <QAbstractItemView>
#include <QAbstractTableModel>
#include <QApplication>
#include <QButtonGroup>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QEasingCurve>
#include <QFileInfo>
#include <QFormLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QMenu>
#include <QPainter>
#include <QParallelAnimationGroup>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QSortFilterProxyModel>
#include <QSpinBox>
#include <QStyle>
#include <QStyleOptionProgressBar>
#include <QStyledItemDelegate>
#include <QTableView>
#include <QTextDocument>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>
#include <utility>

namespace {

constexpr int kProgressColumnWidthPx = 140;
constexpr int kWindowTransitionDurationMs = 190;

bool supportsTopLevelWindowTransitions() {
    const QString platformName = QGuiApplication::platformName();
    return platformName != QStringLiteral("offscreen") &&
           platformName != QStringLiteral("minimal");
}

QRect compactWindowRect(const QRect &restingGeometry) {
    QRect compact = restingGeometry;
    compact.setWidth(qMax(220, (restingGeometry.width() * 96) / 100));
    compact.setHeight(qMax(140, (restingGeometry.height() * 96) / 100));
    compact.moveCenter(restingGeometry.center() + QPoint(0, 10));
    return compact;
}

QString statusText(TransferTask::Status s) {
    switch (s) {
    case TransferTask::Status::Queued:
        return TransferQueueDialog::tr("Queued");
    case TransferTask::Status::Running:
        return TransferQueueDialog::tr("Running");
    case TransferTask::Status::Paused:
        return TransferQueueDialog::tr("Paused");
    case TransferTask::Status::Done:
        return TransferQueueDialog::tr("Completed");
    case TransferTask::Status::Error:
        return TransferQueueDialog::tr("Error");
    case TransferTask::Status::Canceled:
        return TransferQueueDialog::tr("Canceled");
    case TransferTask::Status::WaitingForConnection:
        return TransferQueueDialog::tr("Waiting for connection");
    case TransferTask::Status::RetryWaiting:
        return TransferQueueDialog::tr("Retrying");
    case TransferTask::Status::Skipped:
        return TransferQueueDialog::tr("Skipped");
    case TransferTask::Status::Warning:
        return TransferQueueDialog::tr("Warning");
    }
    return {};
}

// Each state has a color of its own, so that it reads at a glance; the word
// beside it says which.
QString statusIconPath(TransferTask::Status s) {
    switch (s) {
    case TransferTask::Status::Running:
        return QStringLiteral(":/assets/icons/status-running.svg");
    case TransferTask::Status::Paused:
        return QStringLiteral(":/assets/icons/status-paused.svg");
    case TransferTask::Status::Done:
        return QStringLiteral(":/assets/icons/status-completed.svg");
    case TransferTask::Status::Error:
        return QStringLiteral(":/assets/icons/status-error.svg");
    case TransferTask::Status::Canceled:
        return QStringLiteral(":/assets/icons/status-canceled.svg");
    case TransferTask::Status::Skipped:
        return QStringLiteral(":/assets/icons/status-skipped.svg");
    case TransferTask::Status::Warning:
        return QStringLiteral(":/assets/icons/status-warning.svg");
    case TransferTask::Status::Queued:
    case TransferTask::Status::WaitingForConnection:
    case TransferTask::Status::RetryWaiting:
        break;
    }
    return QStringLiteral(":/assets/icons/status-waiting.svg");
}

// With the Type column hidden, the icon beside a name says what the task does.
QString typeIconPath(TransferTask::Type type) {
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

QString displayNameForTask(const TransferTask &task) {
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
    return TransferQueueDialog::tr("(unnamed)");
}

QString formatEta(int sec) {
    if (sec < 0)
        return QString::fromUtf8("—");
    const int hours = sec / 3600;
    const int minutes = (sec % 3600) / 60;
    const int seconds = sec % 60;
    if (hours > 0)
        return QString("%1h %2m").arg(hours).arg(minutes, 2, 10, QChar('0'));
    if (minutes > 0)
        return QString("%1m %2s").arg(minutes).arg(seconds, 2, 10, QChar('0'));
    return QString("%1s").arg(seconds);
}

bool canPauseStatus(TransferTask::Status s) {
    return s == TransferTask::Status::Queued ||
           s == TransferTask::Status::Running ||
           s == TransferTask::Status::RetryWaiting ||
           s == TransferTask::Status::WaitingForConnection;
}

bool canResumeStatus(TransferTask::Status s) {
    return s == TransferTask::Status::Paused ||
           s == TransferTask::Status::WaitingForConnection;
}

bool canActOnStatus(TransferTask::Status s) {
    return s == TransferTask::Status::Queued ||
           s == TransferTask::Status::Running ||
           s == TransferTask::Status::Paused ||
           s == TransferTask::Status::RetryWaiting ||
           s == TransferTask::Status::WaitingForConnection;
}

bool canRetryTask(const TransferTask &task) {
    return !task.commitUncertain &&
           (task.status == TransferTask::Status::Error ||
            task.status == TransferTask::Status::Canceled ||
            task.status == TransferTask::Status::Warning ||
            skippedAfterFailure(task));
}

struct SelectedActionsState {
    bool hasSelection = false;
    bool canPause = false;
    bool canResume = false;
    bool canLimit = false;
    bool canCancel = false;
    bool canRetry = false;
    bool canShowDestination = false;
    bool canRemovePartialData = false;
};

using TaskIndexById = QHash<quint64, const TransferTask *>;

TaskIndexById buildTaskIndexById(const QVector<TransferTask> &snapshot) {
    TaskIndexById index;
    index.reserve(snapshot.size());
    for (const auto &task : snapshot)
        index.insert(task.taskId, &task);
    return index;
}

template <typename Callback>
void forEachSelectedTask(const QVector<quint64> &ids,
                         const TaskIndexById &taskIndex, Callback &&callback) {
    for (quint64 taskId : ids) {
        const auto taskIt = taskIndex.constFind(taskId);
        if (taskIt == taskIndex.cend())
            continue;
        callback(taskId, *taskIt.value());
    }
}

template <typename Callback>
void withSelectedTasks(TransferManager *manager, const QVector<quint64> &ids,
                       Callback callback) {
    if (ids.isEmpty())
        return;
    // Use one immutable, ID-scoped snapshot so selected operations see the
    // same state without copying the complete queue.
    const auto snapshot = manager->tasksSnapshot(ids);
    const auto taskIndex = buildTaskIndexById(snapshot);
    forEachSelectedTask(ids, taskIndex, callback);
}

// taskFor finds a selected task, or returns null for one that is gone.
SelectedActionsState buildSelectedActionsState(
    const QVector<quint64> &ids,
    const std::function<const TransferTask *(quint64)> &taskFor) {
    SelectedActionsState out;
    out.hasSelection = !ids.isEmpty();
    for (quint64 taskId : ids) {
        const TransferTask *found = taskFor(taskId);
        if (!found)
            continue;
        const TransferTask &task = *found;
        out.canPause = out.canPause || canPauseStatus(task.status);
        out.canResume = out.canResume || canResumeStatus(task.status);
        out.canLimit = out.canLimit || canActOnStatus(task.status);
        out.canCancel = out.canCancel || canActOnStatus(task.status);
        out.canRetry = out.canRetry || canRetryTask(task);
        out.canShowDestination =
            out.canShowDestination ||
            task.type == TransferTask::Type::Download ||
            task.type == TransferTask::Type::CreateLocalDirectory;
        out.canRemovePartialData =
            out.canRemovePartialData || mayHavePartialData(task);
    }
    return out;
}

// The columns that fit their content are measured again after each change of
// a row, several times a second while transfers run. Hidden, Qt would measure
// every row each time, so those columns keep their widths until the window is
// shown.
class TransferTaskTableView final : public QTableView {
    public:
    using QTableView::QTableView;

    protected:
    int sizeHintForColumn(int column) const override {
        if (!isVisible())
            return columnWidth(column);
        return QTableView::sizeHintForColumn(column);
    }
};

} // namespace

class TransferTaskTableModel final : public QAbstractTableModel {
    public:
    enum Roles {
        StatusRole = Qt::UserRole + 1,
        TaskIdRole,
        ProgressRole,
        TypeRole,
        SourceRole,
        DestinationRole,
        SkippedAfterFailureRole
    };

    enum Column {
        // Keep logical ids stable to avoid corrupting saved header states
        // across versions.
        ColType = 0,
        ColName = 1,
        ColSource = 2,
        ColDestination = 3,
        ColStatus = 4,
        ColProgress = 5,
        ColTransferred = 6,
        ColSpeed = 7,
        ColEta = 8,
        ColAttempts = 9,
        ColError = 10,
        ColCount = 11
    };

    explicit TransferTaskTableModel(QObject *parent = nullptr)
        : QAbstractTableModel(parent) {}

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        if (parent.isValid())
            return 0;
        return static_cast<int>(tasks_.size());
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        if (parent.isValid())
            return 0;
        return ColCount;
    }

    // Headers use it too, so each lines up with its column's text. A state's
    // icon and word start at the left, as the name does.
    static int columnAlignment(int column) {
        switch (column) {
        case ColProgress:
        case ColTransferred:
        case ColSpeed:
        case ColEta:
        case ColType:
        case ColAttempts:
            return static_cast<int>(Qt::AlignCenter);
        default:
            return static_cast<int>(Qt::AlignLeft | Qt::AlignVCenter);
        }
    }

    QVariant headerData(int section, Qt::Orientation orientation,
                        int role) const override {
        if (role == Qt::TextAlignmentRole && orientation == Qt::Horizontal)
            return columnAlignment(section);
        if (role != Qt::DisplayRole)
            return {};
        if (orientation == Qt::Horizontal) {
            switch (section) {
            case ColName:
                return TransferQueueDialog::tr("Name");
            case ColStatus:
                return TransferQueueDialog::tr("Status");
            case ColProgress:
                return TransferQueueDialog::tr("Progress");
            case ColTransferred:
                return TransferQueueDialog::tr("Transferred");
            case ColSpeed:
                return TransferQueueDialog::tr("Speed");
            case ColEta:
                return TransferQueueDialog::tr("ETA");
            case ColType:
                return TransferQueueDialog::tr("Type");
            case ColSource:
                return TransferQueueDialog::tr("Source");
            case ColDestination:
                return TransferQueueDialog::tr("Destination");
            case ColAttempts:
                return TransferQueueDialog::tr("Attempts");
            case ColError:
                return TransferQueueDialog::tr("Error");
            default:
                return {};
            }
        }
        return section + 1;
    }

    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid())
            return {};
        if (index.row() < 0 || index.row() >= tasks_.size())
            return {};
        const auto &task = tasks_[index.row()];

        if (role == StatusRole)
            return static_cast<int>(task.status);
        if (role == TaskIdRole)
            return static_cast<qulonglong>(task.taskId);
        if (role == ProgressRole)
            return task.progress;
        if (role == TypeRole)
            return static_cast<int>(task.type);
        if (role == SourceRole)
            return task.src;
        if (role == DestinationRole)
            return task.dst;
        if (role == SkippedAfterFailureRole)
            return skippedAfterFailure(task);

        if (role == Qt::TextAlignmentRole)
            return columnAlignment(index.column());

        if (role == Qt::ToolTipRole) {
            // Names and errors come from the server: a tooltip would read
            // one such as <img width=4000 height=4000> as markup.
            const auto asText = [](const QString &text) {
                return Qt::convertFromPlainText(text, Qt::WhiteSpacePre);
            };
            if (index.column() == ColSource)
                return asText(task.src);
            if (index.column() == ColDestination)
                return asText(task.dst);
            // The column with the errors is hidden at first.
            if ((index.column() == ColError || index.column() == ColStatus) &&
                !task.error.isEmpty())
                return asText(task.error);
            if (index.column() == ColName)
                return asText(displayNameForTask(task));
        }
        // Read by screen readers, and in gray under the name. Only a copy
        // goes from one path to another.
        if (role == Qt::AccessibleDescriptionRole &&
            index.column() == ColName) {
            const bool copy = task.type == TransferTask::Type::Upload ||
                              task.type == TransferTask::Type::Download;
            return copy ? QStringLiteral("%1 → %2").arg(task.src, task.dst)
                        : task.dst;
        }
        if (role == Qt::AccessibleDescriptionRole &&
            index.column() == ColStatus)
            return task.error;
        if (role == Qt::DecorationRole && index.column() == ColName)
            return cachedIcon(typeIconPath(task.type));
        if (role == Qt::DecorationRole && index.column() == ColStatus)
            return cachedIcon(statusIconPath(task.status));

        if (role != Qt::DisplayRole)
            return {};

        switch (index.column()) {
        case ColName:
            return displayNameForTask(task);
        case ColStatus:
            return statusText(task.status);
        case ColProgress:
            return QString::number(task.progress) + "%";
        case ColTransferred:
            if (task.bytesTotal > 0)
                return QString("%1 / %2").arg(formatByteSize(task.bytesDone),
                                              formatByteSize(task.bytesTotal));
            return formatByteSize(task.bytesDone);
        case ColSpeed:
            return formatTransferRate(task.currentSpeedKBps);
        case ColEta:
            return formatEta(task.etaSeconds);
        case ColType:
            switch (task.type) {
            case TransferTask::Type::Upload:
                return TransferQueueDialog::tr("Upload");
            case TransferTask::Type::Download:
                return TransferQueueDialog::tr("Download");
            case TransferTask::Type::CreateLocalDirectory:
                return TransferQueueDialog::tr("Create local folder");
            case TransferTask::Type::CreateRemoteDirectory:
                return TransferQueueDialog::tr("Create remote folder");
            case TransferTask::Type::DeleteLocalFile:
                return TransferQueueDialog::tr("Delete local file");
            case TransferTask::Type::DeleteLocalDirectory:
                return TransferQueueDialog::tr("Delete local folder");
            case TransferTask::Type::DeleteRemoteFile:
                return TransferQueueDialog::tr("Delete remote file");
            case TransferTask::Type::DeleteRemoteDirectory:
                return TransferQueueDialog::tr("Delete remote folder");
            }
            return {};
        case ColSource:
            return task.src;
        case ColDestination:
            return task.dst;
        case ColAttempts:
            return QString("%1/%2").arg(task.attempts).arg(task.maxAttempts);
        case ColError:
            return task.error;
        default:
            return {};
        }
    }

    // Kept as rows change, so the dialog never counts the whole queue again
    // to refresh its summary.
    struct Counts {
        int total = 0;
        int queued = 0;
        int running = 0;
        int paused = 0;
        int waiting = 0;
        int retrying = 0;
        int done = 0;
        int skipped = 0;
        int failedSkips = 0;
        int error = 0;
        int warning = 0;
        int canceled = 0;
        int retryable = 0;
    };

    const Counts &counts() const { return counts_; }

    void sync(const QVector<TransferTask> &incoming) {
        const bool sameTasks = std::equal(
            tasks_.cbegin(), tasks_.cend(), incoming.cbegin(), incoming.cend(),
            [](const TransferTask &shown, const TransferTask &next) {
                return shown.taskId == next.taskId;
            });
        if (sameTasks) {
            upsert(incoming);
            return;
        }
        beginResetModel();
        tasks_ = incoming;
        rebuildIndex();
        endResetModel();
    }

    void upsert(const QVector<TransferTask> &incoming) {
        QVector<TransferTask> missing;
        missing.reserve(incoming.size());
        // Neighboring rows are announced together: a filter takes about as long
        // for one row as for all of them.
        int firstChanged = -1;
        int lastChanged = -1;
        const auto announceChanged = [&] {
            if (firstChanged >= 0)
                notifyRowsChanged(firstChanged, lastChanged);
            firstChanged = -1;
        };
        for (const auto &task : incoming) {
            const auto found = rowById_.constFind(task.taskId);
            if (found == rowById_.cend()) {
                missing.push_back(task);
                continue;
            }
            const int row = found.value();
            if (!updateRow(row, task))
                continue;
            if (row != lastChanged + 1)
                announceChanged();
            if (firstChanged < 0)
                firstChanged = row;
            lastChanged = row;
        }
        announceChanged();
        if (!missing.isEmpty()) {
            const int first = static_cast<int>(tasks_.size());
            const int last = first + static_cast<int>(missing.size()) - 1;
            beginInsertRows({}, first, last);
            for (const auto &task : missing) {
                // Appending leaves the other rows where they are, so only the
                // new rows reach the index.
                rowById_.insert(task.taskId, static_cast<int>(tasks_.size()));
                tasks_.push_back(task);
                countTask(task, 1);
            }
            endInsertRows();
        }
    }

    void removeTaskIds(const QVector<quint64> &taskIds) {
        QVector<int> rows;
        rows.reserve(taskIds.size());
        for (quint64 taskId : taskIds) {
            const auto found = rowById_.constFind(taskId);
            if (found != rowById_.cend())
                rows.push_back(found.value());
        }
        std::sort(rows.begin(), rows.end());
        rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
        if (rows.isEmpty())
            return;

        const int first = rows.constFirst();
        const int last = rows.constLast();
        if (last - first + 1 == rows.size()) {
            // A single range already shifts survivors only once. Qt handles
            // its persistent indexes and selection through the row signals.
            beginRemoveRows({}, first, last);
            tasks_.remove(first, rows.size());
            rebuildIndex();
            endRemoveRows();
            return;
        }

        // Qt supports discontinuous bulk removal as one layout change. Capture
        // persistent indexes after notifying observers: proxies and selection
        // models may create more indexes in response to this signal.
        emit layoutAboutToBeChanged();
        const QModelIndexList oldIndexes = persistentIndexList();
        QVector<quint64> persistentTaskIds;
        persistentTaskIds.reserve(oldIndexes.size());
        for (const auto &oldIndex : oldIndexes)
            persistentTaskIds.push_back(tasks_.at(oldIndex.row()).taskId);

        int writeRow = 0;
        qsizetype removedIndex = 0;
        for (int readRow = 0; readRow < tasks_.size(); ++readRow) {
            if (removedIndex < rows.size() && rows[removedIndex] == readRow) {
                ++removedIndex;
                continue;
            }
            if (writeRow != readRow)
                tasks_[writeRow] = std::move(tasks_[readRow]);
            ++writeRow;
        }
        tasks_.resize(writeRow);
        rebuildIndex();

        QModelIndexList newIndexes;
        newIndexes.reserve(oldIndexes.size());
        for (qsizetype indexNumber = 0; indexNumber < oldIndexes.size();
             ++indexNumber) {
            const auto row = rowById_.constFind(persistentTaskIds[indexNumber]);
            newIndexes.push_back(
                row == rowById_.cend()
                    ? QModelIndex()
                    : index(row.value(), oldIndexes[indexNumber].column()));
        }
        changePersistentIndexList(oldIndexes, newIndexes);
        emit layoutChanged();
    }

    const TransferTask *taskById(quint64 taskId) const {
        const auto found = rowById_.constFind(taskId);
        return found == rowById_.cend() ? nullptr : &tasks_[found.value()];
    }

    private:
    // Read once: the rows repaint several times a second while transfers run.
    QIcon cachedIcon(const QString &path) const {
        QIcon &icon = icons_[path];
        if (icon.isNull())
            icon = openscpui::paletteIcon(path);
        return icon;
    }

    static bool differs(const TransferTask &prev, const TransferTask &next) {
        return prev.type != next.type || prev.src != next.src ||
               prev.dst != next.dst || prev.status != next.status ||
               prev.progress != next.progress ||
               prev.bytesDone != next.bytesDone ||
               prev.bytesTotal != next.bytesTotal ||
               prev.currentSpeedKBps != next.currentSpeedKBps ||
               prev.etaSeconds != next.etaSeconds ||
               prev.attempts != next.attempts ||
               prev.maxAttempts != next.maxAttempts ||
               prev.error != next.error || prev.phase != next.phase ||
               prev.skippedByFailedDependency != next.skippedByFailedDependency;
    }

    void countTask(const TransferTask &task, int delta) {
        counts_.total += delta;
        if (canRetryTask(task))
            counts_.retryable += delta;
        switch (task.status) {
        case TransferTask::Status::Queued:
            counts_.queued += delta;
            break;
        case TransferTask::Status::Running:
            counts_.running += delta;
            break;
        case TransferTask::Status::Paused:
            counts_.paused += delta;
            break;
        case TransferTask::Status::WaitingForConnection:
            counts_.waiting += delta;
            break;
        case TransferTask::Status::RetryWaiting:
            counts_.retrying += delta;
            break;
        case TransferTask::Status::Done:
            counts_.done += delta;
            break;
        case TransferTask::Status::Skipped:
            if (skippedAfterFailure(task))
                counts_.failedSkips += delta;
            else
                counts_.skipped += delta;
            break;
        case TransferTask::Status::Error:
            counts_.error += delta;
            break;
        case TransferTask::Status::Warning:
            counts_.warning += delta;
            break;
        case TransferTask::Status::Canceled:
            counts_.canceled += delta;
            break;
        }
    }

    // Returns whether what the row shows changed.
    bool updateRow(int row, const TransferTask &next) {
        const bool changed = differs(tasks_[row], next);
        countTask(tasks_[row], -1);
        countTask(next, 1);
        tasks_[row] = next;
        return changed;
    }

    void notifyRowsChanged(int first, int last) {
        emit dataChanged(index(first, 0), index(last, ColCount - 1),
                         {Qt::DisplayRole, Qt::DecorationRole,
                          Qt::TextAlignmentRole, Qt::ToolTipRole,
                          Qt::AccessibleDescriptionRole, StatusRole, TaskIdRole,
                          ProgressRole, TypeRole, SourceRole, DestinationRole,
                          SkippedAfterFailureRole});
    }

    void rebuildIndex() {
        rowById_.clear();
        rowById_.reserve(tasks_.size());
        counts_ = {};
        for (int row = 0; row < tasks_.size(); ++row) {
            rowById_.insert(tasks_[row].taskId, row);
            countTask(tasks_[row], 1);
        }
    }

    QVector<TransferTask> tasks_;
    QHash<quint64, int> rowById_;
    Counts counts_;
    mutable QHash<QString, QIcon> icons_;
};

class TransferTaskFilterProxyModel final : public QSortFilterProxyModel {
    public:
    explicit TransferTaskFilterProxyModel(QObject *parent = nullptr)
        : QSortFilterProxyModel(parent) {
        setDynamicSortFilter(true);
    }

    void setFilterMode(int mode) {
        if (mode_ == mode)
            return;
        mode_ = mode;
        invalidate();
    }

    protected:
    bool filterAcceptsRow(int sourceRow,
                          const QModelIndex &sourceParent) const override {
        if (mode_ == 0)
            return true; // All

        const QModelIndex statusIdx = sourceModel()->index(
            sourceRow, TransferTaskTableModel::ColStatus, sourceParent);
        const QVariant raw =
            sourceModel()->data(statusIdx, TransferTaskTableModel::StatusRole);
        if (!raw.isValid())
            return true;
        const auto status = static_cast<TransferTask::Status>(raw.toInt());
        // A task skipped after a failed prerequisite is a failure.
        const bool failedSkip =
            sourceModel()
                ->data(statusIdx,
                       TransferTaskTableModel::SkippedAfterFailureRole)
                .toBool();

        switch (mode_) {
        case 1: // Active
            return status == TransferTask::Status::Queued ||
                   status == TransferTask::Status::Running ||
                   status == TransferTask::Status::Paused ||
                   status == TransferTask::Status::WaitingForConnection ||
                   status == TransferTask::Status::RetryWaiting;
        case 2: // Errors
            return status == TransferTask::Status::Error ||
                   status == TransferTask::Status::Warning || failedSkip;
        case 3: // Completed
            return status == TransferTask::Status::Done ||
                   (status == TransferTask::Status::Skipped && !failedSkip);
        case 4: // Canceled
            return status == TransferTask::Status::Canceled;
        default:
            return true;
        }
    }

    private:
    int mode_ = 0;
};

namespace {

// The progress as the system draws its bars, with the percentage beside it:
// macOS draws no text in a bar. Screen readers still read the cell's text.
class TransferProgressDelegate final : public QStyledItemDelegate {
    public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override {
        QStyleOptionViewItem item = option;
        initStyleOption(&item, index);
        const QString percent = item.text;
        // The style draws the background and selection; the bar and the
        // percentage are drawn here.
        item.text.clear();
        const QWidget *widget = item.widget;
        QStyle *style = widget ? widget->style() : QApplication::style();
        style->drawControl(QStyle::CE_ItemViewItem, &item, painter, widget);

        const QRect area = item.rect.adjusted(6, 0, -6, 0);
        const int percentWidth =
            item.fontMetrics.horizontalAdvance(QStringLiteral("100%"));
        const int barHeight = qMin(area.height(), item.fontMetrics.height());
        QStyleOptionProgressBar bar;
        bar.state =
            (item.state & (QStyle::State_Enabled | QStyle::State_Active)) |
            QStyle::State_Horizontal;
        bar.direction = item.direction;
        bar.palette = item.palette;
        bar.fontMetrics = item.fontMetrics;
        bar.rect = QRect(0, 0, area.width() - percentWidth - 6, barHeight);
        bar.minimum = 0;
        bar.maximum = 100;
        bar.progress = qBound(
            0, index.data(TransferTaskTableModel::ProgressRole).toInt(), 100);
        bar.textVisible = false;
        painter->save();
        // macOS places a native bar right only when its rectangle starts at
        // the painter's origin.
        painter->translate(
            QPoint(area.left(), area.center().y() - barHeight / 2));
        style->drawControl(QStyle::CE_ProgressBar, &bar, painter, widget);
        painter->restore();

        const QPalette::ColorGroup group =
            !(item.state & QStyle::State_Enabled) ? QPalette::Disabled
            : (item.state & QStyle::State_Active) ? QPalette::Active
                                                  : QPalette::Inactive;
        const bool selected = item.state & QStyle::State_Selected;
        painter->save();
        painter->setFont(item.font);
        painter->setPen(item.palette.color(
            group, selected ? QPalette::HighlightedText : QPalette::Text));
        painter->drawText(QRect(area.right() - percentWidth + 1, area.top(),
                                percentWidth, area.height()),
                          Qt::AlignRight | Qt::AlignVCenter, percent);
        painter->restore();
    }
};

} // namespace

TransferQueueDialog::TransferQueueDialog(TransferManager *mgr, QWidget *parent)
    : QDialog(parent), mgr_(mgr) {
    setWindowTitle(tr("Transfer queue"));
    resize(1020, 560);
    setMinimumSize(820, 420);
    setSizeGripEnabled(true);

    auto *lay = new QVBoxLayout(this);

    // Row 1: filters, each with its count, which updateSummary() writes.
    auto *filters = new QWidget(this);
    auto *filterLayout = new QHBoxLayout(filters);
    filterLayout->setContentsMargins(0, 0, 0, 0);
    filterLayout->setSpacing(6);
    filterLayout->addWidget(new QLabel(tr("Show:"), filters));
    // Screen readers take a filter's name from its text, count included.
    auto makeChip = [filters](const QString &objectName,
                              const QString &accessibleDescription) {
        auto *chipButton = new QToolButton(filters);
        chipButton->setObjectName(objectName);
        chipButton->setCheckable(true);
        chipButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
        chipButton->setAccessibleDescription(accessibleDescription);
        return chipButton;
    };
    filterAllBtn_ =
        makeChip(QStringLiteral("transferFilterAll"), tr("Show all transfers"));
    filterActiveBtn_ = makeChip(QStringLiteral("transferFilterActive"),
                                tr("Show active transfers"));
    filterErrorsBtn_ = makeChip(QStringLiteral("transferFilterErrors"),
                                tr("Show transfers with errors or warnings"));
    filterCompletedBtn_ = makeChip(QStringLiteral("transferFilterCompleted"),
                                   tr("Show completed transfers"));
    filterCanceledBtn_ = makeChip(QStringLiteral("transferFilterCanceled"),
                                  tr("Show canceled transfers"));
    filterGroup_ = new QButtonGroup(this);
    filterGroup_->setExclusive(true);
    filterGroup_->addButton(filterAllBtn_, FilterAll);
    filterGroup_->addButton(filterActiveBtn_, FilterActive);
    filterGroup_->addButton(filterErrorsBtn_, FilterErrors);
    filterGroup_->addButton(filterCompletedBtn_, FilterCompleted);
    filterGroup_->addButton(filterCanceledBtn_, FilterCanceled);
    filterAllBtn_->setChecked(true);
    filterLayout->addWidget(filterAllBtn_);
    filterLayout->addWidget(filterActiveBtn_);
    filterLayout->addWidget(filterErrorsBtn_);
    filterLayout->addWidget(filterCompletedBtn_);
    filterLayout->addWidget(filterCanceledBtn_);
    filterLayout->addStretch();
    lay->addWidget(filters);

    // Row 2: table
    model_ = new TransferTaskTableModel(this);
    proxy_ = new TransferTaskFilterProxyModel(this);
    proxy_->setSourceModel(model_);

    table_ = new TransferTaskTableView(this);
    table_->setObjectName(QStringLiteral("transferQueueTable"));
    table_->setAccessibleName(tr("Transfers"));
    table_->setAccessibleDescription(
        tr("Transfer queue. Select one or more rows to manage them."));
    table_->setModel(proxy_);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setAlternatingRowColors(true);
    table_->setShowGrid(false);
    table_->setContextMenuPolicy(Qt::CustomContextMenu);
    table_->setWordWrap(false);
    table_->setTextElideMode(Qt::ElideMiddle);
    table_->verticalHeader()->setVisible(false);
    table_->horizontalHeader()->setSectionsMovable(true);
    // Each row names the transfer and, in gray under it, where it goes.
    table_->setItemDelegateForColumn(
        TransferTaskTableModel::ColName,
        new openscpui::TwoLineItemDelegate(table_));
    table_->setItemDelegateForColumn(TransferTaskTableModel::ColProgress,
                                     new TransferProgressDelegate(table_));
    table_->verticalHeader()->setDefaultSectionSize(
        2 * table_->fontMetrics().height() + 8);
    table_->horizontalHeader()->setSectionResizeMode(
        TransferTaskTableModel::ColName, QHeaderView::Stretch);
    table_->horizontalHeader()->setSectionResizeMode(
        TransferTaskTableModel::ColStatus, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(
        TransferTaskTableModel::ColProgress, QHeaderView::Fixed);
    table_->horizontalHeader()->setSectionResizeMode(
        TransferTaskTableModel::ColTransferred, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(
        TransferTaskTableModel::ColSpeed, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(
        TransferTaskTableModel::ColEta, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(
        TransferTaskTableModel::ColType, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(
        TransferTaskTableModel::ColSource, QHeaderView::Stretch);
    table_->horizontalHeader()->setSectionResizeMode(
        TransferTaskTableModel::ColDestination, QHeaderView::Stretch);
    table_->horizontalHeader()->setSectionResizeMode(
        TransferTaskTableModel::ColAttempts, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(
        TransferTaskTableModel::ColError, QHeaderView::Stretch);
    table_->setColumnWidth(TransferTaskTableModel::ColName, 190);
    table_->setColumnWidth(TransferTaskTableModel::ColProgress,
                           kProgressColumnWidthPx);

    // Default visual order (without changing logical column ids).
    auto *header = table_->horizontalHeader();
    const QList<int> desiredOrder = {TransferTaskTableModel::ColName,
                                     TransferTaskTableModel::ColProgress,
                                     TransferTaskTableModel::ColSpeed,
                                     TransferTaskTableModel::ColEta,
                                     TransferTaskTableModel::ColStatus,
                                     TransferTaskTableModel::ColTransferred,
                                     TransferTaskTableModel::ColType,
                                     TransferTaskTableModel::ColSource,
                                     TransferTaskTableModel::ColDestination,
                                     TransferTaskTableModel::ColAttempts,
                                     TransferTaskTableModel::ColError};
    for (int visual = 0; visual < desiredOrder.size(); ++visual) {
        const int logical = desiredOrder[visual];
        const int currentVisual = header->visualIndex(logical);
        if (currentVisual >= 0 && currentVisual != visual)
            header->moveSection(currentVisual, visual);
    }
    // The rest wait in the header's menu; the name and the source and
    // destination under it say most of it.
    for (const int hidden :
         {TransferTaskTableModel::ColTransferred,
          TransferTaskTableModel::ColType, TransferTaskTableModel::ColSource,
          TransferTaskTableModel::ColDestination,
          TransferTaskTableModel::ColAttempts,
          TransferTaskTableModel::ColError})
        header->setSectionHidden(hidden, true);
    openscpui::enableHeaderColumnMenu(header, TransferTaskTableModel::ColName);
    lay->addWidget(table_, 1);

    emptyStateLabel_ = new QLabel(table_->viewport());
    emptyStateLabel_->setObjectName(QStringLiteral("transferQueueEmptyState"));
    emptyStateLabel_->setAlignment(Qt::AlignCenter);
    emptyStateLabel_->setWordWrap(true);
    emptyStateLabel_->setForegroundRole(QPalette::PlaceholderText);
    emptyStateLabel_->setAttribute(Qt::WA_TransparentForMouseEvents);
    auto *emptyStateLayout = new QVBoxLayout(table_->viewport());
    emptyStateLayout->setContentsMargins(24, 24, 24, 24);
    emptyStateLayout->addWidget(emptyStateLabel_, 0, Qt::AlignCenter);

    // Row 3: what runs now and the queue's settings; the filters count the
    // rest.
    auto *badges = new QWidget(this);
    badges->setObjectName(QStringLiteral("transferQueueSummary"));
    badges->setAccessibleName(tr("Transfer summary"));
    auto *hbBadges = new QHBoxLayout(badges);
    hbBadges->setContentsMargins(0, 0, 0, 0);
    hbBadges->setSpacing(6);
    auto makeBadge = [badges](const QString &text, const QString &objectName) {
        auto *badgeLabel = new QLabel(text, badges);
        badgeLabel->setObjectName(objectName);
        badgeLabel->setMargin(4);
        return badgeLabel;
    };
    badgeRunning_ =
        makeBadge(tr("Running: 0"), QStringLiteral("transferBadgeRunning"));
    badgePaused_ =
        makeBadge(tr("Paused: 0"), QStringLiteral("transferBadgePaused"));
    badgeParallel_ = makeBadge(tr("Parallel: %1").arg(mgr_->maxConcurrent()),
                               QStringLiteral("transferBadgeParallel"));
    badgeLimit_ = makeBadge(tr("Global limit: off"),
                            QStringLiteral("transferBadgeLimit"));
    hbBadges->addWidget(badgeRunning_);
    hbBadges->addWidget(badgePaused_);
    hbBadges->addStretch();
    hbBadges->addWidget(badgeParallel_);
    hbBadges->addWidget(badgeLimit_);
    lay->addWidget(badges);

    // Row 4: the selection's actions, and the whole queue's in one menu
    auto *actionsRow = new QHBoxLayout;
    actionsRow->setSpacing(6);
    auto *selectionActions = new QWidget(this);
    selectionActions->setObjectName(
        QStringLiteral("transferQueueSelectionActions"));
    selectionActions->setAccessibleName(tr("Selected transfers"));
    auto *selectionActionsLayout = new QHBoxLayout(selectionActions);
    selectionActionsLayout->setContentsMargins(0, 0, 0, 0);
    selectionActionsLayout->setSpacing(6);

    auto *selectionLabel = new QLabel(tr("Selected:"), selectionActions);
    pauseSelBtn_ = new QPushButton(tr("Pause"), selectionActions);
    resumeSelBtn_ = new QPushButton(tr("Resume"), selectionActions);
    stopSelBtn_ = new QPushButton(tr("Cancel"), selectionActions);
    limitSelBtn_ = new QPushButton(tr("Limit…"), selectionActions);
    selectionLabel->setBuddy(pauseSelBtn_);

    pauseSelBtn_->setToolTip(tr("Pause the selected transfers"));
    resumeSelBtn_->setToolTip(tr("Resume the selected transfers"));
    stopSelBtn_->setToolTip(tr("Cancel the selected transfers"));
    limitSelBtn_->setToolTip(
        tr("Set a speed limit for the selected transfers"));
    for (QPushButton *button :
         {pauseSelBtn_, resumeSelBtn_, stopSelBtn_, limitSelBtn_}) {
        button->setAccessibleDescription(button->toolTip());
    }

    selectionActionsLayout->addWidget(selectionLabel);
    selectionActionsLayout->addWidget(pauseSelBtn_);
    selectionActionsLayout->addWidget(resumeSelBtn_);
    selectionActionsLayout->addWidget(stopSelBtn_);
    selectionActionsLayout->addWidget(limitSelBtn_);
    actionsRow->addWidget(selectionActions);
    actionsRow->addStretch();

    auto *queueActions = new QWidget(this);
    queueActions->setObjectName(QStringLiteral("transferQueueGlobalActions"));
    queueActions->setAccessibleName(tr("Transfer queue actions"));
    auto *queueActionsLayout = new QHBoxLayout(queueActions);
    queueActionsLayout->setContentsMargins(0, 0, 0, 0);
    queueActionsLayout->setSpacing(6);

    auto *queueMenuButton = new QPushButton(tr("Queue"), queueActions);
    queueMenuButton->setObjectName(QStringLiteral("transferQueueMenuButton"));
    queueMenuButton->setToolTip(tr("Transfer queue actions"));
    queueMenuButton->setAccessibleDescription(queueMenuButton->toolTip());
    auto *queueMenu = new QMenu(queueMenuButton);
    queueMenu->setToolTipsVisible(true);
    pauseAllAction_ = queueMenu->addAction(tr("Pause"));
    resumeAllAction_ = queueMenu->addAction(tr("Resume"));
    retryAction_ = queueMenu->addAction(tr("Retry"));
    cancelAllAction_ = queueMenu->addAction(tr("Cancel all"));
    queueMenu->addSeparator();
    clearCompletedAction_ = queueMenu->addAction(tr("Clear completed"));
    clearFailedAction_ = queueMenu->addAction(tr("Clear failed/canceled"));
    queueMenu->addSeparator();
    QAction *queueOptionsAction = queueMenu->addAction(tr("Options…"));
    queueOptionsAction->setObjectName(
        QStringLiteral("transferQueueOptionsAction"));
    queueMenuButton->setMenu(queueMenu);

    pauseAllAction_->setToolTip(tr("Pause all queued and running transfers"));
    resumeAllAction_->setToolTip(
        tr("Resume the paused queue and paused tasks"));
    retryAction_->setToolTip(
        tr("Retry transfers with Error or Canceled status"));
    cancelAllAction_->setToolTip(
        tr("Cancel all queued, running, and paused transfers"));
    queueOptionsAction->setToolTip(
        tr("Configure speed limits and automatic cleanup"));

    closeBtn_ = new QPushButton(tr("Close"), queueActions);
    closeBtn_->setObjectName(QStringLiteral("transferQueueCloseButton"));
    closeBtn_->setToolTip(tr("Close the transfer queue"));
    closeBtn_->setAccessibleDescription(closeBtn_->toolTip());

    queueActionsLayout->addWidget(queueMenuButton);
    queueActionsLayout->addWidget(closeBtn_);
    actionsRow->addWidget(queueActions);
    lay->addLayout(actionsRow);

    buildQueueOptionsDialog();

    // Connections
    connect(pauseAllAction_, &QAction::triggered, this,
            &TransferQueueDialog::onPause);
    connect(resumeAllAction_, &QAction::triggered, this,
            &TransferQueueDialog::onResume);
    connect(pauseSelBtn_, &QPushButton::clicked, this,
            &TransferQueueDialog::onPauseSelected);
    connect(resumeSelBtn_, &QPushButton::clicked, this,
            &TransferQueueDialog::onResumeSelected);
    connect(limitSelBtn_, &QPushButton::clicked, this,
            &TransferQueueDialog::onLimitSelected);
    connect(stopSelBtn_, &QPushButton::clicked, this,
            &TransferQueueDialog::onStopSelected);
    connect(cancelAllAction_, &QAction::triggered, this,
            &TransferQueueDialog::onStopAll);
    connect(retryAction_, &QAction::triggered, this,
            &TransferQueueDialog::onRetry);
    connect(clearCompletedAction_, &QAction::triggered, this,
            &TransferQueueDialog::onClearDone);
    connect(clearFailedAction_, &QAction::triggered, this,
            &TransferQueueDialog::onClearFailedCanceled);
    connect(queueOptionsAction, &QAction::triggered, this,
            &TransferQueueDialog::onOpenQueueOptions);
    connect(closeBtn_, &QPushButton::clicked, this,
            &TransferQueueDialog::reject);
    connect(filterGroup_, &QButtonGroup::idClicked, this,
            &TransferQueueDialog::onFilterChanged);
    summaryTimer_ = new QTimer(this);
    summaryTimer_->setSingleShot(true);
    summaryTimer_->setInterval(100);
    connect(summaryTimer_, &QTimer::timeout, this,
            &TransferQueueDialog::updateSummary);
    connect(mgr_, &TransferManager::tasksAdded, this,
            &TransferQueueDialog::onTasksAdded);
    connect(mgr_, &TransferManager::tasksUpdated, this,
            &TransferQueueDialog::onTasksUpdated);
    connect(mgr_, &TransferManager::tasksRemoved, this,
            &TransferQueueDialog::onTasksRemoved);
    connect(mgr_, &TransferManager::queueSettingsChanged, this,
            &TransferQueueDialog::onQueueSettingsChanged);
    connect(table_->selectionModel(), &QItemSelectionModel::selectionChanged,
            this, [this] {
                summarySelectionStale_ = true;
                updateSummary();
            });
    // Rows that leave the table may leave the selection without a signal.
    connect(proxy_, &QAbstractItemModel::rowsAboutToBeRemoved, this,
            [this] { summarySelectionStale_ = true; });
    connect(table_, &QTableView::customContextMenuRequested, this,
            &TransferQueueDialog::showContextMenu);
    connect(this, &QDialog::finished, this, [this] { saveUiState(); });

    loadUiState();
    refresh();
}

void TransferQueueDialog::buildQueueOptionsDialog() {
    queueOptionsDialog_ = new QDialog(this);
    queueOptionsDialog_->setObjectName(
        QStringLiteral("transferQueueOptionsDialog"));
    queueOptionsDialog_->setWindowTitle(tr("Queue options"));
    queueOptionsDialog_->setModal(true);
    queueOptionsDialog_->setSizeGripEnabled(false);

    auto *optionsLayout = new QVBoxLayout(queueOptionsDialog_);
    optionsLayout->setSizeConstraint(QLayout::SetFixedSize);
    auto *optionsForm = new QFormLayout;
    optionsForm->setFieldGrowthPolicy(QFormLayout::FieldsStayAtSizeHint);
    optionsForm->setVerticalSpacing(10);

    auto *speedField = new QWidget(queueOptionsDialog_);
    auto *speedFieldLayout = new QHBoxLayout(speedField);
    speedFieldLayout->setContentsMargins(0, 0, 0, 0);
    speedFieldLayout->setSpacing(6);
    speedSpin_ = new QSpinBox(speedField);
    speedSpin_->setObjectName(QStringLiteral("transferQueueSpeedLimit"));
    speedSpin_->setRange(0, 1'000'000);
    speedSpin_->setValue(mgr_->globalSpeedLimitKBps());
    speedSpin_->setSuffix(QStringLiteral(" KB/s"));
    speedSpin_->setAccessibleName(tr("Global speed limit"));
    auto *applySpeedButton = new QPushButton(tr("Apply limit"), speedField);
    applySpeedButton->setObjectName(QStringLiteral("transferQueueApplyLimit"));
    applySpeedButton->setAccessibleDescription(
        tr("Apply the global speed limit to the transfer queue"));
    speedFieldLayout->addWidget(speedSpin_);
    speedFieldLayout->addWidget(applySpeedButton);
    optionsForm->addRow(tr("Global speed limit:"), speedField);

    autoClearModeCombo_ = new QComboBox(queueOptionsDialog_);
    autoClearModeCombo_->setObjectName(
        QStringLiteral("transferQueueAutoClearMode"));
    autoClearModeCombo_->addItem(tr("Off"),
                                 static_cast<int>(TransferAutoClearMode::Off));
    autoClearModeCombo_->addItem(
        tr("Completed"), static_cast<int>(TransferAutoClearMode::Completed));
    autoClearModeCombo_->addItem(
        tr("Failed/Canceled"),
        static_cast<int>(TransferAutoClearMode::FailedCanceled));
    autoClearModeCombo_->addItem(
        tr("All finished"), static_cast<int>(TransferAutoClearMode::Finished));
    autoClearModeCombo_->setAccessibleName(tr("Automatic queue cleanup"));
    optionsForm->addRow(tr("Automatic cleanup:"), autoClearModeCombo_);

    autoClearMinutesSpin_ = new QSpinBox(queueOptionsDialog_);
    autoClearMinutesSpin_->setObjectName(
        QStringLiteral("transferQueueAutoClearDelay"));
    autoClearMinutesSpin_->setRange(1, 1440);
    autoClearMinutesSpin_->setSuffix(tr(" min"));
    autoClearMinutesSpin_->setAccessibleName(tr("Automatic cleanup delay"));
    optionsForm->addRow(tr("Cleanup delay:"), autoClearMinutesSpin_);
    optionsLayout->addLayout(optionsForm);

    auto *buttons =
        new QDialogButtonBox(QDialogButtonBox::Close, queueOptionsDialog_);
    connect(buttons, &QDialogButtonBox::rejected, queueOptionsDialog_,
            &QDialog::reject);
    optionsLayout->addWidget(buttons);

    connect(applySpeedButton, &QPushButton::clicked, this,
            &TransferQueueDialog::onApplyGlobalSpeed);
    connect(autoClearModeCombo_, &QComboBox::currentIndexChanged, this,
            &TransferQueueDialog::onAutoClearChanged);
    connect(autoClearMinutesSpin_, &QSpinBox::valueChanged, this,
            &TransferQueueDialog::onAutoClearChanged);
}

void TransferQueueDialog::presentAnimated() {
    if (!supportsTopLevelWindowTransitions()) {
        stopWindowTransition();
        show();
        return;
    }

    if (isVisible() && windowTransition_ != WindowTransition::Hiding) {
        raise();
        activateWindow();
        return;
    }
    startWindowTransition(WindowTransition::Showing);
}

void TransferQueueDialog::reject() {
    if (!supportsTopLevelWindowTransitions()) {
        stopWindowTransition();
        QDialog::reject();
        return;
    }

    if (!isVisible()) {
        stopWindowTransition();
        QDialog::reject();
        return;
    }
    startWindowTransition(WindowTransition::Hiding);
}

void TransferQueueDialog::closeEvent(QCloseEvent *event) {
    // Quitting, or logging out, closes every window and stops at one that
    // stays visible. Only a click on the close button waits for the animation.
    if (!event->spontaneous() && isVisible()) {
        if (windowTransition_ != WindowTransition::None) {
            stopWindowTransition();
            setGeometry(restingGeometry_);
            hide();
            setWindowOpacity(1.0);
        }
        QDialog::reject();
    }
    QDialog::closeEvent(event);
}

void TransferQueueDialog::startWindowTransition(WindowTransition transition) {
    const bool showing = transition == WindowTransition::Showing;
    if (!showing && windowTransition_ == WindowTransition::Hiding)
        return;

    const bool wasVisible = isVisible();
    if ((showing && !wasVisible) ||
        (!showing && windowTransition_ == WindowTransition::None) ||
        !restingGeometry_.isValid()) {
        restingGeometry_ = geometry();
    }

    if (showing && !wasVisible) {
        setGeometry(compactWindowRect(restingGeometry_));
        setWindowOpacity(0.0);
        show();
    }
    if (showing) {
        raise();
        activateWindow();
    }

    const QRect startGeometry = geometry();
    const qreal startOpacity = windowOpacity();
    const QRect endGeometry =
        showing ? restingGeometry_ : compactWindowRect(restingGeometry_);
    const qreal endOpacity = showing ? 1.0 : 0.0;

    stopWindowTransition();
    windowTransition_ = transition;

    auto *group = new QParallelAnimationGroup(this);
    auto *fade = new QPropertyAnimation(this, "windowOpacity", group);
    fade->setDuration(kWindowTransitionDurationMs);
    fade->setStartValue(startOpacity);
    fade->setEndValue(endOpacity);
    fade->setEasingCurve(QEasingCurve::OutCubic);

    auto *geometryAnimation = new QPropertyAnimation(this, "geometry", group);
    geometryAnimation->setDuration(kWindowTransitionDurationMs);
    geometryAnimation->setStartValue(startGeometry);
    geometryAnimation->setEndValue(endGeometry);
    geometryAnimation->setEasingCurve(QEasingCurve::OutCubic);

    windowTransitionAnimation_ = group;
    connect(group, &QParallelAnimationGroup::finished, this,
            [this, group, transition] {
                if (windowTransitionAnimation_ != group) {
                    group->deleteLater();
                    return;
                }
                windowTransitionAnimation_.clear();
                windowTransition_ = WindowTransition::None;
                setGeometry(restingGeometry_);
                // Opaque again while still on screen, it would flash.
                if (transition == WindowTransition::Hiding)
                    hide();
                setWindowOpacity(1.0);
                group->deleteLater();
                if (transition == WindowTransition::Hiding)
                    QDialog::reject();
            });
    group->start();
}

void TransferQueueDialog::stopWindowTransition() {
    QParallelAnimationGroup *animation = windowTransitionAnimation_.data();
    windowTransitionAnimation_.clear();
    windowTransition_ = WindowTransition::None;
    if (!animation)
        return;
    animation->stop();
    animation->deleteLater();
}

void TransferQueueDialog::refresh() {
    if (!model_)
        return;
    // Refresh always works from manager snapshot to avoid stale view state.
    const auto snapshot = mgr_->tasksSnapshot();
    model_->sync(snapshot);
    summarySelectionStale_ = true;
    updateSummary();
}

void TransferQueueDialog::onTasksAdded(const QVector<quint64> &taskIds) {
    if (!model_)
        return;
    model_->upsert(mgr_->tasksSnapshot(taskIds));
    scheduleSummaryUpdate();
}

void TransferQueueDialog::onTasksUpdated(const QVector<quint64> &taskIds) {
    if (!model_)
        return;
    model_->upsert(mgr_->tasksSnapshot(taskIds));
    scheduleSummaryUpdate();
}

void TransferQueueDialog::onTasksRemoved(const QVector<quint64> &taskIds) {
    if (!model_)
        return;
    model_->removeTaskIds(taskIds);
    summarySelectionStale_ = true;
    scheduleSummaryUpdate();
}

void TransferQueueDialog::onQueueSettingsChanged() {
    if (speedSpin_ && queueOptionsDialog_ &&
        !queueOptionsDialog_->isVisible()) {
        speedSpin_->setValue(mgr_->globalSpeedLimitKBps());
    }
    updateSummary();
}

void TransferQueueDialog::onPause() {
    mgr_->pauseAll();
}
void TransferQueueDialog::onResume() {
    mgr_->resumeAll();
}
void TransferQueueDialog::onRetry() {
    mgr_->retryFailed();
}
void TransferQueueDialog::onClearDone() {
    mgr_->clearCompleted();
}

void TransferQueueDialog::onPauseSelected() {
    const auto ids = selectedTaskIds();
    withSelectedTasks(mgr_, ids,
                      [this](quint64 taskId, const TransferTask &task) {
                          if (canPauseStatus(task.status))
                              mgr_->pauseTask(taskId);
                      });
}

void TransferQueueDialog::onResumeSelected() {
    const auto ids = selectedTaskIds();
    withSelectedTasks(mgr_, ids,
                      [this](quint64 taskId, const TransferTask &task) {
                          if (canResumeStatus(task.status))
                              mgr_->resumeTask(taskId);
                      });
}

void TransferQueueDialog::onApplyGlobalSpeed() {
    mgr_->setGlobalSpeedLimitKBps(speedSpin_->value());
    updateSummary();
}

void TransferQueueDialog::onLimitSelected() {
    const auto ids = selectedTaskIds();
    if (ids.isEmpty())
        return;
    QVector<quint64> eligible;
    eligible.reserve(ids.size());
    withSelectedTasks(mgr_, ids, [&](quint64 taskId, const TransferTask &task) {
        if (canActOnStatus(task.status))
            eligible.push_back(taskId);
    });
    if (eligible.isEmpty())
        return;

    bool inputAccepted = false;
    const int speedLimitKbps = QInputDialog::getInt(
        this, tr("Limit for %n tasks", nullptr, pluralCount(eligible.size())),
        tr("KB/s (0 = no limit)"), 0, 0, 1'000'000, 1, &inputAccepted);
    if (!inputAccepted)
        return;
    for (quint64 taskId : eligible)
        mgr_->setTaskSpeedLimit(taskId, speedLimitKbps);
}

void TransferQueueDialog::onStopSelected() {
    const auto ids = selectedTaskIds();
    withSelectedTasks(mgr_, ids,
                      [this](quint64 taskId, const TransferTask &task) {
                          if (canActOnStatus(task.status))
                              mgr_->cancelTask(taskId);
                      });
}

void TransferQueueDialog::onStopAll() {
    mgr_->cancelAll();
}

void TransferQueueDialog::onFilterChanged(int filterId) {
    if (!proxy_)
        return;
    proxy_->setFilterMode(filterId);
    if (table_)
        table_->clearSelection();
    // Hiding every selected row empties the selection without a signal.
    summarySelectionStale_ = true;
    updateSummary();
    saveUiState();
}

void TransferQueueDialog::onRetrySelected() {
    const auto ids = selectedTaskIds();
    withSelectedTasks(mgr_, ids,
                      [this](quint64 taskId, const TransferTask &task) {
                          if (canRetryTask(task))
                              mgr_->retryTask(taskId);
                      });
}

void TransferQueueDialog::onShowDestinationFolder() {
    const auto ids = selectedTaskIds();
    if (ids.isEmpty())
        return;

    QStringList destinations;
    withSelectedTasks(mgr_, ids, [&](quint64, const TransferTask &task) {
        if (task.type != TransferTask::Type::Download &&
            task.type != TransferTask::Type::CreateLocalDirectory)
            return;
        if (!task.dst.isEmpty())
            destinations.push_back(task.dst);
    });
    if (destinations.isEmpty())
        return;

    const openscpui::PathActionResult result =
        openscpui::PlatformPathActions::revealPaths(destinations);
    if (result.failed())
        UiAlerts::warning(this, tr("Show folder"), result.error);
}

void TransferQueueDialog::onCopySourcePath() {
    const auto ids = selectedTaskIds();
    if (ids.isEmpty())
        return;
    QStringList lines;
    withSelectedTasks(mgr_, ids, [&](quint64, const TransferTask &task) {
        lines << task.src;
    });
    if (!lines.isEmpty())
        QGuiApplication::clipboard()->setText(lines.join("\n"));
}

void TransferQueueDialog::onCopyDestinationPath() {
    const auto ids = selectedTaskIds();
    if (ids.isEmpty())
        return;
    QStringList lines;
    withSelectedTasks(mgr_, ids, [&](quint64, const TransferTask &task) {
        lines << task.dst;
    });
    if (!lines.isEmpty())
        QGuiApplication::clipboard()->setText(lines.join("\n"));
}

void TransferQueueDialog::onClearFinished() {
    mgr_->clearCompleted();
    mgr_->clearFailedCanceled();
}

void TransferQueueDialog::onClearFailedCanceled() {
    mgr_->clearFailedCanceled();
}

void TransferQueueDialog::onAutoClearChanged() {
    if (suppressAutoClearSignal_ || !autoClearModeCombo_ ||
        !autoClearMinutesSpin_)
        return;
    // Saved only here: until it is changed in this window, the queue follows
    // the default in Settings.
    openscpui::AppSettings settings;
    settings.setValue(openscpui::settingskeys::kTransferQueueAutoClearMode,
                      autoClearModeCombo_->currentData().toInt());
    settings.setValue(openscpui::settingskeys::kTransferQueueAutoClearMinutes,
                      autoClearMinutesSpin_->value());
    mgr_->setAutoClear(storedTransferAutoClearRule(settings));
    updateSummary();
}

void TransferQueueDialog::onOpenQueueOptions() {
    if (!queueOptionsDialog_ || !speedSpin_)
        return;
    speedSpin_->setValue(mgr_->globalSpeedLimitKBps());
    showAutoClearRule();
    queueOptionsDialog_->open();
}

void TransferQueueDialog::showAutoClearRule() {
    openscpui::AppSettings settings;
    const TransferAutoClearRule autoClear =
        storedTransferAutoClearRule(settings);
    suppressAutoClearSignal_ = true;
    if (autoClearModeCombo_) {
        autoClearModeCombo_->setCurrentIndex(
            autoClearModeCombo_->findData(static_cast<int>(autoClear.mode)));
    }
    if (autoClearMinutesSpin_)
        autoClearMinutesSpin_->setValue(autoClear.minutes);
    suppressAutoClearSignal_ = false;
}

void TransferQueueDialog::updateEmptyState() {
    if (!emptyStateLabel_ || !model_)
        return;
    const bool hasVisibleTasks = proxy_ && proxy_->rowCount() > 0;
    const QString emptyText = model_->counts().total == 0
                                  ? tr("No transfers in the queue\nTransfers "
                                       "will appear here when they start.")
                                  : tr("No transfers match this filter");
    emptyStateLabel_->setText(emptyText);
    emptyStateLabel_->setAccessibleName(emptyText);
    emptyStateLabel_->setVisible(!hasVisibleTasks);
}

void TransferQueueDialog::scheduleSummaryUpdate() {
    if (!summaryTimer_)
        return;
    // The first change in a window is shown after it, and the ones that
    // follow ride along with it.
    if (!summaryTimer_->isActive())
        summaryTimer_->start();
    updateEmptyState();
}

void TransferQueueDialog::updateSummary() {
    if (!model_)
        return;

    // The model counts rows as they change, so the badges and the action
    // enablement never walk the queue.
    const auto &counts = model_->counts();
    const int queued = counts.queued;
    const int running = counts.running;
    const int paused = counts.paused;
    const int waiting = counts.waiting;
    const int retrying = counts.retrying;
    const int done = counts.done;
    const int skipped = counts.skipped;
    const int failedSkips = counts.failedSkips;
    const int error = counts.error;
    const int warning = counts.warning;
    const int canceled = counts.canceled;
    const int retryable = counts.retryable;

    const int active = queued + running + paused + waiting + retrying;
    if (filterAllBtn_)
        filterAllBtn_->setText(tr("All (%1)").arg(counts.total));
    if (filterActiveBtn_)
        filterActiveBtn_->setText(tr("Active (%1)").arg(active));
    if (filterErrorsBtn_)
        filterErrorsBtn_->setText(
            tr("Errors (%1)").arg(error + warning + failedSkips));
    if (filterCompletedBtn_)
        filterCompletedBtn_->setText(tr("Completed (%1)").arg(done + skipped));
    if (filterCanceledBtn_)
        filterCanceledBtn_->setText(tr("Canceled (%1)").arg(canceled));
    if (badgeRunning_)
        badgeRunning_->setText(tr("Running: %1").arg(running));
    if (badgePaused_)
        badgePaused_->setText(tr("Paused: %1").arg(paused));
    if (badgeParallel_)
        badgeParallel_->setText(tr("Parallel: %1").arg(mgr_->maxConcurrent()));

    const int gkb = mgr_->globalSpeedLimitKBps();
    if (badgeLimit_) {
        badgeLimit_->setText(gkb > 0 ? tr("Global limit: %1 KB/s").arg(gkb)
                                     : tr("Global limit: off"));
    }

    updateEmptyState();
    const bool hasAny = counts.total > 0;
    const bool queuePaused = mgr_ && mgr_->isQueuePaused();
    const bool canPause =
        !queuePaused && (queued + running + retrying + waiting) > 0;
    const bool canResume = queuePaused || paused + waiting > 0;
    const bool canRetry = retryable > 0;
    const bool canClearDone = (done + skipped) > 0;
    const bool canClearFailed = (error + warning + canceled + failedSkips) > 0;
    const bool canCancelAll = active > 0;
    // This runs several times a second while transfers run: the selection is
    // read again only once it changes, and its tasks come from the table's
    // own copy, without the queue's lock.
    if (summarySelectionStale_) {
        summarySelection_ = selectedTaskIds();
        summarySelectionStale_ = false;
    }
    const auto selectedState =
        buildSelectedActionsState(summarySelection_, [this](quint64 taskId) {
            return model_->taskById(taskId);
        });

    if (pauseAllAction_)
        pauseAllAction_->setEnabled(hasAny && canPause);
    if (resumeAllAction_)
        resumeAllAction_->setEnabled(hasAny && canResume);
    if (retryAction_)
        retryAction_->setEnabled(hasAny && canRetry);
    if (clearCompletedAction_)
        clearCompletedAction_->setEnabled(hasAny && canClearDone);
    if (clearFailedAction_)
        clearFailedAction_->setEnabled(hasAny && canClearFailed);
    if (pauseSelBtn_)
        pauseSelBtn_->setEnabled(selectedState.canPause);
    if (resumeSelBtn_)
        resumeSelBtn_->setEnabled(selectedState.canResume);
    if (limitSelBtn_)
        limitSelBtn_->setEnabled(selectedState.canLimit);
    if (stopSelBtn_)
        stopSelBtn_->setEnabled(selectedState.canCancel);
    if (cancelAllAction_)
        cancelAllAction_->setEnabled(hasAny && canCancelAll);

    const int autoMode = autoClearModeCombo_
                             ? autoClearModeCombo_->currentData().toInt()
                             : static_cast<int>(TransferAutoClearMode::Off);
    if (autoClearMinutesSpin_)
        autoClearMinutesSpin_->setEnabled(
            autoMode != static_cast<int>(TransferAutoClearMode::Off));
}

QVector<quint64> TransferQueueDialog::selectedTaskIds() const {
    QVector<quint64> ids;
    if (!table_)
        return ids;

    const auto rows = openscpui::selectedRows(*table_);
    ids.reserve(rows.size());
    for (const QModelIndex &idx : rows) {
        const QVariant raw = idx.data(TransferTaskTableModel::TaskIdRole);
        bool conversionOk = false;
        const quint64 taskId = raw.toULongLong(&conversionOk);
        if (conversionOk)
            ids.push_back(taskId);
    }
    return ids;
}

void TransferQueueDialog::showContextMenu(const QPoint &pos) {
    QModelIndex clickedIndex = table_->indexAt(pos);
    QPoint menuPosition = pos;
    // Keyboard context-menu requests may not carry a viewport position. Use
    // the current row so Menu/Shift+F10 exposes the same actions as a click.
    if (!clickedIndex.isValid() && table_->currentIndex().isValid()) {
        clickedIndex = table_->currentIndex();
        menuPosition = table_->visualRect(clickedIndex).center();
    }
    if (!clickedIndex.isValid())
        return;

    if (!table_->selectionModel()->isSelected(clickedIndex)) {
        table_->clearSelection();
        table_->selectRow(clickedIndex.row());
    }

    const auto ids = selectedTaskIds();
    const auto snapshot = mgr_->tasksSnapshot(ids);
    const auto taskIndex = buildTaskIndexById(snapshot);
    const auto selectedState = buildSelectedActionsState(
        ids, [&taskIndex](quint64 taskId) { return taskIndex.value(taskId); });

    QMenu menu(this);
    QAction *actPauseSel = menu.addAction(tr("Pause selected"));
    QAction *actResumeSel = menu.addAction(tr("Resume selected"));
    QAction *actLimitSel = menu.addAction(tr("Limit selected"));
    QAction *actCancelSel = menu.addAction(tr("Cancel selected"));
    QAction *actRetrySel = menu.addAction(tr("Retry selected"));
    menu.addSeparator();
    QAction *actShowDest = menu.addAction(tr("Show folder"));
    QAction *actCopySrc = menu.addAction(tr("Copy source path"));
    QAction *actCopyDst = menu.addAction(tr("Copy destination path"));
    menu.addSeparator();
    QAction *actClearFinished = menu.addAction(tr("Clear finished"));
    QAction *actRemove = menu.addAction(tr("Remove selected tasks"));
    QAction *actRemoveWithPartial =
        menu.addAction(tr("Remove tasks and partial data"));

    actPauseSel->setEnabled(selectedState.canPause);
    actResumeSel->setEnabled(selectedState.canResume);
    actLimitSel->setEnabled(selectedState.canLimit);
    actCancelSel->setEnabled(selectedState.canCancel);
    actRetrySel->setEnabled(selectedState.canRetry);
    actShowDest->setEnabled(selectedState.canShowDestination);
    actCopySrc->setEnabled(selectedState.hasSelection);
    actCopyDst->setEnabled(selectedState.hasSelection);
    actClearFinished->setEnabled(true);
    actRemove->setEnabled(selectedState.hasSelection);
    actRemoveWithPartial->setEnabled(selectedState.canRemovePartialData);

    QAction *chosen = menu.exec(table_->viewport()->mapToGlobal(menuPosition));
    if (!chosen)
        return;
    if (chosen == actPauseSel)
        onPauseSelected();
    else if (chosen == actResumeSel)
        onResumeSelected();
    else if (chosen == actLimitSel)
        onLimitSelected();
    else if (chosen == actCancelSel)
        onStopSelected();
    else if (chosen == actRetrySel)
        onRetrySelected();
    else if (chosen == actShowDest)
        onShowDestinationFolder();
    else if (chosen == actCopySrc)
        onCopySourcePath();
    else if (chosen == actCopyDst)
        onCopyDestinationPath();
    else if (chosen == actClearFinished)
        onClearFinished();
    else if (chosen == actRemove)
        mgr_->removeTasks(ids, false);
    else if (chosen == actRemoveWithPartial)
        mgr_->removeTasks(ids, true);
}

void TransferQueueDialog::loadUiState() {
    openscpui::AppSettings settings;

    const QByteArray geom =
        settings.value(openscpui::settingskeys::kTransferQueueGeometry)
            .toByteArray();
    if (!geom.isEmpty())
        restoreGeometry(geom);

    if (table_ && table_->horizontalHeader()) {
        const QByteArray header =
            settings.value(openscpui::settingskeys::kTransferQueueHeaderState)
                .toByteArray();
        if (!header.isEmpty())
            table_->horizontalHeader()->restoreState(header);
        // Fitting only the rows on screen keeps each change of a row cheap
        // with a long history. The saved state also restores this setting,
        // which earlier versions left at Qt's 1000 rows.
        table_->horizontalHeader()->setResizeContentsPrecision(0);
        table_->horizontalHeader()->setSectionResizeMode(
            TransferTaskTableModel::ColProgress, QHeaderView::Fixed);
        table_->setColumnWidth(TransferTaskTableModel::ColProgress,
                               kProgressColumnWidthPx);
    }

    const int filter =
        settings
            .value(openscpui::settingskeys::kTransferQueueFilterMode, FilterAll)
            .toInt();
    if (filterGroup_ && filterGroup_->button(filter)) {
        filterGroup_->button(filter)->setChecked(true);
        if (proxy_)
            proxy_->setFilterMode(filter);
    }

    showAutoClearRule();
}

void TransferQueueDialog::saveUiState() const {
    openscpui::AppSettings settings;
    settings.setValue(openscpui::settingskeys::kTransferQueueGeometry,
                      saveGeometry());

    if (table_ && table_->horizontalHeader()) {
        settings.setValue(openscpui::settingskeys::kTransferQueueHeaderState,
                          table_->horizontalHeader()->saveState());
    }

    int filterMode = FilterAll;
    if (filterGroup_ && filterGroup_->checkedButton()) {
        filterMode = filterGroup_->id(filterGroup_->checkedButton());
    }
    settings.setValue(openscpui::settingskeys::kTransferQueueFilterMode,
                      filterMode);
    settings.sync();
}
