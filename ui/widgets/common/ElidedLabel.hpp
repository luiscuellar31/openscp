// A label that shows as much of its text as fits. Screen readers get all of
// it, and so does whoever points at it.
#pragma once

#include <QLabel>

namespace openscpui {

class ElidedLabel final : public QLabel {
    public:
    explicit ElidedLabel(Qt::TextElideMode mode, QWidget *parent = nullptr);
    QSize minimumSizeHint() const override;

    protected:
    bool event(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;

    private:
    QString shownText() const;

    const Qt::TextElideMode mode_;
};

} // namespace openscpui
