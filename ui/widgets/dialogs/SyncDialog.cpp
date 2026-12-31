// One-way directory comparison, filtering, preview, and execution planning.
#include "widgets/dialogs/SyncDialog.hpp"

#include "logic/common/AppSettings.hpp"
#include "logic/common/RowSelection.hpp"
#include "logic/common/TimeUtils.hpp"
#include "logic/common/UiAlerts.hpp"
#include "logic/common/UiFormatters.hpp"
#include "widgets/common/Appearance.hpp"
#include "widgets/common/StretchedColumns.hpp"

#include <QAbstractItemView>
#include <QAbstractTableModel>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSortFilterProxyModel>
#include <QStyle>
#include <QTableView>
#include <QTextDocument>
#include <QThreadPool>
#include <QTimer>
#include <QVBoxLayout>
#include <QVariantList>
#include <QVariantMap>

#include <algorithm>
#include <functional>
#include <utility>

namespace {

QString actionText(SyncAction action) {
    switch (action) {
    case SyncAction::Keep:
        return QCoreApplication::translate("SyncDialog", "Keep");
    case SyncAction::Copy:
        return QCoreApplication::translate("SyncDialog", "Copy");
    case SyncAction::CreateDirectory:
        return QCoreApplication::translate("SyncDialog", "Create folder");
    case SyncAction::DeleteFile:
        return QCoreApplication::translate("SyncDialog", "Delete file");
    case SyncAction::DeleteDirectory:
        return QCoreApplication::translate("SyncDialog", "Delete folder");
    case SyncAction::Conflict:
        return QCoreApplication::translate("SyncDialog", "Conflict");
    case SyncAction::Unknown:
        return QCoreApplication::translate("SyncDialog", "Skip");
    }
    return {};
}

QString entryTypeText(SyncEntryType type) {
    switch (type) {
    case SyncEntryType::File:
        return QCoreApplication::translate("SyncDialog", "File");
    case SyncEntryType::Directory:
        return QCoreApplication::translate("SyncDialog", "Folder");
    case SyncEntryType::SymbolicLink:
        return QCoreApplication::translate("SyncDialog", "Symbolic link");
    case SyncEntryType::Other:
        return QCoreApplication::translate("SyncDialog", "Other");
    }
    return {};
}

// As the panels show times, with seconds: the comparison tells times apart
// by more than two seconds, which minutes alone would hide.
QString comparisonTime(qint64 modifiedMs) {
    const openscpui::ShortTimeStyle &style = openscpui::systemShortTimeStyle();
    QString format = style.format;
    if (!format.contains(QStringLiteral("ss")))
        format.replace(QStringLiteral("mm"), QStringLiteral("mm:ss"));
    return style.locale.toString(QDateTime::fromMSecsSinceEpoch(modifiedMs),
                                 format);
}

QString entryMetadataText(const std::optional<SyncSnapshotEntry> &entry) {
    if (!entry)
        return QString::fromUtf8("—");

    QStringList details{entryTypeText(entry->type)};
    if (entry->type == SyncEntryType::File) {
        details.push_back(entry->size ? formatByteSize(*entry->size)
                                      : QCoreApplication::translate(
                                            "SyncDialog", "unknown size"));
    }
    if (entry->modifiedMs) {
        details.push_back(comparisonTime(*entry->modifiedMs));
    } else if (entry->type == SyncEntryType::File) {
        details.push_back(
            QCoreApplication::translate("SyncDialog", "unknown date"));
    }
    if (!entry->metadataReliable)
        details.push_back(
            QCoreApplication::translate("SyncDialog", "uncertain data"));
    if (!entry->checksumAlgorithm.isEmpty() && !entry->checksum.isEmpty())
        details.push_back(
            QCoreApplication::translate("SyncDialog", "contents compared"));
    return details.join(QStringLiteral(", "));
}

// An empty Include field means every file, as its placeholder says.
QString includeFieldText(const QString &patterns) {
    return patterns == QStringLiteral("**") ? QString() : patterns;
}

QString selectionKey(const SyncComparisonItem &item) {
    return item.relativePath + QChar(0x1f) +
           QString::number(static_cast<int>(item.action));
}

} // namespace

class SyncComparisonTableModel final : public QAbstractTableModel {
    public:
    enum Column {
        PathColumn = 0,
        SourceColumn = 1,
        DestinationColumn = 2,
        ActionColumn = 3,
        ReasonColumn = 4,
        ColumnCount = 5,
    };

