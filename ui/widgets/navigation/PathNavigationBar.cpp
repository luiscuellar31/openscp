#include "widgets/navigation/PathNavigationBar.hpp"

#include "widgets/common/InputModalityTracker.hpp"

#include <QAction>
#include <QClipboard>
#include <QDir>
#include <QEvent>
#include <QFocusEvent>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPoint>
#include <QSizePolicy>
#include <QStyleOptionFocusRect>
#include <QStyleOptionFrame>
#include <QTextDocument>
#include <QToolButton>

namespace {

class PathLineEdit final : public QLineEdit {
    public:
    using QLineEdit::QLineEdit;

    void setKeyboardFocusVisible(bool visible) {
        if (keyboardFocusVisible_ == visible)
            return;
        keyboardFocusVisible_ = visible;
        setProperty("keyboardFocusVisible", visible);
        update();
    }

    protected:
    void paintEvent(QPaintEvent *event) override {
        QLineEdit::paintEvent(event);
        markHiddenEnds();
        if (!keyboardFocusVisible_)
            return;

        QStyleOptionFocusRect option;
        option.initFrom(this);
        option.rect = rect().adjusted(1, 1, -1, -1);
        option.state |= QStyle::State_KeyboardFocusChange;
        option.backgroundColor = palette().color(QPalette::Base);

        QPainter painter(this);
        style()->drawPrimitive(QStyle::PE_FrameFocusRect, &option, &painter,
                               this);
    }

    private:
    // A path too long for the field scrolls with no sign of the part out of
    // view, which this marks with an ellipsis at each end that is cut. The
    // text stays whole, for screen readers and for clicks on its folders.
    void markHiddenEnds() {
        const QString shown = text();
        if (shown.isEmpty())
            return;
        QStyleOptionFrame option;
        initStyleOption(&option);
        // Where QLineEdit draws text: inside its frame and text margins, and
        // beside the buttons at its ends, such as the favorite star.
        QRect area =
            style()
                ->subElementRect(QStyle::SE_LineEditContents, &option, this)
                .marginsRemoved(textMargins());
        for (const QToolButton *button : findChildren<QToolButton *>(
                 QString(), Qt::FindDirectChildrenOnly)) {
            if (button->isHidden())
                continue;
            if (button->geometry().center().x() > area.center().x())
                area.setRight(qMin(area.right(), button->x() - 1));
            else
                area.setLeft(qMax(area.left(), button->geometry().right() + 1));
        }
        const QFontMetrics metrics = fontMetrics();
        const int textWidth = metrics.horizontalAdvance(shown);
        // QLineEdit keeps two pixels between its text and each side.
        if (textWidth <= area.width() - 4)
            return;

        // The caret's rectangle spans the text's line; QRect::center() would
        // round its middle a pixel to the left.
        const QRect line = cursorRect();
        const int textStart =
            qRound(QRectF(line).center().x()) -
            metrics.horizontalAdvance(shown.left(cursorPosition()));
        const auto xAt = [&](qsizetype index) {
            return textStart + metrics.horizontalAdvance(shown.left(index));
        };
        const QString ellipsis(QChar(0x2026));
        const int markWidth = metrics.horizontalAdvance(ellipsis) + 4;
        const bool startHidden = textStart < area.left();
        const bool endHidden = textStart + textWidth > area.right() + 1;
        QPainter painter(this);
        painter.setPen(palette().color(QPalette::Text));
        // Each mark covers the letters it cuts, up to the next whole one,
        // and sits against it. The field gives the closest one; measuring from
        // the end of the path would take longer the longer the path is.
        const auto closestTo = [&](int x) -> qsizetype {
            return cursorPositionAt(QPoint(x, line.center().y()));
        };
        if (startHidden || !endHidden) {
            qsizetype first = closestTo(area.left() + markWidth);
            while (first < shown.size() && xAt(first) < area.left() + markWidth)
                ++first;
            const QRect box(area.left(), line.top(), xAt(first) - area.left(),
                            line.height());
            painter.fillRect(box, palette().brush(QPalette::Base));
            painter.drawText(box, Qt::AlignRight | Qt::AlignVCenter, ellipsis);
        }
        if (endHidden) {
            qsizetype last = closestTo(area.right() + 1 - markWidth);
            while (last > 0 && xAt(last) > area.right() + 1 - markWidth)
                --last;
            const QRect box(xAt(last), line.top(), area.right() + 1 - xAt(last),
                            line.height());
            painter.fillRect(box, palette().brush(QPalette::Base));
            painter.drawText(box, Qt::AlignLeft | Qt::AlignVCenter, ellipsis);
        }
    }

    bool keyboardFocusVisible_ = false;
};

} // namespace

