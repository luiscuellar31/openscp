#include "widgets/transfers/TransferStrip.hpp"

#include "logic/common/UiFormatters.hpp"
#include "logic/transfers/TransferManager.hpp"
#include "logic/transfers/TransferPresentation.hpp"
#include "widgets/common/Appearance.hpp"
#include "widgets/common/ElidedLabel.hpp"
#include "widgets/common/KeyboardFocusIndicator.hpp"
#include "widgets/common/PaletteIcon.hpp"

#include <QElapsedTimer>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace openscpui {
namespace {

using Status = TransferTask::Status;

constexpr int kRows = 3;
constexpr int kIconSize = 16;
// The icon of a flat button ends in line with the words above it.
constexpr int kEndMargin = 4;
// What takes less than this ends before the panels move to make room for it.
// What ends stays for as long, so that it can be read, and the next one does
// not take its place under the pointer that was about to cancel it.
constexpr int kMomentMs = 800;

QToolButton *createButton(QWidget *parent) {
    auto *button = new QToolButton(parent);
    button->setAutoRaise(true);
    button->setIconSize(QSize(kIconSize, kIconSize));
    button->setFocusPolicy(Qt::TabFocus);
    new KeyboardFocusIndicator(button);
    return button;
}

void setCommand(QToolButton *button, const char *icon, const QString &text) {
    button->setIcon(paletteIcon(
        QStringLiteral(":/assets/icons/%1.svg").arg(QLatin1String(icon))));
    button->setToolTip(text);
    button->setAccessibleName(text);
}

QString speedAndTimeLeft(double kibibytesPerSecond, int seconds) {
    const QString speed = formatTransferRate(kibibytesPerSecond);
    return seconds < 0 ? speed
                       : TransferStrip::tr("%1, %2 left")
                             .arg(speed, formatTimeLeft(seconds));
}

QString progressText(const TransferTask &task) {
    if (task.status != Status::Running)
        return transferStatusText(task.status);
    return task.currentSpeedKBps > 0
               ? speedAndTimeLeft(task.currentSpeedKBps, task.etaSeconds)
               : TransferStrip::tr("Starting…");
}

} // namespace

class TransferRow final : public QWidget {
    public:
    TransferRow(TransferManager *transfers, QWidget *parent) : QWidget(parent) {
        auto *line = new QHBoxLayout(this);
        line->setContentsMargins(kEdge + kIconSize + kIconGap, 1, kEndMargin,
                                 1);
        line->setSpacing(kIconGap);
        name_ = new ElidedLabel(Qt::ElideMiddle, this);
        name_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        line->addWidget(name_, 1);
        line->addSpacing(8);
        bar_ = new QProgressBar(this);
        bar_->setTextVisible(false);
        bar_->setFixedWidth(220);
        line->addWidget(bar_);
        percent_ = new QLabel(this);
        percent_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        percent_->setFixedWidth(
            percent_->fontMetrics().horizontalAdvance(percentText(100)));
        line->addWidget(percent_);
        line->addSpacing(8);
        // With room for the longest, the bars of all the rows line up.
        detail_ = new QLabel(this);
        detail_->setFont(smallFont());
        detail_->setForegroundRole(QPalette::PlaceholderText);
        detail_->setFixedWidth(detail_->fontMetrics().horizontalAdvance(
            speedAndTimeLeft(1023 * 1024, 59 * 60 + 59)));
        line->addWidget(detail_);
        pause_ = createButton(this);
        line->addWidget(pause_);
        cancel_ = createButton(this);
        setCommand(cancel_, "action-close", TransferStrip::tr("Cancel"));
        line->addWidget(cancel_);
        connect(pause_, &QToolButton::clicked, this, [this, transfers] {
            if (stopped_)
                transfers->resumeTask(taskId_);
            else
                transfers->pauseTask(taskId_);
        });
        connect(cancel_, &QToolButton::clicked, this,
                [this, transfers] { transfers->cancelTask(taskId_); });
        hide();
    }

    // Zero when the row is free.
    quint64 taskId() const { return taskId_; }