    explicit SyncComparisonTableModel(QObject *parent = nullptr)
        : QAbstractTableModel(parent) {}

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : static_cast<int>(items_.size());
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : ColumnCount;
    }

    QVariant data(const QModelIndex &index,
                  int role = Qt::DisplayRole) const override {
        if (!index.isValid() || index.row() < 0 ||
            index.row() >= items_.size()) {
            return {};
        }
        const SyncComparisonItem &item = items_.at(index.row());

        if (role == Qt::CheckStateRole && index.column() == ActionColumn &&
            isSyncActionable(item.action)) {
            return item.selected ? Qt::Checked : Qt::Unchecked;
        }
        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case PathColumn:
                return item.relativePath;
            case SourceColumn:
                return entryMetadataText(item.source);
            case DestinationColumn:
                return entryMetadataText(item.destination);
            case ActionColumn:
                return actionText(item.action);
            case ReasonColumn:
                return item.reason;
            default:
                return {};
            }
        }
        if (role == Qt::ToolTipRole) {
            // Names come from the servers: show them as text, not markup.
            return Qt::convertFromPlainText(
                QStringLiteral("%1\n%2: %3\n%4: %5\n%6")
                    .arg(item.relativePath,
                         QCoreApplication::translate("SyncDialog", "Source"),
                         entryMetadataText(item.source),
                         QCoreApplication::translate("SyncDialog",
                                                     "Destination"),
                         entryMetadataText(item.destination), item.reason),
                Qt::WhiteSpacePre);
        }
        if (role == Qt::UserRole) {
            if (index.column() == ActionColumn)
                return static_cast<int>(item.action);
            return item.relativePath;
        }
        return {};
    }

    QVariant headerData(int section, Qt::Orientation orientation,
                        int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return QAbstractTableModel::headerData(section, orientation, role);
        switch (section) {
        case PathColumn:
            return QCoreApplication::translate("SyncDialog", "Path");
        case SourceColumn:
            return QCoreApplication::translate("SyncDialog", "In the source");
        case DestinationColumn:
            return QCoreApplication::translate("SyncDialog",
                                               "In the destination");
        case ActionColumn:
            return QCoreApplication::translate("SyncDialog", "Action");
        case ReasonColumn:
            return QCoreApplication::translate("SyncDialog", "Reason");
        default:
            return {};
        }
    }

    Qt::ItemFlags flags(const QModelIndex &index) const override {
        Qt::ItemFlags result = QAbstractTableModel::flags(index);
        if (index.isValid() && index.column() == ActionColumn &&
            isSyncActionable(items_.at(index.row()).action)) {
            result |= Qt::ItemIsUserCheckable;
        }
        return result;
    }

    bool setData(const QModelIndex &index, const QVariant &value,
                 int role = Qt::EditRole) override {
        if (!index.isValid() || index.row() < 0 ||
            index.row() >= items_.size() || index.column() != ActionColumn ||
            role != Qt::CheckStateRole ||
            !isSyncActionable(items_.at(index.row()).action)) {
            return false;
        }

        SyncComparisonItem &item = items_[index.row()];
        const bool selected =
            static_cast<Qt::CheckState>(value.toInt()) == Qt::Checked;
        if (item.selected == selected)
            return true;
        item.selected = selected;
        selectionOverrides_.insert(selectionKey(item), selected);
        emit dataChanged(index, index, {Qt::CheckStateRole, Qt::DisplayRole});
        if (selectionChanged_)
            selectionChanged_();
        return true;
    }

    void setItems(QVector<SyncComparisonItem> items) {
        for (SyncComparisonItem &item : items) {
            if (!isSyncActionable(item.action))
                continue;
            const auto override =
                selectionOverrides_.constFind(selectionKey(item));
            if (override != selectionOverrides_.cend())
                item.selected = *override;
        }

        beginResetModel();
        items_ = std::move(items);
        endResetModel();
        if (selectionChanged_)
            selectionChanged_();
    }

    const QVector<SyncComparisonItem> &items() const { return items_; }

    void setAllActionable(bool selected) {
        if (items_.isEmpty())
            return;
        bool changed = false;
        for (SyncComparisonItem &item : items_) {
            if (!isSyncActionable(item.action) || item.selected == selected)
                continue;
            item.selected = selected;
            selectionOverrides_.insert(selectionKey(item), selected);
            changed = true;
        }
        if (!changed)
            return;
        emit dataChanged(
            index(0, ActionColumn),
            index(static_cast<int>(items_.size() - 1), ActionColumn),
            {Qt::CheckStateRole});
        if (selectionChanged_)
            selectionChanged_();
    }

    void setSelectionChangedCallback(std::function<void()> callback) {
        selectionChanged_ = std::move(callback);
    }

    private:
    QVector<SyncComparisonItem> items_;
    QHash<QString, bool> selectionOverrides_;
    std::function<void()> selectionChanged_;
};

