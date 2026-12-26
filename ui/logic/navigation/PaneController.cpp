#include "logic/navigation/PaneController.hpp"

#include "logic/common/RowSelection.hpp"
#include "logic/common/UiAlerts.hpp"
#include "logic/common/UiFormatters.hpp"
#include "logic/navigation/RemotePath.hpp"
#include "logic/remote/LocalTreeDiscovery.hpp"
#include "logic/remote/RemoteModel.hpp"
#include "logic/remote/RemoteOperationController.hpp"

#include <QAbstractButton>
#include <QAbstractItemModel>
#include <QAbstractItemView>
#include <QCheckBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QFrame>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QProgressDialog>
#include <QPushButton>
#include <QStatusBar>
#include <QTreeView>
#include <QVBoxLayout>

#include <algorithm>
#include <memory>

namespace openscpui {

namespace {

constexpr int kMaximumSearchMatches = 5000;

struct SearchRequest {
    QString pattern;
    bool recursive = false;
};

bool promptSearch(QWidget *parent, const QString &panelLabel,
                  SearchRequest *request) {
    if (!request)
        return false;

    QDialog dialog(parent);
    dialog.setWindowTitle(
        QCoreApplication::translate("MainWindow", "Search items (%1)")
            .arg(panelLabel));
    auto *layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(12, 12, 12, 12);
    layout->setSpacing(8);

    auto *help = new QLabel(
        QCoreApplication::translate(
            "MainWindow",
            "Pattern accepts wildcard (*, ?) or regex.\nExamples: *report*, "
            "report, ^report_.*\\.pdf$"),
        &dialog);
    help->setWordWrap(true);
    layout->addWidget(help);

    auto *pattern = new QLineEdit(&dialog);
    pattern->setPlaceholderText(
        QCoreApplication::translate("MainWindow", "e.g. *report*"));
    pattern->setClearButtonEnabled(true);
    layout->addWidget(pattern);

    auto *recursive =
        new QCheckBox(QCoreApplication::translate(
                          "MainWindow", "Search recursively in subfolders"),
                      &dialog);
    layout->addWidget(recursive);

    auto *buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog,
                     &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog,
                     &QDialog::reject);
    layout->addWidget(buttons);

    QAbstractButton *acceptButton = buttons->button(QDialogButtonBox::Ok);
    if (acceptButton)
        acceptButton->setEnabled(false);
    QObject::connect(pattern, &QLineEdit::textChanged, &dialog,
                     [acceptButton](const QString &text) {
                         if (acceptButton)
                             acceptButton->setEnabled(
                                 !text.trimmed().isEmpty());
                     });

    pattern->setFocus();
    dialog.adjustSize();
    dialog.setMinimumSize(dialog.sizeHint());
    dialog.resize(dialog.sizeHint());
    if (dialog.exec() != QDialog::Accepted)
        return false;

    request->pattern = pattern->text().trimmed();
    request->recursive = recursive->isChecked();
    return !request->pattern.isEmpty();
}

void showSearchResults(QWidget *parent, const QString &panelLabel,
                       const QString &basePath,
                       const QVector<QPair<QString, bool>> &rows,
                       int scanErrors, bool canceled, bool truncated) {
    QDialog dialog(parent);
    dialog.setWindowTitle(
        QCoreApplication::translate("MainWindow", "Search results (%1)")
            .arg(panelLabel));

    auto *layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(12, 12, 12, 12);
    layout->setSpacing(8);

    QString summary =
        QCoreApplication::translate("MainWindow", "Base: %1\nMatches: %2")
            .arg(basePath, QString::number(rows.size()));
    if (scanErrors > 0) {
        summary += QStringLiteral("\n") +
                   QCoreApplication::translate("MainWindow", "Scan errors: %1")
                       .arg(scanErrors);
    }
    if (canceled)
        summary += QStringLiteral("\n") +
                   QCoreApplication::translate("MainWindow",
                                               "Search canceled by user.");
    if (truncated) {
        summary += QStringLiteral("\n") +
                   QCoreApplication::translate(
                       "MainWindow", "Results truncated to safety limit.");
    }

    auto *summaryLabel = new QLabel(summary, &dialog);
    // The folder's name comes from the server: show it as text, not markup.
    summaryLabel->setTextFormat(Qt::PlainText);
    summaryLabel->setWordWrap(true);
    summaryLabel->setFrameStyle(static_cast<int>(QFrame::StyledPanel) |
                                static_cast<int>(QFrame::Plain));
    summaryLabel->setMargin(8);
    layout->addWidget(summaryLabel);

    auto *list = new QListWidget(&dialog);
    list->setSelectionMode(QAbstractItemView::ExtendedSelection);
    list->setSelectionBehavior(QAbstractItemView::SelectRows);
    list->setAlternatingRowColors(true);
    list->setUniformItemSizes(true);
    list->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    for (const auto &[path, isDirectory] : rows) {
        QString label = path;
        if (isDirectory && !label.endsWith(QLatin1Char('/')))
            label += QLatin1Char('/');
        list->addItem(label);
    }
    layout->addWidget(list, 1);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog,
                     &QDialog::reject);
    layout->addWidget(buttons);

