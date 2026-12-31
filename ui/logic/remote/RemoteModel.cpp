// Remote model implementation (table: Name, Size, Date, Permissions).
#include "logic/remote/RemoteModel.hpp"

#include "logic/common/MainWindowSharedUtils.hpp"
#include "logic/common/TimeUtils.hpp"
#include "logic/common/UiFormatters.hpp"

#include <QCollator>
#include <QLocale>
#include <QMimeData>
#include <QVariant>

#include <algorithm>
#include <array>
#include <numeric>

namespace {

QString permissionText(bool isDir, bool isLink, quint32 mode) {
    QString permissions(10, '-');
    permissions[0] = isLink ? 'l' : (isDir ? 'd' : '-');
    constexpr std::array<std::pair<quint32, char>, 9> bits{{
        {0400, 'r'},
        {0200, 'w'},
        {0100, 'x'},
        {0040, 'r'},
        {0020, 'w'},
        {0010, 'x'},
        {0004, 'r'},
        {0002, 'w'},
        {0001, 'x'},
    }};
    qsizetype position = 1;
    for (const auto &[mask, flag] : bits) {
        if ((mode & mask) != 0)
            permissions[position] = QLatin1Char(flag);
        ++position;
    }
    return permissions;
}

} // namespace

RemoteModel::RemoteModel(QObject *parent) : QAbstractTableModel(parent) {
}

int RemoteModel::rowCount(const QModelIndex &parent) const {
    if (parent.isValid())
        return 0;
    if (loading_)
        return 1;
    return static_cast<int>(items_.size());
}

QVariant RemoteModel::data(const QModelIndex &index, int role) const {
    if (loading_) {
        if (index.isValid() && index.row() == 0 && index.column() == 0 &&
            role == Qt::DisplayRole) {
            return tr("Loading…");
        }
        return {};
    }
    const Item *entry = itemForIndex(index);
    if (!entry)
        return {};
    const Item &item = *entry;
    if (role == Qt::DecorationRole && index.column() == 0 && iconFor_)
        return iconFor_(item.name, item.isDir, item.isLink);
    // Sizes line up at their end, as in the local panel.
    if (role == Qt::TextAlignmentRole && index.column() == 1)
        return static_cast<int>(Qt::AlignTrailing | Qt::AlignVCenter);
    if (role == openscpui::kShortDateRole && index.column() == 2 &&
        item.mtime > 0)
        return openscpui::localShortDate(
            QDateTime::fromSecsSinceEpoch(static_cast<qint64>(item.mtime)));
    if (role == Qt::DisplayRole) {
        switch (index.column()) {
        case 0:
            // The icon tells a folder or a link, as in the local panel.
            return item.name;
        case 1:
            if (item.isDir)
                return QVariant();
            if (!item.hasSize)
                return QStringLiteral("—");
            return formatByteSize(item.size);
        case 2:
            if (item.mtime > 0)
                return openscpui::localShortTime(item.mtime);
            else
                return QVariant();
        case 3:
            return permissionText(item.isDir, item.isLink, item.mode);
        default:
            break;
        }
    }
    // For screen readers, which cannot see the icon.
    if (role == Qt::AccessibleDescriptionRole && index.column() == 0 &&
        item.isDir)
        return tr("Folder");
    if (role == Qt::ToolTipRole) {
        if (item.isDir)
            return tr("Folder");
        if (!item.hasSize) {
            return tr("The server does not say its size");
        }
        QStringList details{tr("File"), formatByteSize(item.size)};
        if (item.size >= 1024)
            details << formatExactByteSize(item.size);
        if (item.mtime > 0)
            details << openscpui::localShortTime(item.mtime);
        return details.join(QStringLiteral(", "));
    }
    return {};
}

Qt::ItemFlags RemoteModel::flags(const QModelIndex &index) const {
    if (!index.isValid())
        return Qt::NoItemFlags;
    if (loading_)
        return Qt::ItemIsEnabled;
    return Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDragEnabled;
}