SyncDialog::SyncDialog(QWidget *parent) : QDialog(parent) {
    buildUi();
    loadPresets();
    applyOptionsToControls();
    rebuildComparison();
}

SyncDialog::~SyncDialog() {
    comparisonStopSource_.request_stop();
}

void SyncDialog::buildUi() {
    setWindowTitle(tr("Compare and synchronize folders"));
    resize(1120, 680);

    auto *root = new QVBoxLayout(this);

    auto *directionGroup = new QGroupBox(tr("Folders"), this);
    auto *directionLayout = new QFormLayout(directionGroup);
    directionCombo_ = new QComboBox(directionGroup);
    directionCombo_->addItem(tr("This computer → Server"),
                             static_cast<int>(SyncDirection::LocalToRemote));
    directionCombo_->addItem(tr("Server → This computer"),
                             static_cast<int>(SyncDirection::RemoteToLocal));
    directionLayout->addRow(tr("Copy direction"), directionCombo_);
    sourceRootLabel_ = new QLabel(directionGroup);
    destinationRootLabel_ = new QLabel(directionGroup);
    for (QLabel *label : {sourceRootLabel_, destinationRootLabel_}) {
        // The server names the remote folder: show it as text, not markup.
        label->setTextFormat(Qt::PlainText);
        label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    }
    directionLayout->addRow(tr("Source"), sourceRootLabel_);
    directionLayout->addRow(tr("Destination"), destinationRootLabel_);
    root->addWidget(directionGroup);

    auto *filterGroup = new QGroupBox(tr("Filters"), this);
    auto *filterLayout = new QFormLayout(filterGroup);
    filterLayout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    auto *presetRow = new QWidget(filterGroup);
    auto *presetLayout = new QHBoxLayout(presetRow);
    presetLayout->setContentsMargins(0, 0, 0, 0);
    presetCombo_ = new QComboBox(presetRow);
    presetCombo_->setAccessibleName(tr("Saved filter"));
    savePresetButton_ = new QPushButton(tr("Save filter…"), presetRow);
    deletePresetButton_ = new QPushButton(tr("Delete filter"), presetRow);
    presetLayout->addWidget(presetCombo_, 1);
    presetLayout->addWidget(savePresetButton_);
    presetLayout->addWidget(deletePresetButton_);
    filterLayout->addRow(tr("Saved filter"), presetRow);
    openscpui::centerRowLabels(*filterLayout);

    const QString patternHelp =
        QLatin1Char('\n') +
        tr("The name of a folder covers everything in it.\n* stands for any "
           "text in a name, ? for one character, and ** also for the folders "
           "in between: photos/**/*.jpg\nUpper and lower case are different.");
    includeEdit_ = new QLineEdit(filterGroup);
    includeEdit_->setPlaceholderText(
        tr("Everything, or for example: *.jpg; photos"));
    includeEdit_->setToolTip(
        tr("Only what matches is compared. Separate several patterns with "
           "semicolons.") +
        patternHelp);
    filterLayout->addRow(tr("Include"), includeEdit_);

    excludeEdit_ = new QPlainTextEdit(filterGroup);
    excludeEdit_->setMaximumHeight(72);
    excludeEdit_->setPlaceholderText(
        tr("Nothing, or for example: *.tmp; backups"));
    excludeEdit_->setToolTip(
        tr("What matches is left out. Write one pattern per line, or separate "
           "them with semicolons.") +
        patternHelp);
    filterLayout->addRow(tr("Exclude"), excludeEdit_);

    auto *filterFlagsLayout = new QGridLayout;
    filterFlagsLayout->setHorizontalSpacing(20);
    includeHiddenCheck_ =
        new QCheckBox(tr("Include hidden files"), filterGroup);
    mirrorCheck_ =
        new QCheckBox(tr("Delete what the source does not have"), filterGroup);
    mirrorCheck_->setToolTip(
        tr("If this is off, what is only in the destination stays there."));
    // Kept out of the box's label, which the row is too narrow to show whole;
    // it sits under that label's text.
    auto *mirrorNote = new QLabel(
        tr("Deleting is permanent, so OpenSCP asks first."), filterGroup);
    mirrorNote->setForegroundRole(QPalette::PlaceholderText);
    mirrorNote->setIndent(
        style()->pixelMetric(QStyle::PM_IndicatorWidth, nullptr, mirrorCheck_) +
        style()->pixelMetric(QStyle::PM_CheckBoxLabelSpacing, nullptr,
                             mirrorCheck_));
    filterFlagsLayout->addWidget(includeHiddenCheck_, 0, 0);
    filterFlagsLayout->addWidget(mirrorCheck_, 0, 1);
    filterFlagsLayout->addWidget(mirrorNote, 1, 1);
    filterFlagsLayout->setColumnStretch(2, 1);
    filterLayout->addRow(QString(), filterFlagsLayout);
    root->addWidget(filterGroup);

    // macOS centers each form on its own. Both start at the left instead,
    // with their labels as wide, so their fields form one column; a label
    // keeps the side its platform puts it on.
    int labelWidth = 0;
    QList<QLabel *> labels;
    for (QFormLayout *form : {directionLayout, filterLayout}) {
        form->setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
        for (int row = 0; row < form->rowCount(); ++row) {
            QLayoutItem *item = form->itemAt(row, QFormLayout::LabelRole);
            auto *label =
                qobject_cast<QLabel *>(item ? item->widget() : nullptr);
            if (!label)
                continue;
            label->setAlignment(form->labelAlignment() | Qt::AlignVCenter);
            labels.push_back(label);
            labelWidth = std::max(labelWidth, label->sizeHint().width());
        }
    }
    for (QLabel *label : labels)
        label->setMinimumWidth(labelWidth);

    auto *previewActions = new QHBoxLayout;
    auto *selectAllButton = new QPushButton(tr("Select all changes"), this);
    auto *selectNoneButton = new QPushButton(tr("Select none"), this);
    checksumButton_ = new QPushButton(tr("Compare the contents…"), this);
    checksumButton_->setVisible(false);
    checksumButton_->setToolTip(
        tr("Compares files by their contents (SHA-256), not only by size and "
           "date.\nSelect some rows to compare only those."));
    previewActions->addWidget(selectAllButton);
    previewActions->addWidget(selectNoneButton);
    previewActions->addWidget(checksumButton_);
    previewActions->addStretch(1);
    root->addLayout(previewActions);

    comparisonModel_ = new SyncComparisonTableModel(this);
    sortProxy_ = new QSortFilterProxyModel(this);
    sortProxy_->setSourceModel(comparisonModel_);
    sortProxy_->setSortRole(Qt::UserRole);
    sortProxy_->setDynamicSortFilter(false);
    previewTable_ = new QTableView(this);
    previewTable_->setAccessibleName(windowTitle());
    previewTable_->setModel(sortProxy_);
    previewTable_->setAlternatingRowColors(true);
    previewTable_->setShowGrid(false);
    previewTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    previewTable_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    previewTable_->setSortingEnabled(true);
    previewTable_->sortByColumn(SyncComparisonTableModel::PathColumn,
                                Qt::AscendingOrder);
    previewTable_->verticalHeader()->setVisible(false);
    previewTable_->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft |
                                                           Qt::AlignVCenter);
    previewTable_->horizontalHeader()->setHighlightSections(false);
    previewTable_->horizontalHeader()->setSectionResizeMode(
        SyncComparisonTableModel::SourceColumn, QHeaderView::ResizeToContents);
    previewTable_->horizontalHeader()->setSectionResizeMode(
        SyncComparisonTableModel::DestinationColumn,
        QHeaderView::ResizeToContents);
    previewTable_->horizontalHeader()->setSectionResizeMode(
        SyncComparisonTableModel::ActionColumn, QHeaderView::ResizeToContents);
    openscpui::stretchColumns(previewTable_->horizontalHeader(),
                              {SyncComparisonTableModel::PathColumn,
                               SyncComparisonTableModel::ReasonColumn});
    root->addWidget(previewTable_, 1);

    buttonBox_ = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttonBox_->button(QDialogButtonBox::Ok)->setText(tr("Synchronize"));
    // Beside the button that does it.
    summaryLabel_ = new QLabel(this);
    summaryLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto *footer = new QHBoxLayout;
    footer->addWidget(summaryLabel_);
    footer->addWidget(buttonBox_, 1);
    root->addLayout(footer);

    rebuildTimer_ = new QTimer(this);
    rebuildTimer_->setSingleShot(true);
    rebuildTimer_->setInterval(180);
    connect(rebuildTimer_, &QTimer::timeout, this,
            &SyncDialog::rebuildComparison);

    connect(directionCombo_, &QComboBox::currentIndexChanged, this,
            [this](int) {
                if (!applyingControls_)
                    scheduleRebuild();
                updateRootLabels();
            });
    connect(includeEdit_, &QLineEdit::textEdited, this,
            [this](const QString &) {
                markPresetAsCustom();
                scheduleRebuild();
            });
    connect(excludeEdit_, &QPlainTextEdit::textChanged, this, [this] {
        if (applyingControls_)
            return;
        markPresetAsCustom();
        scheduleRebuild();
    });
    connect(includeHiddenCheck_, &QCheckBox::toggled, this, [this](bool) {
        if (applyingControls_)
            return;
        markPresetAsCustom();
        scheduleRebuild();
    });
    connect(mirrorCheck_, &QCheckBox::toggled, this, [this](bool) {
        if (!applyingControls_)
            scheduleRebuild();
    });
    connect(presetCombo_, &QComboBox::activated, this,
            &SyncDialog::applySelectedPreset);
    connect(presetCombo_, &QComboBox::currentIndexChanged, this, [this](int) {
        deletePresetButton_->setEnabled(presetCombo_->currentIndex() > 0);
    });
    connect(savePresetButton_, &QPushButton::clicked, this,
            &SyncDialog::saveCurrentPreset);
    connect(deletePresetButton_, &QPushButton::clicked, this,
            &SyncDialog::deleteCurrentPreset);
    connect(selectAllButton, &QPushButton::clicked, this,
            [this] { selectAllActionable(true); });
    connect(selectNoneButton, &QPushButton::clicked, this,
            [this] { selectAllActionable(false); });
    connect(checksumButton_, &QPushButton::clicked, this,
            &SyncDialog::requestChecksums);
    connect(buttonBox_, &QDialogButtonBox::accepted, this,
            &SyncDialog::acceptRequested);
    connect(buttonBox_, &QDialogButtonBox::rejected, this, &QDialog::reject);

    comparisonModel_->setSelectionChangedCallback([this] { updateSummary(); });
}

