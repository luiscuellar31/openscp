#include "QtTestSupport.hpp"
#include "TestHarness.hpp"
#include "logic/common/AppSettings.hpp"
#include "logic/common/TimeUtils.hpp"
#include "logic/common/UiAlerts.hpp"
#include "logic/transfers/TransferManager.hpp"
#include "widgets/common/AppStyle.hpp"
#include "widgets/common/ElidedLabel.hpp"
#include "widgets/common/FocusTraversalController.hpp"
#include "widgets/common/InputModalityTracker.hpp"
#include "widgets/common/PaletteIcon.hpp"
#include "widgets/common/StatusCell.hpp"
#include "widgets/common/ToolbarKeyboardNavigation.hpp"
#include "widgets/common/TwoLineItemDelegate.hpp"
#include "widgets/dialogs/AboutDialog.hpp"
#include "widgets/dialogs/ConnectionDialog.hpp"
#include "widgets/dialogs/PermissionsDialog.hpp"
#include "widgets/dialogs/SettingsDialog.hpp"
#include "widgets/dialogs/SyncDialog.hpp"
#include "widgets/dialogs/TransferQueueDialog.hpp"
#include "widgets/files/DragAwareTreeView.hpp"
#include "widgets/files/PanelHeader.hpp"
#include "widgets/navigation/OpenPathDialog.hpp"
#include "widgets/navigation/PathNavigationBar.hpp"
#include "widgets/navigation/SavedSiteList.hpp"

#include <QAbstractButton>
#include <QAbstractSpinBox>
#include <QAccessible>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFont>
#include <QFormLayout>
#include <QFrame>
#include <QHeaderView>
#include <QHelpEvent>
#include <QKeyEvent>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QProxyStyle>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSizePolicy>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QStyleFactory>
#include <QStyleOption>
#include <QTableView>
#include <QTextBrowser>
#include <QTextDocumentFragment>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QToolTip>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace {

using openscp::testsupport::flushUiEvents;
using openscp::testsupport::TemporaryDir;
using openscp::testsupport::waitUntil;

class OrderedFocusWindow final : public QWidget {
    public:
    QList<QWidget *> order;

    protected:
    bool focusNextPrevChild(bool next) override {
        return openscpui::moveKeyboardFocus(order, QApplication::focusWidget(),
                                            next);
    }
};

// For a key that closes a dialog inside its exec(). Processing events there, as
// sendKey() does, takes the event that wakes exec(), which then only returns
// at the next timer: a minute later on Windows.
void pressKey(QWidget *target, Qt::Key key,
              Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    QKeyEvent press(QEvent::KeyPress, key, modifiers);
    QApplication::sendEvent(target, &press);
}

void sendKey(QWidget *target, Qt::Key key,
             Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    pressKey(target, key, modifiers);
    QKeyEvent release(QEvent::KeyRelease, key, modifiers);
    QApplication::sendEvent(target, &release);
    flushUiEvents();
}

QPoint textPosition(QLineEdit *display, int cursorPosition) {
    const int verticalCenter = display->height() / 2;
    for (int horizontalPosition = 0; horizontalPosition < display->width();
         ++horizontalPosition) {
        const QPoint candidate(horizontalPosition, verticalCenter);
        if (display->cursorPositionAt(candidate) == cursorPosition)
            return candidate;
    }
    return display->rect().center();
}

void sendMouseEvent(QWidget *target, QEvent::Type type, const QPoint &position,
                    Qt::MouseButton button, Qt::MouseButtons buttons) {
    const QPoint globalPosition = target->mapToGlobal(position);
    QMouseEvent event(type, QPointF(position), QPointF(globalPosition), button,
                      buttons, Qt::NoModifier);
    QApplication::sendEvent(target, &event);
    flushUiEvents();
}

class SettingsDialogFixture final {
    public:
    SettingsDialogFixture() {
        dialog.show();
        flushUiEvents();
        sections = dialog.findChild<QListWidget *>();
        pages = dialog.findChild<QStackedWidget *>();
    }

    bool valid() const { return sections && pages; }

    bool selectPage(int index) {
        if (!valid() || index < 0 || index >= sections->count() ||
            index >= pages->count()) {
            return false;
        }
        sections->setCurrentRow(index);
        return pages->currentIndex() == index;
    }

    QWidget *currentPage() const {
        QWidget *current = pages ? pages->currentWidget() : nullptr;
        auto *scroll = qobject_cast<QScrollArea *>(current);
        return scroll ? scroll->widget() : current;
    }

    QList<QFormLayout *> currentForms() const {
        QWidget *page = currentPage();
        return page ? page->findChildren<QFormLayout *>()
                    : QList<QFormLayout *>();
    }

    SettingsDialog dialog;
    QListWidget *sections = nullptr;
    QStackedWidget *pages = nullptr;
};

// "Yes" says nothing to who did not read the question.
OPENSCP_TEST(testAQuestionNamesWhatItsButtonsDo, test) {
    QWidget window;
    window.show();
    const auto ask = [&window](const QString &otherwise,
                               const std::function<void(QMessageBox &)> &look) {
        QTimer::singleShot(0, &window, [&look] {
            if (auto *box = qobject_cast<QMessageBox *>(
                    QApplication::activeModalWidget()))
                look(*box);
        });
        return UiAlerts::confirm(
            &window, QMessageBox::Warning, QStringLiteral("Delete"),
            QStringLiteral("Delete <b>a</b>?\n\n/srv/<b>a</b>\nFor good."),
            QStringLiteral("Delete"), otherwise);
    };

    bool named = false;
    bool plain = true;
    test.check(!ask({},
                    [&](QMessageBox &box) {
                        named =
                            box.text() == QStringLiteral("Delete <b>a</b>?") &&
                            box.informativeText() ==
                                QStringLiteral("/srv/<b>a</b>\nFor good.") &&
                            box.buttons().size() == 2 &&
                            box.button(QMessageBox::Yes)->text() ==
                                QStringLiteral("Delete") &&
                            box.standardButton(box.defaultButton()) ==
                                QMessageBox::Cancel;
                        for (const QLabel *label : box.findChildren<QLabel *>())
                            plain =
                                plain && (label->text().isEmpty() ||
                                          label->textFormat() == Qt::PlainText);
                        pressKey(&box, Qt::Key_Return);
                    }),
               "Enter should not go ahead");
    test.check(named, "the question should be told apart from its details, "
                      "with a button that names the action");
    test.check(plain, "a name in the question should not be read as markup");
    test.check(
        !ask({}, [](QMessageBox &box) { pressKey(&box, Qt::Key_Escape); }),
        "Esc should not go ahead");
    test.check(
        ask({},
            [](QMessageBox &box) { box.button(QMessageBox::Yes)->click(); }),
        "the button that names the action should go ahead");

    QString other;
    test.check(!ask(QStringLiteral("Keep"),
                    [&other](QMessageBox &box) {
                        other = box.defaultButton()->text();
                        pressKey(&box, Qt::Key_Escape);
                    }) &&
                   other == QStringLiteral("Keep"),
               "the other button should have its own words: " +
                   other.toStdString());
}

OPENSCP_TEST(testPermissionsDialogShowsEveryMode, test) {
    const QString path = QStringLiteral("/srv/<b>app</b>");
    PermissionsDialog dialog(path, false);
    dialog.show();
    flushUiEvents();
    const auto labels = dialog.findChildren<QLabel *>();
    test.check(std::any_of(labels.begin(), labels.end(),
                           [&path](const QLabel *label) {
                               return label->text() == path &&
                                      label->textFormat() == Qt::PlainText;
                           }),
               "the dialog should say what gets the permissions");
    bool kept = true;
    for (unsigned int mode = 0; mode <= 0777; ++mode) {
        dialog.setMode(mode);
        kept = kept && dialog.mode() == mode;
    }
    test.check(kept, "the dialog should give back each mode it is given");

    // Tab goes through the boxes along each row, from Read to Execute.
    dialog.setMode(0);
    std::vector<unsigned int> bits;
    for (QWidget *next = dialog.nextInFocusChain(); next != &dialog;
         next = next->nextInFocusChain()) {
        auto *box = qobject_cast<QCheckBox *>(next);
        if (!box || !box->text().isEmpty())
            continue;
        box->setChecked(true);
        bits.push_back(dialog.mode());
        box->setChecked(false);
    }
    test.check(bits == std::vector<unsigned int>{0400, 0040, 0004, 0200, 0020,
                                                 0002, 0100, 0010, 0001},
               "each box should stand for its own permission");

    auto *presets = dialog.findChild<QComboBox *>();
    test.check(presets != nullptr, "the dialog should offer presets");
    if (!presets)
        return;
    dialog.setMode(0644);
    test.check(presets->currentData().toInt() == 0644,
               "a known mode should select its preset");
    presets->setCurrentIndex(presets->findData(0755));
    test.check(dialog.mode() == 0755, "a preset should set its mode");

    PermissionsDialog folder(path, true);
    folder.show();
    flushUiEvents();
    const auto offersTheContents = [](const PermissionsDialog &shown) {
        const auto boxes = shown.findChildren<QCheckBox *>();
        return std::any_of(
            boxes.begin(), boxes.end(), [](const QCheckBox *box) {
                return !box->text().isEmpty() && box->isVisible();
            });
    };
    test.check(offersTheContents(folder) && !offersTheContents(dialog),
               "only a folder should offer to change what is inside");
    test.check(folder.findChild<QComboBox *>()->findData(0644) < 0,
               "a folder should not offer a preset that keeps everyone out");
}