    dialog.adjustSize();
    dialog.setMinimumSize(dialog.sizeHint());
    dialog.resize(dialog.sizeHint());
    dialog.exec();
}

void showStatus(const PaneController::SearchContext &context,
                const QString &message, int timeoutMs) {
    if (context.statusBar)
        context.statusBar->showMessage(message, timeoutMs);
}

void reportResults(const PaneController::SearchContext &context,
                   const QString &basePath,
                   const QVector<QPair<QString, bool>> &matches, int scanErrors,
                   bool canceled, bool truncated) {
    if (matches.isEmpty()) {
        QString message =
            canceled ? QCoreApplication::translate("MainWindow",
                                                   "Search canceled in %1.")
                           .arg(context.panelLabel)
                     : QCoreApplication::translate(
                           "MainWindow", "No recursive matches found in %1.")
                           .arg(context.panelLabel);
        if (scanErrors > 0) {
            message += QStringLiteral("  ") +
                       QCoreApplication::translate("MainWindow",
                                                   "Folders with errors: %1")
                           .arg(scanErrors);
        }
        showStatus(context, message, 5000);
        return;
    }

    showSearchResults(context.dialogParent, context.panelLabel, basePath,
                      matches, scanErrors, canceled, truncated);
    QString message = QCoreApplication::translate(
                          "MainWindow", "Found %n recursive matches in %1.",
                          nullptr, pluralCount(matches.size()))
                          .arg(context.panelLabel);
    if (truncated) {
        message +=
            QStringLiteral("  ") +
            QCoreApplication::translate("MainWindow", "Results limited to %1.")
                .arg(kMaximumSearchMatches);
    }
    if (scanErrors > 0) {
        message +=
            QStringLiteral("  ") +
            QCoreApplication::translate("MainWindow", "Folders with errors: %1")
                .arg(scanErrors);
    }
    if (canceled)
        message += QStringLiteral("  ") +
                   QCoreApplication::translate("MainWindow", "(Canceled)");
    showStatus(context, message, 6000);
}

int selectCurrentFolderMatches(const PaneController::SearchContext &context,
                               const QRegularExpression &expression) {
    QTreeView *view = context.view;
    if (!view || !view->model() || !view->selectionModel())
        return 0;

    QAbstractItemModel *model = view->model();
    QItemSelectionModel *selection = view->selectionModel();
    selection->clearSelection();
    QModelIndex firstMatch;
    QVector<int> matchedRows;
    int matches = 0;

    const QModelIndex root = view->rootIndex();
    const int rowCount = model->rowCount(root);
    for (int row = 0; row < rowCount; ++row) {
        const QModelIndex index = model->index(row, 0, root);
        QString name = context.isRemote && context.remoteModel
                           ? context.remoteModel->nameAt(index)
                           : model->data(index, Qt::DisplayRole).toString();
        if (!context.isRemote && name.endsWith(QLatin1Char('/')))
            name.chop(1);
        if (!expression.match(name).hasMatch())
            continue;

        matchedRows.push_back(row);
        if (!firstMatch.isValid())
            firstMatch = index;
        ++matches;
    }

    if (!matchedRows.isEmpty()) {
        selection->select(
            openscpui::rowSelection(*model, root, std::move(matchedRows)),
            QItemSelectionModel::Select | QItemSelectionModel::Rows);
    }
    if (firstMatch.isValid()) {
        selection->setCurrentIndex(firstMatch, QItemSelectionModel::NoUpdate);
        view->scrollTo(firstMatch, QAbstractItemView::PositionAtCenter);
    }
    return matches;
}