void SyncDialog::setSnapshots(QVector<SyncSnapshotEntry> localSnapshot,
                              QVector<SyncSnapshotEntry> remoteSnapshot) {
    localSnapshot_ = std::move(localSnapshot);
    remoteSnapshot_ = std::move(remoteSnapshot);
    rebuildComparison();
}

void SyncDialog::setScanCoverage(SyncScanCoverage coverage) {
    coverage_ = std::move(coverage);
    if (!localSnapshot_.isEmpty() || !remoteSnapshot_.isEmpty())
        rebuildComparison();
}

void SyncDialog::setRootPaths(const QString &localRoot,
                              const QString &remoteRoot) {
    localRoot_ = localRoot;
    remoteRoot_ = remoteRoot;
    updateRootLabels();
}

void SyncDialog::setChecksumAvailable(bool available) {
    checksumAvailable_ = available;
    checksumButton_->setVisible(available);
    checksumButton_->setEnabled(available && !checksumBusy_);
}

void SyncDialog::setChecksumBusy(bool busy) {
    checksumBusy_ = busy;
    checksumButton_->setEnabled(checksumAvailable_ && !busy);
    checksumButton_->setText(busy ? tr("Comparing the contents…")
                                  : tr("Compare the contents…"));
    if (buttonBox_ && buttonBox_->button(QDialogButtonBox::Ok)) {
        buttonBox_->button(QDialogButtonBox::Ok)
            ->setEnabled(!busy && !comparisonBusy_);
    }
}

