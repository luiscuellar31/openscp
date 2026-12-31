// Site manager: list, add/edit/remove, and select to connect.
#pragma once
#include "logic/persistence/SiteEntry.hpp"

#include <QDialog>
#include <QVector>

class QLineEdit;
class QPushButton;
class QSortFilterProxyModel;
class QStackedWidget;
class QListView;
class QWidget;
class SiteListModel;

class SiteManagerDialog : public QDialog {
    Q_OBJECT
    public:
    explicit SiteManagerDialog(QWidget *parent = nullptr);
    bool selectedOptions(openscp::SessionOptions &out) const;
    // A site's options with its saved credentials and the global security
    // preferences, as a connection needs them.
    static void optionsForConnection(const SiteEntry &site,
                                     openscp::SessionOptions &out,
                                     QWidget *parent);
    bool selectedSite(SiteEntry &out) const;
    void reloadFromSettings();

    private slots:
    void onAdd();
    void onEdit();
    void onDuplicate();
    void onRemove();
    void onConnect();
    void updateButtons();

    private:
    void loadSites();
    bool saveSites();
    // Saves and shows `sites`; when saving fails, warns and shows what is
    // stored.
    bool storeSites(const QVector<SiteEntry> &sites);
    // Deletes what was saved only for a site that is gone.
    void forgetSite(const SiteEntry &removed,
                    const QVector<SiteEntry> &remainingSites);
    // Asks whether to remove the host key of a removed site from known_hosts,
    // unless another of `remainingSites` still connects to that server.
    void offerHostKeyRemoval(const SiteEntry &removed,
                             const QVector<SiteEntry> &remainingSites);
    void refresh();
    int selectedSiteIndex() const;
    void selectSite(const QString &siteId);
    void selectSiteIndex(int siteIndex);

    QVector<SiteEntry> sites_;
    SiteListModel *model_ = nullptr;
    QSortFilterProxyModel *proxy_ = nullptr;
    QStackedWidget *contentStack_ = nullptr;
    QListView *list_ = nullptr;
    QWidget *emptyState_ = nullptr;
    QLineEdit *search_ = nullptr;
    QPushButton *emptyAddButton_ = nullptr;
    QPushButton *btAdd_ = nullptr;
    QPushButton *btEdit_ = nullptr;
    QPushButton *btDuplicate_ = nullptr;
    QPushButton *btDel_ = nullptr;
    QPushButton *btConn_ = nullptr;
    QPushButton *btClose_ = nullptr;
};