void RemoteModel::setLoading(const QString &path) {
    beginResetModel();
    items_.clear();
    currentPath_ = normalizeRemotePath(path);
    loading_ = true;
    endResetModel();
}

void RemoteModel::clearLoading() {
    if (!loading_)
        return;
    beginResetModel();
    loading_ = false;
    endResetModel();
}

void RemoteModel::setEntries(const QString &path,
                             const std::vector<openscp::FileInfo> &entries) {
    std::vector<Item> nextItems;
    nextItems.reserve(entries.size());
    for (const auto &fileInfo : entries) {
        const QString name = QString::fromStdString(fileInfo.name);
        if (!showHidden_ && name.startsWith('.'))
            continue;
        nextItems.push_back(itemFor(name, fileInfo));
    }
    sortItemsVector(nextItems, sortColumn_, sortOrder_);
    beginResetModel();
    loading_ = false;
    items_ = std::move(nextItems);
    currentPath_ = normalizeRemotePath(path);
    endResetModel();
    emit rootPathLoaded(currentPath_);
}

void RemoteModel::upsertEntry(const openscp::FileInfo &info) {
    const QString name = QString::fromStdString(info.name);
    if (loading_ || (!showHidden_ && name.startsWith('.')))
        return;
    Item item = itemFor(name, info);
    const auto existing =
        std::find_if(items_.begin(), items_.end(),
                     [&name](const Item &entry) { return entry.name == name; });
    if (existing != items_.end()) {
        *existing = std::move(item);
        const int row = static_cast<int>(existing - items_.begin());
        emit dataChanged(index(row, 0), index(row, columnCount() - 1));
    } else {
        const int row = static_cast<int>(items_.size());
        beginInsertRows({}, row, row);
        items_.push_back(std::move(item));
        endInsertRows();
    }
    sort(sortColumn_, sortOrder_);
}

RemoteModel::Item RemoteModel::itemFor(const QString &name,
                                       const openscp::FileInfo &info) {
    const bool isLink = (info.mode & 0120000u) == 0120000u;
    return {name,          info.is_dir, isLink,   info.size,
            info.has_size, info.mtime,  info.mode};
}

bool RemoteModel::hasEntry(const QString &name,
                           Qt::CaseSensitivity sensitivity) const {
    return std::any_of(items_.cbegin(), items_.cend(),
                       [&name, sensitivity](const Item &entry) {
                           return entry.name.compare(name, sensitivity) == 0;
                       });
}

std::vector<std::size_t> RemoteModel::sortedRows(const std::vector<Item> &items,
                                                 int column,
                                                 Qt::SortOrder order) const {
    // As Qt sorts the names of the local panel: file2 goes before file10.
    QCollator collator;
    collator.setNumericMode(true);
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    // The C locale would put every capital letter first.
    if (collator.locale() == QLocale::c())
        collator.setLocale(QLocale(QLocale::English));
    std::vector<QCollatorSortKey> nameKeys;
    nameKeys.reserve(items.size());
    for (const Item &item : items)
        nameKeys.push_back(collator.sortKey(item.name));
    const auto ascendingLess = [&](std::size_t left, std::size_t right) {
        const Item &leftItem = items[left];
        const Item &rightItem = items[right];
        switch (column) {
        case 1:
            if (leftItem.size != rightItem.size)
                return leftItem.size < rightItem.size;
            break;
        case 2:
            if (leftItem.mtime != rightItem.mtime)
                return leftItem.mtime < rightItem.mtime;
            break;
        case 3:
            if (leftItem.mode != rightItem.mode)
                return leftItem.mode < rightItem.mode;
            break;
        default:
            break;
        }
        const int byName = nameKeys[left].compare(nameKeys[right]);
        if (byName != 0)
            return byName < 0;
        return leftItem.name < rightItem.name;
    };
    const bool asc = (order == Qt::AscendingOrder);
    std::vector<std::size_t> rows(items.size());
    std::iota(rows.begin(), rows.end(), std::size_t{0});
    std::stable_sort(rows.begin(), rows.end(),
                     [&](std::size_t left, std::size_t right) {
                         if (items[left].isDir != items[right].isDir)
                             return items[left].isDir;
                         return asc ? ascendingLess(left, right)
                                    : ascendingLess(right, left);
                     });
    return rows;
}

