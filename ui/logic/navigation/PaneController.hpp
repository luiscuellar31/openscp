#pragma once

#include <QObject>
#include <QPointer>
#include <QRegularExpression>
#include <QSet>
#include <QString>

#include <functional>

class LocalTreeDiscovery;
class QStatusBar;
class QTreeView;
class QWidget;
class RemoteModel;
class RemoteOperationController;

namespace openscpui {

class PaneController final : public QObject {
    public:
    struct SearchContext {
        QWidget *dialogParent = nullptr;
        QStatusBar *statusBar = nullptr;
        QTreeView *view = nullptr;
        RemoteModel *remoteModel = nullptr;
        RemoteOperationController *remoteOperations = nullptr;
        QString localBasePath;
        bool isRemote = false;
        bool includeHidden = false;
        std::function<void()> remoteActivitySucceeded;
    };

    explicit PaneController(QObject *parent = nullptr);
    ~PaneController() override;

    void search(const SearchContext &context);
    void cancelSearches();

    // Matches the names that have this text, or that fit its wildcards or the
    // regular expression that it is.
    static QRegularExpression compileSearchPattern(const QString &pattern);

    private:
    void searchLocalSubfolders(const SearchContext &context,
                               const QString &folder,
                               const QRegularExpression &expression);
    void searchRemoteSubfolders(const SearchContext &context,
                                const QString &folder,
                                const QRegularExpression &expression);

    QSet<LocalTreeDiscovery *> localSearches_;
};

} // namespace openscpui