SyncComparisonOptions SyncDialog::comparisonOptions() const {
    SyncComparisonOptions current = options_;
    if (!directionCombo_)
        return current;

    current.direction =
        static_cast<SyncDirection>(directionCombo_->currentData().toInt());
    current.includePatterns =
        SyncComparisonEngine::parsePatterns(includeEdit_->text());
    if (current.includePatterns.isEmpty())
        current.includePatterns.push_back(QStringLiteral("**"));
    current.excludePatterns =
        SyncComparisonEngine::parsePatterns(excludeEdit_->toPlainText());
    current.includeHidden = includeHiddenCheck_->isChecked();
    current.mirror = mirrorCheck_->isChecked();
    return current;
}

QVector<SyncComparisonItem> SyncDialog::comparisonItems() const {
    return comparisonModel_ ? comparisonModel_->items()
                            : QVector<SyncComparisonItem>{};
}

SyncExecutionPlan SyncDialog::executionPlan() const {
    return SyncComparisonEngine::makeExecutionPlan(
        comparisonItems(), comparisonOptions(), coverage_);
}

void SyncDialog::rebuildComparison() {
    rebuildTimer_->stop();
    syncOptionsFromControls();
    updateRootLabels();
    ++comparisonGeneration_;
    comparisonStopSource_.request_stop();
    if (localSnapshot_.isEmpty() && remoteSnapshot_.isEmpty()) {
        // Nothing to compare, so the empty preview is ready right away.
        applyComparison({});
        return;
    }

    // Comparing tens of thousands of entries takes longer than a frame, so it
    // runs off this thread and only the newest result reaches the preview.
    setComparisonBusy(true);
    comparisonStopSource_ = std::stop_source{};
    const std::stop_token stopToken = comparisonStopSource_.get_token();
    QPointer<SyncDialog> self(this);
    const quint64 generation = comparisonGeneration_;
    const QVector<SyncSnapshotEntry> local = localSnapshot_;
    const QVector<SyncSnapshotEntry> remote = remoteSnapshot_;
    const SyncComparisonOptions options = options_;
    const SyncScanCoverage coverage = coverage_;
    QThreadPool::globalInstance()->start([self, generation, local, remote,
                                          options, coverage, stopToken] {
        if (stopToken.stop_requested())
            return;
        QVector<SyncComparisonItem> items = SyncComparisonEngine::compare(
            local, remote, options, coverage, stopToken);
        // The token can change while compare() runs on this worker.
        // cppcheck-suppress identicalConditionAfterEarlyExit
        if (stopToken.stop_requested())
            return;
        QMetaObject::invokeMethod(
            qApp,
            [self, generation, stopToken, items = std::move(items)]() mutable {
                // Stop can be requested while this callback waits in the queue.
                // cppcheck-suppress identicalConditionAfterEarlyExit
                if (stopToken.stop_requested() || !self ||
                    generation != self->comparisonGeneration_)
                    return;
                self->applyComparison(std::move(items));
            },
            Qt::QueuedConnection);
    });
}

