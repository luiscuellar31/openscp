#include "widgets/navigation/OpenPathDialog.hpp"

#include "widgets/common/TwoLineItemDelegate.hpp"

#include <QAbstractItemView>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QFont>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QStyle>
#include <QTextDocument>
#include <QTimer>
#include <QVBoxLayout>

namespace openscpui {

namespace {

constexpr int kFavoritePathRole = Qt::UserRole;

} // namespace

OpenPathDialog::OpenPathDialog(const QString &currentPath,
                               const QStringList &recentPaths,
                               const QStringList &favorites,
                               Qt::CaseSensitivity pathCaseSensitivity,
                               const QIcon &folderIcon, QWidget *parent)
    : QDialog(parent), pathCaseSensitivity_(pathCaseSensitivity),
      folderIcon_(folderIcon.isNull()
                      ? style()->standardIcon(QStyle::SP_DirOpenIcon)
                      : folderIcon) {
    setObjectName(QStringLiteral("openPathDialog"));
    setWindowTitle(tr("Go to folder"));
    resize(620, 390);
    setMinimumSize(480, 320);

    auto *layout = new QVBoxLayout(this);
    layout->setSpacing(10);

    auto *headingLayout = new QHBoxLayout;
    auto *iconLabel = new QLabel(this);
    iconLabel->setPixmap(folderIcon_.pixmap(32, 32));
    auto *headingLabel =
        new QLabel(tr("Write a path or choose a favorite"), this);
    QFont headingFont = headingLabel->font();
    headingFont.setBold(true);
    headingLabel->setFont(headingFont);
    headingLayout->addWidget(iconLabel);
    headingLayout->addWidget(headingLabel, 1);
    layout->addLayout(headingLayout);

    pathCombo_ = new QComboBox(this);
    pathCombo_->setObjectName(QStringLiteral("openPathCombo"));
    pathCombo_->setEditable(true);
    pathCombo_->setInsertPolicy(QComboBox::NoInsert);
    pathCombo_->setMaxVisibleItems(14);
    pathCombo_->addItem(currentPath);
    for (const QString &recentPath : recentPaths) {
        bool alreadyAdded = recentPath.isEmpty();
        for (int index = 0; !alreadyAdded && index < pathCombo_->count();
             ++index) {
            alreadyAdded = pathCombo_->itemText(index).compare(
                               recentPath, pathCaseSensitivity_) == 0;
        }
        if (alreadyAdded) {
            continue;
        }
        pathCombo_->addItem(recentPath);
    }
    pathCombo_->setCurrentText(currentPath);
    layout->addWidget(pathCombo_);

    auto *favoritesGroup = new QGroupBox(tr("Favorites"), this);
    auto *favoritesLayout = new QHBoxLayout(favoritesGroup);
    favoritesList_ = new QListWidget(favoritesGroup);
    favoritesList_->setObjectName(QStringLiteral("openPathFavoritesList"));
    favoritesList_->setItemDelegate(new TwoLineItemDelegate(favoritesList_));
    favoritesList_->setIconSize(QSize(32, 32));
    favoritesList_->setAlternatingRowColors(true);
    favoritesList_->setSelectionMode(QAbstractItemView::SingleSelection);
    favoritesLayout->addWidget(favoritesList_, 1);

    auto *favoriteButtonsLayout = new QVBoxLayout;
    addFavoriteButton_ = new QPushButton(tr("Add"), favoritesGroup);
    removeFavoriteButton_ = new QPushButton(tr("Remove"), favoritesGroup);
    addFavoriteButton_->setObjectName(QStringLiteral("addPathFavoriteButton"));
    removeFavoriteButton_->setObjectName(
        QStringLiteral("removePathFavoriteButton"));
    favoriteButtonsLayout->addWidget(addFavoriteButton_);
    favoriteButtonsLayout->addWidget(removeFavoriteButton_);
    favoriteButtonsLayout->addStretch(1);
    favoritesLayout->addLayout(favoriteButtonsLayout);
    layout->addWidget(favoritesGroup, 1);

    auto *buttons = new QDialogButtonBox(
        QDialogButtonBox::Open | QDialogButtonBox::Cancel, this);
    openButton_ = buttons->button(QDialogButtonBox::Open);
    openButton_->setText(tr("Open"));
    openButton_->setDefault(true);
    layout->addSpacing(10);
    layout->addWidget(buttons);

    connect(pathCombo_->lineEdit(), &QLineEdit::textChanged, this,
            [this] { updateActions(); });
    connect(favoritesList_, &QListWidget::currentRowChanged, this, [this](int) {
        const QString favorite = selectedFavorite();
        if (!favorite.isEmpty())
            pathCombo_->setCurrentText(favorite);
        updateActions();
    });
    connect(favoritesList_, &QListWidget::itemDoubleClicked, this,
            [this](QListWidgetItem *) {
                if (!selectedFavorite().isEmpty())
                    accept();
            });
    connect(addFavoriteButton_, &QPushButton::clicked, this, [this] {
        const QString path = selectedPath();
        if (!path.isEmpty() && !containsFavorite(path))
            emit addFavoriteRequested(path);
    });
    connect(removeFavoriteButton_, &QPushButton::clicked, this, [this] {
        const QString path = selectedFavorite();
        if (!path.isEmpty())
            emit removeFavoriteRequested(path);
    });
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        if (!selectedPath().isEmpty())
            accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    setFavorites(favorites);
    QTimer::singleShot(0, this, [this] {
        pathCombo_->setFocus(Qt::OtherFocusReason);
        pathCombo_->lineEdit()->selectAll();
    });
}

QString OpenPathDialog::selectedPath() const {
    const QString text = pathCombo_->currentText();
    // A folder's name may end in a space, so a path from the lists stays as it
    // is. A typed or pasted one loses the spaces around it.
    const bool listed =
        pathCombo_->findText(text) >= 0 || text == selectedFavorite();
    return listed ? text : text.trimmed();
}

void OpenPathDialog::setFavorites(const QStringList &favorites) {
    favoritesList_->clear();
    for (const QString &favorite : favorites) {
        if (favorite.isEmpty() || containsFavorite(favorite))
            continue;
        // A root has no name of its own.
        const QString name = QFileInfo(favorite).fileName();
        auto *item = new QListWidgetItem(
            folderIcon_, name.isEmpty() ? favorite : name, favoritesList_);
        item->setData(Qt::AccessibleDescriptionRole, favorite);
        item->setData(kFavoritePathRole, favorite);
        // A remote folder name could otherwise be read as markup.
        item->setToolTip(Qt::convertFromPlainText(favorite, Qt::WhiteSpacePre));
    }
    if (favoritesList_->count() == 0) {
        auto *emptyItem =
            new QListWidgetItem(tr("No favorites yet"), favoritesList_);
        emptyItem->setFlags(Qt::NoItemFlags);
    }
    updateActions();
}

QString OpenPathDialog::selectedFavorite() const {
    const QListWidgetItem *item = favoritesList_->currentItem();
    return item ? item->data(kFavoritePathRole).toString() : QString();
}

bool OpenPathDialog::containsFavorite(const QString &path) const {
    for (int row = 0; row < favoritesList_->count(); ++row) {
        const QString favorite =
            favoritesList_->item(row)->data(kFavoritePathRole).toString();
        if (!favorite.isEmpty() &&
            favorite.compare(path, pathCaseSensitivity_) == 0) {
            return true;
        }
    }
    return false;
}

void OpenPathDialog::updateActions() {
    const QString path = selectedPath();
    openButton_->setEnabled(!path.isEmpty());
    addFavoriteButton_->setEnabled(!path.isEmpty() && !containsFavorite(path));
    removeFavoriteButton_->setEnabled(!selectedFavorite().isEmpty());
}

} // namespace openscpui
