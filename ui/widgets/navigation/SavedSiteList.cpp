#include "widgets/navigation/SavedSiteList.hpp"

#include "logic/common/UiFormatters.hpp"
#include "logic/navigation/NavigationStore.hpp"
#include "widgets/common/AppStyle.hpp"
#include "widgets/common/InputModalityTracker.hpp"
#include "widgets/common/KeyboardFocusIndicator.hpp"
#include "widgets/common/PaletteIcon.hpp"
#include "widgets/common/ToolbarKeyboardNavigation.hpp"
#include "widgets/files/PanelHeader.hpp"

#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QPushButton>
#include <QTextDocument>
#include <QToolBar>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace openscpui {
namespace {

QIcon siteIcon(const char *name) {
    return paletteIcon(
        QStringLiteral(":/assets/icons/%1.svg").arg(QLatin1String(name)));
}

QString accountOf(const SiteEntry &site) {
    return NavigationStore::describeAccount(
        QString::fromStdString(site.opt.username),
        QString::fromStdString(site.opt.host), site.opt.port,
        site.opt.protocol);
}

} // namespace

SavedSiteList::SavedSiteList(QWidget *parent) : QWidget(parent) {
    auto *column = new QVBoxLayout(this);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(0);

    tools_ = new QToolBar(tr("Saved sites"), this);
    tools_->setIconSize(QSize(16, 16));
    tools_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    tools_->setMinimumHeight(36);
    tools_
        ->addAction(siteIcon("action-connect"), tr("Another server…"), this,
                    &SavedSiteList::otherServerRequested)
        ->setToolTip(tr("Connect to a server that is not in the list"));
    tools_
        ->addAction(siteIcon("action-open-saved-sites"), tr("Manage sites…"),
                    this, &SavedSiteList::manageRequested)
        ->setToolTip(tr("Add, edit or delete saved sites"));
    QAction *localFolder =
        tools_->addAction(siteIcon("place-computer"), tr("Open a local folder"),
                          this, &SavedSiteList::localFolderRequested);
    localFolder->setObjectName(QStringLiteral("openLocalFolderAction"));
    localFolder->setToolTip(
        tr("Use this panel for another folder of this computer"));
    column->addWidget(tools_);
    configureToolbarKeyboardNavigation(tools_);

    list_ = new QTreeWidget(this);
    list_->setObjectName(QStringLiteral("panelSiteList"));
    list_->setAccessibleName(tr("Saved sites"));
    list_->setProperty(kPanelListProperty, true);
    list_->setProperty(kButtonListProperty, true);
    list_->setFrameShape(QFrame::NoFrame);
    list_->setRootIsDecorated(false);
    list_->setUniformRowHeights(true);
    list_->setAllColumnsShowFocus(true);
    list_->setAlternatingRowColors(true);
    list_->setIconSize(QSize(16, 16));
    list_->setHeaderLabels({tr("Name"), tr("Server"), tr("Protocol")});
    list_->header()->setHighlightSections(false);
    list_->header()->setSectionsMovable(false);
    list_->header()->setStretchLastSection(false);
    new KeyboardFocusIndicator(list_);
    list_->installEventFilter(this);
    list_->viewport()->installEventFilter(this);
    list_->viewport()->setAttribute(Qt::WA_Hover);
    list_->viewport()->setCursor(Qt::PointingHandCursor);
    connect(list_, &QTreeWidget::itemClicked, this,
            [this](QTreeWidgetItem *item) {
                chooseSite(list_->indexOfTopLevelItem(item));
            });
    column->addWidget(list_, 1);

    emptyState_ = new QWidget(this);
    emptyState_->setAutoFillBackground(true);
    emptyState_->setBackgroundRole(QPalette::Base);
    auto *middle = new QVBoxLayout(emptyState_);
    middle->setSpacing(12);
    middle->addStretch(2);
    auto *explanation =
        new QLabel(tr("The sites you save will appear here."), emptyState_);
    explanation->setForegroundRole(QPalette::PlaceholderText);
    explanation->setAlignment(Qt::AlignCenter);
    explanation->setWordWrap(true);
    middle->addWidget(explanation);
    connectButton_ = new QPushButton(tr("Connect to a server…"), emptyState_);
    connectButton_->setObjectName(QStringLiteral("connectToServerButton"));
    connect(connectButton_, &QPushButton::clicked, this,
            &SavedSiteList::otherServerRequested);
    middle->addWidget(connectButton_, 0, Qt::AlignHCenter);
    middle->addStretch(3);
    column->addWidget(emptyState_, 1);

    summary_ = createPanelFooter(this);
    summary_->setObjectName(QStringLiteral("savedSitesSummary"));
    column->addWidget(summary_);
    setFocusProxy(list_);
}