// A search in subfolders while it runs. Its callbacks share it.
struct SubfolderSearch {
    SubfolderSearch(const PaneController::SearchContext &searchContext,
                    const QRegularExpression &searchExpression,
                    const QString &searchBasePath)
        : context(searchContext), expression(searchExpression),
          basePath(searchBasePath),
          progress(new QProgressDialog(
              QCoreApplication::translate("MainWindow",
                                          "Searching recursively in %1...")
                  .arg(context.panelLabel),
              QCoreApplication::translate("MainWindow", "Cancel"), 0, 0,
              context.dialogParent)) {
        matches.reserve(kMaximumSearchMatches);
        UiAlerts::showLabelAsText(*progress);
        progress->setWindowModality(Qt::NonModal);
        progress->setMinimumDuration(0);
        progress->setAutoClose(false);
        progress->show();
    }
    SubfolderSearch(const SubfolderSearch &) = delete;
    SubfolderSearch &operator=(const SubfolderSearch &) = delete;

    // Returns false once the results are full.
    bool add(const QString &name, const QString &relativePath,
             bool isDirectory) {
        if (expression.match(name).hasMatch()) {
            matches.push_back({relativePath, isDirectory});
            truncated = matches.size() >= kMaximumSearchMatches;
        }
        return !truncated;
    }

    void showScanned(const QString &path, quint64 visited) const {
        if (!progress)
            return;
        progress->setLabelText(
            QCoreApplication::translate(
                "MainWindow", "Scanning %1\nVisited: %2  |  Matches: %3")
                .arg(path, QString::number(visited),
                     QString::number(matches.size())));
    }

    // Full results cancel the search too, which is not the user's doing.
    void finish(int scanErrors, bool canceled) const {
        if (progress) {
            progress->hide();
            progress->deleteLater();
        }
        reportResults(context, basePath, matches, scanErrors,
                      canceledByUser || (canceled && !truncated), truncated);
    }

    PaneController::SearchContext context;
    QRegularExpression expression;
    QString basePath;
    QVector<QPair<QString, bool>> matches;
    bool canceledByUser = false;
    bool truncated = false;
    QPointer<QProgressDialog> progress;
};

struct RemoteSubfolderSearch : SubfolderSearch {
    using SubfolderSearch::SubfolderSearch;

    RemoteOperationController::JobId jobId = 0;
    QVector<QMetaObject::Connection> connections;
};

} // namespace

PaneController::PaneController(QObject *parent) : QObject(parent) {
}

PaneController::~PaneController() {
    cancelSearches();
}

void PaneController::search(const SearchContext &context) {
    if (!context.view || !context.view->model() ||
        !context.view->selectionModel()) {
        return;
    }

    const QPointer<RemoteModel> remoteModel = context.remoteModel;
    SearchRequest request;
    if (!promptSearch(context.dialogParent, context.panelLabel, &request))
        return;
    // The connection can be lost while this is asked, and its model with it.
    if (context.isRemote && !remoteModel) {
        UiAlerts::warning(
            context.dialogParent,
            QCoreApplication::translate("MainWindow", "Server"),
            QCoreApplication::translate("MainWindow",
                                        "There is no connection to a server."));
        return;
    }

    QString expressionError;
    const QRegularExpression expression =
        compileSearchPattern(request.pattern, &expressionError);
    if (!expression.isValid()) {
        UiAlerts::warning(
            context.dialogParent,
            QCoreApplication::translate("MainWindow", "Invalid pattern"),
            QCoreApplication::translate("MainWindow",
                                        "The pattern is not valid.\n%1")
                .arg(expressionError.isEmpty()
                         ? QCoreApplication::translate("MainWindow",
                                                       "Unknown regex error.")
                         : expressionError));
        return;
    }

    if (!request.recursive) {
        const int matches = selectCurrentFolderMatches(context, expression);
        const QString message =
            matches > 0 ? QCoreApplication::translate("MainWindow",
                                                      "Found %n matches in %1.",
                                                      nullptr, matches)
                              .arg(context.panelLabel)
                        : QCoreApplication::translate("MainWindow",
                                                      "No matches found in %1.")
                              .arg(context.panelLabel);
        showStatus(context, message, 4000);
        return;
    }

    if (context.isRemote)
        searchRemoteSubfolders(context, expression);
    else
        searchLocalSubfolders(context, expression);
}