void SyncDialog::applyComparison(QVector<SyncComparisonItem> items) {
    comparisonModel_->setItems(std::move(items));
    setComparisonBusy(false);
    updateSummary();
}

void SyncDialog::setComparisonBusy(bool busy) {
    comparisonBusy_ = busy;
    if (buttonBox_ && buttonBox_->button(QDialogButtonBox::Ok)) {
        buttonBox_->button(QDialogButtonBox::Ok)
            ->setEnabled(!busy && !checksumBusy_);
    }
    if (busy && summaryLabel_)
        summaryLabel_->setText(tr("Comparing folders…"));
}

void SyncDialog::scheduleRebuild() {
    if (applyingControls_ || !rebuildTimer_)
        return;
    // Invalidate a result already in flight as soon as its options change.
    ++comparisonGeneration_;
    comparisonStopSource_.request_stop();
    setComparisonBusy(true);
    rebuildTimer_->start();
}

void SyncDialog::updateRootLabels() {
    if (!sourceRootLabel_ || !destinationRootLabel_ || !directionCombo_)
        return;
    const SyncDirection direction =
        static_cast<SyncDirection>(directionCombo_->currentData().toInt());
    const QString local = localRoot_.isEmpty()
                              ? tr("(current folder of this computer)")
                              : localRoot_;
    const QString remote = remoteRoot_.isEmpty()
                               ? tr("(current folder of the server)")
                               : remoteRoot_;
    const QString source =
        direction == SyncDirection::LocalToRemote ? local : remote;
    const QString destination =
        direction == SyncDirection::LocalToRemote ? remote : local;
    sourceRootLabel_->setText(source);
    sourceRootLabel_->setToolTip(
        Qt::convertFromPlainText(source, Qt::WhiteSpacePre));
    destinationRootLabel_->setText(destination);
    destinationRootLabel_->setToolTip(
        Qt::convertFromPlainText(destination, Qt::WhiteSpacePre));
}