OPENSCP_TEST(testPathSegmentToolTipShowsFolderNamesAsText, test) {
    // A remote folder named like markup was laid out as markup in the
    // tooltip that offers to open it.
    openscpui::PathNavigationBar bar(openscpui::PathFlavor::Remote,
                                     QStringLiteral("/<b>a/reports"));
    bar.resize(480, bar.sizeHint().height());
    bar.show();
    flushUiEvents();
    auto *display = qobject_cast<QLineEdit *>(bar.focusProxy());
    test.check(display != nullptr, "the path bar should have its field");
    if (!display)
        return;
    // A point over the folder's name, whose characters start after "/".
    QPoint over(-1, display->height() / 2);
    for (int x = 0; x < display->width() && over.x() < 0; ++x) {
        if (display->cursorPositionAt(QPoint(x, over.y())) == 3)
            over.setX(x);
    }
    QMouseEvent move(QEvent::MouseMove, QPointF(over),
                     QPointF(display->mapToGlobal(over)), Qt::NoButton,
                     Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(display, &move);
    const QString shown =
        QTextDocumentFragment::fromHtml(display->toolTip()).toPlainText();
    test.check(over.x() >= 0 && shown == QStringLiteral("Open /<b>a"),
               "the tooltip should show the folder's name as text: " +
                   shown.toStdString());
}

OPENSCP_TEST(testFavoriteToolTipShowsFolderNamesAsText, test) {
    const QString favorite = QStringLiteral("/<b>a/reports");
    openscpui::OpenPathDialog dialog(QStringLiteral("/"), {}, {favorite},
                                     Qt::CaseSensitive, QIcon());
    const auto *list = dialog.findChild<QListWidget *>(
        QStringLiteral("openPathFavoritesList"));
    test.check(list && list->count() == 1 &&
                   QTextDocumentFragment::fromHtml(list->item(0)->toolTip())
                           .toPlainText() == favorite,
               "the tooltip should show the folder's name as text");
    test.check(
        list && list->count() == 1 &&
            list->item(0)->text() == QStringLiteral("reports") &&
            list->item(0)->data(Qt::AccessibleDescriptionRole).toString() ==
                favorite,
        "a favorite should have its name first and then its path");
}

OPENSCP_TEST(testOpenPathKeepsTheSpacesOfListedFolders, test) {
    const QString recent = QStringLiteral("/recent ");
    const QString favorite = QStringLiteral("/favorite ");
    openscpui::OpenPathDialog dialog(QStringLiteral("/"), {recent}, {favorite},
                                     Qt::CaseSensitive, QIcon());
    auto *path = dialog.findChild<QComboBox *>();
    auto *list = dialog.findChild<QListWidget *>(
        QStringLiteral("openPathFavoritesList"));
    test.check(path && list && list->count() == 1, "the dialog has its lists");
    if (!path || !list || list->count() != 1)
        return;
    path->setCurrentIndex(path->findText(recent));
    test.check(dialog.selectedPath() == recent,
               "a recent folder should open under its exact name");
    list->setCurrentRow(0);
    test.check(dialog.selectedPath() == favorite,
               "a favorite should open under its exact name");
    path->setEditText(QStringLiteral(" /typed "));
    test.check(dialog.selectedPath() == QStringLiteral("/typed"),
               "a typed path should lose the spaces around it");
}

// Draws the selected rows of a list as Windows 10 does: light, so that the
// text on them stays dark.
class LightSelectionStyle final : public QProxyStyle {
    public:
    LightSelectionStyle() : QProxyStyle(QStringLiteral("fusion")) {
        setObjectName(QStringLiteral("windowsvista"));
    }
    void drawPrimitive(PrimitiveElement element, const QStyleOption *option,
                       QPainter *painter,
                       const QWidget *widget) const override {
        if (element == PE_PanelItemViewItem &&
            (option->state & State_Selected)) {
            painter->fillRect(option->rect, QColor(0xcc, 0xe8, 0xff));
            return;
        }
        QProxyStyle::drawPrimitive(element, option, painter, widget);
    }
};

OPENSCP_TEST(testSelectedRowsStayLegible, test) {
    TemporaryDir folder;
    QFile square(folder.filePath(QStringLiteral("square.svg")));
    test.check(square.open(QIODevice::WriteOnly), "the icon needs its file");
    square.write("<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 16 16'>"
                 "<path fill='currentColor' d='M2 2h12v12H2z'/></svg>");
    square.close();
    const QPalette original = QApplication::palette();
    QPalette palette = original;
    palette.setColor(QPalette::Base, Qt::white);
    palette.setColor(QPalette::Text, Qt::black);
    palette.setColor(QPalette::WindowText, Qt::black);
    palette.setColor(QPalette::Highlight, QColor(0x00, 0x50, 0xb0));
    palette.setColor(QPalette::HighlightedText, Qt::white);
    QApplication::setPalette(palette);

    LightSelectionStyle lightSelection;
    const std::unique_ptr<QStyle> darkSelection(
        QStyleFactory::create(QStringLiteral("fusion")));
    for (QStyle *style :
         {static_cast<QStyle *>(&lightSelection), darkSelection.get()}) {
        QListWidget list;
        list.setStyle(style);
        list.setItemDelegate(new openscpui::TwoLineItemDelegate(&list));
        list.setIconSize(QSize(24, 24));
        auto *item =
            new QListWidgetItem(openscpui::paletteIcon(square.fileName()),
                                QStringLiteral("Build archive"), &list);
        item->setData(Qt::AccessibleDescriptionRole,
                      QStringLiteral("ci@builds.example"));
        item->setSelected(true);
        list.resize(260, 60);
        list.show();
        flushUiEvents();
        const QImage image = list.viewport()->grab().toImage();
        const QRect row = list.visualItemRect(item);
        const auto contrast = [&](int left, int right) {
            const int background =
                qGray(image.pixel(row.right() - 3, row.center().y()));
            int strongest = 0;
            for (int y = row.top() + 2; y < row.bottom() - 2; ++y) {
                for (int x = left; x < right; ++x) {
                    strongest =
                        std::max(strongest, std::abs(qGray(image.pixel(x, y)) -
                                                     background));
                }
            }
            return strongest;
        };
        test.check(contrast(4, 24) > 128 && contrast(40, 200) > 128,
                   "the icon and the text of a selected row should stand out: "
                   "icon " +
                       std::to_string(contrast(4, 24)) + ", text " +
                       std::to_string(contrast(40, 200)));
    }
    QApplication::setPalette(original);
}

OPENSCP_TEST(testPathFieldPreservesAppearanceAndKeyboardNavigation, test) {
    openscpui::PathNavigationBar bar(openscpui::PathFlavor::Remote,
                                     QStringLiteral("/projects/reports"));
    bar.resize(480, bar.sizeHint().height());
    bar.show();
    flushUiEvents();

    auto *display = qobject_cast<QLineEdit *>(bar.focusProxy());
    test.check(display &&
                   display->text() == QStringLiteral("/projects/reports"),
               "the complete path should remain visible in its field");
    if (!display)
        return;

    QAccessibleInterface *interface =
        QAccessible::queryAccessibleInterface(display);
    test.check(display->isReadOnly() &&
                   display->focusPolicy() == Qt::StrongFocus && interface &&
                   interface->role() == QAccessible::EditableText &&
                   interface->state().focusable && interface->state().readOnly,
               "the path field should expose readable and focusable text");
    test.check(!display->accessibleName().trimmed().isEmpty() &&
                   !display->accessibleDescription().trimmed().isEmpty(),
               "the path field should describe its keyboard interaction");
    test.check(!display->property("keyboardFocusVisible").toBool(),
               "the path field should not add an idle focus frame");

    QString requestedPath;
    int openDialogRequests = 0;
    QObject::connect(&bar, &openscpui::PathNavigationBar::pathRequested, &bar,
                     [&](const QString &path) { requestedPath = path; });
    QObject::connect(&bar, &openscpui::PathNavigationBar::openDialogRequested,
                     &bar, [&] { ++openDialogRequests; });

    display->clearFocus();
    flushUiEvents();
    display->setFocus(Qt::TabFocusReason);
    flushUiEvents();
    test.check(display->property("keyboardFocusVisible").toBool(),
               "Tab focus should show the path focus frame");
    sendKey(display, Qt::Key_Left);
    test.check(display->selectedText() == QStringLiteral("projects"),
               "Left should visibly select the parent path segment");
    sendKey(display, Qt::Key_Space);
    test.check(requestedPath == QStringLiteral("/projects"),
               "Space should navigate to a parent path segment");

    sendKey(display, Qt::Key_End);
    sendKey(display, Qt::Key_Return);
    test.check(openDialogRequests == 1,
               "Enter should activate the current-folder action");

    display->clearFocus();
    flushUiEvents();
    test.check(!display->property("keyboardFocusVisible").toBool(),
               "leaving the path field should hide its focus frame");
    display->setFocus(Qt::BacktabFocusReason);
    flushUiEvents();
    test.check(display->property("keyboardFocusVisible").toBool(),
               "Shift+Tab focus should show the path focus frame");

    const QPointF pointerPosition(2.0, 2.0);
    const QPointF globalPointerPosition =
        bar.mapToGlobal(pointerPosition.toPoint());
    QMouseEvent pointerPress(QEvent::MouseButtonPress, pointerPosition,
                             globalPointerPosition, Qt::LeftButton,
                             Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&bar, &pointerPress);
    flushUiEvents();
    test.check(display->hasFocus() &&
                   !display->property("keyboardFocusVisible").toBool(),
               "pointer input elsewhere should hide the path focus frame");

    sendKey(display, Qt::Key_Left);
    test.check(!display->property("keyboardFocusVisible").toBool(),
               "non-traversal keys should not reveal the path focus frame");
    sendKey(display, Qt::Key_Escape, Qt::ShiftModifier);
    test.check(display->property("keyboardFocusVisible").toBool(),
               "Shift+Esc should reveal the current path focus frame");

    const int initialFontHeight = display->fontMetrics().height();
    QFont largerFont = bar.font();
    largerFont.setPointSize(qMax(18, largerFont.pointSize() + 6));
    bar.setFont(largerFont);
    flushUiEvents();
    test.check(display->fontMetrics().height() > initialFontHeight,
               "path navigation should inherit larger accessibility fonts");
}

OPENSCP_TEST(testDisablingTheFocusedViewDoesNotPassTheFocusOn, test) {
    // The remote panel while it lists a folder, with the main toolbar's
    // "Disconnect" next in the window's order.
    OrderedFocusWindow window;
    auto *layout = new QVBoxLayout(&window);
    auto *panel = new DragAwareTreeView(&window);
    auto *disconnect = new QPushButton(QStringLiteral("Disconnect"), &window);
    auto *path = new QLineEdit(&window);
    layout->addWidget(panel);
    layout->addWidget(disconnect);
    layout->addWidget(path);
    window.order = {panel, disconnect, path};
    window.show();
    flushUiEvents();

    panel->setFocus(Qt::OtherFocusReason);
    panel->setEnabled(false);
    flushUiEvents();
    test.check(QApplication::focusWidget() == disconnect,
               "disabling the focused view passes the focus to the next "
               "widget, which a listing must not do");
    panel->setEnabled(true);
    panel->setFocus(Qt::OtherFocusReason);
    flushUiEvents();

    const bool held = openscpui::disableWithoutPassingFocus(panel);
    flushUiEvents();
    test.check(held && !panel->isEnabled() &&
                   QApplication::focusWidget() == nullptr,
               "while the view is disabled, no other widget should get the "
               "focus, so Enter cannot press Disconnect");
    openscpui::enableRestoringFocus(panel, held);
    flushUiEvents();
    test.check(panel->isEnabled() && QApplication::focusWidget() == panel,
               "the view should get the focus back once enabled");

    const bool heldAgain = openscpui::disableWithoutPassingFocus(panel);
    path->setFocus(Qt::MouseFocusReason);
    openscpui::enableRestoringFocus(panel, heldAgain);
    flushUiEvents();
    test.check(QApplication::focusWidget() == path,
               "focus the user moved meanwhile should stay where it went");
}

OPENSCP_TEST(testPathFieldKeyboardCanReachTheRoot, test) {
    openscpui::PathNavigationBar bar(openscpui::PathFlavor::Remote,
                                     QStringLiteral("/projects/reports"));
    bar.show();
    flushUiEvents();

    auto *display = qobject_cast<QLineEdit *>(bar.focusProxy());
    if (!display) {
        test.check(false, "the path field should exist");
        return;
    }

    QString requestedPath;
    QObject::connect(&bar, &openscpui::PathNavigationBar::pathRequested, &bar,
                     [&](const QString &path) { requestedPath = path; });
    display->setFocus(Qt::TabFocusReason);
    sendKey(display, Qt::Key_Home);
    sendKey(display, Qt::Key_Return);
    test.check(requestedPath == QStringLiteral("/"),
               "Home and Enter should navigate to the root segment");
}

OPENSCP_TEST(testPathFieldNamesTheHomeFolder, test) {
    const QString home = QDir::cleanPath(QDir::homePath());
    const QString folder = home + QStringLiteral("/Documents/2026");
    openscpui::PathNavigationBar bar(openscpui::PathFlavor::Local, folder);
    bar.show();
    flushUiEvents();

    auto *display = qobject_cast<QLineEdit *>(bar.focusProxy());
    test.check(display &&
                   display->text() == QDir::toNativeSeparators(QStringLiteral(
                                          "Home/Documents/2026")) &&
                   bar.path() == folder,
               "the field should show the home folder by its name");
    if (!display)
        return;

    QString requestedPath;
    QObject::connect(&bar, &openscpui::PathNavigationBar::pathRequested, &bar,
                     [&](const QString &path) { requestedPath = path; });
    display->setFocus(Qt::TabFocusReason);
    sendKey(display, Qt::Key_Home);
    sendKey(display, Qt::Key_Return);
    test.check(requestedPath == home,
               "the name of the home folder should lead to it");

    display->selectAll();
    sendKey(display, Qt::Key_C, Qt::ControlModifier);
    test.check(QGuiApplication::clipboard()->text() ==
                   QDir::toNativeSeparators(folder),
               "copying what the field shows should give the real path");
}

OPENSCP_TEST(testPathFieldClickRequiresMatchingPressAndRelease, test) {
    openscpui::PathNavigationBar bar(openscpui::PathFlavor::Remote,
                                     QStringLiteral("/projects/reports"));
    bar.resize(480, bar.sizeHint().height());
    bar.show();
    flushUiEvents();

    auto *display = qobject_cast<QLineEdit *>(bar.focusProxy());
    test.check(display, "the path field should exist");
    if (!display)
        return;

    int navigationRequests = 0;
    QString requestedPath;
    QObject::connect(&bar, &openscpui::PathNavigationBar::pathRequested, &bar,
                     [&](const QString &path) {
                         ++navigationRequests;
                         requestedPath = path;
                     });

    const QPoint projects = textPosition(display, 4);
    sendMouseEvent(display, QEvent::MouseButtonRelease, projects,
                   Qt::LeftButton, Qt::NoButton);
    test.check(navigationRequests == 0,
               "a release without a matching press should do nothing");
    navigationRequests = 0;
    requestedPath.clear();

    sendMouseEvent(display, QEvent::MouseButtonPress, projects, Qt::LeftButton,
                   Qt::LeftButton);
    sendMouseEvent(display, QEvent::MouseButtonRelease, projects,
                   Qt::LeftButton, Qt::NoButton);
    test.check(navigationRequests == 1 &&
                   requestedPath == QStringLiteral("/projects"),
               "a click should activate the segment where it began");
}

OPENSCP_TEST(testPathFieldDragCancelsActivation, test) {
    openscpui::PathNavigationBar bar(openscpui::PathFlavor::Remote,
                                     QStringLiteral("/projects/reports"));
    bar.resize(480, bar.sizeHint().height());
    bar.show();
    flushUiEvents();

    auto *display = qobject_cast<QLineEdit *>(bar.focusProxy());
    test.check(display, "the path field should exist");
    if (!display)
        return;

    int navigationRequests = 0;
    int openDialogRequests = 0;
    QObject::connect(&bar, &openscpui::PathNavigationBar::pathRequested, &bar,
                     [&](const QString &) { ++navigationRequests; });
    QObject::connect(&bar, &openscpui::PathNavigationBar::openDialogRequested,
                     &bar, [&] { ++openDialogRequests; });

    const QPoint projects = textPosition(display, 4);
    const QPoint reports = textPosition(display, 12);
    sendMouseEvent(display, QEvent::MouseButtonPress, projects, Qt::LeftButton,
                   Qt::LeftButton);
    sendMouseEvent(display, QEvent::MouseMove, reports, Qt::NoButton,
                   Qt::LeftButton);
    sendMouseEvent(display, QEvent::MouseMove, projects, Qt::NoButton,
                   Qt::LeftButton);
    sendMouseEvent(display, QEvent::MouseButtonRelease, projects,
                   Qt::LeftButton, Qt::NoButton);
    test.check(navigationRequests == 0 && openDialogRequests == 0,
               "dragging to another segment should cancel activation");

    const QPoint outside(-4, display->height() / 2);
    sendMouseEvent(display, QEvent::MouseButtonPress, projects, Qt::LeftButton,
                   Qt::LeftButton);
    sendMouseEvent(display, QEvent::MouseMove, outside, Qt::NoButton,
                   Qt::LeftButton);
    sendMouseEvent(display, QEvent::MouseMove, projects, Qt::NoButton,
                   Qt::LeftButton);
    sendMouseEvent(display, QEvent::MouseButtonRelease, projects,
                   Qt::LeftButton, Qt::NoButton);
    test.check(navigationRequests == 0 && openDialogRequests == 0,
               "dragging outside the field should cancel activation");
}

OPENSCP_TEST(testPathFieldDoubleClickActivatesOnce, test) {
    openscpui::PathNavigationBar bar(openscpui::PathFlavor::Remote,
                                     QStringLiteral("/projects/reports"));
    bar.resize(480, bar.sizeHint().height());
    bar.show();
    flushUiEvents();

    auto *display = qobject_cast<QLineEdit *>(bar.focusProxy());
    test.check(display, "the path field should exist");
    if (!display)
        return;

    int navigationRequests = 0;
    QObject::connect(&bar, &openscpui::PathNavigationBar::pathRequested, &bar,
                     [&](const QString &) { ++navigationRequests; });

    const QPoint projects = textPosition(display, 4);
    sendMouseEvent(display, QEvent::MouseButtonPress, projects, Qt::LeftButton,
                   Qt::LeftButton);
    sendMouseEvent(display, QEvent::MouseButtonRelease, projects,
                   Qt::LeftButton, Qt::NoButton);
    sendMouseEvent(display, QEvent::MouseButtonDblClick, projects,
                   Qt::LeftButton, Qt::LeftButton);
    sendMouseEvent(display, QEvent::MouseButtonRelease, projects,
                   Qt::LeftButton, Qt::NoButton);

    test.check(navigationRequests == 1,
               "a double click should activate its segment exactly once");
}

OPENSCP_TEST(testToolbarActionsParticipateInKeyboardTraversal, test) {
    OrderedFocusWindow window;
    auto *layout = new QVBoxLayout(&window);
    auto *beforeToolbar = new QLineEdit(&window);
    auto *toolbar = new QToolBar(&window);
    QAction *firstAction = toolbar->addAction(QStringLiteral("&First"));
    QAction *disabledAction = toolbar->addAction(QStringLiteral("Disabled"));
    QAction *lastAction = toolbar->addAction(QStringLiteral("Last"));
    disabledAction->setEnabled(false);
    int firstActionTriggers = 0;
    QObject::connect(firstAction, &QAction::triggered, &window,
                     [&] { ++firstActionTriggers; });
    layout->addWidget(beforeToolbar);
    layout->addWidget(toolbar);
    openscpui::configureToolbarKeyboardNavigation(toolbar);
    window.order.push_back(beforeToolbar);
    window.order.append(openscpui::toolbarKeyboardFocusWidgets(toolbar));
    window.show();
    flushUiEvents();

    auto *firstButton =
        qobject_cast<QToolButton *>(toolbar->widgetForAction(firstAction));
    auto *disabledButton =
        qobject_cast<QToolButton *>(toolbar->widgetForAction(disabledAction));
    auto *lastButton =
        qobject_cast<QToolButton *>(toolbar->widgetForAction(lastAction));
    test.check(firstButton && disabledButton && lastButton,
               "toolbar action buttons should be available");
    if (!firstButton || !disabledButton || !lastButton)
        return;

    test.check(firstButton->focusPolicy() == Qt::TabFocus &&
                   disabledButton->focusPolicy() == Qt::TabFocus &&
                   lastButton->focusPolicy() == Qt::TabFocus,
               "toolbar actions should explicitly accept keyboard traversal");
    test.check(!firstButton->testAttribute(Qt::WA_MacShowFocusRect) &&
                   !(firstButton->focusPolicy() & Qt::ClickFocus) &&
                   !firstButton->property("keyboardFocusVisible").toBool(),
               "toolbar focus cues should be explicit and keyboard-only");
    const auto spokenName = [](QWidget *control) {
        QAccessibleInterface *interface =
            QAccessible::queryAccessibleInterface(control);
        return interface ? interface->text(QAccessible::Name) : QString();
    };
    test.check(spokenName(firstButton) == QStringLiteral("First") &&
                   spokenName(lastButton) == QStringLiteral("Last"),
               "icon toolbar actions should be named by their text");

    beforeToolbar->setFocus(Qt::TabFocusReason);
    flushUiEvents();
    sendKey(beforeToolbar, Qt::Key_Tab);
    test.check(QApplication::focusWidget() == firstButton,
               "Tab should enter a toolbar at its first enabled action");
    auto *focusIndicator = firstButton->findChild<QWidget *>(
        QStringLiteral("keyboardFocusIndicator"), Qt::FindDirectChildrenOnly);
    test.check(firstButton->property("keyboardFocusVisible").toBool() &&
                   focusIndicator && focusIndicator->isVisible(),
               "Tab should show a visible focus outline on a toolbar action");

    sendKey(firstButton, Qt::Key_Space);
    sendKey(firstButton, Qt::Key_Return);
    test.check(firstActionTriggers == 2,
               "Space and Enter should each activate a focused toolbar action");

    sendKey(firstButton, Qt::Key_Tab);
    test.check(QApplication::focusWidget() == lastButton,
               "Tab should move to the next enabled toolbar action");
    test.check(!firstButton->property("keyboardFocusVisible").toBool() &&
                   lastButton->property("keyboardFocusVisible").toBool(),
               "the focus outline should follow keyboard traversal");

    sendKey(lastButton, Qt::Key_Backtab, Qt::ShiftModifier);
    test.check(QApplication::focusWidget() == firstButton,
               "Shift+Tab should move to the previous enabled toolbar action");
    test.check(firstButton->property("keyboardFocusVisible").toBool(),
               "Shift+Tab should also show the toolbar focus outline");

    const QPointF localPosition(2.0, 2.0);
    const QPointF globalPosition =
        beforeToolbar->mapToGlobal(localPosition.toPoint());
    QMouseEvent mousePress(QEvent::MouseButtonPress, localPosition,
                           globalPosition, Qt::LeftButton, Qt::LeftButton,
                           Qt::NoModifier);
    QApplication::sendEvent(beforeToolbar, &mousePress);
    flushUiEvents();
    test.check(QApplication::focusWidget() == firstButton &&
                   !firstButton->property("keyboardFocusVisible").toBool() &&
                   focusIndicator && !focusIndicator->isVisible(),
               "using the mouse should hide the keyboard-only focus outline");

    auto *extension = openscpui::toolbarPopupExtensionButton(toolbar);
    test.check(extension && extension->menu() && !extension->isCheckable() &&
                   !extension->isChecked(),
               "the semantic toolbar extension adapter should find and "
               "normalize the popup button");
    if (extension && extension->menu()) {
        extension->setObjectName(QStringLiteral("renamedQtExtension"));
        extension->setCheckable(true);
        extension->setChecked(true);
        extension->setDown(true);
        extension->menu()->show();
        flushUiEvents();
        extension->menu()->hide();
        flushUiEvents();
        test.check(!extension->isDown() && !extension->isChecked(),
                   "closing the overflow menu should clear its pressed state "
                   "without relying on a private Qt object name");
    }

    // As the favorite star does when it is turned on.
    lastAction->setText(QStringLiteral("Renamed"));
    test.check(spokenName(lastButton) == QStringLiteral("Renamed"),
               "a toolbar button should follow the text of its action");
}

OPENSCP_TEST(testFilePanelShowsKeyboardOnlyFocusOutline, test) {
    OrderedFocusWindow window;
    auto *layout = new QVBoxLayout(&window);
    auto *beforePanel = new QLineEdit(&window);
    auto *panel = new DragAwareTreeView(&window);
    layout->addWidget(beforePanel);
    layout->addWidget(panel);
    window.order = {beforePanel, panel};
    window.resize(420, 280);
    window.show();
    flushUiEvents();

    auto *focusIndicator = panel->findChild<QWidget *>(
        QStringLiteral("keyboardFocusIndicator"), Qt::FindDirectChildrenOnly);
    test.check(focusIndicator && !focusIndicator->isVisible() &&
                   !panel->property("keyboardFocusVisible").toBool(),
               "a file panel should not show an idle focus outline");

    beforePanel->setFocus(Qt::TabFocusReason);
    sendKey(beforePanel, Qt::Key_Tab);
    test.check(QApplication::focusWidget() == panel &&
                   panel->property("keyboardFocusVisible").toBool() &&
                   focusIndicator && focusIndicator->isVisible(),
               "Tab focus should outline the complete file panel");

    const QPointF localPosition(4.0, 4.0);
    const QPointF globalPosition =
        panel->viewport()->mapToGlobal(localPosition.toPoint());
    QMouseEvent mousePress(QEvent::MouseButtonPress, localPosition,
                           globalPosition, Qt::LeftButton, Qt::LeftButton,
                           Qt::NoModifier);
    QApplication::sendEvent(panel->viewport(), &mousePress);
    flushUiEvents();
    test.check(!panel->property("keyboardFocusVisible").toBool() &&
                   focusIndicator && !focusIndicator->isVisible(),
               "using the mouse should hide the panel focus outline");

    sendKey(panel, Qt::Key_Down);
    test.check(!panel->property("keyboardFocusVisible").toBool() &&
                   focusIndicator && !focusIndicator->isVisible(),
               "non-traversal keys should not reveal the panel focus outline");

    sendKey(panel, Qt::Key_Escape);
    test.check(!panel->property("keyboardFocusVisible").toBool() &&
                   focusIndicator && !focusIndicator->isVisible(),
               "Esc should not reveal the panel focus outline");

    sendKey(panel, Qt::Key_Escape, Qt::ShiftModifier);
    test.check(panel->property("keyboardFocusVisible").toBool() &&
                   focusIndicator && focusIndicator->isVisible(),
               "Shift+Esc should reveal the panel focus outline");
}

// They were painted over it, so that side was missing.
OPENSCP_TEST(testTheFocusOutlineStaysOverTheScrollBars, test) {
    OrderedFocusWindow window;
    auto *layout = new QVBoxLayout(&window);
    auto *beforePanel = new QLineEdit(&window);
    auto *panel = new DragAwareTreeView(&window);
    QStandardItemModel model(80, 1);
    panel->setModel(&model);
    layout->addWidget(beforePanel);
    layout->addWidget(panel);
    window.order = {beforePanel, panel};
    window.resize(420, 280);
    window.show();
    beforePanel->setFocus(Qt::TabFocusReason);
    sendKey(beforePanel, Qt::Key_Tab);

    const auto isWhole = [&] {
        flushUiEvents();
        const QImage picture = panel->grab().toImage();
        const QColor outline = panel->palette().color(QPalette::Highlight);
        return picture.pixelColor(picture.width() - 1, picture.height() / 2) ==
               outline;
    };
    test.check(isWhole(), "the outline should be whole");
    window.resize(420, 320);
    model.setRowCount(160);
    test.check(isWhole(), "nor should a new layout of the list cut it");
}

// Name, Size and Modified left empty room or needed to scroll sideways.
OPENSCP_TEST(testTheNamesOfAFilePanelTakeItsFreeRoom, test) {
    QStandardItemModel model(80, 3);
    DragAwareTreeView panel;
    panel.setModel(&model);
    QHeaderView *columns = panel.header();
    columns->resizeSection(1, 80);
    columns->resizeSection(2, 120);
    panel.resize(600, 160);
    panel.show();
    flushUiEvents();
    const int name = columns->sectionSize(0);
    test.check(columns->length() == panel.viewport()->width() &&
                   columns->sectionSize(1) == 80,
               "the columns should fill the panel");

    const int date = columns->sectionPosition(2);
    model.setRowCount(1);
    flushUiEvents();
    test.check(columns->length() == panel.viewport()->width() &&
                   columns->sectionPosition(2) == date,
               "a scroll bar that goes away should move no column");

    panel.resize(800, 160);
    flushUiEvents();
    test.check(columns->sectionSize(0) == name + 200 &&
                   columns->sectionSize(1) == 80,
               "a wider panel should only make its names wider");
    columns->setSectionHidden(1, true);
    flushUiEvents();
    test.check(columns->sectionSize(0) == name + 280,
               "a column that hides should leave its room to the names");
    columns->setSectionHidden(1, false);
    flushUiEvents();
    test.check(columns->sectionSize(0) == name + 200,
               "a column that shows should take its room from the names");
    panel.resize(200, 160);
    flushUiEvents();
    test.check(columns->sectionSize(0) >= 150,
               "a narrow panel should still show its names");
}

// In a small window they were cut, and the panel had to scroll sideways.
OPENSCP_TEST(testDatesLeaveOutTheirTimeInANarrowPanel, test) {
    // Keeps the last text that a cell wrote: the one of the last column.
    class WritingStyle final : public QProxyStyle {
        public:
        void drawControl(ControlElement element, const QStyleOption *option,
                         QPainter *painter,
                         const QWidget *widget) const override {
            if (element == CE_ItemViewItem)
                written =
                    static_cast<const QStyleOptionViewItem *>(option)->text;
            QProxyStyle::drawControl(element, option, painter, widget);
        }
        mutable QString written;
    };
    WritingStyle style;
    QStandardItemModel model(1, 3);
    model.setHorizontalHeaderLabels({QString(), QString(), QString()});
    const QString day = QStringLiteral("12/28/28");
    const QString whole = day + QStringLiteral(" 10:58 PM");
    auto *date = new QStandardItem(whole);
    date->setData(day, openscpui::kShortDateRole);
    model.setItem(0, 2, date);
    DragAwareTreeView panel;
    panel.setStyle(&style);
    panel.setModel(&model);
    panel.header()->resizeSection(1, 60);
    const auto widthFor = [&](const QString &text) {
        return panel.fontMetrics().horizontalAdvance(text) + 16;
    };
    panel.setDateColumn(2, widthFor(whole), widthFor(day));
    panel.show();

    const auto writtenDate = [&] {
        flushUiEvents();
        panel.viewport()->grab();
        return style.written;
    };
    // Too little for the other columns and a name of 150.
    const int narrow = 60 + widthFor(whole) + 140;
    panel.resize(500, 160);
    test.check(writtenDate() == whole &&
                   panel.header()->sectionSize(2) >= widthFor(whole),
               "with room, a date should have its time");
    panel.resize(narrow, 160);
    test.check(writtenDate() == day && panel.header()->sectionSize(0) > 150 &&
                   panel.horizontalScrollBar()->maximum() == 0,
               "without it, the names should have the room of the time");
    panel.resize(500, 160);
    test.check(writtenDate() == whole,
               "a wider panel should show the time again");

    panel.header()->resizeSection(2, widthFor(whole) + 40);
    panel.resize(narrow, 160);
    flushUiEvents();
    test.check(panel.header()->sectionSize(2) >= widthFor(whole) + 40,
               "a width chosen by hand should stay");
}

// It is a list to go through, and a click or a key on a site connects to it.
OPENSCP_TEST(testASavedSiteAnswersAsAButton, test) {
    OrderedFocusWindow window;
    auto *layout = new QVBoxLayout(&window);
    auto *before = new QLineEdit(&window);
    auto *sites = new openscpui::SavedSiteList(&window);
    layout->addWidget(before);
    layout->addWidget(sites);
    auto *list =
        sites->findChild<QTreeWidget *>(QStringLiteral("panelSiteList"));
    auto *connectButton = sites->findChild<QPushButton *>(
        QStringLiteral("connectToServerButton"));
    test.check(list && connectButton, "the sites should have their list");
    if (!list || !connectButton)
        return;
    window.order = {before, list};
    SiteEntry tests;
    tests.name = QStringLiteral("<b>Tests</b>");
    tests.opt.host = "tests.example";
    SiteEntry archive;
    archive.name = QStringLiteral("archive");
    archive.opt.host = "archive.example";
    SiteEntry web;
    web.name = QStringLiteral("Web");
    web.opt.host = "web.example";
    sites->setSites({web, archive, tests});
    window.show();
    flushUiEvents();
    QStringList chosen;
    QObject::connect(sites, &openscpui::SavedSiteList::siteChosen, &window,
                     [&chosen](const SiteEntry &site) { chosen << site.name; });

    before->setFocus(Qt::TabFocusReason);
    sendKey(before, Qt::Key_Tab);
    test.check(list->hasFocus() && list->currentItem() == list->topLevelItem(0),
               "whoever arrives with the keyboard should see where they are");
    sendKey(list, Qt::Key_Down);
    for (const Qt::Key key : {Qt::Key_Return, Qt::Key_Enter, Qt::Key_Space})
        sendKey(list, key);
    test.check(chosen == QStringList(3, archive.name),
               "each key that presses a button should choose the site: " +
                   chosen.join(QStringLiteral(", ")).toStdString());
    chosen.clear();
    const QPoint place = list->visualItemRect(list->topLevelItem(2)).center();
    sendMouseEvent(list->viewport(), QEvent::MouseButtonPress, place,
                   Qt::LeftButton, Qt::LeftButton);
    sendMouseEvent(list->viewport(), QEvent::MouseButtonRelease, place,
                   Qt::LeftButton, Qt::NoButton);
    test.check(chosen == QStringList{web.name},
               "one click should choose the site");
    test.check(
        QTextDocumentFragment::fromHtml(list->topLevelItem(0)->toolTip(0))
                .toPlainText() == QStringLiteral("<b>Tests</b>\ntests.example"),
        "the name of a site should never be read as markup");

    int otherServer = 0;
    QObject::connect(sites, &openscpui::SavedSiteList::otherServerRequested,
                     &window, [&otherServer] { ++otherServer; });
    test.check(!connectButton->isVisible(), "the sites need no other button");
    sites->setSites({});
    sites->setFocus();
    test.check(!list->isVisible() && connectButton->hasFocus(),
               "without sites there should be a button to start with");
    connectButton->click();
    test.check(otherServer == 1, "it should ask for the server");
}

OPENSCP_TEST(testATextThatDoesNotFitCanStillBeRead, test) {
    const QString text = QStringLiteral("a <long> name that does not fit.txt");
    openscpui::ElidedLabel label(Qt::ElideMiddle);
    label.setText(text);
    label.resize(60, 20);
    label.show();
    flushUiEvents();
    const auto toolTip = [&label] {
        QHelpEvent help(QEvent::ToolTip, QPoint(5, 5),
                        label.mapToGlobal(QPoint(5, 5)));
        QApplication::sendEvent(&label, &help);
        return QTextDocumentFragment::fromHtml(QToolTip::text()).toPlainText();
    };
    const QAccessibleInterface *interface =
        QAccessible::queryAccessibleInterface(&label);
    test.check(interface && interface->text(QAccessible::Name) == text,
               "a screen reader should read all of it");
    test.check(label.minimumSizeHint().width() <= 60,
               "the text should not keep its window from getting narrower");
    test.check(toolTip() == text, "pointing at it should show all of it");
    label.resize(label.sizeHint());
    // A tool tip takes a moment to go.
    test.check(waitUntil([&] { return toolTip().isEmpty(); }),
               "a text that fits should not be said twice");
}

// Nothing but color or an icon would tell a failure from its reason.
OPENSCP_TEST(testTheStatusBarGivesTheReasonAsText, test) {
    QWidget window;
    openscpui::StatusCell cell(false, &window);
    const QString text = QStringLiteral("Could not copy <b>.txt");
    const QString reason = QStringLiteral("The disk is full");
    cell.setContent({}, text, QStringLiteral("16:20"), reason);
    const QLabel *label = cell.findChild<QLabel *>();
    const QString toolTip =
        QTextDocumentFragment::fromHtml(label->toolTip()).toPlainText();
    test.check(label->text() == text &&
                   label->accessibleDescription() == reason &&
                   toolTip == text + QLatin1Char('\n') + reason,
               "who points at it and a screen reader should get the reason: " +
                   toolTip.toStdString());
    cell.cover(QStringLiteral("Two\nlines"));
    test.check(label->text() == QStringLiteral("Two lines") &&
                   label->accessibleDescription().isEmpty() &&
                   label->toolTip().isEmpty(),
               "a message should not keep the reason of what it covers");
    cell.setBlank(true);
    test.check(label->text() == QStringLiteral("Two lines"),
               "a message should be read even over nothing");
    cell.cover({});
    test.check(label->text().isEmpty() && label->toolTip().isEmpty(),
               "what is told somewhere else should not be said twice");
    cell.setBlank(false);
    test.check(label->text() == text, "and then it should be back");

    openscpui::PanelWarning warning(&window);
    test.check(warning.isHidden(), "without a warning there should be no band");
    warning.setText(QStringLiteral("FTP traffic is not encrypted"));
    test.check(!warning.isHidden() &&
                   warning.findChild<QLabel *>()->text().startsWith(
                       QStringLiteral("FTP")),
               "a warning should be read in its panel");
    warning.setText({});
    test.check(warning.isHidden(), "the band should go with its warning");
}

OPENSCP_TEST(testFilePanelScrollBarsHideWhenIdleOnlyOnMacos, test) {
    QStandardItemModel model(80, 3);
    for (int row = 0; row < model.rowCount(); ++row) {
        model.setData(model.index(row, 0),
                      QStringLiteral("long-file-name-%1.txt").arg(row));
    }

    DragAwareTreeView panel;
    panel.setModel(&model);
    panel.header()->resizeSection(1, 600);
    panel.resize(240, 160);
    panel.show();
    flushUiEvents();

    test.check(panel.verticalScrollBar()->maximum() > 0 &&
                   panel.horizontalScrollBar()->maximum() > 0,
               "the fixture should require both file-panel scrollbars");
    test.check(panel.verticalScrollBarPolicy() == Qt::ScrollBarAsNeeded &&
                   panel.horizontalScrollBarPolicy() == Qt::ScrollBarAsNeeded,
               "file-panel scrollbars should be available when shown");

    const auto scrollBarsAreHidden = [&panel] {
        return panel.verticalScrollBarPolicy() == Qt::ScrollBarAlwaysOff &&
               panel.horizontalScrollBarPolicy() == Qt::ScrollBarAlwaysOff;
    };
#ifdef Q_OS_MACOS
    test.check(waitUntil(scrollBarsAreHidden, std::chrono::milliseconds(3000)),
               "file-panel scrollbars should hide after inactivity");
#else
    // Elsewhere a hidden bar could not be dragged with the mouse.
    test.check(!waitUntil(scrollBarsAreHidden, std::chrono::milliseconds(3000)),
               "file-panel scrollbars should stay visible outside macOS");
#endif

    const int initialScrollPosition = panel.verticalScrollBar()->value();
    const QPoint localPosition = panel.viewport()->rect().center();
    QWheelEvent wheelEvent(
        QPointF(localPosition),
        QPointF(panel.viewport()->mapToGlobal(localPosition)), QPoint(),
        QPoint(0, -120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase,
        false);
    QApplication::sendEvent(panel.viewport(), &wheelEvent);
    flushUiEvents();

    test.check(panel.verticalScrollBar()->value() > initialScrollPosition,
               "the wheel should scroll the file panel");
    test.check(panel.verticalScrollBarPolicy() == Qt::ScrollBarAsNeeded &&
                   panel.horizontalScrollBarPolicy() == Qt::ScrollBarAsNeeded,
               "scrolling should show both file-panel scrollbars");
#ifdef Q_OS_MACOS
    test.check(waitUntil(scrollBarsAreHidden, std::chrono::milliseconds(3000)),
               "file-panel scrollbars should hide again after scrolling");
#endif
}

OPENSCP_TEST(testPointerDialogCloseDoesNotCreateKeyboardFocus, test) {
    QWidget window;
    auto *layout = new QVBoxLayout(&window);
    auto *beforePanel = new QLineEdit(&window);
    auto *panel = new DragAwareTreeView(&window);
    layout->addWidget(beforePanel);
    layout->addWidget(panel);
    window.show();
    flushUiEvents();

    auto *tracker = openscpui::inputModalityTracker();
    test.check(tracker != nullptr,
               "the input modality tracker should be available");
    if (!tracker)
        return;

    sendKey(beforePanel, Qt::Key_Escape, Qt::ShiftModifier);
    test.check(tracker->isKeyboardActive(),
               "Shift+Esc should activate keyboard focus cues");

    const QPointF titleBarPosition(4.0, 4.0);
    const QPointF titleBarGlobalPosition =
        window.mapToGlobal(titleBarPosition.toPoint());
    QMouseEvent nativeTitleBarPress(
        QEvent::NonClientAreaMouseButtonPress, titleBarPosition,
        titleBarGlobalPosition, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&window, &nativeTitleBarPress);
    beforePanel->setFocus(Qt::OtherFocusReason);
    panel->setFocus(Qt::TabFocusReason);
    flushUiEvents();

    test.check(!tracker->isKeyboardActive(),
               "a native title-bar click should activate pointer modality");
    test.check(!panel->property("keyboardFocusVisible").toBool(),
               "focus restoration after a pointer close should not look like "
               "Tab navigation");
}

OPENSCP_TEST(testAboutDialogOpensCompactStructuredCredits, test) {
    AboutDialog dialog;
    dialog.show();
    flushUiEvents();

    auto *creditsButton =
        dialog.findChild<QPushButton *>(QStringLiteral("aboutCreditsButton"));
    test.check(creditsButton != nullptr,
               "the About dialog should expose its credits on demand");
    if (!creditsButton)
        return;

    const QSize aboutMinimum = dialog.minimumSize();
    test.check(aboutMinimum.width() >= 440 &&
                   aboutMinimum.height() >= dialog.minimumSizeHint().height(),
               "the About dialog should enforce its compact minimum size");
    test.check(dialog.size() == QSize(460, 0).expandedTo(aboutMinimum),
               "the About dialog should open as tall as its content");
    auto *buttons = dialog.findChild<QDialogButtonBox *>();
    QPushButton *closeButton =
        buttons ? buttons->button(QDialogButtonBox::Close) : nullptr;
    test.check(closeButton && closeButton->isDefault() &&
                   !creditsButton->autoDefault(),
               "Enter should close the About dialog, not open the credits");
    dialog.resize(1, 1);
    flushUiEvents();
    test.check(dialog.size() == aboutMinimum && creditsButton->isVisible() &&
                   dialog.contentsRect().contains(creditsButton->geometry()),
               "the About dialog should keep its actions usable at minimum "
               "size");

    bool structuredCreditsFound = false;
    bool compactCreditsFound = false;
    bool minimumCreditsFound = false;
    bool readableCreditsFound = false;
    QTimer::singleShot(
        0, &dialog,
        [&dialog, &structuredCreditsFound, &compactCreditsFound,
         &minimumCreditsFound, &readableCreditsFound] {
            auto *creditsDialog =
                dialog.findChild<QDialog *>(QStringLiteral("creditsDialog"));
            if (!creditsDialog)
                return;
            auto *componentList = creditsDialog->findChild<QListWidget *>(
                QStringLiteral("creditComponentList"));
            auto *details = creditsDialog->findChild<QTextBrowser *>(
                QStringLiteral("creditDetailsBrowser"));
            structuredCreditsFound = componentList &&
                                     componentList->count() > 0 && details &&
                                     !details->toPlainText().isEmpty();
            readableCreditsFound =
                componentList &&
                componentList
                        ->findItems(QStringLiteral("Qt 6"), Qt::MatchExactly)
                        .size() == 1 &&
                details && !details->toHtml().contains(QStringLiteral("<ul")) &&
                !details->toHtml().contains(QStringLiteral("<li"));
            const QSize creditsMinimum = creditsDialog->minimumSize();
            compactCreditsFound =
                creditsMinimum.width() >= 520 &&
                creditsMinimum.height() >= 340 &&
                creditsDialog->size() ==
                    QSize(560, 360).expandedTo(creditsMinimum);
            creditsDialog->resize(1, 1);
            flushUiEvents();
            minimumCreditsFound =
                creditsDialog->size() == creditsMinimum && componentList &&
                componentList->width() >= componentList->minimumWidth() &&
                details && details->width() > 0;
            creditsDialog->reject();
        });
    creditsButton->click();

    test.check(structuredCreditsFound,
               "credits should use a component list with focused details");
    test.check(compactCreditsFound,
               "the credits browser should open at its compact preferred "
               "size");
    test.check(minimumCreditsFound,
               "the credits browser should preserve both panes at minimum "
               "size");
    test.check(readableCreditsFound,
               "credits should use concise component names and field rows, "
               "not Markdown bullets");
}

OPENSCP_TEST(testTransferQueueUsesNativeFocusAndAccessibleState, test) {
    TransferManager manager;
    TransferQueueDialog dialog(&manager);
    dialog.resize(dialog.minimumSize());
    dialog.show();
    flushUiEvents();

    auto *table =
        dialog.findChild<QTableView *>(QStringLiteral("transferQueueTable"));
    test.check(table != nullptr, "the transfer table should be discoverable");
    if (!table)
        return;

    QAccessibleInterface *tableInterface =
        QAccessible::queryAccessibleInterface(table);
    test.check(table->focusPolicy() != Qt::NoFocus &&
                   table->styleSheet().isEmpty(),
               "the transfer table should retain the platform focus style");
    test.check(tableInterface && tableInterface->role() == QAccessible::Table &&
                   tableInterface->tableInterface(),
               "the transfer table should expose table semantics");

    auto *summary =
        dialog.findChild<QWidget *>(QStringLiteral("transferQueueSummary"));
    auto *selectionActions = dialog.findChild<QWidget *>(
        QStringLiteral("transferQueueSelectionActions"));
    auto *globalActions = dialog.findChild<QWidget *>(
        QStringLiteral("transferQueueGlobalActions"));
    auto *emptyState =
        dialog.findChild<QLabel *>(QStringLiteral("transferQueueEmptyState"));
    auto *badge =
        dialog.findChild<QLabel *>(QStringLiteral("transferBadgeRunning"));
    test.check(summary && !summary->accessibleName().trimmed().isEmpty(),
               "the queue summary should have an accessible group name");
    test.check(badge && badge->frameShape() == QFrame::NoFrame &&
                   badge->styleSheet().isEmpty() &&
                   !badge->testAttribute(Qt::WA_SetPalette),
               "summary badges should be borderless and use the platform "
               "palette");
    test.check(selectionActions && globalActions &&
                   summary->y() < selectionActions->y() &&
                   selectionActions->y() == globalActions->y(),
               "the summary should sit above a single row of actions for the "
               "selection and the queue");
    test.check(emptyState && emptyState->isVisible() &&
                   !emptyState->text().trimmed().isEmpty() &&
                   !emptyState->accessibleName().trimmed().isEmpty(),
               "an empty queue should explain the otherwise blank table");

    auto *allFilter =
        dialog.findChild<QPushButton *>(QStringLiteral("transferFilterAll"));
    auto *completedFilter = dialog.findChild<QPushButton *>(
        QStringLiteral("transferFilterCompleted"));
    QAccessibleInterface *filterInterface =
        allFilter ? QAccessible::queryAccessibleInterface(allFilter) : nullptr;
    test.check(allFilter && filterInterface &&
                   filterInterface->state().checkable &&
                   filterInterface->state().checked &&
                   filterInterface->actionInterface() &&
                   !allFilter->accessibleDescription().trimmed().isEmpty(),
               "queue filters should expose their checked state and action");
    test.check(filterInterface &&
                   filterInterface->text(QAccessible::Name) ==
                       TransferQueueDialog::tr("All (%1)").arg(0),
               "a filter's accessible name should carry its count");

    manager.enqueueUpload(QStringLiteral("/tmp/source.txt"),
                          QStringLiteral("/remote/source.txt"));
    flushUiEvents();
    test.check(emptyState && table->model()->rowCount() == 1 &&
                   !emptyState->isVisible(),
               "the empty state should disappear when a transfer is added");
    if (completedFilter && allFilter && emptyState) {
        completedFilter->click();
        flushUiEvents();
        test.check(table->model()->rowCount() == 0 && emptyState->isVisible(),
                   "an empty filter should show its own explanatory state");
        allFilter->click();
        flushUiEvents();
    }

    auto *closeButton = dialog.findChild<QPushButton *>(
        QStringLiteral("transferQueueCloseButton"));
    auto *queueMenuButton = dialog.findChild<QPushButton *>(
        QStringLiteral("transferQueueMenuButton"));
    auto *optionsAction = dialog.findChild<QAction *>(
        QStringLiteral("transferQueueOptionsAction"));
    auto *optionsDialog = dialog.findChild<QDialog *>(
        QStringLiteral("transferQueueOptionsDialog"));
    auto *speedLimit =
        dialog.findChild<QSpinBox *>(QStringLiteral("transferQueueSpeedLimit"));
    auto *applyLimit = dialog.findChild<QPushButton *>(
        QStringLiteral("transferQueueApplyLimit"));
    auto *autoClearMode = dialog.findChild<QComboBox *>(
        QStringLiteral("transferQueueAutoClearMode"));
    auto *autoClearDelay = dialog.findChild<QSpinBox *>(
        QStringLiteral("transferQueueAutoClearDelay"));
    bool allActionLabelsFit = true;
    for (QPushButton *button : dialog.findChildren<QPushButton *>()) {
        if (!button->isVisible())
            continue;
        allActionLabelsFit =
            allActionLabelsFit && button->width() >= button->sizeHint().width();
    }
    test.check(closeButton &&
                   !closeButton->accessibleDescription().trimmed().isEmpty(),
               "queue actions should explain their effect to assistive tools");
    test.check(
        queueMenuButton && queueMenuButton->menu() &&
            queueMenuButton->menu()->actions().contains(optionsAction) &&
            !queueMenuButton->accessibleDescription().trimmed().isEmpty(),
        "queue-wide and cleanup actions should share an accessible menu");
    test.check(optionsAction && optionsDialog && optionsDialog->layout() &&
                   optionsDialog->layout()->sizeConstraint() ==
                       QLayout::SetFixedSize &&
                   speedLimit && applyLimit && autoClearMode && autoClearDelay,
               "queue settings should live in a compact reusable dialog");
    if (speedLimit && applyLimit) {
        speedLimit->setValue(128);
        applyLimit->click();
        test.check(manager.globalSpeedLimitKBps() == 128,
                   "the relocated global speed control should remain wired");
        manager.setGlobalSpeedLimitKBps(0);
    }
    if (autoClearMode && autoClearDelay) {
        const int completedIndex = autoClearMode->findText(
            TransferQueueDialog::tr("Completed transfers"), Qt::MatchExactly);
        autoClearMode->setCurrentIndex(completedIndex);
        flushUiEvents();
        test.check(completedIndex >= 0 && autoClearDelay->isEnabled(),
                   "automatic cleanup should still control its delay field");
    }
    bool optionsOpenedCompactly = false;
    if (optionsAction && optionsDialog) {
        const QString platformName = QGuiApplication::platformName();
        const bool canPresentModalWindow =
            platformName != QStringLiteral("offscreen") &&
            platformName != QStringLiteral("minimal");
        if (canPresentModalWindow) {
            optionsAction->trigger();
            flushUiEvents();
            optionsOpenedCompactly =
                optionsDialog->isVisible() && optionsDialog->isModal() &&
                optionsDialog->size().width() < dialog.size().width() &&
                optionsDialog->size().height() < dialog.size().height();
            optionsDialog->reject();
            flushUiEvents();
        } else {
            const QSize optionsSize = optionsDialog->sizeHint();
            optionsOpenedCompactly =
                optionsSize.width() < dialog.size().width() &&
                optionsSize.height() < dialog.size().height();
        }
    }
    test.check(optionsOpenedCompactly,
               "queue options should open as a compact modal dialog");
    test.check(allActionLabelsFit,
               "queue action labels should fit at the minimum window size");
}

OPENSCP_TEST(testSettingsRestoresDefaultStagingFolderOnApply, test) {
    const QString customRoot =
        QDir(QDir::tempPath())
            .filePath(QStringLiteral("openscp-custom-staging-test"));
    const QString defaultRoot = openscpui::defaultStagingRootPath();
    {
        openscpui::AppSettings settings;
        settings.clear();
        settings.setValue(openscpui::settingskeys::kStagingRoot, customRoot);
        settings.sync();
    }

    {
        SettingsDialog dialog;
        auto *path = dialog.findChild<QLineEdit *>(
            QStringLiteral("settingsStagingRoot"));
        auto *choose = dialog.findChild<QPushButton *>(
            QStringLiteral("settingsChooseStagingRoot"));
        auto *restore = dialog.findChild<QPushButton *>(
            QStringLiteral("settingsRestoreDefaultStagingRoot"));
        auto *apply = dialog.findChild<QPushButton *>(
            QStringLiteral("settingsApplyButton"));
        auto *sections = dialog.findChild<QListWidget *>();
        dialog.show();
        if (sections)
            sections->setCurrentRow(sections->count() - 1);
        flushUiEvents();
        test.check(
            path && choose && restore && apply && path->text() == customRoot &&
                path->toolTip() == customRoot && path->cursorPosition() == 0 &&
                restore->isEnabled() && !apply->isEnabled() &&
                !choose->autoDefault() && !choose->isDefault() &&
                !restore->autoDefault() && !restore->isDefault() &&
                !restore->text().trimmed().isEmpty() &&
                restore->icon().isNull() && !restore->isFlat() &&
                restore->style() == choose->style() &&
                !restore->accessibleName().trimmed().isEmpty() &&
                !restore->accessibleDescription().trimmed().isEmpty(),
            "staging actions should use matching native push buttons "
            "without taking the dialog default action");
        if (path && choose && restore && apply) {
            restore->click();
            test.check(path->text() == defaultRoot &&
                           path->toolTip() == defaultRoot &&
                           path->cursorPosition() == 0 &&
                           !restore->isEnabled() && apply->isEnabled() &&
                           apply->isDefault() && !choose->isDefault(),
                       "restoring should update only the field and mark "
                       "settings as modified");
        }
        dialog.reject();
    }

    {
        openscpui::AppSettings settings;
        test.check(
            settings.value(openscpui::settingskeys::kStagingRoot).toString() ==
                customRoot,
            "closing without Apply should preserve the custom path");
    }

    {
        SettingsDialog dialog;
        auto *restore = dialog.findChild<QPushButton *>(
            QStringLiteral("settingsRestoreDefaultStagingRoot"));
        auto *apply = dialog.findChild<QPushButton *>(
            QStringLiteral("settingsApplyButton"));
        if (restore && apply) {
            restore->click();
            apply->click();
        }
    }

    {
        openscpui::AppSettings settings;
        test.check(!settings.contains(openscpui::settingskeys::kStagingRoot) &&
                       openscpui::effectiveStagingRootPath(settings) ==
                           defaultRoot,
                   "Apply should remove the override and restore the central "
                   "default without touching the filesystem");
        settings.clear();
        settings.sync();
    }
}

OPENSCP_TEST(testSettingsDownloadDurabilityFailsSafeAndPersists, test) {
    {
        openscpui::AppSettings settings;
        settings.clear();
        settings.setValue(openscpui::settingskeys::kTransferLocalFileDurability,
                          999);
        settings.sync();
    }

    SettingsDialog dialog;
    auto *durability = dialog.findChild<QComboBox *>(
        QStringLiteral("settingsLocalFileDurability"));
    auto *apply =
        dialog.findChild<QPushButton *>(QStringLiteral("settingsApplyButton"));
    const int maximum =
        static_cast<int>(openscp::LocalFileDurability::FileAndDirectory);
    const int buffered =
        static_cast<int>(openscp::LocalFileDurability::Buffered);
    test.check(durability && apply &&
                   durability->currentData().toInt() == maximum,
               "invalid persisted durability should load as the safest mode");
    if (durability && apply) {
        durability->setCurrentIndex(durability->findData(buffered));
        test.check(apply->isEnabled(),
                   "changing download durability should enable Apply");
        apply->click();
    }

    openscpui::AppSettings settings;
    test.check(
        settings.value(openscpui::settingskeys::kTransferLocalFileDurability)
                .toInt() == buffered,
        "Apply should persist the selected download durability");
    settings.clear();
    settings.sync();
}

// The same choices are found in Settings and in each connection, so they read
// the same in both and explain themselves without opening the list.
OPENSCP_TEST(testConnectionChoicesExplainThemselvesAlikeInBothDialogs, test) {
    {
        openscpui::AppSettings settings;
        settings.clear();
        settings.sync();
    }
    ConnectionDialog connection;
    SettingsDialog settingsDialog;
    const auto comboWith = [](QWidget &dialog, const QString &choice) {
        const auto combos = dialog.findChildren<QComboBox *>();
        const auto found = std::find_if(combos.cbegin(), combos.cend(),
                                        [&choice](const QComboBox *combo) {
                                            return combo->findText(choice) >= 0;
                                        });
        return found == combos.cend() ? nullptr : *found;
    };
    for (const QString &choice :
         {QStringLiteral("SCP only (less safe uploads)"),
          QStringLiteral("Do not check (not recommended)"),
          QStringLiteral("Never (not recommended)")}) {
        auto *inConnection = comboWith(connection, choice);
        auto *inSettings = comboWith(settingsDialog, choice);
        test.check(inConnection && inSettings,
                   "both dialogs should offer " + choice.toStdString());
        if (!inConnection || !inSettings)
            continue;
        const QString first = inConnection->toolTip();
        test.check(inConnection->currentText() == inSettings->currentText(),
                   "both dialogs should start with the same choice");
        test.check(!first.isEmpty() && first == inSettings->toolTip(),
                   "the closed box should explain its choice in both dialogs");
        inConnection->setCurrentText(choice);
        test.check(!inConnection->toolTip().isEmpty() &&
                       inConnection->toolTip() != first,
                   "another choice should bring its own explanation");
    }
}

OPENSCP_TEST(testSettingsShowAndKeepApplicationDefaults, test) {
    using namespace openscpui::settingskeys;
    {
        openscpui::AppSettings settings;
        settings.clear();
        settings.sync();
    }

    SettingsDialog dialog;
    QList<int> spinValues;
    for (const auto *spin : dialog.findChildren<QSpinBox *>())
        spinValues << spin->value();
    test.check(spinValues.contains(kDefaultStagingConfirmationItems) &&
                   spinValues.contains(kDefaultStagingConfirmationMiB),
               "staging thresholds should show the defaults dragging uses");

    auto *durability = dialog.findChild<QComboBox *>(
        QStringLiteral("settingsLocalFileDurability"));
    auto *apply =
        dialog.findChild<QPushButton *>(QStringLiteral("settingsApplyButton"));
    test.check(durability && apply, "the durability setting should exist");
    if (durability && apply) {
        durability->setCurrentIndex(durability->findData(
            static_cast<int>(openscp::LocalFileDurability::Buffered)));
        apply->click();
    }
    openscpui::AppSettings settings;
    test.check(settings.contains(kTransferLocalFileDurability) &&
                   !settings.contains(kStagingConfirmationItems) &&
                   !settings.contains(kStagingConfirmationMiB),
               "Apply should save only what changed, so other settings keep "
               "following their defaults");
    settings.clear();
    settings.sync();
}

OPENSCP_TEST(testSettingsPagesUseSharedFormStructure, test) {
    SettingsDialogFixture fixture;
    test.check(fixture.valid(),
               "the Settings dialog should expose sections and pages");
    if (!fixture.valid())
        return;
    SettingsDialog &dialog = fixture.dialog;
    auto *sections = fixture.sections;
    auto *pages = fixture.pages;
    const QList<int> expectedSectionCounts = {3, 1, 3, 1, 4, 1, 2};
    int sectionCount = 0;
    bool pageStructureMatches = true;
    bool sectionStructureMatches = true;
    bool contentIsIndented = true;
    bool notesShareTheHeadingAxis = true;
    bool checksRideIndentedSpanningRows = true;
    int noteCount = 0;
    int checkCount = 0;
    QMargins sharedPageMargins;
    QMargins sharedFormMargins;
    int sharedPageSpacing = -1;
    int sharedSectionSpacing = -1;
    int sharedHorizontalSpacing = -1;
    int sharedVerticalSpacing = -1;

    if (sections && pages) {
        for (int pageIndex = 0; pageIndex < pages->count(); ++pageIndex) {
            fixture.selectPage(pageIndex);
            flushUiEvents();
            auto *scroll = qobject_cast<QScrollArea *>(pages->currentWidget());
            QWidget *page = fixture.currentPage();
            auto *pageLayout =
                page ? qobject_cast<QVBoxLayout *>(page->layout()) : nullptr;
            if (!scroll || !page || !pageLayout) {
                pageStructureMatches = false;
                continue;
            }

            QList<QWidget *> pageSections;
            for (QWidget *child : page->findChildren<QWidget *>(
                     QString(), Qt::FindDirectChildrenOnly)) {
                if (child->property("settingsSection").toBool())
                    pageSections.push_back(child);
            }
            if (pageIndex == 0) {
                sharedPageMargins = pageLayout->contentsMargins();
                sharedPageSpacing = pageLayout->spacing();
            }
            pageStructureMatches =
                pageStructureMatches &&
                scroll->property("settingsPageScroll").toBool() &&
                scroll->horizontalScrollBarPolicy() == Qt::ScrollBarAlwaysOff &&
                page->property("settingsFormPage").toBool() &&
                pageLayout->contentsMargins() == sharedPageMargins &&
                pageLayout->spacing() == sharedPageSpacing &&
                pageIndex < expectedSectionCounts.size() &&
                pageSections.size() == expectedSectionCounts.at(pageIndex);

            for (QWidget *section : pageSections) {
                ++sectionCount;
                auto *sectionLayout =
                    qobject_cast<QVBoxLayout *>(section->layout());
                auto *form = section->findChild<QFormLayout *>();
                QLabel *heading = nullptr;
                for (QLabel *candidate : section->findChildren<QLabel *>(
                         QString(), Qt::FindDirectChildrenOnly)) {
                    if (candidate->property("settingsSectionHeading")
                            .toBool()) {
                        heading = candidate;
                        break;
                    }
                }

                if (!sectionLayout || !form || !heading) {
                    sectionStructureMatches = false;
                    continue;
                }
                if (sharedHorizontalSpacing < 0) {
                    sharedFormMargins = form->contentsMargins();
                    sharedSectionSpacing = sectionLayout->spacing();
                    sharedHorizontalSpacing = form->horizontalSpacing();
                    sharedVerticalSpacing = form->verticalSpacing();
                }
                const int expectedIndent =
                    qMax(0, page->style()->pixelMetric(
                                QStyle::PM_LayoutLeftMargin, nullptr, page));
                sectionStructureMatches =
                    sectionStructureMatches && heading->font().bold() &&
                    sectionLayout->contentsMargins() == QMargins() &&
                    sectionLayout->spacing() == sharedSectionSpacing &&
                    sectionLayout->count() >= 2 &&
                    sectionLayout->itemAt(0)->widget() == heading &&
                    sectionLayout->itemAt(sectionLayout->count() - 1)
                            ->layout() == form &&
                    form->property("settingsFormLayout").toBool() &&
                    form->contentsMargins() == sharedFormMargins &&
                    form->contentsMargins().left() == expectedIndent &&
                    form->contentsMargins().top() == 0 &&
                    form->contentsMargins().right() == 0 &&
                    form->contentsMargins().bottom() == 0 &&
                    form->property("settingsSectionIndent").toInt() ==
                        expectedIndent &&
                    form->horizontalSpacing() == sharedHorizontalSpacing &&
                    form->verticalSpacing() == sharedVerticalSpacing &&
                    form->fieldGrowthPolicy() ==
                        QFormLayout::AllNonFixedFieldsGrow &&
                    form->rowWrapPolicy() == QFormLayout::WrapLongRows &&
                    form->formAlignment().testFlag(Qt::AlignLeft) &&
                    form->formAlignment().testFlag(Qt::AlignTop);

                int contentLeft = std::numeric_limits<int>::max();
                for (int row = 0; row < form->rowCount(); ++row) {
                    for (QFormLayout::ItemRole role :
                         {QFormLayout::LabelRole, QFormLayout::FieldRole,
                          QFormLayout::SpanningRole}) {
                        QLayoutItem *item = form->itemAt(row, role);
                        QWidget *widget = item ? item->widget() : nullptr;
                        if (widget) {
                            contentLeft =
                                qMin(contentLeft,
                                     widget->mapTo(&dialog, QPoint()).x());
                        }
                    }
                }
                for (int index = 1; index + 1 < sectionLayout->count();
                     ++index) {
                    auto *note = qobject_cast<QLabel *>(
                        sectionLayout->itemAt(index)->widget());
                    ++noteCount;
                    notesShareTheHeadingAxis =
                        notesShareTheHeadingAxis && note &&
                        note->property("settingsFormNote").toBool() &&
                        note->wordWrap() &&
                        note->mapTo(&dialog, QPoint()).x() ==
                            heading->mapTo(&dialog, QPoint()).x();
                }
                for (QCheckBox *check : section->findChildren<QCheckBox *>()) {
                    QWidget *checkRow = check->parentWidget();
                    int formRow = -1;
                    QFormLayout::ItemRole checkRole = QFormLayout::LabelRole;
                    if (checkRow &&
                        checkRow->property("settingsCheckRow").toBool()) {
                        form->getWidgetPosition(checkRow, &formRow, &checkRole);
                    }
                    ++checkCount;
                    checksRideIndentedSpanningRows =
                        checksRideIndentedSpanningRows && formRow >= 0 &&
                        checkRole == QFormLayout::SpanningRole &&
                        check->mapTo(&dialog, QPoint()).x() >
                            checkRow->mapTo(&dialog, QPoint()).x();
                }
                contentIsIndented =
                    contentIsIndented &&
                    contentLeft != std::numeric_limits<int>::max() &&
                    heading->mapTo(&dialog, QPoint()).x() < contentLeft;
            }
        }
    } else {
        pageStructureMatches = false;
    }

    test.check(pages && pages->count() == 7 && pageStructureMatches,
               "every settings page should use the same responsive form base");
    test.check(sectionCount == 15 && sectionStructureMatches &&
                   contentIsIndented,
               "every section should lead one consistently indented form");
    test.check(noteCount == 3 && notesShareTheHeadingAxis,
               "settings guidance should align with its section heading");
    test.check(checkCount > 0 && checksRideIndentedSpanningRows,
               "settings checks should span their forms from the field axis");
}

OPENSCP_TEST(testSettingsInlineActionPreservesNativeBounds, test) {
    SettingsDialogFixture fixture;
    test.check(fixture.valid(),
               "the Settings dialog should expose sections and pages");
    if (!fixture.valid())
        return;
    SettingsDialog &dialog = fixture.dialog;

    auto *button = dialog.findChild<QPushButton *>(
        QStringLiteral("settingsRestoreDefaultLayout"));
    QWidget *section = button ? button->parentWidget() : nullptr;
    while (section && !section->property("settingsSection").toBool())
        section = section->parentWidget();
    QWidget *row = button ? button->parentWidget() : nullptr;
    auto *rowLayout =
        row ? qobject_cast<QHBoxLayout *>(row->layout()) : nullptr;
    const QRect buttonInSection =
        button && section
            ? QRect(button->mapTo(section, QPoint()), button->size())
            : QRect();

    test.check(
        button && section && row && row != section && rowLayout &&
            rowLayout->contentsMargins() == QMargins() &&
            row->rect().contains(button->geometry()) &&
            section->rect().contains(buttonInSection) &&
            button->visibleRegion().boundingRect().contains(button->rect()),
        "native inline actions should remain fully inside their row "
        "and section bounds");
}

OPENSCP_TEST(testSettingsPageSwitchKeepsWrappedRowsStable, test) {
    SettingsDialogFixture fixture;
    test.check(fixture.valid(),
               "the Settings dialog should expose sections and pages");
    if (!fixture.valid())
        return;
    SettingsDialog &dialog = fixture.dialog;
    auto *sections = fixture.sections;
    auto *pages = fixture.pages;
    QList<int> changes;
    if (pages) {
        QObject::connect(pages, &QStackedWidget::currentChanged, &dialog,
                         [&changes](int index) { changes.push_back(index); });
    }

    bool switchesAreStable = sections && pages;
    int inspectedSwitches = 0;
    const auto switchToPage = [&](int index) {
        changes.clear();
        const bool selected = fixture.selectPage(index);

        // The wrap a page carries when it is switched in has to be its final
        // one: a correction landing afterwards is the reflow users see.
        QList<QPair<QCheckBox *, QPair<int, int>>> rowsOnArrival;
        if (pages && pages->currentWidget()) {
            for (QCheckBox *check :
                 pages->currentWidget()->findChildren<QCheckBox *>()) {
                if (check->isVisible()) {
                    rowsOnArrival.push_back(
                        {check, {check->minimumHeight(), check->height()}});
                }
            }
        }
        switchesAreStable = switchesAreStable && selected &&
                            pages->currentIndex() == index &&
                            changes == QList<int>{index};

        flushUiEvents();
        for (const auto &[check, onArrival] : rowsOnArrival) {
            ++inspectedSwitches;
            switchesAreStable =
                switchesAreStable && check && check->isVisible() &&
                onArrival.first == check->minimumHeight() &&
                onArrival.second <=
                    check->height() + check->fontMetrics().lineSpacing();
        }
    };

    for (int index : {1, 5, 3, 6, 0, 4, 2})
        switchToPage(index);

    // A resize leaves the pages that are off screen holding the wrap they had
    // at the previous width, so switching after one is the harder case.
    for (const QSize &size :
         {QSize(1180, 760), QSize(760, 560), QSize(860, 620)}) {
        dialog.resize(size);
        flushUiEvents();
        for (int index : {4, 6, 0, 3})
            switchToPage(index);
    }

    test.check(switchesAreStable && inspectedSwitches > 0,
               "switching settings pages should select only the requested "
               "page and paint it at its settled size");
}

OPENSCP_TEST(testSettingsOpensWithoutResettlingWrappedRows, test) {
    SettingsDialog dialog;
    dialog.resize(860, 620);
    dialog.show();

    QList<QPair<QCheckBox *, int>> paintedHeights;
    for (QCheckBox *check : dialog.findChildren<QCheckBox *>()) {
        if (check->isVisible())
            paintedHeights.push_back({check, check->height()});
    }
    flushUiEvents();

    bool opensSettled = !paintedHeights.isEmpty();
    for (const auto &[check, paintedHeight] : paintedHeights)
        opensSettled = opensSettled && check->height() == paintedHeight;

    test.check(opensSettled,
               "opening Settings should paint its wrapped rows at the size "
               "they keep");
}

OPENSCP_TEST(testSettingsChooseWhatHappensToFiles, test) {
    struct Choice {
        const char *control;
        const char *key;
        const char *initial;
        const char *chosen;
    };
    constexpr Choice choices[] = {
        {"settingsLocalDeleteMode", openscpui::settingskeys::kUiLocalDeleteMode,
         "trash", "permanent"},
        {"settingsExistingFileMode",
         openscpui::settingskeys::kTransferExistingFileMode, "ask", "skip"},
    };
    for (const Choice &choice : choices) {
        const std::string name = choice.control;
        openscpui::AppSettings().remove(choice.key);
        SettingsDialogFixture fixture;
        auto *mode = fixture.dialog.findChild<QComboBox *>(
            QString::fromLatin1(choice.control));
        auto *apply = fixture.dialog.findChild<QPushButton *>(
            QStringLiteral("settingsApplyButton"));
        test.check(mode && apply &&
                       mode->currentData().toString() ==
                           QLatin1String(choice.initial),
                   name + " should start with the safe choice");
        if (!mode || !apply)
            continue;
        mode->setCurrentIndex(
            mode->findData(QString::fromLatin1(choice.chosen)));
        apply->click();
        test.check(openscpui::AppSettings().value(choice.key).toString() ==
                       QLatin1String(choice.chosen),
                   name + " should be saved");
        openscpui::AppSettings().remove(choice.key);
    }
}

// Until one is checked, OpenSCP works as it did before having it.
OPENSCP_TEST(testSettingsStartWithTheirExtrasOff, test) {
    struct Extra {
        const char *control;
        const char *key;
    };
    constexpr Extra extras[] = {
        {"settingsReopenLocalFolders",
         openscpui::settingskeys::kUiReopenLocalFolders},
        {"settingsSkipSystemFiles",
         openscpui::settingskeys::kTransferSkipSystemFiles},
        {"settingsKeepAwake", openscpui::settingskeys::kTransferKeepAwake},
        {"settingsAlertWhenFinished",
         openscpui::settingskeys::kTransferAlertWhenFinished},
    };
    for (const Extra &extra : extras) {
        const std::string name = extra.control;
        openscpui::AppSettings().remove(extra.key);
        SettingsDialogFixture fixture;
        auto *check = fixture.dialog.findChild<QCheckBox *>(
            QString::fromLatin1(extra.control));
        auto *apply = fixture.dialog.findChild<QPushButton *>(
            QStringLiteral("settingsApplyButton"));
        test.check(check && apply && !check->isChecked(),
                   name + " should start unchecked");
        if (!check || !apply)
            continue;
        check->setChecked(true);
        apply->click();
        test.check(openscpui::AppSettings().value(extra.key).toBool(),
                   name + " should be saved");
        openscpui::AppSettings().remove(extra.key);
    }
}

OPENSCP_TEST(testSettingsLabelsAndFieldsShareAxes, test) {
    SettingsDialogFixture fixture;
    test.check(fixture.valid(),
               "the Settings dialog should expose sections and pages");
    if (!fixture.valid())
        return;
    SettingsDialog &dialog = fixture.dialog;
    auto *sections = fixture.sections;
    auto *pages = fixture.pages;
    int sharedLabelWidth = -1;
    // Where the system puts them, as the other forms do.
    const Qt::Alignment labelSide = Qt::Alignment(dialog.style()->styleHint(
                                        QStyle::SH_FormLayoutLabelAlignment)) |
                                    Qt::AlignVCenter;
    int sharedFieldAxis = -1;
    int formLabelCount = 0;
    bool labelsShareAxis = true;
    bool fieldsShareAxis = true;
    bool labelBuddiesMatch = true;
    bool networkUsesSharedRoles = false;
    bool checksShareTheFieldAxis = true;
    int checkAxisCount = 0;

    for (int pageIndex = 0; sections && pages && pageIndex < pages->count();
         ++pageIndex) {
        fixture.selectPage(pageIndex);
        flushUiEvents();
        const QList<QFormLayout *> forms = fixture.currentForms();
        if (forms.isEmpty()) {
            fieldsShareAxis = false;
            continue;
        }
        for (QFormLayout *form : forms) {
            for (int row = 0; row < form->rowCount(); ++row) {
                QLayoutItem *labelItem =
                    form->itemAt(row, QFormLayout::LabelRole);
                QLayoutItem *fieldItem =
                    form->itemAt(row, QFormLayout::FieldRole);
                auto *label = labelItem
                                  ? qobject_cast<QLabel *>(labelItem->widget())
                                  : nullptr;
                QWidget *field = fieldItem ? fieldItem->widget() : nullptr;
                if (!label || !field ||
                    !label->property("settingsFormLabel").toBool()) {
                    continue;
                }

                ++formLabelCount;
                if (sharedLabelWidth < 0)
                    sharedLabelWidth = label->width();
                labelsShareAxis =
                    labelsShareAxis &&
                    qAbs(label->width() - sharedLabelWidth) <= 1 &&
                    label->minimumWidth() == label->maximumWidth() &&
                    label->alignment() == labelSide;
                QWidget *buddy = label->buddy();
                labelBuddiesMatch =
                    labelBuddiesMatch && buddy &&
                    (buddy == field || field->isAncestorOf(buddy));

                const int fieldAxis = field->mapTo(&dialog, QPoint()).x();
                if (sharedFieldAxis < 0)
                    sharedFieldAxis = fieldAxis;
                fieldsShareAxis =
                    fieldsShareAxis && qAbs(fieldAxis - sharedFieldAxis) <= 4;
                if (label->text() ==
                    SettingsDialog::tr("Check the connection every:")) {
                    int labelRow = -1;
                    QFormLayout::ItemRole labelRole = QFormLayout::SpanningRole;
                    form->getWidgetPosition(label, &labelRow, &labelRole);
                    networkUsesSharedRoles =
                        labelRole == QFormLayout::LabelRole &&
                        fieldItem ==
                            form->itemAt(labelRow, QFormLayout::FieldRole) &&
                        field->property("settingsFieldRole").toString() ==
                            QStringLiteral("compact") &&
                        qAbs(fieldAxis - sharedFieldAxis) <= 4;
                }
            }
        }

        QWidget *page = fixture.currentPage();
        for (QCheckBox *check :
             page ? page->findChildren<QCheckBox *>() : QList<QCheckBox *>()) {
            if (sharedFieldAxis < 0)
                continue;
            ++checkAxisCount;
            checksShareTheFieldAxis = checksShareTheFieldAxis &&
                                      qAbs(check->mapTo(&dialog, QPoint()).x() -
                                           sharedFieldAxis) <= 4;
        }
    }

    test.check(formLabelCount >= 15 && sharedLabelWidth > 0 &&
                   labelsShareAxis && fieldsShareAxis && labelBuddiesMatch,
               "settings labels and fields should share common visual axes");
    test.check(checkAxisCount > 0 && checksShareTheFieldAxis,
               "label-less checks should start on the shared field axis");
    test.check(networkUsesSharedRoles,
               "Network should use the shared label and field columns");
}

OPENSCP_TEST(testSettingsPathRowsUseNativeVerticalGeometry, test) {
    SettingsDialogFixture fixture;
    test.check(fixture.valid(),
               "the Settings dialog should expose sections and pages");
    if (!fixture.valid())
        return;
    SettingsDialog &dialog = fixture.dialog;
    for (int pageIndex = 0; pageIndex < fixture.pages->count(); ++pageIndex) {
        fixture.selectPage(pageIndex);
        flushUiEvents();
    }

    int pathCount = 0;
    bool rowsAreAligned = true;
    for (QWidget *widget : dialog.findChildren<QWidget *>()) {
        if (widget->property("settingsFieldRole").toString() !=
            QStringLiteral("path")) {
            continue;
        }
        auto *edit = qobject_cast<QLineEdit *>(widget);
        QWidget *rowWidget = edit ? edit->parentWidget() : nullptr;
        auto *row = rowWidget ? qobject_cast<QHBoxLayout *>(rowWidget->layout())
                              : nullptr;
        QLabel *label = nullptr;
        for (QLabel *candidate : dialog.findChildren<QLabel *>()) {
            if (candidate->buddy() == edit) {
                label = candidate;
                break;
            }
        }
        if (!edit || !rowWidget || !row || !label) {
            rowsAreAligned = false;
            continue;
        }

        ++pathCount;
        QLineEdit reference;
        reference.setFont(edit->font());
        const auto centerTwice = [&dialog](const QWidget *control) {
            return control->mapTo(&dialog, QPoint()).y() * 2 +
                   control->height();
        };
        rowsAreAligned =
            rowsAreAligned && row->contentsMargins() == QMargins() &&
            label->alignment().testFlag(Qt::AlignVCenter) &&
            edit->sizeHint().height() == reference.sizeHint().height() &&
            edit->minimumSizeHint().height() ==
                reference.minimumSizeHint().height() &&
            qAbs(centerTwice(edit) - centerTwice(label)) <= 4;
        for (QPushButton *button : rowWidget->findChildren<QPushButton *>()) {
            rowsAreAligned =
                rowsAreAligned &&
                qAbs(centerTwice(edit) - centerTwice(button)) <= 4 &&
                button->height() >= button->sizeHint().height();
        }
    }

    test.check(pathCount == 3 && rowsAreAligned,
               "path rows should preserve native heights and vertical centers");
}

OPENSCP_TEST(testSettingsControlsUseSharedWidthRoles, test) {
    SettingsDialogFixture fixture;
    test.check(fixture.valid(),
               "the Settings dialog should expose sections and pages");
    if (!fixture.valid())
        return;
    SettingsDialog &dialog = fixture.dialog;
    for (int pageIndex = 0; pageIndex < fixture.pages->count(); ++pageIndex) {
        fixture.selectPage(pageIndex);
        flushUiEvents();
    }

    int standardFieldCount = 0;
    int compactFieldCount = 0;
    int pathFieldCount = 0;
    int sharedCompactWidth = -1;
    bool fieldRolesMatch = true;
    for (QWidget *widget : dialog.findChildren<QWidget *>()) {
        const QString role = widget->property("settingsFieldRole").toString();
        if (role == QStringLiteral("standard")) {
            ++standardFieldCount;
            fieldRolesMatch = fieldRolesMatch &&
                              widget->sizePolicy().horizontalPolicy() ==
                                  QSizePolicy::Expanding &&
                              widget->maximumWidth() < QWIDGETSIZE_MAX;
        } else if (role == QStringLiteral("compact")) {
            ++compactFieldCount;
            if (sharedCompactWidth < 0)
                sharedCompactWidth = widget->width();
            fieldRolesMatch = fieldRolesMatch &&
                              widget->sizePolicy().horizontalPolicy() ==
                                  QSizePolicy::Preferred &&
                              widget->maximumWidth() < QWIDGETSIZE_MAX &&
                              widget->width() == sharedCompactWidth;
        } else if (role == QStringLiteral("path")) {
            auto *edit = qobject_cast<QLineEdit *>(widget);
            ++pathFieldCount;
            fieldRolesMatch =
                fieldRolesMatch && edit && edit->toolTip() == edit->text() &&
                !edit->accessibleName().trimmed().isEmpty() &&
                !edit->accessibleDescription().trimmed().isEmpty() &&
                widget->sizePolicy().horizontalPolicy() ==
                    QSizePolicy::Expanding &&
                widget->maximumWidth() == QWIDGETSIZE_MAX &&
                widget->property("settingsElidesPath").toBool();
        }
    }

    int pathRowCount = 0;
    bool pathRowsYieldWidth = true;
    for (QWidget *widget : dialog.findChildren<QWidget *>()) {
        if (!widget->property("settingsPathRow").toBool())
            continue;
        ++pathRowCount;
        pathRowsYieldWidth =
            pathRowsYieldWidth &&
            widget->sizePolicy().horizontalPolicy() == QSizePolicy::Ignored;
    }

    int inlineActionCount = 0;
    bool inlineActionsAreSecondary = true;
    for (const QPushButton *button : dialog.findChildren<QPushButton *>()) {
        if (!button->property("settingsInlineAction").toBool())
            continue;
        ++inlineActionCount;
        inlineActionsAreSecondary =
            inlineActionsAreSecondary && !button->autoDefault() &&
            !button->isDefault() &&
            button->sizePolicy().horizontalPolicy() == QSizePolicy::Maximum &&
            button->width() >= button->sizeHint().width();
    }

    test.check(
        standardFieldCount > 0 && compactFieldCount > 0 &&
            pathFieldCount == 3 && pathRowCount == 3 && fieldRolesMatch &&
            pathRowsYieldWidth,
        "settings controls should use standard, compact, and path roles");
    test.check(inlineActionCount >= 5 && inlineActionsAreSecondary,
               "inline settings actions should fit and remain secondary");
}

OPENSCP_TEST(testSettingsPathsStayResponsiveAndPreserveValues, test) {
    SettingsDialogFixture fixture;
    test.check(fixture.valid(),
               "the Settings dialog should expose sections and pages");
    if (!fixture.valid())
        return;
    SettingsDialog &dialog = fixture.dialog;
    auto *pages = fixture.pages;
    bool responsiveWithoutHorizontalScroll = true;
    QLabel *longTranslatedLabel = nullptr;
    for (QLabel *label : dialog.findChildren<QLabel *>()) {
        if (label->text() ==
            SettingsDialog::tr("Check the connection every:")) {
            longTranslatedLabel = label;
            label->setText(QStringLiteral(
                "Long translated name of the connection check interval:"));
            break;
        }
    }
    const QList<QSize> dialogSizes = {dialog.minimumSize(), QSize(860, 620),
                                      QSize(1180, 760)};
    for (const QSize &size : dialogSizes) {
        dialog.resize(size);
        for (int pageIndex = 0; pageIndex < pages->count(); ++pageIndex) {
            fixture.selectPage(pageIndex);
            flushUiEvents();
            auto *scroll = qobject_cast<QScrollArea *>(pages->currentWidget());
            responsiveWithoutHorizontalScroll =
                responsiveWithoutHorizontalScroll && scroll &&
                scroll->horizontalScrollBar()->maximum() == 0;
        }
    }
    test.check(responsiveWithoutHorizontalScroll && longTranslatedLabel &&
                   longTranslatedLabel->height() >
                       longTranslatedLabel->fontMetrics().height(),
               "settings pages should not need horizontal scrolling");

    auto *path =
        dialog.findChild<QLineEdit *>(QStringLiteral("settingsStagingRoot"));
    auto *apply =
        dialog.findChild<QPushButton *>(QStringLiteral("settingsApplyButton"));
    if (path) {
        const QString longPath = QStringLiteral("/very/long/settings/path/") +
                                 QString(240, QLatin1Char('x')) +
                                 QStringLiteral("/folder");
        if (auto *close = dialog.findChild<QPushButton *>(
                QStringLiteral("settingsCloseButton"))) {
            close->setFocus();
        }
        path->setText(longPath);
        path->repaint();
        flushUiEvents();
        test.check(
            path->fontMetrics().horizontalAdvance(longPath) >
                    path->contentsRect().width() &&
                path->property("settingsElidesPath").toBool() &&
                path->text() == longPath && path->toolTip() == longPath &&
                path->cursorPosition() == 0 && path->selectedText().isEmpty() &&
                !path->accessibleName().trimmed().isEmpty() &&
                !path->accessibleDescription().trimmed().isEmpty(),
            "an elided path should preserve its full editable value and "
            "accessible context");
    }

    if (path && apply) {
        test.check(apply->isEnabled() && apply->isDefault(),
                   "Apply should become the only default action when dirty");
    }
}

OPENSCP_TEST(testDisclosureSectionsExposeStateAndAction, test) {
    ConnectionDialog dialog;
    auto *section = dialog.findChild<QToolButton *>(
        QStringLiteral("connectionSecuritySectionToggle"));
    QAccessibleInterface *interface =
        section ? QAccessible::queryAccessibleInterface(section) : nullptr;
    test.check(section && interface && interface->state().checkable &&
                   !interface->state().checked &&
                   interface->actionInterface() &&
                   !section->accessibleName().trimmed().isEmpty() &&
                   !section->accessibleDescription().trimmed().isEmpty(),
               "collapsed disclosure sections should expose state and action");
    if (!section || !interface)
        return;

    section->click();
    flushUiEvents();
    interface = QAccessible::queryAccessibleInterface(section);
    test.check(interface && interface->state().checked,
               "expanded disclosure sections should expose their new state");
}

// The controls that Tab reaches and a screen reader could not name. A label
// only names a control that has the same parent.
QStringList namelessControls(const QWidget &window) {
    QStringList nameless;
    for (const QWidget *control : window.findChildren<QWidget *>()) {
        // A spin box or a shortcut field names the field inside it.
        if (!control->isVisible() || !(control->focusPolicy() & Qt::TabFocus) ||
            qobject_cast<const QScrollArea *>(control) ||
            qobject_cast<const QAbstractSpinBox *>(control->parentWidget()) ||
            qobject_cast<const QKeySequenceEdit *>(control->parentWidget()))
            continue;
        QString name = control->accessibleName();
        if (const auto *button = qobject_cast<const QAbstractButton *>(control))
            name += button->text();
        for (const QLabel *label :
             control->parentWidget()->findChildren<QLabel *>(
                 QString(), Qt::FindDirectChildrenOnly)) {
            if (label->buddy() == control)
                name += label->text();
        }
        if (name.trimmed().isEmpty())
            nameless << QStringLiteral("%1 %2").arg(
                QLatin1String(control->metaObject()->className()),
                control->objectName());
    }
    return nameless;
}

// The last case: the first focus of these dialogs counts as keyboard use, and
// others expect none before their own.
OPENSCP_TEST(testEveryControlHasAName, test) {
    const auto check = [&test](const QWidget &window, const char *name) {
        const QStringList nameless = namelessControls(window);
        test.check(nameless.isEmpty(),
                   std::string(name) + " has controls without a name: " +
                       nameless.join(QStringLiteral(", ")).toStdString());
    };
    {
        ConnectionDialog dialog;
        dialog.setSiteNameVisible(true);
        dialog.show();
        for (auto *toggle : dialog.findChildren<QToolButton *>())
            if (toggle->objectName().endsWith(QStringLiteral("SectionToggle")))
                toggle->setChecked(true);
        auto *protocol =
            dialog.findChild<QComboBox *>(QStringLiteral("connectionProtocol"));
        auto *proxy = dialog.findChild<QComboBox *>(
            QStringLiteral("connectionProxyType"));
        auto *jump = dialog.findChild<QCheckBox *>(
            QStringLiteral("connectionJumpEnabled"));
        test.check(protocol && proxy && jump,
                   "the connection dialog should expose its options");
        if (!protocol || !proxy || !jump)
            return;
        for (int index = 0; index < protocol->count(); ++index) {
            protocol->setCurrentIndex(index);
            proxy->setCurrentIndex(1);
            flushUiEvents();
            check(dialog, "the connection dialog, through a proxy,");
            proxy->setCurrentIndex(0);
            jump->setChecked(true);
            flushUiEvents();
            check(dialog, "the connection dialog, through a jump host,");
            jump->setChecked(false);
        }
    }
    SettingsDialogFixture settings;
    test.check(settings.valid(), "the settings should have their pages");
    for (int page = 0; settings.selectPage(page); ++page) {
        flushUiEvents();
        check(settings.dialog, "the settings dialog");
    }
    SyncDialog sync;
    sync.show();
    flushUiEvents();
    check(sync, "the synchronization dialog");
    PermissionsDialog permissions(QStringLiteral("/srv/app"), true);
    permissions.show();
    flushUiEvents();
    check(permissions, "the permissions dialog");
}

} // namespace

int main(int argc, char **argv) {
    QApplication application(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("OpenSCP-tests"));
    QApplication::setApplicationName(
        QStringLiteral("accessibility-widget-tests"));
    QApplication::setStyle(openscpui::createAppStyle());

    openscp::testsupport::IsolatedSettings settingsRoot;
    if (!settingsRoot.isValid()) {
        std::cerr << "[FAIL] could not create isolated settings directory\n";
        return 1;
    }
    openscp::test::TestHarness harness("Accessible widgets");
    const int result = harness.run(argc, argv);
    openscp::testsupport::drainThreadPool();
    return result;
}