    void showTask(const TransferTask &task) {
        const bool stopped = task.status == Status::Paused ||
                             task.status == Status::WaitingForConnection;
        if (taskId_ != task.taskId) {
            icon_ = paletteIcon(transferIconPath(task.type));
            const QString name = transferName(task);
            name_->setText(name);
            bar_->setAccessibleName(name);
            pause_->setAccessibleDescription(name);
            cancel_->setAccessibleDescription(name);
            endedAt_.invalidate();
            update();
        }
        if (taskId_ != task.taskId || stopped_ != stopped) {
            setCommand(pause_, stopped ? "action-resume" : "action-pause",
                       stopped ? TransferStrip::tr("Resume")
                               : TransferStrip::tr("Pause"));
        }
        taskId_ = task.taskId;
        stopped_ = stopped;
        bar_->setValue(task.progress);
        percent_->setText(percentText(task.progress));
        detail_->setText(progressText(task));
        if (!isTerminalTransferStatus(task.status))
            endedAt_.invalidate();
        else if (!endedAt_.isValid())
            endedAt_.start();
    }

    void release() {
        taskId_ = 0;
        endedAt_.invalidate();
    }

    // For how long what ended is still here.
    int stayMs() const {
        return endedAt_.isValid()
                   ? qMax(0, kMomentMs - static_cast<int>(endedAt_.elapsed()))
                   : 0;
    }

    QList<QWidget *> keyboardFocusWidgets() const { return {pause_, cancel_}; }

    protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        icon_.paint(&painter, QRect(kEdge, (height() - kIconSize) / 2,
                                    kIconSize, kIconSize));
    }

    private:
    static QString percentText(int percent) {
        return TransferStrip::tr("%1%").arg(percent);
    }

    QIcon icon_;
    ElidedLabel *name_ = nullptr;
    QProgressBar *bar_ = nullptr;
    QLabel *percent_ = nullptr;
    QLabel *detail_ = nullptr;
    QToolButton *pause_ = nullptr;
    QToolButton *cancel_ = nullptr;
    quint64 taskId_ = 0;
    bool stopped_ = false;
    QElapsedTimer endedAt_;
};

TransferStrip::TransferStrip(TransferManager *transfers, QWidget *parent)
    : QWidget(parent), transfers_(transfers) {
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto *column = new QVBoxLayout(this);
    column->setContentsMargins(0, 4, 0, 3);
    column->setSpacing(0);
    for (int row = 0; row < kRows; ++row) {
        rows_ << new TransferRow(transfers, this);
        column->addWidget(rows_.constLast());
    }
    more_ = new QLabel(this);
    more_->setFont(smallFont());
    more_->setForegroundRole(QPalette::PlaceholderText);
    more_->setContentsMargins(kEdge + kIconSize + kIconGap, 0, 0, 2);
    column->addWidget(more_);
    createNotice();
    column->addWidget(notice_);

    appear_.setSingleShot(true);
    appear_.setInterval(kMomentMs);
    connect(&appear_, &QTimer::timeout, this, [this] {
        showsRows_ = true;
        refresh();
    });
    settle_.setSingleShot(true);
    connect(&settle_, &QTimer::timeout, this, &TransferStrip::refresh);
    hide();
}

void TransferStrip::createNotice() {
    notice_ = new QWidget(this);
    auto *line = new QHBoxLayout(notice_);
    line->setContentsMargins(kEdge + kIconSize + kIconGap, 1, kEndMargin, 1);
    line->setSpacing(kEdge);
    noticeText_ = new ElidedLabel(Qt::ElideMiddle, notice_);
    line->addWidget(noticeText_);
    // It gives way to what failed.
    noticeReason_ = new ElidedLabel(Qt::ElideRight, notice_);
    noticeReason_->setFont(smallFont());
    noticeReason_->setForegroundRole(QPalette::PlaceholderText);
    noticeReason_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    line->addWidget(noticeReason_, 1);
    showQueue_ = new QPushButton(tr("Show transfers"), notice_);
    connect(showQueue_, &QPushButton::clicked, this,
            &TransferStrip::queueRequested);
    line->addWidget(showQueue_);
    dismiss_ = createButton(notice_);
    setCommand(dismiss_, "action-close", tr("Dismiss"));
    connect(dismiss_, &QToolButton::clicked, this, [this] { setOutcome({}); });
    line->addWidget(dismiss_);
    notice_->hide();
}