void PaneController::searchRemoteSubfolders(
    const SearchContext &context, const QRegularExpression &expression) {
    RemoteOperationController *operations = context.remoteOperations;
    if (!context.remoteModel || !operations ||
        !operations->hasRequestedSession()) {
        UiAlerts::warning(
            context.dialogParent,
            QCoreApplication::translate("MainWindow", "Server"),
            QCoreApplication::translate("MainWindow",
                                        "There is no connection to a server."));
        return;
    }

    const auto search = std::make_shared<RemoteSubfolderSearch>(
        context, expression,
        ::normalizeRemotePath(context.remoteModel->rootPath()));
    search->connections = {
        connect(
            operations, &RemoteOperationController::entriesBatchReady, this,
            [search,
             operations](const RemoteOperationController::EntryBatch &batch) {
                if (batch.job.id != search->jobId || search->truncated)
                    return;
                for (const auto &entry : batch.entries) {
                    if (!search->add(QString::fromStdString(entry.info.name),
                                     entry.relativePath, entry.info.is_dir)) {
                        operations->cancel(
                            search->jobId,
                            RemoteOperationController::Interrupt::No);
                        break;
                    }
                }
            }),
        connect(operations, &RemoteOperationController::jobProgress, this,
                [search](const RemoteOperationController::Progress &progress) {
                    if (progress.job.id == search->jobId)
                        search->showScanned(progress.currentPath,
                                            progress.visitedEntries);
                }),
        connect(
            operations, &RemoteOperationController::jobFinished, this,
            [search](const RemoteOperationController::Completion &completion) {
                using Outcome = RemoteOperationController::Outcome;
                if (completion.result.job.id != search->jobId)
                    return;
                for (const auto &connection : search->connections)
                    QObject::disconnect(connection);
                const Outcome outcome = completion.result.outcome;
                if (outcome == Outcome::Succeeded &&
                    search->context.remoteActivitySucceeded)
                    search->context.remoteActivitySucceeded();
                int scanErrors = static_cast<int>(completion.failedEntries +
                                                  completion.depthLimits);
                if (outcome == Outcome::Failed && scanErrors == 0)
                    scanErrors = 1;
                search->finish(scanErrors, outcome == Outcome::Canceled);
            }),
    };
    connect(search->progress, &QProgressDialog::canceled, operations,
            [search, operations] {
                search->canceledByUser = true;
                operations->cancel(search->jobId);
            });

    RemoteOperationController::TraverseRequest traversal;
    traversal.rootPath = search->basePath;
    traversal.traversal.includeHidden = context.includeHidden;
    traversal.traversal.skipSymlinks = true;
    traversal.traversal.maxDepth = 32;
    traversal.traversal.batchSize = 250;
    search->jobId = operations->submit(traversal);
}

