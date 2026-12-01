// Read-only, data-only model for remote entries.
#pragma once
#include "openscp/RemoteFileInfo.hpp"

#include <QAbstractTableModel>
#include <QIcon>
#include <QLocale>

#include <functional>
#include <utility>
#include <vector>

class RemoteModel : public QAbstractTableModel {
    Q_OBJECT
    public:
    explicit RemoteModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        Q_UNUSED(parent);
        return 4;
    }
    QVariant data(const QModelIndex &index, int role) const override;
    QVariant headerData(int section, Qt::Orientation orientation,
                        int role) const override;
    Qt::ItemFlags flags(const QModelIndex &index) const override;
    QStringList mimeTypes() const override;
    QMimeData *mimeData(const QModelIndexList &indexes) const override;
    Qt::DropActions supportedDragActions() const override {
        return Qt::CopyAction;
    }
    void sort(int column, Qt::SortOrder order) override;
    // Data-only update path used by RemoteOperationController.
    void setEntries(const QString &path,
                    const std::vector<openscp::FileInfo> &entries);
    void setLoading(const QString &path);
    void clearLoading();
    bool isLoading() const { return loading_; }
    // Puts `info` in place of the entry with its name, or adds it, in sort
    // order; the selection and the current row stay on their entries.
    void upsertEntry(const openscp::FileInfo &info);
    bool hasEntry(const QString &name,
                  Qt::CaseSensitivity sensitivity = Qt::CaseSensitive) const;

    QString rootPath() const { return currentPath_; }

    bool isDir(const QModelIndex &index) const;
    QString nameAt(const QModelIndex &index) const;
    bool hasSize(const QModelIndex &index) const;
    quint64 sizeAt(const QModelIndex &index) const;
    void setShowHidden(bool showHiddenEnabled) {
        showHidden_ = showHiddenEnabled;
    }
    bool showHidden() const { return showHidden_; }
    // Which icon each entry shows beside its name; without it, none.
    using IconFor =
        std::function<QIcon(const QString &name, bool isDir, bool isLink)>;
    void setIcons(IconFor iconFor) { iconFor_ = std::move(iconFor); }

    signals:
    void rootPathLoaded(const QString &path, bool loadOk, const QString &error);

    private:
    QString currentPath_;
    struct Item {
        QString name;
        bool isDir;
        bool isLink;
        quint64 size;
        bool hasSize;
        quint64 mtime;
        quint32 mode;
        quint32 uid;
        quint32 gid;
        QString permissions;
    };
    std::vector<Item> items_;
    QLocale locale_;
    IconFor iconFor_;
    bool showHidden_ = false; // hide names starting with '.' if false
    bool loading_ = false;
    int sortColumn_ = 0;
    Qt::SortOrder sortOrder_ = Qt::AscendingOrder;

    const Item *itemForIndex(const QModelIndex &index) const;
    static Item itemFor(const QString &name, const openscp::FileInfo &info);
    // Item rows in display order. Equal keys fall back to the name, so every
    // sort gives the same order.
    std::vector<std::size_t> sortedRows(const std::vector<Item> &items,
                                        int column, Qt::SortOrder order) const;
    void sortItemsVector(std::vector<Item> &items, int column,
                         Qt::SortOrder order) const;
};