void RemoteModel::sortItemsVector(std::vector<Item> &items, int column,
                                  Qt::SortOrder order) const {
    std::vector<Item> sorted;
    sorted.reserve(items.size());
    for (const std::size_t row : sortedRows(items, column, order))
        sorted.push_back(std::move(items[row]));
    items = std::move(sorted);
}

const RemoteModel::Item *
RemoteModel::itemForIndex(const QModelIndex &index) const {
    if (!index.isValid() || index.model() != this)
        return nullptr;
    const int row = index.row();
    if (row < 0 || row >= static_cast<int>(items_.size()))
        return nullptr;
    return &items_[static_cast<std::size_t>(row)];
}

bool RemoteModel::isDir(const QModelIndex &index) const {
    const Item *item = itemForIndex(index);
    return item ? item->isDir : false;
}

QString RemoteModel::nameAt(const QModelIndex &index) const {
    const Item *item = itemForIndex(index);
    return item ? item->name : QString();
}

bool RemoteModel::hasSize(const QModelIndex &index) const {
    const Item *item = itemForIndex(index);
    return item ? item->hasSize : false;
}

quint64 RemoteModel::sizeAt(const QModelIndex &index) const {
    const Item *item = itemForIndex(index);
    return item ? item->size : 0;
}

QVariant RemoteModel::headerData(int section, Qt::Orientation orientation,
                                 int role) const {
    if (orientation != Qt::Horizontal)
        return {};
    if (role == Qt::TextAlignmentRole && section == 1)
        return static_cast<int>(Qt::AlignTrailing | Qt::AlignVCenter);
    if (role != Qt::DisplayRole)
        return {};
    switch (section) {
    case 0:
        return tr("Name");
    case 1:
        return tr("Size");
    case 2:
        return tr("Modified");
    case 3:
        return tr("Permissions");
    default:
        break;
    }
    return {};
}

QStringList RemoteModel::mimeTypes() const {
    // Prefer native file URLs so Finder/Explorer can accept external drags
    return {QStringLiteral("text/uri-list")};
}

QMimeData *RemoteModel::mimeData(const QModelIndexList &indexes) const {
    Q_UNUSED(indexes);
    // Do not perform synchronous downloads here. DragAwareTreeView handles
    // asynchronous staging and will create the final QMimeData when ready.
    // Return an empty QMimeData so default drag handlers can still proceed
    // (they won't be used for remote model in our customized view).
    return new QMimeData();
}

void RemoteModel::sort(int column, Qt::SortOrder order) {
    sortColumn_ = column;
    sortOrder_ = order;
    if (items_.empty())
        return;
    emit layoutAboutToBeChanged({}, QAbstractItemModel::VerticalSortHint);
    const std::vector<std::size_t> rows =
        sortedRows(items_, sortColumn_, sortOrder_);
    std::vector<Item> sorted;
    sorted.reserve(items_.size());
    std::vector<int> newRowByOldRow(items_.size());
    for (std::size_t newRow = 0; newRow < rows.size(); ++newRow) {
        sorted.push_back(std::move(items_[rows[newRow]]));
        newRowByOldRow[rows[newRow]] = static_cast<int>(newRow);
    }
    items_ = std::move(sorted);

    // The view keeps its selection and current index as persistent indexes.
    // Move them with their entries, or they would point at other files.
    const QModelIndexList from = persistentIndexList();
    QModelIndexList to;
    to.reserve(from.size());
    for (const QModelIndex &index : from) {
        to.push_back(
            createIndex(newRowByOldRow[static_cast<std::size_t>(index.row())],
                        index.column()));
    }
    changePersistentIndexList(from, to);
    emit layoutChanged({}, QAbstractItemModel::VerticalSortHint);
}