void PaneController::searchLocalSubfolders(
    const SearchContext &context, const QRegularExpression &expression) {
    const QString basePath = QDir::cleanPath(context.localBasePath);
    if (basePath.isEmpty() || !QDir(basePath).exists()) {
        UiAlerts::warning(
            context.dialogParent,
            QCoreApplication::translate("MainWindow", "Invalid folder"),
            QCoreApplication::translate("MainWindow",
                                        "The current folder does not exist."));
        return;
    }

    auto *discovery = new LocalTreeDiscovery(this);
    localSearches_.insert(discovery);
    const auto search =
        std::make_shared<SubfolderSearch>(context, expression, basePath);
    connect(discovery, &LocalTreeDiscovery::batchReady, this,
            [search, discovery](const LocalTreeDiscoveryBatch &batch) {
                if (search->truncated)
                    return;
                for (const auto &entry : batch.entries) {
                    if (entry.relativePath.isEmpty())
                        continue;
                    if (!search->add(
                            QFileInfo(entry.localPath).fileName(),
                            entry.relativePath,
                            entry.type ==
                                LocalTreeDiscoveryEntry::Type::Directory)) {
                        discovery->cancel();
                        break;
                    }
                }
            });
    connect(discovery, &LocalTreeDiscovery::progressChanged, this,
            [search](const LocalTreeDiscoveryCounters &counters,
                     const QString &currentPath) {
                search->showScanned(QDir::fromNativeSeparators(currentPath),
                                    counters.itemCount);
            });
    const auto finish = [this, search,
                         discovery](const LocalTreeDiscoveryCounters &counters,
                                    bool canceled) {
        localSearches_.remove(discovery);
        discovery->deleteLater();
        search->finish(static_cast<int>(counters.inaccessibleEntries +
                                        counters.depthLimits),
                       canceled);
    };
    connect(discovery, &LocalTreeDiscovery::finished, this,
            [finish](const LocalTreeDiscoveryCounters &counters) {
                finish(counters, false);
            });
    connect(discovery, &LocalTreeDiscovery::canceled, this,
            [finish](const LocalTreeDiscoveryCounters &counters) {
                finish(counters, true);
            });
    connect(
        discovery, &LocalTreeDiscovery::largeTreeConfirmationRequired, this,
        [search, running = QPointer<LocalTreeDiscovery>(discovery)](
            const LocalTreeDiscoveryCounters &counters) {
            const bool goOn = UiAlerts::confirm(
                search->context.dialogParent, QMessageBox::NoIcon,
                QCoreApplication::translate("MainWindow", "Large search"),
                QCoreApplication::translate(
                    "MainWindow",
                    "The search has looked at %Ln items.\nIt can still take a "
                    "long time.",
                    nullptr, pluralCount(counters.itemCount)),
                QCoreApplication::translate("MainWindow", "Continue"));
            // The window may have closed while the question was open.
            if (!running)
                return;
            if (goOn)
                running->continueAfterLargeTreeConfirmation();
            else
                running->cancel();
        });
    connect(search->progress, &QProgressDialog::canceled, discovery,
            [search, discovery] {
                search->canceledByUser = true;
                discovery->cancel();
            });

    LocalTreeDiscoveryOptions options;
    options.roots = {{basePath}};
    options.batchSize = 250;
    options.maximumDepth = 32;
    options.includeHidden = context.includeHidden;
    discovery->start(options);
}

void PaneController::cancelSearches() {
    const auto searches = localSearches_;
    for (LocalTreeDiscovery *search : searches) {
        if (search)
            search->cancel();
    }
}

QRegularExpression
PaneController::compileSearchPattern(const QString &rawPattern,
                                     QString *error) {
    if (error)
        error->clear();
    const QString pattern = rawPattern.trimmed();
    if (pattern.isEmpty())
        return {};

    // A plain dot is common in wildcard file names (for example *.pdf), so it
    // must not force regex mode. Anchors, escapes, groups and character
    // classes are unambiguous regex intent.
    static const QString regexMetadata = QStringLiteral("\\^$+()[]{}|");
    const bool containsRegexMetadata =
        std::any_of(pattern.cbegin(), pattern.cend(), [&](QChar character) {
            return regexMetadata.contains(character);
        });

    QString expression;
    if (containsRegexMetadata) {
        expression = pattern;
    } else if (pattern.contains(QLatin1Char('*')) ||
               pattern.contains(QLatin1Char('?'))) {
        expression.reserve((pattern.size() * 2) + 4);
        expression += QLatin1Char('^');
        for (QChar character : pattern) {
            if (character == QLatin1Char('*'))
                expression += QStringLiteral(".*");
            else if (character == QLatin1Char('?'))
                expression += QLatin1Char('.');
            else
                expression += QRegularExpression::escape(QString(character));
        }
        expression += QLatin1Char('$');
    } else {
        expression =
            QStringLiteral(".*%1.*").arg(QRegularExpression::escape(pattern));
    }

    QRegularExpression compiled(expression,
                                QRegularExpression::CaseInsensitiveOption);
    if (!compiled.isValid() && error)
        *error = compiled.errorString();
    return compiled;
}

} // namespace openscpui
