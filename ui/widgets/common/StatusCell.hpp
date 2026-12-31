// A part of the status bar: a text after its icon, if it has one, and, dimmed,
// the time when it happened.
#pragma once

#include <QIcon>
#include <QString>
#include <QWidget>

class QLabel;

namespace openscpui {

class ElidedLabel;

class StatusCell final : public QWidget {
    public:
    // Divided, a line sets it apart from the one before.
    StatusCell(bool divided, QWidget *parent);
    // Whoever points at the text reads `detail` as well.
    void setContent(const QIcon &icon, const QString &text,
                    const QString &time = {}, const QString &detail = {});
    // Leaves the content out, for as long as it is told somewhere else.
    void setBlank(bool blank);
    // Shows this message instead, until it is empty.
    void cover(const QString &message);
    // Leaves room for this text, so one that changes does not move the rest.
    void reserve(const QString &longest);

    protected:
    void paintEvent(QPaintEvent *event) override;

    private:
    void refresh();
    bool showsIcon() const;

    QIcon icon_;
    QString text_;
    QString detail_;
    QString message_;
    bool blank_ = false;
    ElidedLabel *textLabel_ = nullptr;
    QLabel *timeLabel_ = nullptr;
    const bool divided_;
};

} // namespace openscpui