namespace openscpui {

PathNavigationBar::PathNavigationBar(PathFlavor flavor,
                                     const QString &initialPath,
                                     QWidget *parent)
    : QWidget(parent), flavor_(flavor) {
    setObjectName(QStringLiteral("pathNavigationBar"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    // Among the buttons of its panel, which have no room around them.
    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(5, 0, 5, 0);

    display_ = new PathLineEdit(this);
    display_->setObjectName(QStringLiteral("pathDisplay"));
    display_->setReadOnly(true);
    display_->setFocusPolicy(Qt::StrongFocus);
    setFocusProxy(display_);
    display_->setAttribute(Qt::WA_MacShowFocusRect, false);
    display_->setMouseTracking(true);
    display_->setAccessibleName(tr("Current folder path"));
    defaultToolTip_ = tr("Click the path or press %1 to go to another folder.")
                          .arg(QKeySequence(QKeySequence::Open)
                                   .toString(QKeySequence::NativeText));
    display_->setToolTip(defaultToolTip_);
    display_->installEventFilter(this);
    if (InputModalityTracker *tracker = inputModalityTracker()) {
        connect(tracker, &InputModalityTracker::modalityChanged, this,
                [this](InputModality modality) {
                    if (display_->hasFocus()) {
                        setKeyboardFocusVisible(modality ==
                                                InputModality::Keyboard);
                    }
                });
    }
    layout->addWidget(display_);

    setPath(initialPath);
}

void PathNavigationBar::setPath(const QString &path) {
    committedPath_ = path;
    rebuildDisplay();
}

void PathNavigationBar::setPathFlavor(PathFlavor flavor) {
    if (flavor_ == flavor)
        return;
    flavor_ = flavor;
    rebuildDisplay();
}

void PathNavigationBar::requestOpenDialog() {
    emit openDialogRequested();
}

void PathNavigationBar::addTrailingAction(QAction *action) {
    display_->addAction(action, QLineEdit::TrailingPosition);
}

bool PathNavigationBar::eventFilter(QObject *watched, QEvent *event) {
    if (watched != display_)
        return QWidget::eventFilter(watched, event);

    if (event->type() == QEvent::FocusIn) {
        const auto *focusEvent = static_cast<QFocusEvent *>(event);
        const InputModalityTracker *tracker = inputModalityTracker();
        const bool keyboardInput = tracker && tracker->isKeyboardActive();
        setKeyboardFocusVisible(keyboardInput);
        if (keyboardInput || focusEvent->reason() == Qt::ShortcutFocusReason) {
            focusedSegment_ = segments_.isEmpty() ? -1 : segments_.size() - 1;
            updateSegmentPresentation(focusedSegment_, false);
        }
    } else if (event->type() == QEvent::FocusOut) {
        setKeyboardFocusVisible(false);
        if (hoveredSegment_ < 0)
            updateSegmentPresentation(-1, false);
    } else if (event->type() == QEvent::KeyPress) {
        auto *keyEvent = static_cast<QKeyEvent *>(event);
        if (segments_.isEmpty())
            return QWidget::eventFilter(watched, event);
        if (keyEvent->key() == Qt::Key_Left) {
            focusedSegment_ = qMax<qsizetype>(0, focusedSegment_ - 1);
            updateSegmentPresentation(focusedSegment_, false);
            return true;
        }
        if (keyEvent->key() == Qt::Key_Right) {
            focusedSegment_ =
                qMin<qsizetype>(segments_.size() - 1, focusedSegment_ + 1);
            updateSegmentPresentation(focusedSegment_, false);
            return true;
        }
        if (keyEvent->key() == Qt::Key_Home) {
            focusedSegment_ = 0;
            updateSegmentPresentation(focusedSegment_, false);
            return true;
        }
        if (keyEvent->key() == Qt::Key_End) {
            focusedSegment_ = segments_.size() - 1;
            updateSegmentPresentation(focusedSegment_, false);
            return true;
        }
        if (keyEvent->matches(QKeySequence::Copy) &&
            display_->selectedText() == displayPath_) {
            // The text can start with "Home", which is no path elsewhere.
            QGuiApplication::clipboard()->setText(
                flavor_ == PathFlavor::Local
                    ? QDir::toNativeSeparators(committedPath_)
                    : committedPath_);
            return true;
        }
        if (keyEvent->key() == Qt::Key_Enter ||
            keyEvent->key() == Qt::Key_Return ||
            keyEvent->key() == Qt::Key_Space) {
            activateSegment(focusedSegment_);
            return true;
        }
    } else if (event->type() == QEvent::MouseMove) {
        const auto *mouseEvent = static_cast<QMouseEvent *>(event);
        hoveredSegment_ = segmentAt(mouseEvent->position().toPoint());
        if ((mouseEvent->buttons() & Qt::LeftButton) &&
            hoveredSegment_ != pressedSegment_) {
            pressedSegment_ = -1;
        }
        updateSegmentPresentation(hoveredSegment_, true);
    } else if (event->type() == QEvent::Leave) {
        pressedSegment_ = -1;
        hoveredSegment_ = -1;
        updateSegmentPresentation(display_->hasFocus() ? focusedSegment_ : -1,
                                  false);
    } else if (event->type() == QEvent::MouseButtonPress) {
        const auto *mouseEvent = static_cast<QMouseEvent *>(event);
        if (mouseEvent->button() == Qt::LeftButton) {
            suppressNextRelease_ = false;
            pressedSegment_ = segmentAt(mouseEvent->position().toPoint());
            return true;
        }
    } else if (event->type() == QEvent::MouseButtonDblClick) {
        const auto *mouseEvent = static_cast<QMouseEvent *>(event);
        if (mouseEvent->button() == Qt::LeftButton) {
            pressedSegment_ = -1;
            suppressNextRelease_ = true;
            return true;
        }
    } else if (event->type() == QEvent::MouseButtonRelease) {
        const auto *mouseEvent = static_cast<QMouseEvent *>(event);
        if (mouseEvent->button() == Qt::LeftButton) {
            if (suppressNextRelease_) {
                suppressNextRelease_ = false;
                pressedSegment_ = -1;
                return true;
            }
            const qsizetype pressedSegment = pressedSegment_;
            pressedSegment_ = -1;
            const qsizetype releasedSegment =
                segmentAt(mouseEvent->position().toPoint());
            if (pressedSegment >= 0 && releasedSegment == pressedSegment) {
                focusedSegment_ = pressedSegment;
                activateSegment(focusedSegment_);
            }
            return true;
        }
    }

    return QWidget::eventFilter(watched, event);
}

void PathNavigationBar::rebuildDisplay() {
    segments_ = buildPathSegments(committedPath_, flavor_);
    if (!segments_.isEmpty())
        committedPath_ = segments_.back().target;
    displayPath_ = committedPath_;
    if (flavor_ == PathFlavor::Local) {
        shortenHome(segments_, displayPath_, QDir::cleanPath(QDir::homePath()),
                    tr("Home"));
        displayPath_ = QDir::toNativeSeparators(displayPath_);
    }
    display_->setText(displayPath_);
    display_->setCursorPosition(static_cast<int>(displayPath_.size()));
    hoveredSegment_ = -1;
    focusedSegment_ = segments_.isEmpty() ? -1 : segments_.size() - 1;
    pressedSegment_ = -1;
    suppressNextRelease_ = false;
    updateSegmentPresentation(display_->hasFocus() ? focusedSegment_ : -1,
                              false);
}

qsizetype PathNavigationBar::segmentAt(const QPoint &position) const {
    if (segments_.isEmpty() || displayPath_.isEmpty() ||
        !display_->rect().contains(position)) {
        return -1;
    }

    const qsizetype cursorPosition = display_->cursorPositionAt(position);
    if (cursorPosition >= displayPath_.size())
        return segments_.size() - 1;

    for (qsizetype index = 0; index < segments_.size(); ++index) {
        const PathSegment &segment = segments_.at(index);
        if (cursorPosition >= segment.displayStart &&
            cursorPosition < segment.displayEnd) {
            return index;
        }
        if (cursorPosition < segment.displayStart)
            return qMax<qsizetype>(0, index - 1);
    }
    return segments_.size() - 1;
}

void PathNavigationBar::activateSegment(qsizetype segment) {
    if (segment >= 0 && segment + 1 < segments_.size()) {
        emit pathRequested(segments_.at(segment).target);
        return;
    }
    requestOpenDialog();
}

void PathNavigationBar::setKeyboardFocusVisible(bool visible) {
    static_cast<PathLineEdit *>(display_)->setKeyboardFocusVisible(visible);
}

void PathNavigationBar::updateSegmentPresentation(qsizetype segment,
                                                  bool hovered) {
    if (segment < 0 || segment >= segments_.size()) {
        display_->deselect();
        display_->setCursor(Qt::ArrowCursor);
        display_->setToolTip(defaultToolTip_);
        display_->setAccessibleDescription(
            tr("Use Left and Right to choose a folder of the path, then press "
               "Enter or Space to open it."));
        return;
    }

    const PathSegment &part = segments_.at(segment);
    display_->setSelection(
        static_cast<int>(part.displayStart),
        static_cast<int>(part.displayEnd - part.displayStart));
    display_->setCursor(hovered ? Qt::PointingHandCursor : Qt::ArrowCursor);
    const bool current = segment + 1 == segments_.size();
    const QString action =
        current ? tr("Go to folder…") : tr("Open %1").arg(part.target);
    // A remote folder name could otherwise be read as markup.
    display_->setToolTip(Qt::convertFromPlainText(action, Qt::WhiteSpacePre));
    display_->setAccessibleDescription(
        current ? tr("Current folder %1. Press Enter or Space to write another "
                     "path.")
                      .arg(part.target)
                : tr("Folder %1. Press Enter or Space to open it.")
                      .arg(part.target));
}

} // namespace openscpui