void SyncDialog::updateSummary() {
    if (!summaryLabel_ || !comparisonModel_)
        return;

    qsizetype copies = 0;
    qsizetype newFolders = 0;
    qsizetype deletions = 0;
    qsizetype conflicts = 0;
    qsizetype skipped = 0;
    quint64 knownBytes = 0;
    qsizetype unknownSizes = 0;
    for (const SyncComparisonItem &item : comparisonModel_->items()) {
        if (item.action == SyncAction::Conflict)
            ++conflicts;
        else if (item.action == SyncAction::Unknown)
            ++skipped;
        if (!item.selected || !isSyncActionable(item.action))
            continue;
        if (item.action == SyncAction::CreateDirectory) {
            ++newFolders;
            continue;
        }
        if (item.action != SyncAction::Copy) {
            ++deletions;
            continue;
        }
        ++copies;
        if (!item.source || !item.source->size) {
            ++unknownSizes;
        } else if (*item.source->size >
                   std::numeric_limits<quint64>::max() - knownBytes) {
            knownBytes = std::numeric_limits<quint64>::max();
        } else {
            knownBytes += *item.source->size;
        }
    }

    QStringList parts;
    if (copies > 0) {
        parts << tr("%n files to copy", nullptr, pluralCount(copies));
        if (unknownSizes == 0)
            parts << formatByteSize(knownBytes);
        else if (knownBytes > 0)
            parts << tr("more than %1").arg(formatByteSize(knownBytes));
    }
    if (newFolders > 0)
        parts << tr("%n folders to create", nullptr, pluralCount(newFolders));
    if (deletions > 0)
        parts << tr("%n items to delete", nullptr, pluralCount(deletions));
    if (parts.isEmpty())
        parts << tr("Nothing to synchronize");
    if (conflicts > 0)
        parts << tr("%n conflicts", nullptr, pluralCount(conflicts));
    if (skipped > 0)
        parts << tr("%n skipped", nullptr, pluralCount(skipped));
    summaryLabel_->setText(parts.join(QStringLiteral(", ")));
}

void SyncDialog::syncOptionsFromControls() {
    options_ = comparisonOptions();
}

void SyncDialog::applyOptionsToControls() {
    if (!directionCombo_)
        return;

    applyingControls_ = true;
    const int directionIndex =
        directionCombo_->findData(static_cast<int>(options_.direction));
    directionCombo_->setCurrentIndex(directionIndex >= 0 ? directionIndex : 0);
    includeEdit_->setText(
        includeFieldText(options_.includePatterns.join(QStringLiteral("; "))));
    excludeEdit_->setPlainText(
        options_.excludePatterns.join(QLatin1Char('\n')));
    includeHiddenCheck_->setChecked(options_.includeHidden);
    mirrorCheck_->setChecked(options_.mirror);
    applyingControls_ = false;
    updateRootLabels();
}

void SyncDialog::loadPresets() {
    applyingControls_ = true;
    presetCombo_->clear();
    presetCombo_->addItem(tr("None"));

    openscpui::AppSettings settings;
    const QVariantList presets =
        settings
            .value(QString::fromLatin1(
                openscpui::settingskeys::kSyncFilterPresets))
            .toList();
    for (const QVariant &value : presets) {
        const QVariantMap preset = value.toMap();
        const QString name = preset.value(QStringLiteral("name")).toString();
        if (!name.trimmed().isEmpty())
            presetCombo_->addItem(name, preset);
    }
    presetCombo_->setCurrentIndex(0);
    deletePresetButton_->setEnabled(false);
    applyingControls_ = false;
}

void SyncDialog::saveCurrentPreset() {
    bool accepted = false;
    QString defaultName;
    if (presetCombo_->currentIndex() > 0)
        defaultName = presetCombo_->currentText();
    const QString name =
        QInputDialog::getText(this, tr("Save filter"), tr("Name"),
                              QLineEdit::Normal, defaultName, &accepted)
            .trimmed();
    if (!accepted || name.isEmpty())
        return;

    QVariantMap saved;
    saved.insert(QStringLiteral("name"), name);
    saved.insert(QStringLiteral("include"), includeEdit_->text());
    saved.insert(QStringLiteral("exclude"), excludeEdit_->toPlainText());
    saved.insert(QStringLiteral("hidden"), includeHiddenCheck_->isChecked());

    openscpui::AppSettings settings;
    QVariantList presets = settings
                               .value(QString::fromLatin1(
                                   openscpui::settingskeys::kSyncFilterPresets))
                               .toList();
    bool replaced = false;
    for (QVariant &value : presets) {
        const QVariantMap existing = value.toMap();
        if (existing.value(QStringLiteral("name"))
                .toString()
                .compare(name, Qt::CaseInsensitive) == 0) {
            value = saved;
            replaced = true;
            break;
        }
    }
    if (!replaced)
        presets.push_back(saved);
    settings.setValue(
        QString::fromLatin1(openscpui::settingskeys::kSyncFilterPresets),
        presets);

    loadPresets();
    const int savedIndex = presetCombo_->findText(
        name, Qt::MatchFixedString | Qt::MatchCaseSensitive);
    if (savedIndex >= 0)
        presetCombo_->setCurrentIndex(savedIndex);
}

