// The application's style: what it changes in the one of the system.
#include "TestHarness.hpp"
#include "widgets/common/AppStyle.hpp"

#include <QApplication>
#include <QImage>
#include <QListWidget>
#include <QPainter>
#include <QStyleOption>

#include <memory>

#ifdef Q_OS_MACOS
#include "widgets/common/MacAppStyle.hpp"

#include <QComboBox>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QStyleFactory>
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
