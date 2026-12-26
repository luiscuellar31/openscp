#pragma once

#include <QMessageBox>

class QProgressDialog;
class QString;
class QWidget;

namespace UiAlerts {
void configure(QMessageBox &box, Qt::WindowModality modality = Qt::WindowModal);

// The first line is the message, and the others explain it below.
void setText(QMessageBox &box, const QString &text);

void information(QWidget *parent, const QString &title, const QString &text);
void warning(QWidget *parent, const QString &title, const QString &text);
void critical(QWidget *parent, const QString &title, const QString &text);

// Asks before doing something. One button names it, `action`; the other one,
// "Cancel" or `otherwise`, is the one that Enter and Esc choose.
[[nodiscard]] bool confirm(QWidget *parent, QMessageBox::Icon icon,
                           const QString &title, const QString &text,
                           const QString &action,
                           const QString &otherwise = {});

// Makes a progress dialog show its label as written: the label names remote
// paths, and a server could word one as markup.
void showLabelAsText(QProgressDialog &dialog);
} // namespace UiAlerts
