// Checkbox UI for user/group/others permissions.
#include "widgets/dialogs/PermissionsDialog.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QGridLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>

PermissionsDialog::PermissionsDialog(const QString &path, bool isDirectory,
                                     QWidget *parent)
    : QDialog(parent) {
    setWindowTitle(tr("Change permissions"));
    auto *outer = new QVBoxLayout(this);
    auto *pathLabel = new QLabel(path, this);
    pathLabel->setTextFormat(Qt::PlainText);
    pathLabel->setWordWrap(true);
    outer->addWidget(pathLabel);
    auto *lay = new QGridLayout;
    outer->addLayout(lay);
    const QString classes[]{tr("Owner"), tr("Group"), tr("Others")};
    const QString rights[]{tr("Read"), tr("Write"), tr("Execute")};
    for (int column = 0; column < 3; ++column)
        lay->addWidget(new QLabel(classes[column]), 0, column + 1);
    for (int row = 0; row < 3; ++row) {
        lay->addWidget(new QLabel(rights[row]), row + 1, 0);
        for (int column = 0; column < 3; ++column) {
            auto *box = new QCheckBox(this);
            // Its label is split between its row and its column.
            box->setAccessibleName(
                QStringLiteral("%1: %2").arg(classes[column], rights[row]));
            connect(box, &QCheckBox::toggled, this,
                    &PermissionsDialog::updateOctalPreviewAndPreset);
            lay->addWidget(box, row + 1, column + 1);
            boxes_[column * 3 + row] = box;
        }
    }

    auto *presetLabel = new QLabel(tr("Common choices"));
    lay->addWidget(presetLabel, 4, 0);
    presets_ = new QComboBox(this);
    presets_->addItem(tr("Custom"), -1);
    if (isDirectory) {
        presets_->addItem(tr("Normal folder (755)"), 0755);
        presets_->addItem(tr("Private folder (700)"), 0700);
        presets_->addItem(tr("Shared folder (775)"), 0775);
    } else {
        presets_->addItem(tr("Normal file (644)"), 0644);
        presets_->addItem(tr("Program (755)"), 0755);
        presets_->addItem(tr("Private file (600)"), 0600);
        presets_->addItem(tr("Shared file (664)"), 0664);
    }
    presetLabel->setBuddy(presets_);
    lay->addWidget(presets_, 4, 1, 1, 3);

    octalPreview_ = new QLabel(this);
    lay->addWidget(octalPreview_, 5, 0, 1, 4);

    recursive_ = new QCheckBox(tr("Also apply to everything inside"), this);
    recursive_->setVisible(isDirectory);
    lay->addWidget(recursive_, 6, 0, 1, 4);

    auto *dialogButtons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    // Says what accepting does; it still closes the dialog, as OK did.
    dialogButtons->button(QDialogButtonBox::Ok)->setText(tr("Apply"));
    lay->addWidget(dialogButtons, 7, 0, 1, 4);
    connect(dialogButtons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(dialogButtons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    connect(presets_, &QComboBox::currentIndexChanged, this, [this](int) {
        const QVariant v = presets_->currentData();
        if (!v.isValid())
            return;
        const int presetMode = v.toInt();
        if (presetMode < 0)
            return;
        setMode(static_cast<unsigned int>(presetMode));
    });

    updateOctalPreviewAndPreset();
}

void PermissionsDialog::setMode(unsigned int modeValue) {
    for (int bit = 0; bit < 9; ++bit) {
        const QSignalBlocker guard(boxes_[bit]);
        boxes_[bit]->setChecked(modeValue & (0400u >> bit));
    }
    updateOctalPreviewAndPreset();
}

unsigned int PermissionsDialog::mode() const {
    unsigned int modeValue = 0;
    for (int bit = 0; bit < 9; ++bit) {
        if (boxes_[bit]->isChecked())
            modeValue |= 0400u >> bit;
    }
    return modeValue;
}

bool PermissionsDialog::recursive() const {
    return recursive_->isChecked();
}

void PermissionsDialog::updateOctalPreviewAndPreset() {
    const unsigned int modeValue = mode();
    if (octalPreview_) {
        octalPreview_->setText(
            tr("In numbers: %1")
                .arg(QString("%1").arg(modeValue, 3, 8, QLatin1Char('0'))));
    }
    if (presets_) {
        const int presetIndex = presets_->findData(static_cast<int>(modeValue));
        const QSignalBlocker guard(presets_);
        presets_->setCurrentIndex(presetIndex >= 0 ? presetIndex : 0);
    }
}
