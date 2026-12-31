// Manages saved sites and delegates credential storage to its repository.
#include "widgets/dialogs/SiteManagerDialog.hpp"

#include "logic/common/AppSettings.hpp"
#include "logic/common/UiAlerts.hpp"
#include "logic/connections/TlsKeyTrust.hpp"
#include "logic/navigation/NavigationScope.hpp"
#include "logic/navigation/NavigationStore.hpp"
#include "logic/persistence/SavedSitesPersistence.hpp"
#include "logic/persistence/SiteCredentialRepository.hpp"
#include "openscp/KnownHostsUtils.hpp"
#include "widgets/common/PaletteIcon.hpp"
#include "widgets/common/TwoLineItemDelegate.hpp"
#include "widgets/dialogs/ConnectionDialog.hpp"

#include <QAbstractTableModel>
#include <QDialogButtonBox>
#include <QDir>
#include <QFont>
#include <QFrame>
#include <QIcon>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QPalette>
#include <QPushButton>
#include <QSizePolicy>
#include <QSortFilterProxyModel>
#include <QStackedWidget>
#include <QVBoxLayout>

#include <algorithm>

class SiteListModel final : public QAbstractTableModel {
    public:
    explicit SiteListModel(const QVector<SiteEntry> *sites,
                           QObject *parent = nullptr)
        : QAbstractTableModel(parent), sites_(sites) {}

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() || !sites_ ? 0
                                           : static_cast<int>(sites_->size());
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 4;
    }

    QVariant data(const QModelIndex &index,
                  int role = Qt::DisplayRole) const override {
        if (!index.isValid() || !sites_ || index.row() < 0 ||
            index.row() >= sites_->size()) {
            return {};
        }
        const SiteEntry &site = sites_->at(index.row());
        // The list shows the name, with the server in gray under it.
        if (index.column() == 0 && role == Qt::DecorationRole)
            return serverIcon_;
        if (index.column() == 0 && role == Qt::AccessibleDescriptionRole) {
            return openscpui::NavigationStore::describeServer(
                QString::fromStdString(site.opt.username),
                QString::fromStdString(site.opt.host), site.opt.port,
                site.opt.protocol);
        }
        QString text;
        switch (index.column()) {
        case 0:
            text = site.name;
            break;
        case 1:
            text = QString::fromLatin1(
                openscp::protocolDisplayName(site.opt.protocol));
            break;
        case 2:
            text = QString::fromStdString(site.opt.host);
            break;
        case 3:
            text = QString::fromStdString(site.opt.username);
            break;
        default:
            return {};
        }
        if (role == Qt::DisplayRole || role == Qt::ToolTipRole)
            return text;
        return {};
    }

    void reload() {
        beginResetModel();
        endResetModel();
    }

    private:
    const QVector<SiteEntry> *sites_ = nullptr;
    QIcon serverIcon_ = openscpui::paletteIcon(
        QStringLiteral(":/assets/icons/action-open-saved-sites.svg"));
};

