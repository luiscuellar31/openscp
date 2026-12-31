#include "widgets/common/KeyboardFocusIndicator.hpp"

#include "widgets/common/InputModalityTracker.hpp"

#include <QAbstractScrollArea>
#include <QEvent>
#include <QPainter>
#include <QScrollBar>
#include <QStyle>
#include <QVariant>

namespace {

constexpr auto FocusIndicatorObjectName = "keyboardFocusIndicator";

} // namespace

namespace openscpui {

KeyboardFocusIndicator::KeyboardFocusIndicator(QWidget *target)
    : QWidget(target), target_(target) {
    target_->setAttribute(Qt::WA_MacShowFocusRect, false);
    setObjectName(QString::fromLatin1(FocusIndicatorObjectName));
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setAttribute(Qt::WA_NoSystemBackground);
    setAttribute(Qt::WA_TranslucentBackground);
    setFocusPolicy(Qt::NoFocus);
    target_->setProperty("keyboardFocusVisible", false);
    target_->installEventFilter(this);
    // A list puts them over the outline each time it lays them out.
    if (const auto *list = qobject_cast<QAbstractScrollArea *>(target_)) {
        for (const QScrollBar *bar :
             {list->horizontalScrollBar(), list->verticalScrollBar()})
            bar->parentWidget()->installEventFilter(this);
    }
    if (InputModalityTracker *tracker = inputModalityTracker()) {
        connect(tracker, &InputModalityTracker::modalityChanged, this,
                [this](InputModality modality) {
                    if (target_->hasFocus()) {
                        setKeyboardFocusVisible(modality ==
                                                InputModality::Keyboard);
                    }
                });
    }
    hide();
}

void KeyboardFocusIndicator::setKeyboardFocusVisible(bool visible) {
    target_->setProperty("keyboardFocusVisible", visible);
    if (!visible) {
        hide();
        return;
    }

    setGeometry(target_->rect());
    show();
    raise();
    update();
}

bool KeyboardFocusIndicator::eventFilter(QObject *watched, QEvent *event) {
    if (watched != target_) {
        if (event->type() == QEvent::ZOrderChange && isVisible())
            raise();
        return QWidget::eventFilter(watched, event);
    }

    if (event->type() == QEvent::FocusIn) {
        const InputModalityTracker *tracker = inputModalityTracker();
        setKeyboardFocusVisible(tracker && tracker->isKeyboardActive());
    } else if (event->type() == QEvent::FocusOut) {
        setKeyboardFocusVisible(false);
    } else if (event->type() == QEvent::Resize ||
               event->type() == QEvent::Show) {
        setGeometry(target_->rect());
        if (isVisible())
            raise();
    }
    return QWidget::eventFilter(watched, event);
}

void KeyboardFocusIndicator::paintEvent(QPaintEvent *) {
    if (width() < 3 || height() < 3)
        return;

    const auto group = isActiveWindow() ? QPalette::Active : QPalette::Inactive;
    QColor outline = palette().color(group, QPalette::Highlight);
    if (!outline.isValid())
        outline = palette().color(group, QPalette::WindowText);

    const qreal penWidth = qMax(
        2, style()->pixelMetric(QStyle::PM_DefaultFrameWidth, nullptr, this));
    const qreal inset = penWidth / 2.0;
    const QRectF outlineRect =
        QRectF(rect()).adjusted(inset, inset, -inset, -inset);

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(outline, penWidth));
    painter.drawRoundedRect(outlineRect, 3.0, 3.0);
}

} // namespace openscpui
