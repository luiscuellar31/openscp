// What the connection in use has to transfer, under the panels: a few of its
// tasks with their progress and, once they end, why one failed.
#pragma once

#include "logic/common/ActionReport.hpp"
#include "logic/transfers/TransferTypes.hpp"

#include <QList>
#include <QTimer>
#include <QVector>
#include <QWidget>

#include <map>
#include <optional>

class QLabel;
class QPushButton;
class QToolButton;
class TransferManager;

namespace openscpui {

class ElidedLabel;
class TransferRow;

class TransferStrip final : public QWidget {
    Q_OBJECT

    public:
    explicit TransferStrip(TransferManager *transfers,
                           QWidget *parent = nullptr);
    void observe(const QVector<TransferTask> &changed,
                 const QVector<quint64> &removedIds);
    // A failure, or what has to be checked, comes into view once nothing is
    // pending, and stays until someone dismisses it or another outcome takes
    // its place. "queued" is false when nothing reached the queue, which then
    // has no more to tell.
    void setOutcome(const ActionReport &outcome, bool queued = true);
    // The connection ended, and its tasks wait for the next one.
    void clear();
    [[nodiscard]] QList<QWidget *> keyboardFocusWidgets() const;

    signals:
    void queueRequested();
    // Nobody else has to tell the last failure while it is here.
    void failureShown(bool shown);
    // The button that had the keyboard focus is gone.
    void focusLost();

    protected:
    void paintEvent(QPaintEvent *event) override;

    private:
    void createNotice();
    void fillRows();
    [[nodiscard]] std::optional<TransferTask> nextTask() const;
    void refresh();

    TransferManager *transfers_ = nullptr;
    QList<TransferRow *> rows_;
    QLabel *more_ = nullptr;
    QWidget *notice_ = nullptr;
    ElidedLabel *noticeText_ = nullptr;
    ElidedLabel *noticeReason_ = nullptr;
    QPushButton *showQueue_ = nullptr;
    QToolButton *dismiss_ = nullptr;
    // What has not ended, in the order in which it was added, and whether each
    // one runs already.
    std::map<quint64, bool> pending_;
    ActionReport outcome_;
    bool showsRows_ = false;
    QTimer appear_;
    QTimer settle_;
};

} // namespace openscpui