namespace {

void showSaveIssues(QWidget *parent, const QStringList &issues) {
    if (issues.isEmpty())
        return;
    UiAlerts::warning(
        parent, QObject::tr("Passwords not saved"),
        QObject::tr("Could not save all the passwords of this site.\n%1")
            .arg(issues.join("\n")));
}

void showReadIssues(QWidget *parent, const QStringList &issues) {
    if (issues.isEmpty())
        return;
    UiAlerts::warning(
        parent, QObject::tr("Passwords not read"),
        QObject::tr("Could not read all the saved passwords of this site.\n%1")
            .arg(issues.join("\n")));
}

QString normalizedSiteName(const QString &name) {
    return name.trimmed();
}

bool hasDuplicateSiteName(const QVector<SiteEntry> &sites,
                          const QString &candidate, int ignoreIndex = -1) {
    const QString normalizedCandidate = normalizedSiteName(candidate);
    if (normalizedCandidate.isEmpty())
        return false;
    for (int siteIndex = 0; siteIndex < sites.size(); ++siteIndex) {
        if (siteIndex == ignoreIndex)
            continue;
        if (normalizedSiteName(sites[siteIndex].name)
                .compare(normalizedCandidate, Qt::CaseInsensitive) == 0) {
            return true;
        }
    }
    return false;
}

void showDuplicateNameIssue(QWidget *parent, const QString &name) {
    UiAlerts::warning(
        parent, QObject::tr("Duplicate name"),
        QObject::tr("There is already a site named “%1”.\nWrite another name.")
            .arg(name));
}

void showMissingNameIssue(QWidget *parent) {
    UiAlerts::warning(parent, QObject::tr("Name missing"),
                      QObject::tr("Write a name to save this connection."));
}

// Each change starts from the sites as stored now, so it keeps what the main
// window saved, such as a site's last paths, after this dialog loaded them.
QVector<SiteEntry> storedSites() {
    return SavedSitesPersistence::loadSites().sites;
}

int siteIndexById(const QVector<SiteEntry> &sites, const QString &siteId) {
    for (int siteIndex = 0; siteIndex < sites.size(); ++siteIndex) {
        if (sites[siteIndex].siteId == siteId)
            return siteIndex;
    }
    return -1;
}

} // namespace

