// The application's style: what it changes in the one of the system.
#include "TestHarness.hpp"
#include "widgets/common/AppStyle.hpp"
#include "widgets/common/Appearance.hpp"
#include "widgets/common/FusionAppStyle.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QImage>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPainter>
#include <QProgressBar>
#include <QProgressDialog>
#include <QStyleFactory>
#include <QStyleOption>
#include <QToolTip>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <memory>

#ifdef Q_OS_MACOS
#include "widgets/common/MacAppStyle.hpp"

#include <QComboBox>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QPushButton>
#endif

namespace {

using openscpui::AppStyle;

OPENSCP_TEST(testTheStyleKeepsTheNameOfTheSystemOne, test) {
    const QString system = QApplication::style()->objectName();
    const std::unique_ptr<QStyle> style(openscpui::createAppStyle());
    test.check(!system.isEmpty() && style->objectName() == system,
               "widgets that ask which system style is in use should know");
}

OPENSCP_TEST(testFlatButtonsShowAFrameOnlyUnderThePointer, test) {
    const AppStyle style;
    QStyleOptionToolButton tool;
    tool.rect = QRect(0, 0, 80, 26);
    tool.text = QStringLiteral("&Copy");
    tool.toolButtonStyle = Qt::ToolButtonTextOnly;
    tool.arrowType = Qt::NoArrow;
    const auto isFramed = [&](QStyle::State state) {
        QImage picture(tool.rect.size(), QImage::Format_ARGB32_Premultiplied);
        picture.fill(Qt::transparent);
        QPainter painter(&picture);
        tool.state = QStyle::State_AutoRaise | state;
        style.drawComplexControl(QStyle::CC_ToolButton, &tool, &painter);
        painter.end();
        // Beside the words, where only the frame paints.
        return picture.pixelColor(4, 13).alpha() > 0;
    };
    test.check(!isFramed(QStyle::State_Enabled),
               "a flat button should have no frame of its own");
    test.check(isFramed(QStyle::State_Enabled | QStyle::State_MouseOver) &&
                   isFramed(QStyle::State_Enabled | QStyle::State_On),
               "the pointer or a check should give it one");
    test.check(!isFramed(QStyle::State_MouseOver),
               "a disabled button should not answer the pointer");

    const QSize size = style.sizeFromContents(QStyle::CT_ToolButton, &tool, {});
    tool.text = QStringLiteral("Copy");
    test.check(style.sizeFromContents(QStyle::CT_ToolButton, &tool, {}) == size,
               "the mark of a mnemonic should take no room");
}

OPENSCP_TEST(testAFlatButtonCanShowItsKey, test) {
    const AppStyle style;
    QStyleOptionToolButton tool;
    tool.state = QStyle::State_AutoRaise | QStyle::State_Enabled;
    tool.toolButtonStyle = Qt::ToolButtonTextOnly;
    tool.arrowType = Qt::NoArrow;
    const auto widthOf = [&](const char *text) {
        tool.text = QLatin1String(text);
        return style.sizeFromContents(QStyle::CT_ToolButton, &tool, {}).width();
    };
    const int key = tool.fontMetrics.horizontalAdvance(QStringLiteral("F5"));
    test.check(widthOf("Copy\tF5") > widthOf("Copy") + key,
               "the key should have its own room after the words");
}

OPENSCP_TEST(testTheRowsOfAListHaveRoom, test) {
    AppStyle style;
    QListWidget list;
    list.setStyle(&style);
    list.addItem(QStringLiteral("One"));
    const int row = list.sizeHintForRow(0);
    test.check(row >= 24, "a row should not be tight around its text");
    list.setProperty(openscpui::kSectionListProperty, true);
    test.check(list.sizeHintForRow(0) > row,
               "the sections of a dialog should have more room");
}

OPENSCP_TEST(testARowThatIsAButtonAnswersThePointer, test) {
    AppStyle style;
    // The one of macOS paints nothing without its platform.
    style.setBaseStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    QTreeWidget list;
    QStyleOptionViewItem row;
    row.initFrom(&list);
    row.rect = QRect(0, 0, 80, 26);
    const auto isMarked = [&](QStyle::State state) {
        QImage picture(row.rect.size(), QImage::Format_ARGB32_Premultiplied);
        picture.fill(Qt::transparent);
        QPainter painter(&picture);
        row.state = state;
        style.drawPrimitive(QStyle::PE_PanelItemViewRow, &row, &painter, &list);
        painter.end();
        return picture.pixelColor(40, 13).alpha() > 0;
    };
    const QStyle::State pointed =
        QStyle::State_Enabled | QStyle::State_MouseOver;
    test.check(!isMarked(pointed), "a row of files should not");
    list.setProperty(openscpui::kButtonListProperty, true);
    test.check(isMarked(pointed) && !isMarked(QStyle::State_Enabled),
               "only the row under the pointer should");
    test.check(!isMarked(QStyle::State_MouseOver),
               "a list that waits should not answer");
}

OPENSCP_TEST(testTheListOfAPanelStartsWhereItsTextsDo, test) {
    AppStyle style;
    // The one of macOS paints nothing without its platform.
    style.setBaseStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    QTreeWidget list;
    list.setStyle(&style);
    list.header()->setStyle(&style);
    list.setHeaderLabel(QStringLiteral("Name"));
    auto *file = new QTreeWidgetItem(&list, {QStringLiteral("notes.txt")});
    file->setIcon(0, QPixmap(16, 16));
    QStyleOptionViewItem cell;
    cell.initFrom(&list);
    cell.rect = QRect(100, 0, 200, 24);
    cell.features =
        QStyleOptionViewItem::HasDecoration | QStyleOptionViewItem::HasDisplay;
    cell.decorationSize = QSize(16, 16);
    cell.text = file->text(0);
    cell.index = list.indexFromItem(file);
    const auto icon = [&] {
        return style.subElementRect(QStyle::SE_ItemViewItemDecoration, &cell,
                                    &list);
    };
    const auto words = [&] {
        return style.subElementRect(QStyle::SE_ItemViewItemText, &cell, &list);
    };
    const int between = words().left() - icon().left();
    list.setProperty(openscpui::kPanelListProperty, true);
    const int edge = cell.rect.left() + openscpui::kEdge;
    test.check(icon().left() == edge && icon().width() == 16,
               "the icon of a file should start at the edge of the texts");
    test.check(words().left() - icon().left() == between,
               "its name should stay as far from it");
    const QImage titles = list.header()->grab().toImage();
    const int middle = titles.height() / 2;
    int start = 0;
    while (start < titles.width() &&
           titles.pixelColor(start, middle) == titles.pixelColor(0, middle))
        ++start;
    const qreal title = start / titles.devicePixelRatio();
    test.check(title >= openscpui::kEdge && title < openscpui::kEdge + 4,
               "the title over the names should start there too: " +
                   std::to_string(title));
}

OPENSCP_TEST(testTheButtonsOfADialogHaveRoomBeforeThem, test) {
    AppStyle style;
    style.setBaseStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    QDialog dialog;
    dialog.setStyle(&style);
    auto *layout = new QVBoxLayout(&dialog);
    layout->addWidget(new QLabel(QStringLiteral("Name:")));
    layout->addWidget(new QLabel(QStringLiteral("notes.txt")));
    layout->addWidget(new QDialogButtonBox(QDialogButtonBox::Close));
    layout->activate();
    // On macOS, a widget can be larger than the place its layout gives it.
    const auto roomAfter = [layout](int item) {
        return layout->itemAt(item + 1)->geometry().top() -
               layout->itemAt(item)->geometry().bottom() - 1;
    };
    test.check(roomAfter(1) == 20,
               "the buttons should be apart from the rest: " +
                   std::to_string(roomAfter(1)));
    const int usual =
        style.baseStyle()->pixelMetric(QStyle::PM_LayoutVerticalSpacing);
    test.check(roomAfter(0) == usual,
               "the rest should keep the space of the system's style: " +
                   std::to_string(roomAfter(0)));
    // It has no layout: with no space, its parts would touch.
    const QProgressDialog progress;
    test.check(style.pixelMetric(QStyle::PM_LayoutVerticalSpacing, nullptr,
                                 &progress) == usual,
               "a progress dialog should keep it too");
}

#ifndef Q_OS_MACOS
OPENSCP_TEST(testAQuestionWithoutAnIconStartsAtTheEdge, test) {
    AppStyle style;
    style.setBaseStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    const auto startOfText = [&](QMessageBox::Icon icon) {
        QMessageBox box;
        box.setStyle(&style);
        box.setText(QStringLiteral("Delete “notes.txt”?"));
        box.setIcon(icon);
        box.show();
        const QMargins edges = box.layout()->contentsMargins();
        const QLabel *text =
            box.findChild<QLabel *>(QStringLiteral("qt_msgbox_label"));
        return text ? text->geometry().left() - edges.left() : -1;
    };
    test.check(startOfText(QMessageBox::NoIcon) == 0,
               "the words should not leave room for an icon");
    test.check(startOfText(QMessageBox::Warning) > 0,
               "with one, they should start after it");
}
#endif

// The style of most Linux desktops, whatever the tests run with.
std::unique_ptr<QStyle> fusionStyle() {
    auto style = std::make_unique<openscpui::FusionAppStyle>();
    style->setBaseStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    return style;
}

const QPalette kLightTheme(Qt::white);
const QPalette kDarkTheme(QColor(60, 60, 60), QColor(44, 44, 44));

// What that paints in an area of its own over a window.
template <typename Paint>
QImage painted(const QStyleOption &option, const Paint &paint,
               qreal ratio = 1) {
    QImage picture(option.rect.size() * ratio,
                   QImage::Format_ARGB32_Premultiplied);
    picture.setDevicePixelRatio(ratio);
    picture.fill(option.palette.color(QPalette::Window));
    QPainter painter(&picture);
    paint(painter);
    return picture;
}

OPENSCP_TEST(testTheEdgeOfAFieldCanBeSeenInTheDark, test) {
    const std::unique_ptr<QStyle> style = fusionStyle();
    const auto isLighter = [&](const QPalette &theme, const auto &paint,
                               QStyleOption &option) {
        option.palette = theme;
        option.rect = QRect(0, 0, 60, 26);
        option.state = QStyle::State_Enabled;
        const QImage picture = painted(option, paint);
        return picture.pixelColor(0, 13).lightness() >
               theme.color(QPalette::Window).lightness() + 30;
    };
    QStyleOptionFrame field;
    for (const auto element : {QStyle::PE_FrameLineEdit, QStyle::PE_Frame,
                               QStyle::PE_IndicatorCheckBox}) {
        QStyleOptionButton box;
        QStyleOption &option = element == QStyle::PE_IndicatorCheckBox
                                   ? static_cast<QStyleOption &>(box)
                                   : field;
        test.check(isLighter(
                       kDarkTheme,
                       [&](QPainter &painter) {
                           style->drawPrimitive(element, &option, &painter);
                       },
                       option),
                   "it should be lighter than a dark window: " +
                       std::to_string(element));
    }
    QStyleOptionSpinBox number;
    number.frame = true;
    test.check(isLighter(
                   kDarkTheme,
                   [&](QPainter &painter) {
                       style->drawComplexControl(QStyle::CC_SpinBox, &number,
                                                 &painter);
                   },
                   number),
               "that of a number should too");
}

OPENSCP_TEST(testTheBoxOfALongCheckIsBesideItsFirstLine, test) {
    const std::unique_ptr<QStyle> style = fusionStyle();
    QCheckBox check(QStringLiteral("First\nSecond\nThird"));
    check.setStyle(style.get());
    check.setPalette(kLightTheme);
    check.resize(check.sizeHint());
    const QImage picture = check.grab().toImage();
    int first = picture.height();
    int last = 0;
    for (int y = 0; y < picture.height(); ++y) {
        if (picture.pixelColor(1, y) == picture.pixelColor(1, 0))
            continue;
        first = qMin(first, y);
        last = y;
    }
    test.check(first < last && last < picture.height() / 2,
               "it should not be halfway down the text");
}

OPENSCP_TEST(testAPressedButtonIsLighterInTheDark, test) {
    const std::unique_ptr<QStyle> style = fusionStyle();
    QStyleOptionButton button;
    button.rect = QRect(0, 0, 60, 26);
    button.palette = kDarkTheme;
    const auto lightness = [&](QStyle::State state) {
        button.state = QStyle::State_Enabled | state;
        return painted(button,
                       [&](QPainter &painter) {
                           style->drawPrimitive(QStyle::PE_PanelButtonCommand,
                                                &button, &painter);
                       })
            .pixelColor(30, 13)
            .lightness();
    };
    test.check(lightness(QStyle::State_On) > lightness(QStyle::State_None) + 15,
               "the filter in use should stand out from the others");
}

OPENSCP_TEST(testAProgressBarCanBeReadInAChosenRow, test) {
    const std::unique_ptr<QStyle> style = fusionStyle();
    QStyleOptionProgressBar bar;
    bar.rect = QRect(0, 0, 100, 20);
    bar.palette = kLightTheme;
    bar.palette.setColor(QPalette::Highlight, Qt::red);
    bar.palette.setColor(QPalette::HighlightedText, Qt::white);
    bar.maximum = 100;
    const auto colorAt = [&](int x, int progress, QStyle::State state) {
        bar.progress = progress;
        bar.state = QStyle::State_Enabled | QStyle::State_Horizontal | state;
        return painted(bar,
                       [&](QPainter &painter) {
                           if (state.testFlag(QStyle::State_Selected))
                               painter.fillRect(bar.rect, Qt::red);
                           style->drawControl(QStyle::CE_ProgressBar, &bar,
                                              &painter);
                       })
            .pixelColor(x, 10);
    };
    test.check(colorAt(25, 50, {}) == QColor(Qt::red) &&
                   colorAt(75, 50, {}) != QColor(Qt::red),
               "it should be full as far as it has gone");
    bool untouched = true;
    for (int x = 1; x < 10; ++x)
        untouched = untouched && colorAt(x, 0, {}).saturation() == 0;
    test.check(untouched, "at 0 % nothing should be marked as done");
    test.check(colorAt(25, 50, QStyle::State_Selected) == QColor(Qt::white) &&
                   colorAt(75, 50, QStyle::State_Selected) != QColor(Qt::white),
               "over the color of the row, it should have another");
}

OPENSCP_TEST(testABarWithNoKnownEndDoesNotLookDone, test) {
    const std::unique_ptr<QStyle> style = fusionStyle();
    QProgressBar bar;
    bar.setStyle(style.get());
    QPalette colors = kLightTheme;
    colors.setColor(QPalette::Highlight, Qt::red);
    bar.setPalette(colors);
    bar.setRange(0, 0);
    bar.resize(200, 20);
    const QImage picture = bar.grab().toImage();
    int done = 0;
    for (int x = 0; x < picture.width(); ++x)
        done += picture.pixelColor(x, picture.height() / 2) == QColor(Qt::red);
    test.check(done > 0 && done < picture.width() / 2,
               "only a part of it should have the color of what is done");
}

OPENSCP_TEST(testTheCurrentRowHasALineAroundIt, test) {
    const std::unique_ptr<QStyle> style = fusionStyle();
    QListWidget list;
    QStyleOptionFocusRect focus;
    focus.rect = QRect(0, 0, 100, 24);
    focus.palette = kLightTheme;
    focus.palette.setColor(QPalette::Highlight, Qt::red);
    focus.state = QStyle::State_Enabled | QStyle::State_KeyboardFocusChange;
    const auto picture = [&] {
        return painted(focus, [&](QPainter &painter) {
            style->drawPrimitive(QStyle::PE_FrameFocusRect, &focus, &painter,
                                 &list);
        });
    };
    const QColor window = kLightTheme.color(QPalette::Window);
    test.check(picture().pixelColor(50, 0) != window &&
                   picture().pixelColor(50, 12) == window,
               "it should not look chosen");
    list.setProperty(openscpui::kSectionListProperty, true);
    test.check(picture().pixelColor(50, 3) == window,
               "the chosen section should not need it");
    list.setAttribute(Qt::WA_KeyboardFocusChange);
    test.check(picture().pixelColor(50, 3) != window,
               "unless the keyboard is in use");
}

OPENSCP_TEST(testATitleStartsWhereTheWordsUnderItDo, test) {
    const std::unique_ptr<QStyle> style = fusionStyle();
    QTreeWidget list;
    list.setStyle(style.get());
    list.header()->setStyle(style.get());
    list.header()->setFont(list.font());
    list.setFrameShape(QFrame::NoFrame);
    list.setHeaderLabels({QString(), QStringLiteral("Modified")});
    new QTreeWidgetItem(&list, {QString(), QStringLiteral("Modified")});
    list.resize(300, 100);
    list.show();
    const int column = list.header()->sectionPosition(1);
    const auto start = [&](const QImage &picture, int middle) {
        const qreal ratio = picture.devicePixelRatio();
        int x = static_cast<int>((column + 1) * ratio);
        const int y = static_cast<int>(middle * ratio);
        const QColor background = picture.pixelColor(x, y);
        while (x < picture.width() && picture.pixelColor(x, y) == background)
            ++x;
        return x;
    };
    const int title =
        start(list.header()->grab().toImage(), list.header()->height() / 2);
    const int words =
        start(list.viewport()->grab().toImage(),
              list.visualItemRect(list.topLevelItem(0)).center().y());
    test.check(qAbs(title - words) <= 1,
               std::to_string(title) + " and " + std::to_string(words));
}

OPENSCP_TEST(testTheLineUnderTheMenusIsWholeAt200Percent, test) {
    const std::unique_ptr<QStyle> style = fusionStyle();
    QStyleOptionMenuItem title;
    title.rect = QRect(0, 0, 40, 22);
    title.palette = kLightTheme;
    title.state = QStyle::State_Enabled;
    title.text = QStringLiteral("File");
    const QImage picture = painted(
        title,
        [&](QPainter &painter) {
            style->drawControl(QStyle::CE_MenuBarItem, &title, &painter);
        },
        2);
    bool whole = true;
    for (int x = 0; x < picture.width(); ++x)
        whole = whole && picture.pixelColor(x, 43) == picture.pixelColor(0, 43);
    test.check(whole && picture.pixelColor(0, 43) !=
                            kLightTheme.color(QPalette::Window),
               "it should reach the title that follows");
}

OPENSCP_TEST(testTheColorsThatADesktopDoesNotGiveAreReplaced, test) {
    const std::unique_ptr<QStyle> style = fusionStyle();
    // As the theme of GNOME does.
    const QPalette before = QToolTip::palette();
    QPalette yellow = kLightTheme;
    yellow.setColor(QPalette::ToolTipBase, QColor(255, 255, 220));
    yellow.setColor(QPalette::ToolTipText, Qt::black);
    QToolTip::setPalette(yellow);
    QToolTip::showText(QPoint(), QStringLiteral("Upload"));
    QWidget *note = nullptr;
    for (QWidget *top : QApplication::topLevelWidgets())
        if (top->inherits("QTipLabel"))
            note = top;
    test.check(note != nullptr, "there should be a note");
    if (note) {
        style->polish(note);
        test.check(note->palette().color(QPalette::ToolTipBase).lightness() <
                           64 &&
                       note->palette().color(QPalette::ToolTipText) ==
                           QColor(Qt::white),
                   "a note should not be yellow");
    }
    QToolTip::hideText();
    QToolTip::setPalette(before);

    QPalette theme = kLightTheme;
    theme.setColor(QPalette::Link, Qt::blue);
    style->polish(theme);
    test.check(theme.color(QPalette::Link) != QColor(Qt::blue),
               "nor a link pure blue");
    theme.setColor(QPalette::Link, Qt::darkGreen);
    style->polish(theme);
    test.check(theme.color(QPalette::Link) == QColor(Qt::darkGreen),
               "those of the desktop should stay");
}

#ifdef Q_OS_MACOS
// Without its own platform, macOS does not draw its controls.
bool drawsMacControls(openscp::test::TestContext &test) {
    const bool draws =
        QGuiApplication::platformName() == QLatin1String("cocoa");
    if (!draws)
        test.skip("only the cocoa platform draws the controls of macOS");
    return draws;
}

// The style over the controls of macOS, whatever the tests run with.
std::unique_ptr<QStyle> macStyle() {
    auto style = std::make_unique<openscpui::MacAppStyle>();
    style->setBaseStyle(QStyleFactory::create(QStringLiteral("macos")));
    return style;
}

// The rows of that part of a picture where something is painted, as its first
// one and the one after its last.
std::pair<int, int> paintedRows(const QImage &picture, const QRect &area) {
    const qreal ratio = picture.devicePixelRatio();
    const auto colorAt = [&](int x, int y) {
        return picture.pixelColor((QPointF(x, y) * ratio).toPoint());
    };
    const QColor background = colorAt(area.left(), area.top());
    std::pair<int, int> rows{-1, -1};
    for (int y = area.top(); y <= area.bottom(); ++y) {
        for (int x = area.left(); x <= area.right(); ++x) {
            if (colorAt(x, y) == background)
                continue;
            if (rows.first < 0)
                rows.first = y;
            rows.second = y + 1;
            break;
        }
    }
    return rows;
}

OPENSCP_TEST(testEachRowShowsItsCheckBox, test) {
    // On macOS 27, Qt painted all of them in the corner of the list.
    if (!drawsMacControls(test))
        return;
    const std::unique_ptr<QStyle> style = macStyle();
    QListWidget list;
    list.setStyle(style.get());
    for (int row = 0; row < 4; ++row) {
        auto *item = new QListWidgetItem(QStringLiteral("Row"), &list);
        item->setCheckState(Qt::Checked);
    }
    list.resize(200, 160);
    const QImage picture = list.viewport()->grab().toImage();
    for (int row = 0; row < list.count(); ++row) {
        QRect box = list.visualItemRect(list.item(row));
        box.setWidth(20);
        test.check(paintedRows(picture, box).first >= 0,
                   "row " + std::to_string(row) + " should show its check box");
    }
}

OPENSCP_TEST(testTheControlsOfARowLineUp, test) {
    // Qt measures the controls of macOS 26 as those of before.
    if (!drawsMacControls(test))
        return;
    const std::unique_ptr<QStyle> style = macStyle();
    QWidget row;
    auto *layout = new QHBoxLayout(&row);
    auto *list = new QComboBox;
    list->addItem(QStringLiteral("SFTP"));
    for (QWidget *control :
         {static_cast<QWidget *>(new QLineEdit(QStringLiteral("Text"))),
          static_cast<QWidget *>(new QPushButton(QStringLiteral("Choose"))),
          static_cast<QWidget *>(list)}) {
        control->setStyle(style.get());
        layout->addWidget(control);
    }
    row.resize(400, 60);
    const QImage picture = row.grab().toImage();
    int first = 0;
    for (int index = 0; index < layout->count(); ++index) {
        const auto [top, bottom] =
            paintedRows(picture, layout->itemAt(index)->widget()->geometry());
        test.check(top >= 0, "each control should be painted");
        // Twice the row where its middle is.
        const int middle = top + bottom;
        if (index == 0)
            first = middle;
        test.check(qAbs(middle - first) <= 2,
                   "a control should be halfway down the one beside it");
    }
}
#endif

} // namespace

int main(int argc, char **argv) {
    openscp::test::TestHarness harness("application style");
    return harness.runWithApplication<QApplication>(argc, argv);
}
