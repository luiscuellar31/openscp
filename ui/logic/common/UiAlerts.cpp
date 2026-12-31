#include "logic/common/UiAlerts.hpp"

#include <QFontMetrics>
#include <QLabel>
#include <QMargins>
#include <QProgressDialog>
#include <QPushButton>
#include <QStyle>

namespace UiAlerts {
namespace {
void show(QWidget *parent, QMessageBox::Icon icon, const QString &title,
          const QString &text) {
    QMessageBox box(parent);
    configure(box);
    box.setIcon(icon);
    box.setWindowTitle(title);
    setText(box, text);
    box.exec();
}
} // namespace

void configure(QMessageBox &box, Qt::WindowModality modality) {
    box.setTextFormat(Qt::PlainText);
    box.setWindowModality(modality);
}

void setText(QMessageBox &box, const QString &text) {
    const qsizetype end = text.indexOf(QLatin1Char('\n'));
    const QString details = end < 0 ? QString() : text.mid(end).trimmed();
    box.setText(text.left(end));
    box.setInformativeText(details);
    const auto labels = box.findChildren<QLabel *>();
    for (QLabel *label : labels) {
        // Older versions of Qt leave the details out of the format of the box,
        // and a server could word a name or an error in them as markup.
        label->setTextFormat(Qt::PlainText);
        if (details.isEmpty() || label->text() != details)
            continue;
        // The box is only as wide as its message, too little for a path.
        constexpr int kReadableChars = 56;
        const QFontMetrics metrics = label->fontMetrics();
        const QMargins around = label->contentsMargins();
        label->setMinimumWidth(
            qMin(metrics.size(0, details).width() + 1,
                 kReadableChars * metrics.averageCharWidth()) +
            around.left() + around.right());
#ifdef Q_OS_MACOS
        // Without an icon, the buttons would touch the last line.
        label->setContentsMargins(around + QMargins(0, 0, 0, 8));
#endif
    }
}

void information(QWidget *parent, const QString &title, const QString &text) {
    show(parent, QMessageBox::Information, title, text);
}

void warning(QWidget *parent, const QString &title, const QString &text) {
    show(parent, QMessageBox::Warning, title, text);
}

void critical(QWidget *parent, const QString &title, const QString &text) {
    show(parent, QMessageBox::Critical, title, text);
}

bool confirm(QWidget *parent, QMessageBox::Icon icon, const QString &title,
             const QString &text, const QString &action,
             const QString &otherwise) {
    QMessageBox box(parent);
    configure(box);
    box.setIcon(icon);
    box.setWindowTitle(title);
    setText(box, text);
    box.addButton(QMessageBox::Yes)->setText(action);
    const auto leave =
        otherwise.isEmpty() ? QMessageBox::Cancel : QMessageBox::No;
    QPushButton *stay = box.addButton(leave);
    if (!otherwise.isEmpty())
        stay->setText(otherwise);
    box.setDefaultButton(stay);
    return box.exec() == QMessageBox::Yes;
}

void showLabelAsText(QProgressDialog &dialog) {
    auto *label = new QLabel(dialog.labelText(), &dialog);
    label->setTextFormat(Qt::PlainText);
    // Aligned as the dialog aligns its own label: centered on Windows.
    label->setAlignment(Qt::Alignment(dialog.style()->styleHint(
        QStyle::SH_ProgressDialog_TextLabelAlignment, nullptr, &dialog)));
    dialog.setLabel(label);
}
} // namespace UiAlerts
