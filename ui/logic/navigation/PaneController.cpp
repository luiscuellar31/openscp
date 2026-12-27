#include "logic/navigation/PaneController.hpp"

#include "logic/common/RowSelection.hpp"
#include "logic/common/UiAlerts.hpp"
#include "logic/common/UiFormatters.hpp"
#include "logic/navigation/RemotePath.hpp"
#include "logic/remote/LocalTreeDiscovery.hpp"
#include "logic/remote/RemoteModel.hpp"
#include "logic/remote/RemoteOperationController.hpp"

#include <QAbstractItemModel>
#include <QAbstractItemView>
#include <QCheckBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QFormLayout>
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
constexpr int kDialogWidth = 480;

struct SearchRequest {
    QString pattern;
    bool recursive = false;
};

// Wide enough for its title, and as high as its texts need then.
void fitDialog(QDialog &dialog) {
    QSize size = dialog.sizeHint().expandedTo(QSize(kDialogWidth, 0));
    if (dialog.hasHeightForWidth())
        size.setHeight(dialog.heightForWidth(size.width()));
    dialog.setMinimumSize(size);
    dialog.resize(size);
}

// Folders and the names in them come from the server too: show them as text,
// not markup.
QLabel *textLabel(const QString &text, QWidget *parent) {
    auto *label = new QLabel(text, parent);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    return label;
}