void TransferStrip::observe(const QVector<TransferTask> &changed,
                            const QVector<quint64> &removedIds) {
    // Pausing the whole queue also changes what waits for other servers.
    const QString session = transfers_->sessionIdentity();
    for (const TransferTask &task : changed) {
        if (!isTerminalTransferStatus(task.status) &&
            task.sessionKey == session)
            pending_[task.taskId] = task.status == Status::Running;
        else
            pending_.erase(task.taskId);
        for (TransferRow *row : std::as_const(rows_)) {
            if (row->taskId() == task.taskId)
                row->showTask(task);
        }
    }
    for (const quint64 taskId : removedIds)
        pending_.erase(taskId);
    if (pending_.empty())
        appear_.stop();
    else if (!showsRows_ && !appear_.isActive())
        appear_.start();
    refresh();
}

void TransferStrip::setOutcome(const ActionReport &outcome) {
    outcome_ = outcome;
    noticeText_->setText(outcome.text);
    noticeReason_->setText(outcome.detail.simplified());
    // The icon is painted here, and not by a child.
    update();
    refresh();
    // Again, for whoever has just told the same outcome.
    emit failureShown(!notice_->isHidden());
}

void TransferStrip::clear() {
    pending_.clear();
    for (TransferRow *row : std::as_const(rows_))
        row->release();
    showsRows_ = false;
    appear_.stop();
    settle_.stop();
    setOutcome({});
}

QList<QWidget *> TransferStrip::keyboardFocusWidgets() const {
    QList<QWidget *> widgets;
    for (const TransferRow *row : rows_)
        widgets += row->keyboardFocusWidgets();
    return widgets << showQueue_ << dismiss_;
}

// One that runs goes before those that wait.
std::optional<TransferTask> TransferStrip::nextTask() const {
    const auto waits = [this](const auto &entry) {
        return std::none_of(rows_.cbegin(), rows_.cend(),
                            [&](const TransferRow *row) {
                                return row->taskId() == entry.first;
                            });
    };
    auto next = std::find_if(
        pending_.cbegin(), pending_.cend(),
        [&](const auto &entry) { return entry.second && waits(entry); });
    if (next == pending_.cend())
        next = std::find_if(pending_.cbegin(), pending_.cend(), waits);
    return next == pending_.cend() ? std::nullopt
                                   : transfers_->taskSnapshot(next->first);
}

void TransferStrip::fillRows() {
    int stay = 0;
    for (const TransferRow *row : std::as_const(rows_))
        stay = qMax(stay, row->stayMs());
    // The last ones leave together.
    const bool allEnded = pending_.empty();
    int next = 0;
    for (TransferRow *row : std::as_const(rows_)) {
        if (pending_.contains(row->taskId()))
            continue;
        const int left = allEnded ? stay : row->stayMs();
        if (left > 0) {
            next = next == 0 ? left : qMin(next, left);
            continue;
        }
        row->release();
        if (const auto task = nextTask())
            row->showTask(*task);
    }
    if (next > 0)
        settle_.start(next);
}

void TransferStrip::refresh() {
    const auto hasFocus = [this] {
        const QWidget *focus = window()->focusWidget();
        return focus && isAncestorOf(focus) && focus->isVisibleTo(this);
    };
    const bool hadFocus = hasFocus();
    if (showsRows_)
        fillRows();
    std::size_t shown = 0;
    bool anyRow = false;
    for (TransferRow *row : std::as_const(rows_)) {
        const bool used = row->taskId() != 0;
        row->setVisible(used);
        anyRow = anyRow || used;
        if (pending_.contains(row->taskId()))
            ++shown;
    }
    showsRows_ = anyRow;
    const auto waiting = pluralCount(pending_.size() - shown);
    more_->setVisible(anyRow && waiting > 0);
    more_->setText(tr("and %Ln more", nullptr, waiting));

    const bool tells = !anyRow && outcome_.needsAttention();
    const bool changes = notice_->isHidden() == tells;
    notice_->setVisible(tells);
    setVisible(anyRow || tells);
    if (changes)
        emit failureShown(tells);
    if (hadFocus && !hasFocus())
        emit focusLost();
}

void TransferStrip::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.fillRect(0, 0, width(), 1, lineColor(palette()));
    if (!notice_->isHidden())
        paletteIcon(outcome_.result == ActionResult::Warning
                        ? QStringLiteral(":/assets/icons/status-warning.svg")
                        : QStringLiteral(":/assets/icons/status-error.svg"))
            .paint(&painter,
                   QRect(kEdge,
                         notice_->y() + (notice_->height() - kIconSize) / 2,
                         kIconSize, kIconSize));
}

} // namespace openscpui
