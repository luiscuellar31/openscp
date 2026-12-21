// Simple dialog to edit permissions (POSIX mode) and mark recursive
// application.
#pragma once
#include <QDialog>

class QCheckBox;
class QLabel;
class QComboBox;

class PermissionsDialog : public QDialog {
    Q_OBJECT
    public:
    // `path` is what gets the permissions; the dialog shows it.
    explicit PermissionsDialog(const QString &path, QWidget *parent = nullptr);
    void setMode(unsigned int mode);
    unsigned int mode() const;
    bool recursive() const;

    private:
    void updateOctalPreviewAndPreset();

    // In the order of the mode's bits, from the user's Read, 0400, to the
    // others' Execute, 0001.
    QCheckBox *boxes_[9] = {};
    QCheckBox *recursive_ = nullptr;
    QLabel *octalPreview_ = nullptr;
    QComboBox *presets_ = nullptr;
};