bool promptSearch(QWidget *parent, const QString &folder,
                  SearchRequest *request) {
    if (!request)
        return false;

    QDialog dialog(parent);
    dialog.setWindowTitle(
        QCoreApplication::translate("MainWindow", "Find files"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    layout->addLayout(form);

    auto *pattern = new QLineEdit(&dialog);
    pattern->setPlaceholderText(
        QCoreApplication::translate("MainWindow", "e.g. report or *.pdf"));
    pattern->setClearButtonEnabled(true);
    form->addRow(QCoreApplication::translate("MainWindow", "Name:"), pattern);
    const QString hint = QCoreApplication::translate(
        "MainWindow",
        "Write part of the name, or use * for any text and ? for one "
        "character. Regular expressions work too, such as ^report_.*\\.pdf$.");
    pattern->setAccessibleDescription(hint);
    QLabel *hintLabel = textLabel(hint, &dialog);
    hintLabel->setForegroundRole(QPalette::PlaceholderText);
    form->addRow(QString(), hintLabel);
    form->addRow(QCoreApplication::translate("MainWindow", "Search in:"),
                 textLabel(folder, &dialog));

    auto *recursive =
        new QCheckBox(QCoreApplication::translate(
                          "MainWindow", "Also search in the subfolders"),
                      &dialog);
    form->addRow(QString(), recursive);

    auto *buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog,
                     &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog,
                     &QDialog::reject);
    layout->addWidget(buttons);

    QPushButton *findButton = buttons->button(QDialogButtonBox::Ok);
    findButton->setText(QCoreApplication::translate("MainWindow", "Find"));
    findButton->setEnabled(false);
    QObject::connect(pattern, &QLineEdit::textChanged, &dialog,
                     [findButton](const QString &text) {
                         findButton->setEnabled(!text.trimmed().isEmpty());
                     });

    pattern->setFocus();
    fitDialog(dialog);
    if (dialog.exec() != QDialog::Accepted)
        return false;

    request->pattern = pattern->text().trimmed();
    request->recursive = recursive->isChecked();
    return !request->pattern.isEmpty();
}

// Tells what could not be looked at, after `text`.
QString withUnreadFolders(const QString &text, int unreadFolders,
                          const QString &separator) {
    if (unreadFolders <= 0)
        return text;
    return text + separator +
           QCoreApplication::translate("MainWindow",
                                       "%Ln folders could not be read", nullptr,
                                       unreadFolders);
}

void showSearchResults(QWidget *parent, const QString &folder,
                       const QVector<QPair<QString, bool>> &rows,
                       int unreadFolders, bool canceled, bool truncated) {
    QDialog dialog(parent);
    dialog.setWindowTitle(
        QCoreApplication::translate("MainWindow", "Search results"));
    auto *layout = new QVBoxLayout(&dialog);

    QString summary =
        QCoreApplication::translate("MainWindow", "%Ln items found in %1",
                                    nullptr, pluralCount(rows.size()))
            .arg(folder);
    if (truncated) {
        summary +=
            QLatin1Char('\n') +
            QCoreApplication::translate(
                "MainWindow", "The search stopped there. There may be more.");
    }
    summary = withUnreadFolders(summary, unreadFolders, QStringLiteral("\n"));
    if (canceled) {
        summary += QLatin1Char('\n') +
                   QCoreApplication::translate(
                       "MainWindow", "The search was canceled before it ended");
    }
    layout->addWidget(textLabel(summary, &dialog));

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

    fitDialog(dialog);
    dialog.exec();
}

void showStatus(const PaneController::SearchContext &context,
                const QString &message, int timeoutMs) {
    if (context.statusBar)
        context.statusBar->showMessage(message, timeoutMs);
}

QString nothingFound() {
    return QCoreApplication::translate("MainWindow",
                                       "Nothing found with that name");
}

void reportResults(const PaneController::SearchContext &context,
                   const QString &folder,
                   const QVector<QPair<QString, bool>> &matches,
                   int unreadFolders, bool canceled, bool truncated) {
    if (!matches.isEmpty()) {
        showSearchResults(context.dialogParent, folder, matches, unreadFolders,
                          canceled, truncated);
        return;
    }
    const QString message =
        canceled ? QCoreApplication::translate("MainWindow",
                                               "The search was canceled")
                 : nothingFound();
    showStatus(context,
               withUnreadFolders(message, unreadFolders, QStringLiteral(". ")),
               5000);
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
                    const QString &searchFolder)
        : context(searchContext), expression(searchExpression),
          folder(searchFolder),
          progress(new QProgressDialog(
              QString(), QCoreApplication::translate("MainWindow", "Cancel"), 0,
              0, context.dialogParent)) {
        matches.reserve(kMaximumSearchMatches);
        UiAlerts::showLabelAsText(*progress);
        progress->setWindowTitle(
            QCoreApplication::translate("MainWindow", "Find files"));
        progress->setMinimumWidth(kDialogWidth);
        showVisited(0);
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

    void showVisited(quint64 visited) const {
        if (!progress)
            return;
        progress->setLabelText(
            QCoreApplication::translate("MainWindow", "Searching in %1")
                .arg(folder) +
            QLatin1Char('\n') +
            QCoreApplication::translate("MainWindow",
                                        "Looked at: %L1, found: %L2")
                .arg(visited)
                .arg(matches.size()));
    }

    // Full results cancel the search too, which is not the user's doing.
    void finish(int unreadFolders, bool canceled) const {
        if (progress) {
            progress->hide();
            progress->deleteLater();
        }
        reportResults(context, folder, matches, unreadFolders,
                      canceledByUser || (canceled && !truncated), truncated);
    }

    PaneController::SearchContext context;
    QRegularExpression expression;
    QString folder;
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
    QString folder;
    if (!context.isRemote)
        folder = QDir::cleanPath(context.localBasePath);
    else if (remoteModel)
        folder = ::normalizeRemotePath(remoteModel->rootPath());
    SearchRequest request;
    if (!promptSearch(context.dialogParent,
                      context.isRemote ? folder
                                       : QDir::toNativeSeparators(folder),
                      &request)) {
        return;
    }
    // The connection can be lost while this is asked, and its model with it.
    if (context.isRemote && !remoteModel) {
        UiAlerts::warning(
            context.dialogParent,
            QCoreApplication::translate("MainWindow", "Server"),
            QCoreApplication::translate("MainWindow",
                                        "There is no connection to a server."));
        return;
    }

    const QRegularExpression expression = compileSearchPattern(request.pattern);
    if (!request.recursive) {
        const int matches = selectCurrentFolderMatches(context, expression);
        const QString message =
            matches > 0
                ? QCoreApplication::translate("MainWindow",
                                              "%Ln items found and selected",
                                              nullptr, matches)
                : nothingFound();
        showStatus(context, message, 4000);
        return;
    }

    if (context.isRemote)
        searchRemoteSubfolders(context, folder, expression);
    else
        searchLocalSubfolders(context, folder, expression);
}

void PaneController::searchRemoteSubfolders(
    const SearchContext &context, const QString &folder,
    const QRegularExpression &expression) {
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

    const auto search =
        std::make_shared<RemoteSubfolderSearch>(context, expression, folder);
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
                        search->showVisited(progress.visitedEntries);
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
                int unreadFolders = static_cast<int>(completion.failedEntries +
                                                     completion.depthLimits);
                if (outcome == Outcome::Failed && unreadFolders == 0)
                    unreadFolders = 1;
                search->finish(unreadFolders, outcome == Outcome::Canceled);
            }),
    };
    connect(search->progress, &QProgressDialog::canceled, operations,
            [search, operations] {
                search->canceledByUser = true;
                operations->cancel(search->jobId);
            });

    RemoteOperationController::TraverseRequest traversal;
    traversal.rootPath = folder;
    traversal.traversal.includeHidden = context.includeHidden;
    traversal.traversal.skipSymlinks = true;
    traversal.traversal.maxDepth = 32;
    traversal.traversal.batchSize = 250;
    search->jobId = operations->submit(traversal);
}

