#pragma once

#include "logic/navigation/NavigationStore.hpp"

#include <QDialog>
#include <QString>
#include <QStringList>

class QIcon;
class QListWidget;
class QPushButton;
class QTabWidget;

namespace openscpui {

// What the favorites and the history have in common: a tab for each kind of
// place, and buttons for the one that is selected. It only asks to open a
// place; the window that shows the dialog decides where.
class PlacesDialog : public QDialog {
    Q_OBJECT

    public:
    // In the order of the tabs.
    enum class Place { LocalFolder, RemoteFolder, Server };

    signals:
    // `value` is the path of a folder, or a server as the store encodes it.
    void openRequested(openscpui::PlacesDialog::Place place,
                       const QString &value);
    void favoritesChanged();
    void statusMessage(const QString &text, int timeoutMs);

    protected:
    // Without a remote session `remoteScope` is empty.
    PlacesDialog(NavigationStore &store, const QString &remoteScope,
                 QWidget *parent);

    void addTab(const QString &title);
    // Called after the tabs, so that the Tab key reaches their lists first.
    void addButtons(const QString &favoriteText, const QString &clearText);

    void showFolders(Place place, const QStringList &paths,
                     const QString &emptyText);
    static void addPlace(QListWidget *list, const QIcon &icon,
                         const QString &name, const QString &detail,
                         const QString &value);
    // Selects the first place, or says that there are none.
    static void finishList(QListWidget *list, const QString &emptyText);

    [[nodiscard]] QListWidget *list(Place place) const;
    [[nodiscard]] bool hasPlaces(Place place) const;
    [[nodiscard]] Place currentPlace() const;
    [[nodiscard]] NavigationStore::Location currentLocation() const;
    [[nodiscard]] QString selectedValue() const;

    virtual void updateActions() = 0;

    NavigationStore &store_;
    const QString remoteScope_;
    QTabWidget *tabs_ = nullptr;
    QPushButton *openButton_ = nullptr;
    QPushButton *favoriteButton_ = nullptr;
    QPushButton *clearButton_ = nullptr;

    private:
    void openSelected();
};

class FavoritesDialog final : public PlacesDialog {
    Q_OBJECT

    public:
    FavoritesDialog(NavigationStore &store, const QString &remoteScope,
                    QWidget *parent = nullptr);

    private:
    void populate();
    void updateActions() override;
    void removeSelected();
    void clearCurrentTab();
};

class HistoryDialog final : public PlacesDialog {
    Q_OBJECT

    public:
    HistoryDialog(NavigationStore &store, const QString &remoteScope,
                  QWidget *parent = nullptr);

    private:
    void populate();
    void updateActions() override;
    void toggleSelectedFavorite();
    void clearHistory();
};

} // namespace openscpui