SiteManagerDialog::SiteManagerDialog(QWidget *parent) : QDialog(parent) {
    setWindowTitle(tr("Saved sites"));
    resize(720, 480); // compact default; view will elide/scroll as needed
    auto *mainLayout = new QVBoxLayout(this);

    search_ = new QLineEdit(this);
    search_->setClearButtonEnabled(true);
    search_->setPlaceholderText(
        tr("Search by name, server, user or protocol…"));
    search_->setAccessibleName(tr("Search saved sites"));
    search_->setObjectName(QStringLiteral("siteManagerSearch"));
    mainLayout->addWidget(search_);

    model_ = new SiteListModel(&sites_, this);
    proxy_ = new QSortFilterProxyModel(this);
    proxy_->setSourceModel(model_);
    proxy_->setFilterCaseSensitivity(Qt::CaseInsensitive);
    proxy_->setFilterKeyColumn(-1);
    proxy_->setSortCaseSensitivity(Qt::CaseInsensitive);
    proxy_->setDynamicSortFilter(true);

    // One site per row: its name, and its server in gray under it. The
    // search still matches every column of the model.
    list_ = new QListView(this);
    list_->setObjectName(QStringLiteral("savedSitesList"));
    list_->setModel(proxy_);
    list_->setItemDelegate(new openscpui::TwoLineItemDelegate(list_));
    list_->setIconSize(QSize(32, 32));
    list_->setAlternatingRowColors(true);
    list_->setUniformItemSizes(true);
    // Whole rows, so that selectedRows() finds the site.
    list_->setSelectionBehavior(QAbstractItemView::SelectRows);
    list_->setSelectionMode(QAbstractItemView::SingleSelection);
    proxy_->sort(0, Qt::AscendingOrder);

    contentStack_ = new QStackedWidget(this);
    contentStack_->setObjectName(QStringLiteral("siteManagerContent"));
    contentStack_->addWidget(list_);

    auto *emptyFrame = new QFrame(contentStack_);
    emptyState_ = emptyFrame;
    emptyState_->setObjectName(QStringLiteral("siteManagerEmptyState"));
    emptyFrame->setFrameShape(QFrame::StyledPanel);
    emptyFrame->setAutoFillBackground(true);
    emptyFrame->setBackgroundRole(QPalette::Base);

    auto *emptyLayout = new QVBoxLayout(emptyFrame);
    emptyLayout->setContentsMargins(32, 32, 32, 32);
    emptyLayout->setSpacing(0);
    emptyLayout->addStretch();

    auto *emptyTitle = new QLabel(tr("No saved sites"), emptyFrame);
    emptyTitle->setObjectName(QStringLiteral("siteManagerEmptyTitle"));
    emptyTitle->setAlignment(Qt::AlignCenter);
    QFont titleFont = emptyTitle->font();
    titleFont.setBold(true);
    if (titleFont.pointSizeF() > 0.0)
        titleFont.setPointSizeF(titleFont.pointSizeF() + 2.0);
    emptyTitle->setFont(titleFont);
    emptyLayout->addWidget(emptyTitle);
    emptyLayout->addSpacing(10);

    auto *emptyDescription =
        new QLabel(tr("Save the details of a server here, so you do not have "
                      "to write them every time."),
                   emptyFrame);
    emptyDescription->setObjectName(
        QStringLiteral("siteManagerEmptyDescription"));
    emptyDescription->setAlignment(Qt::AlignCenter);
    emptyDescription->setWordWrap(true);
    QSizePolicy descriptionPolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    descriptionPolicy.setHeightForWidth(true);
    emptyDescription->setSizePolicy(descriptionPolicy);
    emptyLayout->addWidget(emptyDescription);
    emptyLayout->addSpacing(18);

    emptyAddButton_ = new QPushButton(tr("Add site"), emptyFrame);
    emptyAddButton_->setObjectName(QStringLiteral("siteManagerEmptyAddButton"));
    emptyLayout->addWidget(emptyAddButton_, 0, Qt::AlignHCenter);
    emptyLayout->addStretch();

    contentStack_->addWidget(emptyState_);
    mainLayout->addWidget(contentStack_);

    auto *dialogButtons = new QDialogButtonBox(this);
    btAdd_ = dialogButtons->addButton(tr("Add"), QDialogButtonBox::ActionRole);
    btAdd_->setObjectName(QStringLiteral("siteManagerAddButton"));
    btEdit_ =
        dialogButtons->addButton(tr("Edit"), QDialogButtonBox::ActionRole);
    btEdit_->setObjectName(QStringLiteral("siteManagerEditButton"));
    btDuplicate_ =
        dialogButtons->addButton(tr("Duplicate"), QDialogButtonBox::ActionRole);
    btDuplicate_->setObjectName(QStringLiteral("siteManagerDuplicateButton"));
    btDel_ =
        dialogButtons->addButton(tr("Delete"), QDialogButtonBox::ActionRole);
    btDel_->setObjectName(QStringLiteral("siteManagerDeleteButton"));
    btConn_ =
        dialogButtons->addButton(tr("Connect"), QDialogButtonBox::AcceptRole);
    btConn_->setObjectName(QStringLiteral("siteManagerConnectButton"));
    btClose_ = dialogButtons->addButton(QDialogButtonBox::Close);
    if (btClose_) {
        btClose_->setObjectName(QStringLiteral("siteManagerCloseButton"));
        btClose_->setText(tr("Close"));
    }
    mainLayout->addWidget(dialogButtons);
    connect(emptyAddButton_, &QPushButton::clicked, this,
            &SiteManagerDialog::onAdd);
    connect(btAdd_, &QPushButton::clicked, this, &SiteManagerDialog::onAdd);
    connect(btEdit_, &QPushButton::clicked, this, &SiteManagerDialog::onEdit);
    connect(btDuplicate_, &QPushButton::clicked, this,
            &SiteManagerDialog::onDuplicate);
    connect(btDel_, &QPushButton::clicked, this, &SiteManagerDialog::onRemove);
    connect(btConn_, &QPushButton::clicked, this,
            &SiteManagerDialog::onConnect);
    connect(dialogButtons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    loadSites();
    refresh();

    // Initial state: disable Edit/Delete/Connect if there is no selection
    updateButtons();
    connect(list_->selectionModel(), &QItemSelectionModel::selectionChanged,
            this, &SiteManagerDialog::updateButtons);
    connect(search_, &QLineEdit::textChanged, proxy_,
            &QSortFilterProxyModel::setFilterFixedString);
    // Double-click: primary action (connect) for faster workflow.
    connect(list_, &QListView::doubleClicked, this,
            [this](const QModelIndex &index) {
                if (index.isValid())
                    onConnect();
            });
}

void SiteManagerDialog::reloadFromSettings() {
    loadSites();
    refresh();
}

void SiteManagerDialog::loadSites() {
    const SavedSitesPersistence::LoadResult loaded =
        SavedSitesPersistence::loadSites();
    sites_ = loaded.sites;
    if (loaded.needsSave)
        (void)saveSites();
}

bool SiteManagerDialog::saveSites() {
    const auto result = SavedSitesPersistence::saveSites(sites_);
    if (!result.ok) {
        UiAlerts::warning(
            this, tr("Sites not saved"),
            tr("The change could not be saved.\n%1").arg(result.error));
        return false;
    }
    return true;
}

bool SiteManagerDialog::storeSites(const QVector<SiteEntry> &sites) {
    const auto result = SavedSitesPersistence::saveSites(sites);
    if (!result.ok) {
        UiAlerts::warning(
            this, tr("Sites not saved"),
            tr("The change could not be saved.\n%1").arg(result.error));
        sites_ = storedSites();
        refresh();
        return false;
    }
    sites_ = sites;
    refresh();
    return true;
}

void SiteManagerDialog::refresh() {
    if (model_)
        model_->reload();
    const bool isEmpty = sites_.isEmpty();
    if (isEmpty && search_)
        search_->clear();
    if (search_)
        search_->setVisible(!isEmpty);
    if (contentStack_)
        contentStack_->setCurrentWidget(isEmpty ? emptyState_ : list_);
    for (QPushButton *siteAction :
         {btAdd_, btEdit_, btDuplicate_, btDel_, btConn_}) {
        if (siteAction)
            siteAction->setVisible(!isEmpty);
    }
    if (emptyAddButton_)
        emptyAddButton_->setDefault(isEmpty);
    if (btConn_)
        btConn_->setDefault(!isEmpty);
    updateButtons();
}

int SiteManagerDialog::selectedSiteIndex() const {
    if (!list_ || !list_->selectionModel() || !proxy_)
        return -1;
    const QModelIndexList rows = list_->selectionModel()->selectedRows();
    if (rows.isEmpty())
        return -1;
    const QModelIndex source = proxy_->mapToSource(rows.constFirst());
    return source.isValid() ? source.row() : -1;
}

void SiteManagerDialog::selectSite(const QString &siteId) {
    selectSiteIndex(siteIndexById(sites_, siteId));
}

void SiteManagerDialog::selectSiteIndex(int siteIndex) {
    if (!list_ || !model_ || !proxy_ || siteIndex < 0 ||
        siteIndex >= sites_.size()) {
        return;
    }
    const QModelIndex source = model_->index(siteIndex, 0);
    const QModelIndex view = proxy_->mapFromSource(source);
    if (!view.isValid())
        return;
    list_->setCurrentIndex(view);
    list_->scrollTo(view, QAbstractItemView::PositionAtCenter);
    list_->setFocus(Qt::OtherFocusReason);
}

void SiteManagerDialog::onAdd() {
    ConnectionDialog dlg(this);
    dlg.setWindowTitle(tr("Add site"));
    dlg.setSiteNameVisible(true);
    dlg.setAcceptButtonText(tr("Add site"));
    // A site that cannot be saved brings the form back as it was filled in.
    while (dlg.exec() == QDialog::Accepted) {
        const auto sessionOptions = dlg.options();
        QString name = normalizedSiteName(dlg.siteName());
        const QString host =
            QString::fromStdString(sessionOptions.host).trimmed();
        if (name.isEmpty() && !host.isEmpty()) {
            const QString user =
                QString::fromStdString(sessionOptions.username).trimmed();
            name =
                user.isEmpty() ? host : QStringLiteral("%1@%2").arg(user, host);
        }
        if (name.isEmpty()) {
            showMissingNameIssue(this);
            continue;
        }
        QVector<SiteEntry> sites = storedSites();
        if (hasDuplicateSiteName(sites, name)) {
            showDuplicateNameIssue(this, name);
            continue;
        }
        SiteEntry newEntry;
        newEntry.siteId = SavedSitesPersistence::createSiteId();
        newEntry.name = name;
        newEntry.opt = sessionOptions;
        SiteCredentialRepository::clearCredentialFields(newEntry.opt);
        newEntry.initialLocalPath = dlg.initialLocalPath();
        newEntry.initialRemotePath = dlg.initialRemotePath();
        newEntry.rememberLastPaths = dlg.rememberLastPaths();
        sites.push_back(newEntry);
        if (!storeSites(sites))
            continue;
        SiteCredentialRepository credentials;
        showSaveIssues(
            this,
            credentials.saveNew(newEntry, sessionOptions).issueMessages());
        return;
    }
}

void SiteManagerDialog::onEdit() {
    const int modelIndex = selectedSiteIndex();
    if (modelIndex < 0 || modelIndex >= sites_.size())
        return;
    const QString siteId = sites_[modelIndex].siteId;
    const QVector<SiteEntry> current = storedSites();
    const int currentIndex = siteIndexById(current, siteId);
    SiteEntry editedEntry =
        currentIndex >= 0 ? current[currentIndex] : sites_[modelIndex];
    ConnectionDialog dlg(this);
    dlg.setWindowTitle(tr("Edit site"));
    dlg.setSiteNameVisible(true);
    dlg.setAcceptButtonText(tr("Save"));
    dlg.setSiteName(editedEntry.name);
    dlg.setInitialLocalPath(editedEntry.initialLocalPath);
    dlg.setInitialRemotePath(editedEntry.initialRemotePath);
    dlg.setRememberLastPaths(editedEntry.rememberLastPaths);
    SiteCredentialRepository credentials;
    openscp::SessionOptions sessionOptions = editedEntry.opt;
    const SiteCredentialOperationResult loaded =
        credentials.load(editedEntry, sessionOptions);
    showReadIssues(this, loaded.issueMessages());
    dlg.setOptions(sessionOptions);
    while (dlg.exec() == QDialog::Accepted) {
        const openscp::SessionOptions editedOptions = dlg.options();
        editedEntry.opt = editedOptions;
        SiteCredentialRepository::clearCredentialFields(editedEntry.opt);
        editedEntry.initialLocalPath = dlg.initialLocalPath();
        editedEntry.initialRemotePath = dlg.initialRemotePath();
        editedEntry.rememberLastPaths = dlg.rememberLastPaths();
        const QString name = normalizedSiteName(dlg.siteName());
        if (name.isEmpty()) {
            showMissingNameIssue(this);
            continue;
        }
        QVector<SiteEntry> sites = storedSites();
        const int storedIndex = siteIndexById(sites, siteId);
        if (hasDuplicateSiteName(sites, name, storedIndex)) {
            showDuplicateNameIssue(this, name);
            continue;
        }
        editedEntry.name = name;
        if (storedIndex >= 0)
            sites[storedIndex] = editedEntry;
        else
            sites.push_back(editedEntry);
        const bool saved = storeSites(sites);
        selectSite(siteId);
        if (!saved)
            continue;
        // An empty field for a credential that could not be read means
        // unknown, not cleared, so saving keeps the stored value.
        showSaveIssues(
            this,
            credentials.save(editedEntry, editedOptions, loaded.issueKinds())
                .issueMessages());
        return;
    }
}

void SiteManagerDialog::onDuplicate() {
    const int modelIndex = selectedSiteIndex();
    if (modelIndex < 0 || modelIndex >= sites_.size())
        return;

    QVector<SiteEntry> sites = storedSites();
    const int storedIndex = siteIndexById(sites, sites_[modelIndex].siteId);
    const SiteEntry source =
        storedIndex >= 0 ? sites.at(storedIndex) : sites_.at(modelIndex);
    SiteEntry duplicate = source;
    duplicate.siteId = SavedSitesPersistence::createSiteId();
    duplicate.opt.password.reset();
    duplicate.opt.private_key_passphrase.reset();
    duplicate.opt.proxy_password.reset();

    const QString sourceName = source.name.trimmed().isEmpty()
                                   ? tr("Unnamed site")
                                   : source.name.trimmed();
    const QString baseName = tr("%1 copy").arg(sourceName);
    duplicate.name = baseName;
    for (int suffix = 2;
         hasDuplicateSiteName(sites, duplicate.name) && suffix < 10000;
         ++suffix) {
        duplicate.name =
            tr("%1 copy %2").arg(sourceName, QString::number(suffix));
    }
    if (hasDuplicateSiteName(sites, duplicate.name)) {
        duplicate.name =
            QString("%1 %2").arg(baseName, duplicate.siteId.left(6));
    }

    sites.push_back(duplicate);
    if (!storeSites(sites)) {
        selectSite(source.siteId);
        return;
    }
    selectSite(duplicate.siteId);

    if (!UiAlerts::confirm(
            this, QMessageBox::NoIcon, tr("Copy passwords"),
            tr("Copy the saved passwords of “%1” to the duplicate too?")
                .arg(sourceName),
            tr("Copy"), tr("Do not copy")))
        return;

    SiteCredentialRepository credentials;
    showSaveIssues(this, credentials.copy(source, duplicate).issueMessages());
}

void SiteManagerDialog::onRemove() {
    const int modelIndex = selectedSiteIndex();
    if (modelIndex < 0 || modelIndex >= sites_.size())
        return;
    if (!UiAlerts::confirm(
            this, QMessageBox::NoIcon, tr("Delete site"),
            tr("Delete the site “%1” and its saved passwords?\n\nThis cannot "
               "be undone.")
                .arg(sites_[modelIndex].name),
            tr("Delete")))
        return;
    QVector<SiteEntry> sites = storedSites();
    const int storedIndex = siteIndexById(sites, sites_[modelIndex].siteId);
    const SiteEntry removed =
        storedIndex >= 0 ? sites[storedIndex] : sites_[modelIndex];
    if (storedIndex >= 0)
        sites.remove(storedIndex);
    if (!storeSites(sites)) {
        selectSite(removed.siteId);
        return;
    }
    forgetSite(removed, sites);
    offerHostKeyRemoval(removed, sites);
    refresh();
}

void SiteManagerDialog::forgetSite(const SiteEntry &removed,
                                   const QVector<SiteEntry> &remainingSites) {
    // Nothing could use or delete these later: they belong to an identifier
    // that no other site gets, not even one with the same name.
    const QStringList issues =
        SiteCredentialRepository().removeAll(removed).issueMessages();
    if (!issues.isEmpty())
        UiAlerts::warning(
            this, tr("Passwords not deleted"),
            tr("Could not delete all the saved passwords of this site.\n%1")
                .arg(issues.join("\n")));
    openscpui::NavigationStore().forgetRemoteScope(
        openscpui::savedSiteNavigationScope(removed.siteId));

    const auto usesTls = [](const SiteEntry &site) {
        return site.opt.protocol == openscp::Protocol::Ftps ||
               site.opt.protocol == openscp::Protocol::WebDav;
    };
    const bool serverStillUsed =
        std::any_of(remainingSites.cbegin(), remainingSites.cend(),
                    [&](const SiteEntry &site) {
                        return usesTls(site) && openscpui::sharesTlsKeyPin(
                                                    site.opt, removed.opt);
                    });
    if (usesTls(removed) && !serverStillUsed)
        openscpui::forgetTlsKeyPin(removed.opt);
}

void SiteManagerDialog::offerHostKeyRemoval(
    const SiteEntry &removed, const QVector<SiteEntry> &remainingSites) {
    // The key guards every connection to that server, including those of ssh
    // and other programs that read the same file, so it is never removed
    // without asking, nor while another saved site still uses it.
    const auto usesKnownHosts = [](const SiteEntry &site) {
        return openscp::capabilitiesForProtocol(site.opt.protocol)
            .supports_known_hosts;
    };
    if (!usesKnownHosts(removed))
        return;
    const QString host = QString::fromStdString(removed.opt.host);
    const std::uint16_t port = removed.opt.port;
    for (const SiteEntry &site : remainingSites) {
        if (usesKnownHosts(site) && site.opt.port == port &&
            QString::fromStdString(site.opt.host)
                    .compare(host, Qt::CaseInsensitive) == 0) {
            return;
        }
    }
    const QString khPath =
        removed.opt.known_hosts_path
            ? QString::fromStdString(*removed.opt.known_hosts_path)
            : QDir::homePath() + QStringLiteral("/.ssh/known_hosts");
    if (!openscp::HasKnownHostEntry(khPath.toStdString(), host.toStdString(),
                                    port)) {
        return;
    }

    const QString server =
        port == 22 ? host
                   : QStringLiteral("%1:%2").arg(host, QString::number(port));
    if (!UiAlerts::confirm(
            this, QMessageBox::NoIcon, tr("Remove the key of the server"),
            tr("Also remove the saved key of %1?\n\nIt is in %2. Other "
               "programs that use this file, such as ssh, will not recognize "
               "the server until its key is accepted again.")
                .arg(server, khPath),
            tr("Remove"), tr("Keep"))) {
        return;
    }
    std::string error;
    if (!openscp::RemoveKnownHostEntry(khPath.toStdString(), host.toStdString(),
                                       port, error)) {
        UiAlerts::warning(this, tr("Remove the key of the server"),
                          tr("Could not remove the key of the server.\n%1\n%2")
                              .arg(khPath, QString::fromStdString(error)));
    }
}

void SiteManagerDialog::onConnect() {
    accept();
}

bool SiteManagerDialog::selectedOptions(openscp::SessionOptions &out) const {
    const int modelIndex = selectedSiteIndex();
    if (modelIndex < 0 || modelIndex >= sites_.size())
        return false;
    optionsForConnection(sites_[modelIndex], out,
                         const_cast<SiteManagerDialog *>(this));
    return true;
}

void SiteManagerDialog::optionsForConnection(const SiteEntry &site,
                                             openscp::SessionOptions &out,
                                             QWidget *parent) {
    out = site.opt;
    // Apply global security preferences
    {
        openscpui::AppSettings settings;
        out.known_hosts_hash_names =
            settings.value(openscpui::settingskeys::kKnownHostsHashed, true)
                .toBool();
        out.show_fp_hex =
            settings.value(openscpui::settingskeys::kFingerprintHex, false)
                .toBool();
    }
    SiteCredentialRepository credentials;
    showReadIssues(parent, credentials.load(site, out).issueMessages());
}

bool SiteManagerDialog::selectedSite(SiteEntry &out) const {
    const int modelIndex = selectedSiteIndex();
    if (modelIndex < 0 || modelIndex >= sites_.size())
        return false;
    out = sites_.at(modelIndex);
    openscp::SessionOptions options;
    if (!selectedOptions(options))
        return false;
    out.opt = std::move(options);
    return true;
}

void SiteManagerDialog::updateButtons() {
    bool hasSelection = list_ && list_->selectionModel() &&
                        list_->selectionModel()->hasSelection();
    if (btEdit_)
        btEdit_->setEnabled(hasSelection);
    if (btDuplicate_)
        btDuplicate_->setEnabled(hasSelection);
    if (btDel_)
        btDel_->setEnabled(hasSelection);
    if (btConn_)
        btConn_->setEnabled(hasSelection);
}