void PaneController::searchLocalSubfolders(
    const SearchContext &context, const QString &folder,
    const QRegularExpression &expression) {
    const QString shownFolder = QDir::toNativeSeparators(folder);
    if (folder.isEmpty() || !QDir(folder).exists()) {
        UiAlerts::warning(
            context.dialogParent,
            QCoreApplication::translate("MainWindow", "Find files"),
            QCoreApplication::translate("MainWindow",
                                        "This folder does not exist.\n%1")
                .arg(shownFolder));
        return;
    }

    auto *discovery = new LocalTreeDiscovery(this);
    localSearches_.insert(discovery);
    const auto search =
        std::make_shared<SubfolderSearch>(context, expression, shownFolder);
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
    connect(
        discovery, &LocalTreeDiscovery::progressChanged, this,
        [search](const LocalTreeDiscoveryCounters &counters, const QString &) {
            search->showVisited(counters.itemCount);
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
    options.roots = {{folder}};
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
PaneController::compileSearchPattern(const QString &rawPattern) {
    const QString pattern = rawPattern.trimmed();
    if (pattern.isEmpty())
        return {};

    // Part of a name, or all of it when it has wildcards.
    const bool wildcards = pattern.contains(QLatin1Char('*')) ||
                           pattern.contains(QLatin1Char('?'));
    // Escaped whole, as an emoji takes two characters of the text.
    QString expression = QRegularExpression::escape(pattern);
    expression.replace(QStringLiteral("\\*"), QStringLiteral(".*"));
    expression.replace(QStringLiteral("\\?"), QStringLiteral("."));
    if (wildcards)
        expression = QLatin1Char('^') + expression + QLatin1Char('$');

    // It can be a regular expression as well. Names have parentheses and
    // brackets too, so the text itself always counts.
    static const QString regexMetadata = QStringLiteral("\\^$+()[]{}|");
    const bool containsRegexMetadata =
        std::any_of(pattern.cbegin(), pattern.cend(), [&](QChar character) {
            return regexMetadata.contains(character);
        });
    if (containsRegexMetadata && QRegularExpression(pattern).isValid())
        expression += QLatin1Char('|') + pattern;
    return QRegularExpression(expression,
                              QRegularExpression::CaseInsensitiveOption);
}

} // namespace openscpui