QList<QWidget *> SavedSiteList::keyboardFocusWidgets() const {
    QList<QWidget *> widgets = toolbarKeyboardFocusWidgets(tools_);
    widgets << list_ << connectButton_;
    return widgets;
}

void SavedSiteList::setSites(const QVector<SiteEntry> &sites) {
    sites_ = sites;
    std::sort(sites_.begin(), sites_.end(),
              [](const SiteEntry &left, const SiteEntry &right) {
                  return left.name.compare(right.name, Qt::CaseInsensitive) < 0;
              });
    list_->clear();
    for (const SiteEntry &site : std::as_const(sites_)) {
        const QString account = accountOf(site);
        auto *item = new QTreeWidgetItem(
            list_, {site.name, account,
                    QString::fromLatin1(
                        openscp::protocolDisplayName(site.opt.protocol))});
        item->setIcon(0, siteIcon("place-server"));
        // Whole, as a narrow panel can cut both, and never read as markup.
        const QString whole = Qt::convertFromPlainText(
            QStringLiteral("%1\n%2").arg(site.name, account));
        for (int column = 0; column < list_->columnCount(); ++column)
            item->setToolTip(column, whole);
    }
    const bool empty = sites_.isEmpty();
    list_->setVisible(!empty);
    emptyState_->setVisible(empty);
    setFocusProxy(empty ? static_cast<QWidget *>(connectButton_) : list_);
    summary_->setText(empty ? QString()
                            : tr("%n sites. Click one to connect.", nullptr,
                                 pluralCount(sites_.size())));
    fitColumns();
}

void SavedSiteList::chooseSite(int row) {
    if (row >= 0 && row < sites_.size())
        emit siteChosen(sites_.at(row));
}

// The names get the room that the other columns do not need.
void SavedSiteList::fitColumns() {
    constexpr int kNarrowestName = 120;
    const int whole = list_->viewport()->width();
    list_->resizeColumnToContents(1);
    list_->resizeColumnToContents(2);
    QHeaderView *columns = list_->header();
    // A long address leaves room for the name of its site.
    columns->resizeSection(1, qMin(columns->sectionSize(1), whole / 2));
    columns->resizeSection(
        0, qMax(kNarrowestName,
                whole - columns->sectionSize(1) - columns->sectionSize(2)));
}

bool SavedSiteList::eventFilter(QObject *watched, QEvent *event) {
    if (watched == list_->viewport() && event->type() == QEvent::Resize) {
        fitColumns();
    } else if (watched == list_ && event->type() == QEvent::FocusIn) {
        // Whoever arrives with the keyboard sees where they are.
        const InputModalityTracker *input = inputModalityTracker();
        if (input && input->isKeyboardActive() && !list_->currentItem())
            list_->setCurrentItem(list_->topLevelItem(0));
    } else if (watched == list_ && event->type() == QEvent::KeyPress) {
        // As a button does. On macOS no key activates a row.
        const int key = static_cast<QKeyEvent *>(event)->key();
        if (list_->currentItem() &&
            (key == Qt::Key_Return || key == Qt::Key_Enter ||
             key == Qt::Key_Space)) {
            chooseSite(list_->indexOfTopLevelItem(list_->currentItem()));
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

} // namespace openscpui
