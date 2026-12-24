// The saved sites, which the right panel shows until there is a connection.
#pragma once

#include "logic/persistence/SiteEntry.hpp"

#include <QList>
#include <QVector>
#include <QWidget>

class QLabel;
class QPushButton;
class QToolBar;
class QTreeWidget;

namespace openscpui {

class SavedSiteList final : public QWidget {
    Q_OBJECT

    public:
    explicit SavedSiteList(QWidget *parent = nullptr);

    void setSites(const QVector<SiteEntry> &sites);
    // What takes the keyboard focus here, in order.
    [[nodiscard]] QList<QWidget *> keyboardFocusWidgets() const;

    signals:
    void siteChosen(const SiteEntry &site);
    void otherServerRequested();
    void manageRequested();
    void localFolderRequested();

    protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

    private:
    void chooseSite(int row);
    void fitColumns();

    QVector<SiteEntry> sites_;
    QToolBar *tools_ = nullptr;
    QTreeWidget *list_ = nullptr;
    // In place of the list while there are no sites.
    QWidget *emptyState_ = nullptr;
    QPushButton *connectButton_ = nullptr;
    QLabel *summary_ = nullptr;
};

} // namespace openscpui
