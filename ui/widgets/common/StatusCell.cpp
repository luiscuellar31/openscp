#include "widgets/common/StatusCell.hpp"

#include "widgets/common/Appearance.hpp"
#include "widgets/common/ElidedLabel.hpp"

#include <QHBoxLayout>
#include <QPainter>

namespace openscpui {
namespace {

constexpr int kIconSize = 16;
// The status bar leaves these before its first widget.
constexpr int kBarMargin = 2;

} // namespace

StatusCell::StatusCell(bool divided, QWidget *parent)
    : QWidget(parent), divided_(divided) {
    auto *line = new QHBoxLayout(this);
    line->setSpacing(kEdge);
    // The end of a name, which has its extension, says as much as its start.
    textLabel_ = new ElidedLabel(Qt::ElideMiddle, this);
    textLabel_->setFont(smallFont());
    line->addWidget(textLabel_);
    timeLabel_ = new QLabel(this);
    timeLabel_->setFont(smallFont());
    timeLabel_->setForegroundRole(QPalette::PlaceholderText);
    line->addWidget(timeLabel_);
    if (!divided)
        line->addStretch(1);
    setMinimumHeight(22);
    refresh();
}

void StatusCell::setContent(const QIcon &icon, const QString &text,
                            const QString &time, const QString &detail) {
    icon_ = icon;
    text_ = text;
    detail_ = detail;
    timeLabel_->setText(time);
    refresh();
}

void StatusCell::setBlank(bool blank) {
    blank_ = blank;
    refresh();
}

void StatusCell::cover(const QString &message) {
    message_ = message.simplified();
    refresh();
}

void StatusCell::reserve(const QString &longest) {
    textLabel_->setMinimumWidth(
        textLabel_->fontMetrics().horizontalAdvance(longest));
}

bool StatusCell::showsIcon() const {
    return message_.isEmpty() && !blank_ && !icon_.isNull();
}

void StatusCell::refresh() {
    const bool covered = blank_ || !message_.isEmpty();
    textLabel_->setText(covered ? message_ : text_);
    // Without one of its own, the label shows its text when it is cut.
    textLabel_->setToolTip(
        covered || detail_.isEmpty()
            ? QString()
            : Qt::convertFromPlainText(text_ + QLatin1Char('\n') + detail_));
    textLabel_->setAccessibleDescription(covered ? QString() : detail_);
    timeLabel_->setVisible(!covered && !timeLabel_->text().isEmpty());
    const int left = divided_ ? kEdge : kEdge - kBarMargin;
    layout()->setContentsMargins(
        left + (showsIcon() ? kIconSize + kIconGap : 0), 0, kEdge, 0);
    update();
}

void StatusCell::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    if (divided_)
        painter.fillRect(0, 3, 1, height() - 6, lineColor(palette()));
    if (showsIcon())
        icon_.paint(&painter,
                    QRect(divided_ ? kEdge : kEdge - kBarMargin,
                          (height() - kIconSize) / 2, kIconSize, kIconSize));
}

} // namespace openscpui