void SyncDialog::deleteCurrentPreset() {
    if (presetCombo_->currentIndex() <= 0)
        return;
    const QString name = presetCombo_->currentText();
    if (!UiAlerts::confirm(this, QMessageBox::NoIcon, tr("Delete filter"),
                           tr("Delete the filter “%1”?").arg(name),
                           tr("Delete"))) {
        return;
    }

    openscpui::AppSettings settings;
    QVariantList presets = settings
                               .value(QString::fromLatin1(
                                   openscpui::settingskeys::kSyncFilterPresets))
                               .toList();
    for (qsizetype index = presets.size(); index-- > 0;) {
        if (presets.at(index)
                .toMap()
                .value(QStringLiteral("name"))
                .toString()
                .compare(name, Qt::CaseInsensitive) == 0) {
            presets.removeAt(index);
        }
    }
    settings.setValue(
        QString::fromLatin1(openscpui::settingskeys::kSyncFilterPresets),
        presets);
    loadPresets();
}

void SyncDialog::applySelectedPreset(int index) {
    if (index <= 0)
        return;
    const QVariantMap preset = presetCombo_->itemData(index).toMap();
    if (preset.isEmpty())
        return;

    applyingControls_ = true;
    includeEdit_->setText(
        includeFieldText(preset.value(QStringLiteral("include")).toString()));
    excludeEdit_->setPlainText(
        preset.value(QStringLiteral("exclude")).toString());
    includeHiddenCheck_->setChecked(
        preset.value(QStringLiteral("hidden"), false).toBool());
    applyingControls_ = false;
    rebuildComparison();
}

void SyncDialog::markPresetAsCustom() {
    if (!presetCombo_ || applyingControls_ ||
        presetCombo_->currentIndex() == 0) {
        return;
    }
    applyingControls_ = true;
    presetCombo_->setCurrentIndex(0);
    applyingControls_ = false;
}

void SyncDialog::selectAllActionable(bool selected) {
    comparisonModel_->setAllActionable(selected);
}

void SyncDialog::requestChecksums() {
    QSet<QString> paths;
    const QModelIndexList selectedRows =
        openscpui::selectedRows(*previewTable_);
    for (const QModelIndex &proxyIndex : selectedRows) {
        const QModelIndex sourceIndex = sortProxy_->mapToSource(proxyIndex);
        if (!sourceIndex.isValid() ||
            sourceIndex.row() >= comparisonModel_->items().size()) {
            continue;
        }
        const SyncComparisonItem &item =
            comparisonModel_->items().at(sourceIndex.row());
        if (item.source && item.destination &&
            item.source->type == SyncEntryType::File &&
            item.destination->type == SyncEntryType::File) {
            paths.insert(item.relativePath);
        }
    }

    if (paths.isEmpty()) {
        for (const SyncComparisonItem &item : comparisonModel_->items()) {
            if (item.source && item.destination &&
                item.source->type == SyncEntryType::File &&
                item.destination->type == SyncEntryType::File) {
                paths.insert(item.relativePath);
            }
        }
    }
    if (!paths.isEmpty()) {
        QStringList sortedPaths = paths.values();
        std::sort(sortedPaths.begin(), sortedPaths.end());
        emit checksumRequested(sortedPaths);
    }
}

void SyncDialog::acceptRequested() {
    if (checksumBusy_ || comparisonBusy_ || rebuildTimer_->isActive())
        return;
    const SyncExecutionPlan plan = executionPlan();
    if (plan.empty()) {
        UiAlerts::information(
            this, tr("Nothing to synchronize"),
            tr("Select at least one change in the “Action” column."));
        return;
    }

    if (plan.requiresMirrorConfirmation &&
        !UiAlerts::confirm(
            this, QMessageBox::Warning, tr("Delete at the destination"),
            tr("Permanently delete %n items at the destination?\n\nThey do not "
               "exist in the source. The preview shows which ones they are.",
               nullptr, pluralCount(plan.deletes.size())),
            tr("Delete and synchronize"))) {
        return;
    }

    QDialog::accept();
}
